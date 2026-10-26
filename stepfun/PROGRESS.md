# PROGRESS — 600073 阶跃星辰 (StepFun) 端侧推理 + seekdb 混合检索

> 交付目录：`powercontext/stepfun/`（分支 `2026-competition-ecosystem`）
> 目标：满足官方题面 §2.1–§2.5 + §3.1 验收表 + §3.2 测试方法 + §4.1–4.3 提交物。
> 原则：**先落盘、小步走**。每写一个文件立即保存，先出可提交最小交付包，再联调打磨。

## 0. 状态总览

| # | 交付物 | 文件 | 状态 |
|---|---|---|---|
| 1 | 进度文件 | `PROGRESS.md` | ✅ |
| 2 | 依赖与脚本声明 | `package.json`、`.gitignore` | ✅ |
| 3 | 统一配置 | `server/config.mjs` | ✅ |
| 4 | seekdb 数据层 | `server/seekdb-store.mjs` | ✅ **已联调实测** |
| 5 | Node BFF | `server/index.mjs` | ✅ **已联调实测**（静态 + 5 个 API） |
| 6 | 浏览器 UI | `web/index.html`、`style.css`、`app.js` | ✅ 代码完成，待浏览器实测 |
| 7 | 端侧推理封装 | `web/embed.js` | ✅ 代码完成，待浏览器实测 |
| 8 | 示例语料（16 篇中文）+ 分块 | `scripts/corpus.mjs` | ✅ |
| 9 | 语料导入脚本 | `scripts/import.mjs` | ✅ **已实测**（建库/建索引/写入/refresh/冒烟检索） |
| 10 | 评测脚本 + 评测集 | `scripts/eval.mjs`、`benchmarks/eval_queries.json` | ✅ **已实测**（16 query，含消融） |
| 11 | 基准脚本 | `scripts/bench.mjs` | ✅ **已实测**（写入/刷新/检索，中位数+p95） |
| 12 | 数据层自检 | `scripts/smoke.mjs` | ✅ **已实测** |
| 13 | 基准计划 + 结果 | `benchmarks/bench_plan.md`、`results.json`、`results_seekdb.json`、`eval_result_*.json` | ✅ |
| 14 | seekdb 结构/索引/查询 SQL | `docs/seekdb_schema.sql` | ✅（DDL 取自 `SHOW CREATE TABLE` 实测） |
| 15 | 一键复现说明 | `README.md` | ✅ |
| 16 | 一页技术说明 | `技术说明.md` | ✅ |

## 1. 已确认的环境事实

- Node 本机 `v26.5.0` / npm `12.2.1`（题面要求 Node 20+ → 满足）。
- `eco-work/stepfun/tools/` 复用：`node_modules/seekdb@1.4.0`（已装好，未重复安装）、
  `probe-hybrid.mjs`（上一轮的调用姿势参考）、`rexec.js`（SSH，本次未用，环境里没有 `SSH_PASS`）。
- **VPS `107.174.69.137:2881` 可用**：root + 空密码，TCP 可达；本次只建了自有库 `stepfun_kb` 与集合 `kb_docs`，
  未触碰任何其他库/表（`sdk_collections` + `c$v2$<id>` 均为本项目自建）。
- 本机 Windows 不支持 seekdb 嵌入式模式 → 统一 server 模式 + Node BFF（同时满足「浏览器不直连 DB」）。
- 网络：PowerShell 的 HTTPS 栈对 jsDelivr 报 SSL 失败，**Node/浏览器侧正常**（已用 `fetch` 验证
  transformers.js 3.7.6 与 HF 模型文件列表均可访问）。

## 2. 联调实测记录（真实跑通的部分）

### 2.1 数据层（`node scripts/smoke.mjs` / `import.mjs` / `bench.mjs` / `eval.mjs`）

```
seekdb → 建库 stepfun_kb → 建集合 kb_docs（dim=512, cosine, hnsw vsag M=16 εc=200 εs=64, ik smart）
       → 17 分块写入 → refresh_index() → hybridSearch(RRF 60/60)  ✅
```
- 实测 DDL：`c$v2$<collection_id>`（`_id/document/embedding VECTOR(512)/metadata json` +
  `FULLTEXT KEY idx_fts(ik)` + `VECTOR KEY idx_vec(HNSW/COSINE/VSAG, SYNC_MODE=ASYNC)`）。
- 取证 SQL：`DBMS_HYBRID_SEARCH.GET_SQL` 取回 4470 字符单条 SQL，
  含 `match(document) against(...) ` + `cosine_distance(...) APPROXIMATE` + `FULL JOIN` +
  `1/(rank+60)` 求和 → 证明 **RRF 融合发生在 seekdb 内**（见 `docs/seekdb_schema.sql` §6）。
- 延迟（远程 VPS，网络主导）：write 中位 496ms / refresh 中位 598ms / 混合检索中位 1704ms、p95 2898ms（48 样本）。
- 质量链路自检：nDCG@10 混合 0.916 vs 纯向量 0.861；MRR 0.891 vs 0.830（hash 向量，**不代表模型质量**）。

### 2.2 BFF（`node server/index.mjs` + HTTP 调用实测）

```
GET  /                   200  4730B（页面）
GET  /app.js             200 16784B
GET  /api/config         ok
GET  /api/health         ok  count=17 dim=512
GET  /api/corpus         ok  16 篇 → 17 分块
GET  /api/stats          ok  physical_table=c$v2$0a6c7ccc…
POST /api/import         ok  write 9253ms（upsert 覆盖 17 行）/ refresh 721ms
POST /api/search         ok  「怎样让新导入的文档马上能被搜到」→ kb-15 首位，RRF=0.0323
                              「HNSW ef_search 参数」→ 全文串 "HNSW OR ef_search OR 参数" → kb-03 首位
GET  /api/explain        ok  4470 字符 SQL（_fts FULL JOIN _vs）
```

