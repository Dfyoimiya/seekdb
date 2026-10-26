// 检索质量评测：Recall@K / nDCG@K / MRR / Precision@K。
//
// 用法：
//   node scripts/eval.mjs                      # 用离线哈希向量跑通指标代码（⚠️ 数字不代表模型质量）
//   node scripts/eval.mjs --ft or --ft off     # 消融：混合检索 vs 纯向量
//   node scripts/eval.mjs --vectors qvec.json  # 用浏览器导出的真实 query 向量（{queryEmbeddings:{query:[...]}}）
//
// 说明：评测只统计"seekdb 返回的顺序"，脚本内不做任何重排/融合，保证指标反映数据库真实检索能力。
import fs from 'node:fs/promises';
import path from 'node:path';
import { config, ROOT } from '../server/config.mjs';
import * as store from '../server/seekdb-store.mjs';

const arg = (name, fb) => {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 ? process.argv[i + 1] : fb;
};
const hasFlag = (n) => process.argv.includes(`--${n}`);

const EVAL_FILE = path.join(ROOT, 'benchmarks', 'eval_queries.json');

function hashVector(text, dim) {
  const v = new Float64Array(dim);
  const s = String(text ?? '').toLowerCase();
  const chars = [...s];
  const feat = (key, w) => {
    let h = 2166136261;
    for (let k = 0; k < key.length; k++) { h ^= key.charCodeAt(k); h = Math.imul(h, 16777619); }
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

const relOf = (graded, docId) => graded?.[docId] ?? 0;

/** 把 seekdb 返回的 hits 映射成 doc_id 序列（分块 id 形如 kb-03#c0）。 */
const docOf = (hit) => hit?.metadata?.doc_id ?? String(hit?.id ?? '').split('#')[0];

/**
 * 同一篇文档可能有多个分块同时命中，doc 级指标必须先按 doc_id 去重（保留首次出现的位置），
 * 否则 nDCG 的增益会被重复计入而大于 1。
 */
const dedupeDocs = (ids) => {
  const seen = new Set();
  const out = [];
  for (const id of ids) {
    if (seen.has(id)) continue;
    seen.add(id);
    out.push(id);
  }
  return out;
};

function recallAtK(docs, graded, k) {
  const rel = new Set(Object.keys(graded).filter((d) => relOf(graded, d) > 0));
  if (!rel.size) return 1;
  const top = new Set(docs.slice(0, k).filter((d) => rel.has(d)));
  return top.size / rel.size;
}

function precisionAtK(docs, graded, k) {
  const top = docs.slice(0, k);
  if (!top.length) return 0;
  return top.filter((d) => relOf(graded, d) > 0).length / k;
}

function dcg(rels) {
  return rels.reduce((sum, rel, i) => sum + (2 ** rel - 1) / Math.log2(i + 2), 0);
}

function ndcgAtK(docs, graded, k) {
  const gains = docs.slice(0, k).map((d) => relOf(graded, d));
  const ideal = Object.values(graded).filter((r) => r > 0).sort((a, b) => b - a).slice(0, k);
  const idcg = dcg(ideal);
  return idcg === 0 ? 0 : dcg(gains) / idcg;
}

function mrr(docs, graded) {
  const idx = docs.findIndex((d) => relOf(graded, d) > 0);
  return idx < 0 ? 0 : 1 / (idx + 1);
}

const mean = (xs) => (xs.length ? xs.reduce((a, b) => a + b, 0) / xs.length : 0);
const median = (xs) => {
  if (!xs.length) return 0;
  const s = [...xs].sort((a, b) => a - b);
  const m = Math.floor(s.length / 2);
  return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2;
};

async function main() {
  const spec = JSON.parse(await fs.readFile(EVAL_FILE, 'utf8'));
  const K = Number(arg('k', 10));
  const ftMode = arg('ft', config.search.ftMode);
  const vectorsFile = arg('vectors', null);
  const isHash = !vectorsFile;
  if (isHash) {
    console.log('⚠️ 未提供 --vectors：使用离线哈希占位向量，指标仅验证评测代码，不代表模型检索质量。');
  }

  const storeStats = await store.stats();
  if (!storeStats.ok || !storeStats.count) {
    throw new Error(`集合为空或不可用：${JSON.stringify(storeStats).slice(0, 200)}。先运行 node scripts/import.mjs`);
  }
  console.log(`[eval] collection=${storeStats.collection} count=${storeStats.count} dim=${storeStats.dimension} ftMode=${ftMode} K=${K}`);

  let queryVectors = null;
  if (vectorsFile) {
    const raw = JSON.parse(await fs.readFile(String(vectorsFile), 'utf8'));
    queryVectors = raw.queryEmbeddings || raw;
  }

  const rows = [];
  for (const q of spec.queries) {
    const vec = queryVectors ? queryVectors[q.query] : hashVector(q.query, config.embed.dimension);
    if (!vec) throw new Error(`向量文件缺少 query：「${q.query}」`);
    const out = await store.hybridSearch({
      queryText: q.query,
      queryEmbedding: vec,
      topK: K,
      ftMode,
      candidateLimit: storeStats.dimension ? Number(arg('candidates', config.search.candidateLimit)) : undefined,
    });
    const chunkIds = out.hits.map((h) => h.id);
    const docs = dedupeDocs(out.hits.map(docOf));
    const row = {
      id: q.id,
      type: q.type,
      query: q.query,
      fulltext_query: out.fulltextQuery,
      seekdb_search_ms: Number(out.timings.seekdb_search_ms.toFixed(2)),
      top_docs: docs,
      top_chunks: chunkIds,
      top_ids: out.hits.map((h) => h.id),
      top_scores: out.hits.map((h) => h.score),
      recall: recallAtK(docs, q.graded, K),
      precision: precisionAtK(docs, q.graded, K),
      ndcg: ndcgAtK(docs, q.graded, K),
      mrr: mrr(docs, q.graded),
      hit_target: docs.some((d) => relOf(q.graded, d) === 2),
    };
    rows.push(row);
    console.log(`  ${q.id} [${q.type}] R@${K}=${row.recall.toFixed(2)} nDCG@${K}=${row.ndcg.toFixed(3)} | top=${docs.slice(0, 3).join(',')} | target=${row.hit_target ? '✅' : '❌'}`);
  }

  const byType = {};
  for (const t of ['keyword', 'semantic', 'mixed']) {
    const sub = rows.filter((r) => r.type === t);
    if (sub.length) {
      byType[t] = {
        n: sub.length,
        recall: mean(sub.map((r) => r.recall)),
        ndcg: mean(sub.map((r) => r.ndcg)),
        mrr: mean(sub.map((r) => r.mrr)),
      };
    }
  }

  const summary = {
    at: new Date().toISOString(),
    mode: isHash ? 'hash-placeholder（不代表模型质量）' : `vectors:${vectorsFile}`,
    ftMode,
    K,
    seekdb: `${config.seekdb.host}:${config.seekdb.port}/${config.seekdb.database}`,
    collection: storeStats.collection,
    docs: storeStats.count,
    metrics: {
      [`recall@${K}`]: mean(rows.map((r) => r.recall)),
      [`precision@${K}`]: mean(rows.map((r) => r.precision)),
      [`ndcg@${K}`]: mean(rows.map((r) => r.ndcg)),
      mrr: mean(rows.map((r) => r.mrr)),
      target_hit_rate: mean(rows.map((r) => (r.hit_target ? 1 : 0))),
      seekdb_search_ms_median: median(rows.map((r) => r.seekdb_search_ms)),
    },
    by_type: byType,
    queries: rows,
  };

  console.log(`\n[eval] 汇总（${summary.mode}）`);
  console.log(`  Recall@${K}=${summary.metrics[`recall@${K}`].toFixed(3)}  nDCG@${K}=${summary.metrics[`ndcg@${K}`].toFixed(3)}  MRR=${summary.metrics.mrr.toFixed(3)}  targetHit=${summary.metrics.target_hit_rate.toFixed(3)}`);
  for (const [t, m] of Object.entries(byType)) {
    console.log(`  [${t}] n=${m.n} Recall=${m.recall.toFixed(3)} nDCG=${m.ndcg.toFixed(3)} MRR=${m.mrr.toFixed(3)}`);
  }
  console.log(`  seekdb 检索中位延迟 ${summary.metrics.seekdb_search_ms_median.toFixed(1)}ms`);

  const outFile = arg('out', path.join(ROOT, 'benchmarks', `eval_result_${ftMode}${isHash ? '_hash' : ''}.json`));
  await fs.writeFile(outFile, JSON.stringify(summary, null, 2), 'utf8');
  console.log(`[eval] 已写入 ${outFile}`);
  await store.close();
  if (hasFlag('fail-on-empty') && !rows.length) process.exit(1);
}

main().catch(async (err) => {
  console.error('[eval] ❌', err?.message || err);
  await store.close().catch(() => {});
  process.exit(1);
});
