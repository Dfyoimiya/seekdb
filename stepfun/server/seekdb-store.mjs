// seekdb 数据层（服务端）：建库 → 建集合(HNSW 稠密索引 + ik 全文索引) → 写入 → refresh_index → 混合检索。
//
// 关键约束（题面 2.3 / 3.1）：
//   * 向量、原文、元数据全部落在 seekdb；
//   * 混合检索（全文 + 向量 + RRF 融合）**在 seekdb 内完成**，只调一次 collection.hybridSearch()，
//     客户端绝不"各取两路再自己拼"；
//   * 写入后显式 refresh_index()，保证新导入内容可被检索。
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { config, ROOT } from './config.mjs';

let _sdk = null;

/** 加载 seekdb SDK。优先 node_modules/seekdb；本地无安装时允许用 SEEKDB_MODULE 指向已装的 dist/index.mjs。 */
export async function loadSeekdb() {
  if (_sdk) return _sdk;
  try {
    _sdk = await import('seekdb');
  } catch (err) {
    const fallback = process.env.SEEKDB_MODULE;
    if (!fallback) {
      const hint = '\n[提示] 请先在 stepfun/ 目录执行 `npm install`（安装 seekdb ^1.4.0），'
        + '或设置环境变量 SEEKDB_MODULE 指向已安装的 seekdb/dist/index.mjs。';
      err.message = `${err.message}${hint}`;
      throw err;
    }
    _sdk = await import(pathToFileURL(path.resolve(ROOT, fallback)).href);
  }
  return _sdk;
}

const state = {
  client: null,
  collection: null,
  ensured: false,
  lastError: null,
};

const now = () => Number(process.hrtime.bigint() / 1000n) / 1000; // ms（浮点）
async function timed(fn) {
  const t0 = now();
  const value = await fn();
  return { value, ms: now() - t0 };
}

/** 确保 database 存在（幂等）。 */
export async function ensureDatabase() {
  const { SeekdbAdminClient } = await loadSeekdb();
  const { host, port, user, password, database, tenant } = config.seekdb;
  const adminArgs = { host, port, user, password };
  if (tenant) adminArgs.tenant = tenant;
  const admin = new SeekdbAdminClient(adminArgs);
  try {
    const dbs = await admin.listDatabases();
    const names = (dbs || []).map((d) => d?.name ?? d?.Database ?? d);
    if (!names.includes(database)) {
      await admin.createDatabase(database);
      return { created: true, database };
    }
    return { created: false, database };
  } catch (err) {
    // 并发/权限场景下库可能已存在，吞掉"已存在"类错误
    if (/exist/i.test(err?.message || '')) return { created: false, database };
    throw err;
  } finally {
    await admin.close().catch(() => {});
  }
}

export function collectionSchemaConfig() {
  return {
    dimension: config.embed.dimension,
    distance: 'cosine',
    hnsw: { m: 16, efConstruction: 200, efSearch: 64 },
    fulltext: { analyzer: 'ik', ikMode: 'smart' },
  };
}

/** 确保集合存在；已存在则校验维度一致（维度不一致时给出可操作报错）。 */
export async function ensureCollection({ rethrow = true } = {}) {
  if (state.collection && state.ensured) return state.collection;
  const { Schema, VectorIndexConfig, FulltextIndexConfig, SeekdbClient } = await loadSeekdb();
  try {
    await ensureDatabase();
    if (!state.client) {
      state.client = new SeekdbClient({
        host: config.seekdb.host,
        port: config.seekdb.port,
        user: config.seekdb.user,
        password: config.seekdb.password,
        database: config.seekdb.database,
        ...(config.seekdb.tenant ? { tenant: config.seekdb.tenant } : {}),
      });
    }
    const name = config.collection;
    const schema = new Schema({
      vectorIndex: new VectorIndexConfig({
        hnsw: {
          dimension: config.embed.dimension,
          distance: 'cosine',
          type: 'hnsw',
          lib: 'vsag',
          m: 16,
          ef_construction: 200,
          ef_search: 64,
        },
        // 向量一律来自浏览器端推理，服务端不做任何 embedding
        embeddingFunction: null,
      }),
      fulltextIndex: new FulltextIndexConfig('ik', { ik_mode: 'smart' }),
    });

    if (await state.client.hasCollection(name)) {
      // embeddingFunction: null → 跳过 SDK 的 embedding function 解析（否则会尝试加载 @seekdb/default-embed 做服务端推理）
      const col = await state.client.getCollection({ name, embeddingFunction: null });
      if (col.dimension && col.dimension !== config.embed.dimension) {
        throw new Error(
          `集合 ${name} 已存在但维度为 ${col.dimension}，与当前 EMBED_DIM=${config.embed.dimension} 不一致。`
          + '请删除集合（POST /api/reset）或换 SEEKDB_COLLECTION 名称。',
        );
      }
      state.collection = col;
    } else {
      state.collection = await state.client.createCollection({
        name,
        schema,
        embeddingFunction: null,
      });
    }
    state.ensured = true;
    state.lastError = null;
    return state.collection;
  } catch (err) {
    state.lastError = err;
    if (rethrow) throw err;
    return null;
  }
}

