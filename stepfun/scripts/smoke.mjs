// 端到端冒烟自检：不依赖浏览器，验证「seekdb 连接 → 建库 → 建集合 → 写入 → refresh → 混合检索」链路。
// 用于评审在 Linux 上一键确认数据层是否可用，也用于 CI。
//
//   node scripts/smoke.mjs            # 只做连接 + 建集合 + 统计
//   node scripts/smoke.mjs --full     # 再跑一轮 hash 向量的写入/刷新/混合检索（不用于上报指标）
import { config } from '../server/config.mjs';
import * as store from '../server/seekdb-store.mjs';
import { CORPUS, buildChunks } from './corpus.mjs';

const full = process.argv.includes('--full');
const line = (s) => console.log(`[smoke] ${s}`);

function hashVector(text, dim) {
  const v = new Float64Array(dim);
  const s = String(text ?? '').toLowerCase();
  const chars = [...s];
  for (let i = 0; i < chars.length; i++) {
    const feat = (key, w) => {
      let h = 2166136261;
      for (let k = 0; k < key.length; k++) { h ^= key.charCodeAt(k); h = Math.imul(h, 16777619); }
      v[Math.abs(h) % dim] += w;
    };
    feat(chars[i], 0.3);
    if (i + 1 < chars.length) feat(chars[i] + chars[i + 1], 1.0);
  }
  for (const w of s.split(/[^a-z0-9]+/).filter(Boolean)) {
    let h = 2166136261;
    for (let k = 0; k < w.length; k++) { h ^= w.charCodeAt(k); h = Math.imul(h, 16777619); }
    v[Math.abs(h) % dim] += 1.5;
  }
  let n = 0;
  for (let i = 0; i < v.length; i++) n += v[i] * v[i];
  n = Math.sqrt(n) || 1;
  return Array.from(v, (x) => x / n);
}

async function main() {
  line(`target ${config.seekdb.user}@${config.seekdb.host}:${config.seekdb.port}/${config.seekdb.database}`);
  const health = await store.health();
  line(`health: ${JSON.stringify(health, null, 2)}`);
  if (!health.ok) {
    line('❌ seekdb 不可用，检查 SEEKDB_HOST/PORT/USER/PASSWORD 与 server 是否启动');
    process.exit(1);
  }

  if (full) {
    const chunks = buildChunks(CORPUS);
    line(`导入 ${chunks.length} 个分块（hash 占位向量，仅链路验证）…`);
    const res = await store.addDocuments({
      ids: chunks.map((c) => c.id),
      documents: chunks.map((c) => c.text),
      metadatas: chunks.map((c) => c.metadata),
      embeddings: chunks.map((c) => hashVector(c.text, config.embed.dimension)),
      refresh: true,
    });
    line(`write ${res.timings.write_ms.toFixed(1)}ms / refresh ${res.timings.refresh_ms.toFixed(1)}ms`);

    const q = '怎样让新导入的文档马上能被搜到';
    const out = await store.hybridSearch({
      queryText: q,
      queryEmbedding: hashVector(q, config.embed.dimension),
      topK: 5,
      explain: true,
    });
    line(`hybridSearch ${out.timings.seekdb_search_ms.toFixed(1)}ms，fulltextQuery="${out.fulltextQuery}"`);
    for (const h of out.hits) line(`  #${h.rank} ${h.score?.toFixed?.(6) ?? h.score} ${h.metadata?.title ?? h.id}`);
    if (out.sql?.sql) line(`seekdb 生成的 SQL:\n${out.sql.sql.slice(0, 500)}`);
    line(`stats: ${JSON.stringify(await store.stats())}`);
  }

  await store.close();
  line('✅ smoke 通过');
}

main().catch(async (err) => {
  console.error('[smoke] ❌', err?.message || err);
  await store.close().catch(() => {});
  process.exit(1);
});
