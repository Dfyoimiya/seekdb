-- =============================================================================
-- stepfun/ 知识库在 seekdb 中的真实结构与索引配置（参考 + 实测）
--
-- 本文件里的 DDL 来自**实际运行环境**（seekdb server 2881，seekdb-js 1.4.0）：
--   SHOW CREATE TABLE → 见 §2；DESC → 见 §2 备注；集合元数据 → 见 §1。
-- 用途：
--   1) 评审核对「向量/原文/元数据都存在 seekdb」「向量索引与全文索引都已建」；
--   2) 不想用 seekdb-js 时，可按 §3 用纯 SQL 复现等价结构。
-- 注意：集合名 `kb_docs` 由 SEEKDB_COLLECTION 控制；物理表名由 SDK 生成（c$v2$<collection_id>）。
-- =============================================================================

-- -----------------------------------------------------------------------------
-- §1 集合元数据表（由 seekdb-js 自动创建，无需手工建）
-- -----------------------------------------------------------------------------
-- DESC sdk_collections;
--   collection_id   char(32)  PRI  DEFAULT replace(uuid(),'-','')
--   collection_name string    UNI
--   settings        json
--   created_at      timestamp
--   updated_at      timestamp
--
-- 实测一行（节选）：
--   collection_id   = 19587d09d14f11f1a31cda784151fe20
--   collection_name = kb_docs
--   settings = {
--     "schema": {
--       "vectorIndex":   { "hnsw": { "distance": "cosine", "dimension": 512 } },
--       "fulltextIndex": { "analyzer": "ik", "properties": { "ik_mode": "smart" } }
--     },
--     "version": "v2"
--   }
--
-- 说明：schema 中没有 embeddingFunction 字段 —— 本项目创建集合时显式传 `embeddingFunction: null`，
--      即「服务端不做 embedding」，向量全部由浏览器端推理产生后写入。

-- -----------------------------------------------------------------------------
-- §2 每个集合一张物理表：c$v2$<collection_id>（实测 SHOW CREATE TABLE 原文）
-- -----------------------------------------------------------------------------
-- CREATE TABLE `c$v2$19587d09d14f11f1a31cda784151fe20` (
--   `_id`       varbinary(512) NOT NULL,
--   `document`  string DEFAULT NULL,
--   `embedding` VECTOR(512) DEFAULT NULL,
--   `metadata`  json DEFAULT NULL,
--   PRIMARY KEY (`_id`),
--   FULLTEXT KEY `idx_fts` (`document`)
--     WITH PARSER ik PARSER_PROPERTIES=(ik_mode="smart") BLOCK_SIZE 16384,
--   VECTOR KEY `idx_vec` (`embedding`)
--     WITH (DISTANCE=COSINE, TYPE=HNSW, LIB=VSAG, M=16,
--           EF_CONSTRUCTION=200, EF_SEARCH=64, SYNC_MODE=ASYNC) BLOCK_SIZE 16384
-- ) ORGANIZATION HEAP DEFAULT CHARSET = utf8mb4 ROW_FORMAT = DYNAMIC
--   COMPRESSION = 'zstd_1.3.8' BLOCK_SIZE = 16384 TABLET_SIZE = 134217728
--   PCTFREE = 0 LOB_INROW_THRESHOLD=78643
--
-- 字段职责：
--   _id        分块主键（`kb-03` 或 `kb-03#c1`，可复现、可增量 upsert）
--   document   原文分块 → ik 全文索引（BM25 打分）
--   embedding  512 维向量 → HNSW(vsag) cosine 近似检索
--   metadata   { doc_id, title, source, topic, lang, chunk_index, chunk_count, chars }
--
-- 关键：SYNC_MODE=ASYNC 说明向量索引异步构建（写后最终一致），
--      因此写入后必须 refresh 才能保证「新内容可检索」（对应题面 3.1「状态与刷新」）。

-- -----------------------------------------------------------------------------
-- §3 等价的纯 SQL 建表写法（不经 SDK 时使用；字段与参数与 §2 对齐）
-- -----------------------------------------------------------------------------
CREATE DATABASE IF NOT EXISTS stepfun_kb;