/**
 * 批量写入文档 + 向量（向量由浏览器端推理产生，随请求上传）。
 * @param {{ids:string[], documents:string[], metadatas?:object[], embeddings:number[][]}} batch
 */
export async function addDocuments(batch) {
  const col = await ensureCollection();
  const { ids, documents, embeddings } = batch || {};
  if (!Array.isArray(ids) || !Array.isArray(documents) || !Array.isArray(embeddings)) {
    throw new Error('addDocuments 需要 ids / documents / embeddings 三个数组');
  }
  if (!ids.length) throw new Error('addDocuments: 空批次');
  if (ids.length !== documents.length || ids.length !== embeddings.length) {
    throw new Error(`addDocuments: 数组长度不一致 ids=${ids.length} documents=${documents.length} embeddings=${embeddings.length}`);
  }
  for (const v of embeddings) {
    if (!Array.isArray(v) || v.length !== config.embed.dimension) {
      throw new Error(`向量维度不匹配：期望 ${config.embed.dimension}，收到 ${Array.isArray(v) ? v.length : typeof v}`);
    }
  }
  const add = await timed(() => (batch.mode === 'add' ? col.add({
    ids,
    documents,
    metadatas: batch.metadatas ?? ids.map(() => ({})),
    embeddings,
  }) : col.upsert({
    // 默认 upsert：重复导入同一批语料时不会因主键冲突失败，符合「增量写入」的要求
    ids,
    documents,
    metadatas: batch.metadatas ?? ids.map(() => ({})),
    embeddings,
  })));
  // 题面 2.3.3：写入后要显式刷新，保证新文档可被检索。批量导入时在整批写完后刷一次，避免逐条刷新的构建开销。
  const doRefresh = batch.refresh === undefined ? config.autoRefresh : Boolean(batch.refresh);
  const refresh = doRefresh ? await timed(() => col.refresh_index()) : { ms: 0, value: undefined };
  return {
    inserted: ids.length,
    timings: { write_ms: add.ms, refresh_ms: refresh.ms, write_and_refresh_ms: add.ms + refresh.ms },
    refreshed: doRefresh,
  };
}

/** 显式刷新索引（对应题面「refresh 后新增内容可检索」）。 */
export async function refreshIndex() {
  const col = await ensureCollection();
  const t0 = now();
  await col.refresh_index();
  return { refresh_ms: now() - t0 };
}

/**
 * 构造全文路的 query_string。
 * 说明：seekdb-js 把 whereDocument.$contains 原样塞进 query_string.fields=["document"]，
 * 因此这里做"去掉 query_string 元字符 + 多词用 OR 连接"的处理，兼顾中文（ik 分词）与英文。
 */