### 2.3 踩到并已修复的坑（对评审有参考价值，已写进 README FAQ）

1. `Embedding function 'default-embed' is not registered.` —— seekdb-js 读取**已存在**集合时会解析默认
   embedding 包；本项目服务端不做推理，改用 `getCollection({ name, embeddingFunction: null })` 跳过解析。
2. `DBMS_HYBRID_SEARCH` 只认 **snake_case**（`rank_window_size` / `rank_constant`）；直接传 camelCase
   会生成 `1/(rank + )` 的坏 SQL → 取证函数里显式转换。
3. 集合物理表名不是集合名，而是 `c$v2$<collection_id>`；需先查 `sdk_collections` 再匹配
   `information_schema.tables`（`resolvePhysicalTable()`）。
4. 重复导入用 `add` 会 `Duplicate entry`；改为默认 `upsert`（增量导入语义），`--reset` 可清库重建。
5. 评测脚本最初 nDCG 会 >1：同一文档多个分块重复计入增益；已按 `doc_id` 去重（`dedupeDocs`）。
6. 用 `dist/transformers.min.js`（而非包根路径）作为 CDN 入口，才能让 webpack `publicPath` 指向
   `/dist/`，正确解析 `ort-wasm-simd-threaded.jsep.wasm`（已用 HEAD 验证 `/dist/` 下存在、包根下 404）。

## 3. 决策记录

- **推理在主线程**（不用 Worker）：`navigator.gpu` 在 window 上最稳，Worker 里的 WebGPU 支持因版本而异；
  分块量小（17）时主线程 + 进度回调已足够，避免降级风险。批处理与逐批计时仍保留。
- **不引入打包器**：静态 HTML + ES Module + importmap-free 绝对 CDN import，BFF 直接托管 `web/`（零构建）。
- **模型**：`Xenova/bge-small-zh-v1.5`（512 维，中文；同仓库含 fp32/fp16/int8 三份 ONNX，便于同口径量化对比）。
  `dtype: "auto"` 规则 = WebGPU→`fp16`、WASM→`q8`（WebGPU EP 对 int8 算子支持有限）。
- **混合检索只调一次** `collection.hybridSearch()`；客户端不做两路拼合（红线）。
- **全文查询串**：剔除 `query_string` 元字符 + 多词 ` OR ` 连接；UI 可切 OR/AND/raw/off 做消融。

## 4. 未能完成 / 风险

| 项 | 状态 | 说明与处置 |
|---|---|---|
| 浏览器实测（WebGPU/WASM 吞吐、端到端、降级验证） | ❌ 未做 | 本机无法启动带 GPU 的浏览器（无 playwright 浏览器二进制）。已在 `benchmarks/bench_plan.md` §3 写明测量步骤，`results.json` 对应字段标 `pending` |
| 真实模型检索质量（Recall@K/nDCG@K） | ❌ 未做 | 需要浏览器导出真实 query 向量（`--vectors` 通道已实现并测通），否则只能用 hash 向量自检 |
| seekdb 同机部署基线 | ❌ 未做 | 当前 VPS 远程，延迟含公网 RTT；本地部署数字会更低 |
| 图片/多模态扩展 | ❌ 未做 | 题面列为加分项，非基础要求 |
| CDN 依赖 | ⚠️ 风险 | 评审网络若不通 jsDelivr/HF，按 README §5.3 改用本地 `web/vendor/` + `web/models/`；或 `?embed=hash` 只验链路 |

## 5. 时间线（本地时间 Asia/Shanghai）

- 22:24 读三份必读；确认交付目录为空、tools 可复用、VPS 2881 可达
- 22:26 落盘 `PROGRESS.md`
- 22:30–22:45 落盘 `package.json`、`server/config.mjs`、`server/seekdb-store.mjs`、`server/index.mjs`
- 22:38–22:52 落盘 `web/*`（index/style/embed/app）、`scripts/corpus.mjs`
- 22:56 首次连通 VPS seekdb（建库+建集合成功）
- 23:05 定位并修复 `default-embed not registered`；写入 17 分块 + refresh + hybridSearch 首次全通
- 23:20 修复重复导入（`add`→`upsert`）；摸清 `sdk_collections` + `c$v2$<id>` 物理表
- 23:30 修好 `GET_SQL`（snake_case），取回 4470 字符 RRF SQL 取证
- 23:45 落盘 `scripts/eval.mjs`、`bench.mjs`、`benchmarks/eval_queries.json`；修复 nDCG>1 的去重 bug，跑通 16 query + 消融
- 23:50 跑 `bench.mjs --runs 3`（写入/刷新/检索中位数），落盘 `results_seekdb.json`
- 23:52 BFF 全接口 HTTP 实测通过（config/health/corpus/import/search/explain/stats）
- 00:00 落盘 `docs/seekdb_schema.sql`、`README.md`、`技术说明.md`、`benchmarks/bench_plan.md`、`benchmarks/results.json`、`.gitignore`
- 00:05 全部 `.mjs/.js` 通过 `node --check`；`git add stepfun` 本地提交 `a1e00426`（**未 push**）
- 00:06 修复前端二次分块会覆盖 `doc_id/chunk_index` 的问题（保证与 `scripts/corpus.mjs` 口径一致）
