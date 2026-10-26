// 语料导入脚本：建库 → 建集合（HNSW 向量索引 + ik 全文索引）→ 写入 → 刷新索引 → 冒烟检索。
//
// ⚠️ 关于「向量从哪来」：
//   正式链路是浏览器本地推理（web/ + /api/import）。本脚本用于①在没有浏览器时验证 seekdb 侧链路，
//   ②把浏览器导出的向量批量灌库。三种向量来源：
//     --embed hash         （默认）离线哈希占位向量，仅验证链路，**不得用于上报检索质量/吞吐**
//     --vectors <file>     读取浏览器导出的向量 JSON（{ids:[], embeddings:[[]]}），这是真实模型向量
//     --embed transformers 若本机装了 @huggingface/transformers，则用同一模型在 Node 侧推理
//
// 用法：
//   node scripts/import.mjs                        # 默认 hash + 16 篇示例语料
//   node scripts/import.mjs --reset                # 先删集合再导入
//   node scripts/import.mjs --vectors vectors.json # 用浏览器导出的真实向量
//   SEEKDB_HOST=107.174.69.137 node scripts/import.mjs --reset
import fs from 'node:fs/promises';
import { config } from '../server/config.mjs';
import { CORPUS, buildChunks } from './corpus.mjs';
import * as store from '../server/seekdb-store.mjs';

function arg(name, fallback) {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 ? (process.argv[i + 1] ?? true) : fallback;
}
const hasFlag = (name) => process.argv.includes(`--${name}`);

/** 离线哈希向量（与 web/embed.js 的 HashEmbedder 同算法），仅用于链路验证。 */
function hashVector(text, dim) {
  const v = new Float64Array(dim);
  const s = String(text ?? '').toLowerCase();
  const chars = [...s];
  const feat = (key, w) => {
    let h = 2166136261;
    for (let i = 0; i < key.length; i++) { h ^= key.charCodeAt(i); h = Math.imul(h, 16777619); }
    v[Math.abs(h) % dim] += w;
  };
  for (let i = 0; i < chars.length; i++) {
    feat(chars[i], 0.3);
    if (i + 1 < chars.length) feat(chars[i] + chars[i + 1], 1.0);
  }
  for (const w of s.split(/[^a-z0-9]+/).filter(Boolean)) feat(w, 1.5);
  let n = 0;
  for (let i = 0; i < v.length; i++) n += v[i] * v[i];
  n = Math.sqrt(n) || 1;
  return Array.from(v, (x) => x / n);
}

async function nodeTransformersEmbedder(texts) {
  const { pipeline } = await import('@huggingface/transformers');
  const pipe = await pipeline('feature-extraction', config.embed.model, {
    dtype: config.embed.dtype === 'auto' ? 'q8' : config.embed.dtype,
  });
  const out = await pipe(texts, { pooling: 'mean', normalize: true });
  const data = out.tolist();
  return Array.isArray(data[0][0]) ? data[0] : data;
}

const now = () => performance.now();