export function buildFulltextQuery(queryText, mode = config.search.ftMode) {
  const raw = String(queryText ?? '').trim();
  if (!raw) return null;
  if (mode === 'off') return null;
  if (mode === 'raw') return raw;
  const cleaned = raw
    // query_string 元字符会让解析报错，直接空格化
    .replace(/[+\-=&|><!(){}\[\]^"~*?:\\/]/g, ' ')
    .replace(/\s+/g, ' ')
    .trim();
  if (!cleaned) return null;
  const terms = cleaned.split(' ').filter(Boolean);
  if (terms.length <= 1) return cleaned; // 中文整串交给 ik 分词
  return terms.join(mode === 'and' ? ' ' : ' OR ');
}

/** 从检索结果里取出第 0 条查询的若干列。 */
function firstRow(result, key) {
  const arr = result?.[key];
  if (!Array.isArray(arr)) return [];
  const row = Array.isArray(arr[0]) ? arr[0] : arr; // 兼容「扁平」与「按 query 分组」
  return Array.isArray(row) ? row : [];
}

/**
 * 混合检索：全文 + 向量 → seekdb 内 RRF 融合 → topK。
 * @param {{queryText:string, queryEmbedding:number[], topK?:number, candidateLimit?:number,
 *          rrf?:{rankWindowSize:number,rankConstant:number}, ftMode?:string, explain?:boolean}} opts
 */
export async function hybridSearch(opts) {
  const col = await ensureCollection();
  const queryText = String(opts?.queryText ?? '');
  const queryEmbedding = opts?.queryEmbedding;
  if (!Array.isArray(queryEmbedding) || queryEmbedding.length !== config.embed.dimension) {
    throw new Error(`queryEmbedding 维度错误：期望 ${config.embed.dimension}，收到 ${Array.isArray(queryEmbedding) ? queryEmbedding.length : typeof queryEmbedding}`);
  }
  const topK = Math.max(1, Math.min(100, Number(opts?.topK) || config.search.topK));
  const candidateLimit = Math.max(topK, Math.min(500, Number(opts?.candidateLimit) || config.search.candidateLimit));
  const rrf = {
    rankWindowSize: Number(opts?.rrf?.rankWindowSize) || config.search.rrf.rankWindowSize,
    rankConstant: Number(opts?.rrf?.rankConstant) || config.search.rrf.rankConstant,
  };
  const ftQuery = buildFulltextQuery(queryText, opts?.ftMode);

  const params = {
    ...(ftQuery ? { query: { whereDocument: { $contains: ftQuery }, nResults: candidateLimit } } : {}),
    knn: { queryEmbeddings: [queryEmbedding], nResults: candidateLimit },
    rank: { rrf },
    nResults: topK,
    include: ['documents', 'metadatas', 'distances'],
  };

  const { value: result, ms } = await timed(() => col.hybridSearch(params));

  const ids = firstRow(result, 'ids');
  const docs = firstRow(result, 'documents');
  const metas = firstRow(result, 'metadatas');
  const dists = firstRow(result, 'distances');
  const hits = ids.map((id, i) => ({
    id,
    document: docs[i] ?? null,
    metadata: metas[i] ?? {},
    // 混合检索下这个值是 RRF 融合后的排序分数（越大越相关）
    score: dists?.[i] ?? null,
    rank: i + 1,
  }));

  const out = {
    hits,
    fulltextQuery: ftQuery,
    params: { topK, candidateLimit, rrf, ftMode: opts?.ftMode ?? config.search.ftMode },
    timings: { seekdb_search_ms: ms },
  };
  if (opts?.explain) out.sql = await explainHybridSql(queryText, queryEmbedding, { topK, candidateLimit, rrf, ftMode: opts?.ftMode });
  return out;
}

/**
 * 解析集合对应的物理表名。
 * seekdb-js(v2) 把集合元数据存进 `sdk_collections(collection_id, collection_name, settings JSON)`，
 * 物理表名为 `c$v2$<collection_id>`（字段：_id / document / embedding VECTOR(n) / metadata JSON）。
 */
export async function resolvePhysicalTable() {
  const col = await ensureCollection();
  const client = state.client;
  const meta = await client.execute(
    'SELECT collection_id AS cid FROM sdk_collections WHERE collection_name = ?',
    [config.collection],
  );
  const cid = meta?.[0]?.cid ?? meta?.[0]?.CID;
  const candidates = [];
  if (cid) {
    const rows = await client.execute(
      'SELECT table_name AS tn FROM information_schema.tables WHERE table_schema = ? AND table_name LIKE ?',
      [config.seekdb.database, `%${cid}%`],
    );
    for (const r of rows ?? []) candidates.push(r.tn ?? r.TABLE_NAME);
  }
  const direct = await client.execute(
    'SELECT table_name AS tn FROM information_schema.tables WHERE table_schema = ? AND table_name = ?',
    [config.seekdb.database, config.collection],
  );
  for (const r of direct ?? []) candidates.push(r.tn ?? r.TABLE_NAME);
  const table = candidates.find(Boolean) ?? null;
  return { table, collectionId: cid ?? null, collection: col?.name ?? config.collection };
}

/** 用 DBMS_HYBRID_SEARCH.GET_SQL 反查 seekdb 内部真正执行的混合检索 SQL（用于技术说明取证）。 */
export async function explainHybridSql(queryText, queryEmbedding, o = {}) {
  await ensureCollection();
  const client = state.client;
  const ftQuery = buildFulltextQuery(queryText, o.ftMode ?? config.search.ftMode);
  const rrf = o.rrf ?? config.search.rrf;
  const searchParm = {
    ...(ftQuery ? { query: { query_string: { fields: ['document'], query: ftQuery } } } : {}),
    knn: { field: 'embedding', query_vector: queryEmbedding, k: o.candidateLimit ?? config.search.candidateLimit },
    // 注意：DBMS_HYBRID_SEARCH 只认 snake_case；seekdb-js 内部也是把 camelCase 转成 snake_case 再发
    rank: { rrf: { rank_window_size: rrf.rankWindowSize, rank_constant: rrf.rankConstant } },
    size: o.topK ?? config.search.topK,
  };
  const { table, collectionId } = await resolvePhysicalTable();
  if (!table) {
    return { error: '未找到集合的物理表（information_schema 无匹配）', collectionId, search_parm: searchParm };
  }
  try {
    await client.execute('SET @stepfun_search_parm = ?', [JSON.stringify(searchParm)]);
    const sqlRows = await client.execute(
      `SELECT DBMS_HYBRID_SEARCH.GET_SQL('${String(table).replace(/'/g, "''")}', @stepfun_search_parm) AS q FROM dual`,
    );
    return {
      table,
      collection_id: collectionId,
      search_parm: searchParm,
      sql: String(sqlRows?.[0]?.q ?? sqlRows?.[0]?.Q ?? ''),
    };
  } catch (err) {
    // 取证失败不应影响检索本身的返回
    return { table, collection_id: collectionId, search_parm: searchParm, error: err?.message || String(err), sql: '' };
  }
}

/** 集合统计：文档数 + 集合元信息。 */
export async function stats() {
  const col = await ensureCollection({ rethrow: false });
  if (!col) {
    return { ok: false, error: state.lastError?.message || 'seekdb 未连接', connected: false };
  }
  const t0 = now();
  const count = await col.count();
  const phys = await resolvePhysicalTable().catch(() => null);
  return {
    ok: true,
    connected: true,
    collection: col.name,
    physical_table: phys?.table ?? null,
    collection_id: phys?.collectionId ?? null,
    count,
    dimension: col.dimension,
    distance: col.distance,
    count_ms: now() - t0,
    schema: collectionSchemaConfig(),
    autoRefresh: config.autoRefresh,
    rrf: config.search.rrf,
  };
}

/** 健康检查：连得上 seekdb 且集合可用。 */
export async function health() {
  const t0 = now();
  try {
    const col = await ensureCollection({ rethrow: true });
    const count = await col.count();
    return {
      ok: true,
      seekdb: { host: config.seekdb.host, port: config.seekdb.port, database: config.seekdb.database, connected: true },
      collection: { name: col.name, count, dimension: col.dimension, distance: col.distance },
      health_ms: now() - t0,
    };
  } catch (err) {
    return {
      ok: false,
      seekdb: { host: config.seekdb.host, port: config.seekdb.port, database: config.seekdb.database, connected: false },
      error: err?.message || String(err),
      hint: '检查 seekdb server 是否已启动并映射 2881 端口：SEEKDB_HOST/SEEKDB_PORT/SEEKDB_USER/SEEKDB_PASSWORD',
      health_ms: now() - t0,
    };
  }
}

/** 删除集合并重置本地状态（开发/评测用；不影响同库其他集合）。 */
export async function reset() {
  const col = await ensureCollection({ rethrow: false });
  if (col) await state.client.deleteCollection(config.collection);
  state.collection = null;
  state.ensured = false;
  return { dropped: Boolean(col), collection: config.collection };
}

export async function close() {
  if (state.client) await state.client.close().catch(() => {});
  state.client = null;
  state.collection = null;
  state.ensured = false;
}

export function storeConfig() {
  return { collection: config.collection, schema: collectionSchemaConfig(), rrf: config.search.rrf };
}