CREATE TABLE IF NOT EXISTS stepfun_kb.kb_docs_sql (
  `_id`       VARBINARY(512) NOT NULL,
  `document`  LONGTEXT       DEFAULT NULL,
  `embedding` VECTOR(512)    DEFAULT NULL,
  `metadata`  JSON           DEFAULT NULL,
  PRIMARY KEY (`_id`),
  FULLTEXT KEY `idx_fts` (`document`) WITH PARSER ik PARSER_PROPERTIES=(ik_mode="smart"),
  VECTOR KEY `idx_vec` (`embedding`)
    WITH (DISTANCE=COSINE, TYPE=HNSW, LIB=VSAG, M=16,
          EF_CONSTRUCTION=200, EF_SEARCH=64, SYNC_MODE=ASYNC)
);
-- 若上面 VECTOR/FULLTEXT KEY 的行内语法在目标版本不可用，可拆成
--   ALTER TABLE ... ADD VECTOR INDEX ...;  /  ALTER TABLE ... ADD FULLTEXT INDEX ...;
-- 具体以 `SHOW CREATE TABLE` 输出为准（本文件 §2 就是实测输出）。

-- -----------------------------------------------------------------------------
-- §4 写入：显式给向量（向量来自浏览器本地推理）
-- -----------------------------------------------------------------------------
-- INSERT INTO stepfun_kb.kb_docs (`_id`,`document`,`embedding`,`metadata`)
-- VALUES ('kb-03', '<原文分块>', '[0.0123,-0.0456,...]', '{"doc_id":"kb-03","title":"HNSW 图索引原理"}');

-- -----------------------------------------------------------------------------
-- §5 索引刷新（写后必做；对应 collection.refresh_index()）
-- -----------------------------------------------------------------------------
-- CALL dbms_index_manager.refresh();
--
-- 也可只刷新某个表（视版本支持）：
-- ALTER SYSTEM REFRESH INDEX `stepfun_kb`.`c$v2$<collection_id>` ;

-- -----------------------------------------------------------------------------
-- §6 混合检索：项目实际调用的是一条 DBMS_HYBRID_SEARCH 生成的 SQL
--     （客户端一次调用 → seekdb 内 FULL JOIN 全文候选与向量候选 → RRF 融合）
-- -----------------------------------------------------------------------------
-- SET @search_parm = '{
--   "query": { "query_string": { "fields": ["document"], "query": "怎样让新导入的文档马上能被搜到" } },
--   "knn":   { "field": "embedding", "query_vector": [ ... 512 维 ... ], "k": 50 },
--   "rank":  { "rrf": { "rank_window_size": 60, "rank_constant": 60 } },
--   "size":  10
-- }';
-- SELECT DBMS_HYBRID_SEARCH.GET_SQL('c$v2$19587d09d14f11f1a31cda784151fe20', @search_parm) AS q;
--
-- 生成的 SQL 形如（节选）：
--   SELECT ifnull(`_fts`.`_id`,`_vs`.`_id`) AS `_id`, ...,
--          (ifnull(1/(`_fts`.`_keyword_rank`+60),0) + ifnull(1/(`_vs`.`_semantic_rank`+60),0)) AS `_score`
--   FROM (SELECT *, RANK() OVER (ORDER BY `_keyword_score` DESC) AS `_keyword_rank`
--         FROM (SELECT ..., match(`document`) against('...' in natural language mode) AS `_keyword_score`
--               FROM `stepfun_kb`.`c$v2$...` WHERE match(`document`) against('...' in natural language mode)
--               ORDER BY `_keyword_score` DESC LIMIT 1200)) `_fts`
--   FULL JOIN (SELECT *, RANK() OVER (ORDER BY `_semantic_score` DESC) AS `_semantic_rank`
--              FROM (SELECT ..., cosine_distance(`embedding`,'[...]') AS `_distance`,
--                           round(1 - cosine_distance(`embedding`,'[...]')/2, 8) AS `_semantic_score`
--                    FROM `stepfun_kb`.`c$v2$...` ORDER BY `_distance` APPROXIMATE LIMIT 50)) `_vs`
--     ON `_fts`.`__pk_increment` = `_vs`.`__pk_increment`
--   ORDER BY `_score` DESC LIMIT 10;
--
-- 审计要点：
--   * 全文路：match ... against + ik 分词（LIMIT 1200 = rank_window_size 放大候选）
--   * 向量路：cosine_distance + APPROXIMATE（走 HNSW，LIMIT 50 = candidateLimit）
--   * 融合：1/(rank+60) 求和 —— **在 DB 内**，客户端拿到的就是 _score，不存在两路拼合

-- -----------------------------------------------------------------------------
-- §7 自检 SQL
-- -----------------------------------------------------------------------------
-- 集合清单与元数据
SELECT collection_name, collection_id, settings
FROM sdk_collections;
-- 物理表清单
SELECT table_name FROM information_schema.tables
WHERE table_schema = 'stepfun_kb';
-- 文档数
SELECT COUNT(*) FROM `stepfun_kb`.`c$v2$<collection_id>`;
-- 索引是否建立（看输出里的 FULLTEXT KEY / VECTOR KEY）
SHOW CREATE TABLE `stepfun_kb`.`c$v2$<collection_id>`;