async function main() {
  const chunks = buildChunks(CORPUS);
  console.log(`[corpus] ${CORPUS.length} 篇 → ${chunks.length} 个分块`);
  console.log(`[seekdb] ${config.seekdb.user}@${config.seekdb.host}:${config.seekdb.port}/${config.seekdb.database} collection=${config.collection} dim=${config.embed.dimension}`);

  if (hasFlag('reset')) {
    const r = await store.reset();
    console.log(`[reset] dropped=${r.dropped} (${r.collection})`);
  }

  const mode = arg('embed', 'hash');
  const vectorsFile = arg('vectors', null);
  const t0 = now();
  let embeddings;
  if (vectorsFile) {
    const raw = JSON.parse(await fs.readFile(String(vectorsFile), 'utf8'));
    const byId = new Map();
    (raw.ids || []).forEach((id, i) => byId.set(id, raw.embeddings[i]));
    embeddings = chunks.map((c) => byId.get(c.id));
    const missing = embeddings.filter((v) => !v);
    if (missing.length) throw new Error(`向量文件缺少 ${missing.length} 个分块的向量（ids 必须与 corpus 的 chunk id 一致）`);
    console.log(`[embed] 使用 ${vectorsFile} 中的真实模型向量（${embeddings.length} 条）`);
  } else if (mode === 'transformers') {
    console.log('[embed] 使用 @huggingface/transformers 在 Node 侧推理（需先 npm i @huggingface/transformers）');
    embeddings = await nodeTransformersEmbedder(chunks.map((c) => c.text));
  } else {
    console.log('[embed] ⚠️ 使用离线哈希占位向量（非模型推理，仅验证 seekdb 链路；不要用这些数字上报质量/吞吐）');
    embeddings = chunks.map((c) => hashVector(c.text, config.embed.dimension));
  }
  const embedMs = now() - t0;
  console.log(`[embed] ${embeddings.length} 条，耗时 ${embedMs.toFixed(1)}ms（${(embeddings.length / (embedMs / 1000)).toFixed(1)} 条/秒）`);

  const t1 = now();
  const res = await store.addDocuments({
    ids: chunks.map((c) => c.id),
    documents: chunks.map((c) => c.text),
    metadatas: chunks.map((c) => c.metadata),
    embeddings,
    refresh: true,
    mode: hasFlag('add') ? 'add' : 'upsert',
  });
  const totalMs = now() - t1;
  console.log(`[write] ${res.inserted} 条写入 ${res.timings.write_ms.toFixed(1)}ms；refresh_index ${res.timings.refresh_ms.toFixed(1)}ms；合计 ${totalMs.toFixed(1)}ms`);

  const stats = await store.stats();
  console.log(`[stats] collection=${stats.collection} count=${stats.count} dim=${stats.dimension} distance=${stats.distance}`);

  // 冒烟检索：一条查询验证「写入 → refresh → 可检索」
  const probeQuery = '怎样让新导入的文档马上能被搜到';
  const qvec = vectorsFile
    ? (JSON.parse(await fs.readFile(String(vectorsFile), 'utf8')).queryEmbeddings?.[probeQuery] ?? hashVector(probeQuery, config.embed.dimension))
    : hashVector(probeQuery, config.embed.dimension);
  const hits = await store.hybridSearch({ queryText: probeQuery, queryEmbedding: qvec, topK: 5, explain: true });
  console.log(`\n[smoke] query="${probeQuery}" fulltextQuery=${hits.fulltextQuery} seekdb ${hits.timings.seekdb_search_ms.toFixed(1)}ms`);
  for (const h of hits.hits) {
    console.log(`  #${h.rank} score=${h.score} ${h.metadata?.title ?? h.id} | ${String(h.document).slice(0, 46)}`);
  }
  if (hits.sql?.sql) {
    console.log(`\n[default] seekdb 生成的混合检索 SQL（表 ${hits.sql.table}）：\n${hits.sql.sql.slice(0, 700)}`);
  }

  const summary = {
    at: new Date().toISOString(),
    seekdb: `${config.seekdb.host}:${config.seekdb.port}/${config.seekdb.database}`,
    collection: config.collection,
    docs: CORPUS.length,
    chunks: chunks.length,
    embed_mode: vectorsFile ? `vectors:${vectorsFile}` : mode,
    timings: { embed_ms: embedMs, ...res.timings, write_total_ms: totalMs, smoke_search_ms: hits.timings.seekdb_search_ms },
    smoke_hits: hits.hits.map((h) => ({ rank: h.rank, id: h.id, score: h.score, doc_id: h.metadata?.doc_id })),
  };
  console.log(`\n[summary]\n${JSON.stringify(summary, null, 2)}`);
  await store.close();
}

main().catch(async (err) => {
  console.error('[import] 失败：', err?.message || err);
  if (/ECONNREFUSED|ETIMEDOUT|connect/i.test(String(err?.message))) {
    console.error('[import] 提示：确认 seekdb server 已启动、2881 端口可达，并设置 SEEKDB_HOST/PORT/USER/PASSWORD。');
  }
  await store.close().catch(() => {});
  process.exit(1);
});
