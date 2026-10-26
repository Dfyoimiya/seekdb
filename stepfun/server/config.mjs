// 统一配置：环境变量优先，其次默认值。
// BFF(server/index.mjs)、导入脚本、评测与基准脚本共用这一份配置，保证「同一口径」。
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));

/** 交付目录根（stepfun/） */
export const ROOT = path.resolve(__dirname, '..');
export const WEB_ROOT = path.join(ROOT, 'web');

function num(v, d) {
  const n = Number(v);
  return Number.isFinite(n) ? n : d;
}

export const config = {
  http: {
    host: process.env.HOST || '127.0.0.1',
    port: num(process.env.PORT, 8787),
  },
  // seekdb 走 MySQL 协议（server 模式）。Windows 上没有嵌入式模式，只能连 server。
  seekdb: {
    host: process.env.SEEKDB_HOST || '127.0.0.1',
    port: num(process.env.SEEKDB_PORT, 2881),
    user: process.env.SEEKDB_USER || 'root',
    password: process.env.SEEKDB_PASSWORD ?? '',
    database: process.env.SEEKDB_DATABASE || 'stepfun_kb',
    // 仅 OceanBase server 模式需要；纯 seekdb server 留空
    tenant: process.env.SEEKDB_TENANT || undefined,
  },
  collection: process.env.SEEKDB_COLLECTION || 'kb_docs',
  embed: {
    // 中文小模型（24M 参数，512 维）：同一仓库同时提供 fp32/fp16/int8 ONNX，
    // 便于在完全相同的分词器与权重上做量化前后对比（题面 3.2「同一口径」）。
    // 备选：Xenova/all-MiniLM-L6-v2（384 维，英文）——换模型时同步改 EMBED_DIM 并新建集合。
    model: process.env.EMBED_MODEL || 'Xenova/bge-small-zh-v1.5',
    dimension: num(process.env.EMBED_DIM, 512),
    // fp32(基线) | fp16 | q8(INT8)
    dtype: process.env.EMBED_DTYPE || 'q8',
    // webgpu | wasm | auto
    device: process.env.EMBED_DEVICE || 'auto',
    // bge 中文模型的官方检索指令前缀，只加在 query 上（文档不加），可显著提升召回
    queryPrefix: process.env.EMBED_QUERY_PREFIX ?? '为这个句子生成表示以用于检索相关文章：',
  },
  search: {
    // 两路召回各自的候选数（送进 RRF 的 rank window）
    candidateLimit: num(process.env.CANDIDATE_LIMIT, 50),
    topK: num(process.env.TOP_K, 10),
    // RRF：score = Σ 1/(rankConstant + rank_i)
    rrf: {
      rankWindowSize: num(process.env.RRF_WINDOW, 60),
      rankConstant: num(process.env.RRF_CONSTANT, 60),
    },
    // 全文路查询串构造方式：or | and | raw | off
    ftMode: process.env.FT_MODE || 'or',
  },
  // 写入后是否自动 refresh_index（题面 3.1「索引刷新后新增内容可检索」）
  autoRefresh: process.env.AUTO_REFRESH !== '0',
};

/** 暴露给前端的安全子集（不含任何凭据）。 */
export function publicConfig() {
  return {
    model: config.embed.model,
    dimension: config.embed.dimension,
    defaultDtype: config.embed.dtype,
    defaultDevice: config.embed.device,
    queryPrefix: config.embed.queryPrefix,
    collection: config.collection,
    search: config.search,
    autoRefresh: config.autoRefresh,
    // 只暴露 host:port 便于在 UI 上显示数据层位置
    seekdb: { host: config.seekdb.host, port: config.seekdb.port, database: config.seekdb.database },
  };
}
