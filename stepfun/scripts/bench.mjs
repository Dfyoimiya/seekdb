// seekdb 侧基准：写入 / 索引刷新 / 混合检索延迟（重复 N 次取中位数）。
//
// 只测「服务端数据层」。浏览器端的模型下载、加载、向量化吞吐必须在浏览器里用页面顶部的
// 阶段耗时面板测（见 README「性能测试怎么做」与 benchmarks/bench_plan.md）。
//
// 用法：
//   node scripts/bench.mjs --runs 5
//   node scripts/bench.mjs --vectors vectors.json --runs 5   # 用真实模型向量（推荐）
//   node scripts/bench.mjs --out benchmarks/results_seekdb.json
import fs from 'node:fs/promises';
import path from 'node:path';
import { config, ROOT } from '../server/config.mjs';
import { CORPUS, buildChunks } from './corpus.mjs';
import * as store from '../server/seekdb-store.mjs';

const arg = (name, fb) => {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 ? process.argv[i + 1] : fb;
};

const median = (xs) => {
  const s = [...xs].sort((a, b) => a - b);
  const m = Math.floor(s.length / 2);
  return s.length % 2 ? s[m] : (s[m - 1] + s[m]) / 2;
};
const p95 = (xs) => {
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.ceil(s.length * 0.95) - 1)];
};
const round = (x, d = 2) => Number(Number(x).toFixed(d));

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

async function main() {
  const runs = Number(arg('runs', 5));
  const vectorsFile = arg('vectors', null);
  const chunks = buildChunks(CORPUS);
  const evalSpec = JSON.parse(await fs.readFile(path.join(ROOT, 'benchmarks', 'eval_queries.json'), 'utf8'));

  let embeddings;
  let queryVectors;
  let mode = 'hash-placeholder';
  if (vectorsFile) {
    const raw = JSON.parse(await fs.readFile(String(vectorsFile), 'utf8'));
    const byId = new Map((raw.ids || []).map((id, i) => [id, raw.embeddings[i]]));
    embeddings = chunks.map((c) => byId.get(c.id));
    queryVectors = raw.queryEmbeddings || {};
    if (embeddings.some((v) => !v)) throw new Error('向量文件缺少部分分块向量');
    mode = `vectors:${vectorsFile}`;
  } else {
    embeddings = chunks.map((c) => hashVector(c.text, config.embed.dimension));
    queryVectors = Object.fromEntries(evalSpec.queries.map((q) => [q.query, hashVector(q.query, config.embed.dimension)]));
    console.log('⚠️ 未提供 --vectors：使用哈希占位向量，仅测 seekdb 延迟（与模型无关，可复现）。');
  }

  console.log(`[bench] collection=${config.collection} dim=${config.embed.dimension} runs=${runs}`);
  await store.reset();

  // ── 1. 写入 + 刷新（重复 runs 次，每次都 reset 后全量写入，取中位数）
  const writeRuns = [];
  const refreshRuns = [];
  for (let i = 0; i < runs; i++) {
    await store.reset();
    const res = await store.addDocuments({
      ids: chunks.map((c) => c.id),
      documents: chunks.map((c) => c.text),
      metadatas: chunks.map((c) => c.metadata),
      embeddings,
      refresh: true,
      mode: 'add',
    });
    writeRuns.push(res.timings.write_ms);
    refreshRuns.push(res.timings.refresh_ms);
    console.log(`  run#${i + 1} write=${round(res.timings.write_ms)}ms refresh=${round(res.timings.refresh_ms)}ms`);
  }

  // ── 2. 查询延迟（所有评测 query × runs，取中位数/p95）
  const searchMs = [];
  const embedMs = [];
  const hybridVsVector = [];
  for (let i = 0; i < runs; i++) {
    for (const q of evalSpec.queries) {
      const vec = queryVectors[q.query];
      if (!vec) continue;
      const out = await store.hybridSearch({ queryText: q.query, queryEmbedding: vec, topK: config.search.topK, ftMode: 'or' });
      searchMs.push(out.timings.seekdb_search_ms);
      hybridVsVector.push({ q: q.id, hybrid_ms: out.timings.seekdb_search_ms, hybrid_tops: out.hits.slice(0, 3).map((h) => h.id) });
    }
  }

  const rerank = [];
  for (let i = 0; i < Math.min(runs, 3); i++) {
    for (const q of evalSpec.queries.slice(0, 5)) {
      const vec = queryVectors[q.query];
      if (!vec) continue;
      const out = await store.hybridSearch({ queryText: q.query, queryEmbedding: vec, topK: config.search.topK, ftMode: 'off' });
      rerank.push({ q: q.id, vector_only_ms: out.timings.seekdb_search_ms, vector_only_tops: out.hits.slice(0, 3).map((h) => h.id) });
    }
  }

  const explain = await store.explainHybridSql(
    evalSpec.queries[0].query,
    queryVectors[evalSpec.queries[0].query] ?? hashVector(evalSpec.queries[0].query, config.embed.dimension),
    { topK: config.search.topK },
  );

  const stats = await store.stats();
  const result = {
    at: new Date().toISOString(),
    mode,
    note: mode.startsWith('hash') ? '哈希占位向量：延迟数据可复现，但检索质量无意义' : '真实模型向量（由浏览器端推理导出）',
    env: {
      seekdb: `${config.seekdb.host}:${config.seekdb.port}/${config.seekdb.database}`,
      collection: stats.collection,
      physical_table: stats.physical_table,
      dimension: config.embed.dimension,
      distance: 'cosine',
      hnsw: stats.schema?.hnsw,
      fulltext: stats.schema?.fulltext,
      rrf: config.search.rrf,
      run_mode: process.platform === 'win32' ? 'windows-node' : `${process.platform}-node`,
      node: process.version,
      docs: CORPUS.length,
      chunks: chunks.length,
    },
    write: {
      runs: writeRuns.map((x) => round(x)),
      median_ms: round(median(writeRuns)),
      p95_ms: round(p95(writeRuns)),
      per_chunk_ms_median: round(median(writeRuns) / chunks.length),
    },
    refresh_index: {
      runs: refreshRuns.map((x) => round(x)),
      median_ms: round(median(refreshRuns)),
      p95_ms: round(p95(refreshRuns)),
    },
    hybrid_search: {
      samples: searchMs.length,
      median_ms: round(median(searchMs)),
      p95_ms: round(p95(searchMs)),
      min_ms: round(Math.min(...searchMs)),
      max_ms: round(Math.max(...searchMs)),
    },
    vector_only_search: {
      samples: rerank.length,
      median_ms: round(median(rerank.map((r) => r.vector_only_ms))),
    },
    samples: { hybrid: hybridVsVector, vector_only: rerank },
    explain_sql_available: Boolean(explain?.sql),
    explain_sql_head: (explain?.sql || '').slice(0, 1200),
  };

  const outFile = arg('out', path.join(ROOT, 'benchmarks', 'results_seekdb.json'));
  await fs.writeFile(outFile, JSON.stringify(result, null, 2), 'utf8');
  console.log(`\n[bench] write median=${result.write.median_ms}ms refresh median=${result.refresh_index.median_ms}ms hybrid search median=${result.hybrid_search.median_ms}ms p95=${result.hybrid_search.p95_ms}ms`);
  console.log(`[bench] 已写入 ${outFile}`);
  await store.close();
}

main().catch(async (err) => {
  console.error('[bench] ❌', err?.message || err);
  await store.close().catch(() => {});
  process.exit(1);
});
