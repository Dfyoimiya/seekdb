# 端侧 AI 推理性能优化与 seekdb 混合检索 · 迷你知识库

> 2026 第六届 OceanBase 数据库大赛 · 初赛生态题 **600073 阶跃星辰**（20 分）
> 交付位置：`powercontext` 仓库 `2026-competition-ecosystem` 分支的 `stepfun/` 目录

一个**在浏览器里完成向量化、用 seekdb 完成向量 + 全文混合检索（RRF）**的迷你知识库：
导入文本 → 浏览器本地 ONNX 推理出向量 → 写入 seekdb → 输入查询 → 本地查询向量 → seekdb 内混合检索 → 展示排序结果与原文。

## 0. 一眼看懂对照验收标准

| 官方验收项（§3.1） | 本项目落点 |
|---|---|
| 完整流程：导入→向量化→写入→查询→展示 | 页面「导入示例语料」→ 自动切块/向量化/写库/刷新 → 输入框检索 → 结果卡片（排名、RRF 分数、来源、块号、原文高亮） |
| 本地推理：文档与查询 embedding 均在浏览器本地 | `web/embed.js`：Transformers.js v3 + ONNX Runtime Web，`device: "webgpu"`，无任何云端推理调用（只有模型权重从 CDN 下载） |
| 模型量化：INT8/FP16 + 来源/方式/体积/质量 | `Xenova/bge-small-zh-v1.5` 的 fp32 / fp16 / int8 三个 ONNX；体积与压缩比见 §4；质量对比方法见 `benchmarks/bench_plan.md` |
| 后端与降级：优先 WebGPU，不支持自动降级 WASM 并提示 | `probeDevice()` 探测 `navigator.gpu` + `requestAdapter()`；失败或会话创建异常 → 自动重试 WASM，顶栏徽标红/黄明示当前后端与降级原因 |
| seekdb 数据层：向量/原文/元数据存 seekdb，混合检索在库内完成 | `server/seekdb-store.mjs` 只调一次 `collection.hybridSearch()`；生成的 SQL 为 `FULL JOIN + 1/(rank+60)` 的 RRF，见 §6 实测 SQL |
| 状态与刷新：增量导入、refresh 后可检索、集合与会话状态 | `upsert` 增量写入 + `refresh_index()`（默认写后自动刷）+ 页面会话状态面板 + `POST /api/reset` |
| 可复现性 | 本 README + `scripts/smoke.mjs`（一条命令自检数据层）+ 自带 16 篇语料与 16 条评测 query |

## 1. 目录结构

```
stepfun/
├── README.md                 # 本文件：一键复现
├── PROGRESS.md               # 实施进度与卡点记录
├── 技术说明.md                # 一页技术说明（模型与量化 / 端侧运行 / seekdb / 状态与优化）
├── package.json              # 唯一依赖：seekdb ^1.4.0（不引入 express/打包器）
├── web/                      # 浏览器端（纯静态 ES Module，无构建步骤）
│   ├── index.html            # 页面：导入 / 检索 / 后端徽标 / 阶段耗时
│   ├── app.js                # 编排：导入、检索、会话状态、计时
│   ├── embed.js              # 端侧推理封装：WebGPU 优先、WASM 自动降级、dtype、批处理
│   └── style.css
├── server/                   # Node BFF（转发 seekdb，MySQL 协议 2881）
│   ├── index.mjs             # HTTP 服务：静态托管 + /api/*
│   ├── seekdb-store.mjs      # 建库/建集合/写入/refresh/混合检索/取证 SQL
│   └── config.mjs            # 统一配置（环境变量优先）
├── scripts/
│   ├── corpus.mjs            # 16 篇示例语料 + 分块规则（前后端共用）
│   ├── import.mjs            # 语料导入：建库→建索引→写入→刷新→冒烟检索
│   ├── eval.mjs              # Recall@K / nDCG@K / MRR / Precision@K
│   ├── bench.mjs             # seekdb 侧基准（写入/刷新/检索，中位数）
│   └── smoke.mjs             # 数据层一路自检
├── benchmarks/
│   ├── bench_plan.md         # 测试计划与口径（含浏览器侧测量步骤）
│   ├── eval_queries.json     # 16 条评测 query + 分级相关度
│   └── results.json          # 结果汇总（实测值 + 待测占位）
└── docs/seekdb_schema.sql    # 集合/表结构、索引配置、实际 DDL 与查询 SQL
```

## 2. 环境要求

| 项 | 要求 | 说明 |
|---|---|---|
| Node.js | **≥ 20**（实测 v26.5.0） | BFF 与脚本；仅用内置模块 + `seekdb` |
| seekdb | **server 模式**（MySQL 协议 2881） | Windows 不支持嵌入式模式，故统一走 server；Linux 也可用嵌入式，但本项目按 server 交付 |
| 浏览器 | Chrome / Edge 最新版 | WebGPU 需最新版；WASM 降级路径在所有现代浏览器可跑 |
| 网络 | 能访问 `cdn.jsdelivr.net` 与 `huggingface.co` | 仅用于下载 **模型权重文件**（推理仍在本地）；离线方案见 §5.3 |

## 3. 一键复现（三步）

### 3.1 起 seekdb（三选一）

**A. 已有 seekdb server（最省事，本次联调用的是远程 VPS）**

```bash
# 只要 2881 端口可达即可，无须在本机装任何东西
export SEEKDB_HOST=107.174.69.137
export SEEKDB_PORT=2881
export SEEKDB_USER=root
export SEEKDB_PASSWORD=
```

**B. Linux 本机 / WSL2 / 云主机用 Docker 起（评审推荐）**

```bash
docker run -d --name seekdb -p 2881:2881 oceanbase/seekdb:latest
# 等 20~60 秒，日志出现 "ready to accept connections" 后再连
docker logs -f seekdb
export SEEKDB_HOST=127.0.0.1 SEEKDB_PORT=2881 SEEKDB_USER=root SEEKDB_PASSWORD=
```

> 官方镜像与部署文档：<https://docs.seekdb.ai/seekdb/zh-CN/deploy-overview/>
> 若 2881 已被占用或容器未映射端口，BFF 会在 `/api/health` 明确报连接失败。

**C. macOS**：嵌入式可用，但本项目按 server 模式交付，仍建议 Docker 起 server。

### 3.2 起 BFF

```bash
cd stepfun
npm install            # 只装 seekdb 一个依赖（约 1 个包，几秒）
npm start              # 默认 http://127.0.0.1:8787
```

启动输出会打印 seekdb 目标、集合名、维度、RRF 参数，便于核对：

```
[bff] listening http://127.0.0.1:8787
[bff] seekdb     root@127.0.0.1:2881/stepfun_kb (collection=kb_docs, dim=512)
[bff] embedding  model=Xenova/bge-small-zh-v1.5 dtype=q8 device=auto（推理在浏览器执行）
[bff] rrf        window=60 constant=60
```

先自检数据层（可选但推荐）：

```bash
node scripts/smoke.mjs            # 连接 + 建库 + 建集合 + 统计
node scripts/smoke.mjs --full     # 再跑写入→refresh→混合检索（用哈希占位向量，仅链路验证）
```

### 3.3 打开页面

浏览器访问 **<http://127.0.0.1:8787>**，然后：

1. 看顶栏徽标：`seekdb: stepfun_kb · N 条`（绿）、`后端: WEBGPU/WASM`、`精度: q8`。
2. 点 **「导入示例语料（16 篇）」** —— 首次会下载模型权重（约 23MB int8 / 45MB fp16），
   页面显示下载进度 → 本地向量化进度 → 写入与 `refresh_index()` 耗时。
3. 输入查询（示例：`怎样让新导入的文档马上能被搜到`）→ **检索**。
4. 结果卡片显示 `#排名`、`RRF 分数`、`来源`、`块号`、高亮原文；
   展开「检索参数与阶段耗时」可看到**查询向量化 / seekdb 检索 / 端到端**三段耗时。

## 4. 模型、量化与体积（实测文件体积）

模型：**`Xenova/bge-small-zh-v1.5`**（Hugging Face，MIT/Apache 许可，中文小模型，24M 参数，512 维）
<https://huggingface.co/Xenova/bge-small-zh-v1.5>

Transformers.js v3 的 `dtype` 与 ONNX 文件映射（`onnx/` 目录下）：

| dtype | 实际文件 | 文件字节数（实测） | MiB | 相对 fp32 压缩比 | 说明 |
|---|---|---|---|---|---|
| `fp32` | `model.onnx` | 94,851,877 | 90.5 | 1.00× | 量化前基线 |
| `fp16` | `model_fp16.onnx` | 47,497,427 | 45.3 | **2.00×** | 半精度，几乎无损 |
| `q8`(INT8) | `model_quantized.onnx` | 24,010,842 | 22.9 | **3.95×** | 默认精度，体积最小 |
| （备选）`uint8` | `model_uint8.onnx` | 23,903,404 | 22.8 | 3.97× | 仅参考 |

> 口径：**只统计 `onnx/` 下实际下载的模型文件字节数**（含外部权重），不含 tokenizer/配置文件、不含仓库总大小。
> 依据官方 §3.2「按同一口径统计实际模型文件的总体积」。上表数字来自 Hugging Face 文件列表的 `size` 字段，可复现。

切换到基线或 fp16 对比：页面「精度 dtype」选 `fp32` / `fp16` 后点 **「重新加载模型」**，
或在 `import` 时用 `EMBED_DTYPE=fp32` 跑一遍，对比「分阶段耗时」面板与 `benchmarks/results.json`。

### 4.1 为什么默认 `q8`（而不是 `fp16`）

WebGPU 执行提供器对 int8 算子支持有限：Transformers.js 在 `device:"webgpu"` 下对量化模型可能退回 CPU 算子。
因此 `dtype:"auto"` 的规则是 **WebGPU → `fp16`，WASM → `q8`**（见 `web/embed.js#resolveDtype`）。
两者都在题面允许的「INT8 或 FP16」范围内，且都能在同一评测集上对比 fp32 基线。

## 5. 关键实现说明（评审最关心的四点）

### 5.1 推理后端：显式 WebGPU + 自动降级 WASM

```js
// web/embed.js（节选）
const adapter = await navigator.gpu?.requestAdapter();          // 1. 探测
const pipe = await pipeline('feature-extraction', MODEL, {
  device: hasWebGPU ? 'webgpu' : 'wasm',                        // 2. 显式配置
  dtype:  hasWebGPU ? 'fp16'   : 'q8',
});
// 3. 会话创建/推理抛错 → catch 后用 device:'wasm' 重试，并把原因写进顶栏徽标
```

界面提示：顶栏 `后端：WEBGPU`（绿）/ `后端：WASM（已降级）`（黄），鼠标悬停显示降级原因；
`probeDevice()` 的原始原因（如「requestAdapter() 返回空」）也会显示在「分阶段耗时」里。

**验证降级路径**：地址栏用 `chrome://flags/#enable-unsafe-webgpu`（或启动参数 `--disable-gpu`）关闭 WebGPU，
或直接选「推理后端 = wasm」，刷新页面 → 徽标应变黄并显示降级原因，导入与检索仍可完成。

### 5.2 混合检索只在 seekdb 内做一次

BFF 只调用一次 SDK 的混合检索接口，**没有**「先查向量、再查全文、客户端合并」的代码：

```js
await collection.hybridSearch({
  query: { whereDocument: { $contains: ftQuery }, nResults: candidateLimit }, // 全文路
  knn:   { queryEmbeddings: [queryVector], nResults: candidateLimit },        // 向量路
  rank:  { rrf: { rankWindowSize: 60, rankConstant: 60 } },                   // RRF 融合
  nResults: topK,
  include: ['documents', 'metadatas', 'distances'],
});
```

`ftQuery` 的构造规则（`buildFulltextQuery`）：去掉 `query_string` 元字符（`+ - = & | > < ! ( ) { } [ ] ^ " ~ * ? : \ /`），
多词用 ` OR ` 连接（中文整串交给 `ik` 分词器）。页面可切 `OR / AND / raw / 关闭（纯向量）` 做消融。

### 5.3 离线/内网环境（CDN 不通时）

`web/embed.js` 顶部的 `TRANSFORMERS_URL` 与模型 id 都可改。三种方式：

1. **把 transformers.js 放到本地**：下载 `@huggingface/transformers@3.7.6/dist/` 整个目录（含 `transformers.min.js`
   与 `ort-wasm-simd-threaded.jsep.wasm`）到 `web/vendor/transformers/`，把 `TRANSFORMERS_URL` 改成 `./vendor/transformers/transformers.min.js`。
2. **把模型放到本地**：把 HF 仓库的 `onnx/`、`tokenizer.json`、`config.json` 等下载到 `web/models/<org>/<model>/`，
   在 `embed.js` 里设置 `env.allowRemoteModels = false; env.localModelPath = './models/'; env.allowLocalModels = true;`。
3. **无模型联调**：访问 `http://127.0.0.1:8787/?embed=hash` 使用哈希占位 embedder，
   只验证「切块 → 写库 → refresh → 混合检索 → 展示」链路（页面会明确标注这不是模型推理，且**不用于任何上报指标**）。

### 5.4 增量写入与索引刷新

- 写入默认走 `upsert`：重复导入同一批语料不会因主键冲突失败（题面「增量导入」）。
- 每批写完后调用一次 `refresh_index()`（默认开启）；页面上另有「刷新索引」按钮，
  以及环境变量 `AUTO_REFRESH=0` 可关闭自动刷新（用于对比「刷新策略」对检索可见性的影响）。
- seekdb 的 `syncMode` 默认为 `async`（写后最终一致），因此**不刷新时新文档可能搜不到**，
  这正是题面「refresh 后可检索」要验证的行为。

## 6. seekdb 侧数据结构（实测）

`seekdb-js` 在库里建两类对象（详见 `docs/seekdb_schema.sql`）：

```sql
-- 集合元数据
CREATE TABLE sdk_collections (
  collection_id char(32) PRIMARY KEY DEFAULT replace(uuid(),'-',''),
  collection_name string UNIQUE,
  settings json, created_at timestamp, updated_at timestamp
);
-- settings（实测值）
-- {"schema":{"vectorIndex":{"hnsw":{"distance":"cosine","dimension":512}},
--            "fulltextIndex":{"analyzer":"ik","properties":{"ik_mode":"smart"}}},"version":"v2"}

-- 每个集合一张物理表：c$v2$<collection_id>
CREATE TABLE `c$v2$19587d09...` (
  _id       varbinary(512) PRIMARY KEY,
  document  string,          -- 原文（全文索引 + BM25 打分对象）
  embedding VECTOR(512),     -- 向量（HNSW / vsag，cosine）
  metadata  json             -- doc_id / title / source / chunk_index …
);
```

向量索引参数：`type=hnsw, lib=vsag, distance=cosine, M=16, ef_construction=200, ef_search=64`；
全文索引：`analyzer=ik, ik_mode=smart`。

**seekdb 实际生成的混合检索 SQL**（`DBMS_HYBRID_SEARCH.GET_SQL` 反查，已删减向量字面量）：

```sql
SELECT ifnull(`_fts`.`_id`, `_vs`.`_id`) AS `_id`, ... ,
       (ifnull(1 / (`_fts`.`_keyword_rank` + 60), 0)
      + ifnull(1 / (`_vs`.`_semantic_rank`   + 60), 0)) AS `_score`
FROM (
  SELECT *, RANK() OVER (ORDER BY `_keyword_score` DESC) AS `_keyword_rank`
  FROM (SELECT /*+ opt_param('hidden_column_visible','true') */ `__pk_increment`,`_id`,`document`,`embedding`,`metadata`,
               match(`document`) against('怎样让新导入的文档马上能被搜到' in natural language mode) AS `_keyword_score`
        FROM `stepfun_kb`.`c$v2$19587d09...`
        WHERE match(`document`) against('怎样让新导入的文档马上能被搜到' in natural language mode)
        ORDER BY `_keyword_score` DESC LIMIT 1200)) `_fts`
FULL JOIN (
  SELECT *, RANK() OVER (ORDER BY `_semantic_score` DESC) AS `_semantic_rank`
  FROM (SELECT /*+ opt_param('hidden_column_visible','true') */
               cosine_distance(`embedding`, '[<512 维查询向量>]') AS `_distance`, ...,
               round(1 - cosine_distance(`embedding`, '[<512 维查询向量>]')/2, 8) AS `_semantic_score`
        FROM `stepfun_kb`.`c$v2$19587d09...`
        ORDER BY `_distance` APPROXIMATE LIMIT 50)) `_vs`
  ON `_fts`.`__pk_increment` = `_vs`.`__pk_increment`
ORDER BY `_score` DESC, ... LIMIT 5;
```

这段 SQL 说明三件事：**全文用 `MATCH ... AGAINST`（ik 分词）、向量用 `cosine_distance(...) APPROXIMATE`（HNSW）、
融合用 `1/(rank+60)` 求和的全连接**——全部在 seekdb 内完成，客户端只收到最终 `_score`。

## 7. 性能测试怎么做（题面 §3.2 逐条对应）

完整计划见 [`benchmarks/bench_plan.md`](benchmarks/bench_plan.md)，结果见 [`benchmarks/results.json`](benchmarks/results.json)。

**浏览器侧（必须在这里测 embedding 相关项）**

1. 打开开发者工具 → Network 勾选 `Disable cache` 先测「首次」；测「预热后」时保持缓存并二次导入。
2. 页面「分阶段耗时」面板会直接给出：模型下载/加载、文档向量化（含批大小、块/秒）、写入、`refresh_index`、查询向量化、seekdb 检索、端到端。
3. 换 `dtype`（fp32/fp16/q8）× 后端（webgpu/wasm）重复 3–5 次，**取中位数**，把结果填进 `results.json`。

**服务端侧（可脚本化）**

```bash
node scripts/bench.mjs --runs 5                 # 写入/刷新/检索，中位数 + p95
node scripts/eval.mjs --k 10                    # Recall@10 / nDCG@10 / MRR
node scripts/eval.mjs --k 10 --ft off           # 消融：仅向量路（对比混合检索）
```

`scripts/eval.mjs --vectors qvec.json` 可复用浏览器导出的真实 query 向量，
避免不同机器重复下载模型；导出格式：`{"queryEmbeddings": {"<query>": [ ... ]}}`。

## 8. 常见问题

| 现象 | 原因与处理 |
|---|---|
| 页面 `seekdb：未连接` | 2881 不通或凭据错。`node scripts/smoke.mjs` 看具体错误；确认容器端口映射/防火墙 |
| `Embedding function 'default-embed' is not registered` | 这是 seekdb-js 在「读取已有集合」时尝试加载默认 embedding 包导致的。本项目已通过 `getCollection({ name, embeddingFunction: null })` 规避（服务端不做推理） |
| 导入报 `向量维度不匹配` | 换过模型（512↔384）。删集重建：`POST /api/reset` 或换 `SEEKDB_COLLECTION` |
| `Duplicate entry ... for key '_id'` | 用了 `add` 模式重复导入；默认 `upsert` 不会出现，或加 `--reset` |
| 新导入的文档搜不到 | 关掉了自动刷新（`AUTO_REFRESH=0`）→ 点「刷新索引」或 `POST /api/refresh` |
| WebGPU 徽标一直是 WASM | 无独显/禁用硬件加速/无头环境；属预期降级，功能不受影响 |
| 模型下载卡住 | CDN 不通，见 §5.3 的离线方案 |

## 9. 合规声明（题面 §2.5 红线）

- **无云端推理**：仓库内不存在任何 embedding/inference 的远程 API 调用；页面唯一的外部请求是
  `cdn.jsdelivr.net`（transformers.js 代码）与 `huggingface.co`（模型权重文件），二者都不参与"计算"。
- **无服务端预计算回放**：`server/` 内没有任何生成向量的代码路径；BFF 只接收浏览器上传的向量并写库。
  （`scripts/import.mjs` 的 `--embed hash` / `--embed transformers` 仅用于无浏览器时的链路自检，
  且脚本会打印警示；`results.json` 中所有质量/吞吐数字都标注了来源。）
- **检索必须用 seekdb**：排序由 `hybridSearch`（库内 `FULL JOIN + RRF`）产生，客户端不做二次融合或内存检索；
  `scripts/eval.mjs` 也只统计 seekdb 返回的顺序。

## 10. 提交信息

- 基线：`oceanbase/powercontext` @ `2026-competition-ecosystem`
- 交付目录：`stepfun/`（`git add stepfun` 即可，自包含，不依赖仓库其他部分）
- 本次开发落盘的 commit：`a1e00426`（**未 push**；提交到测评平台时以你的分支/commit 为准）
- 依赖：仅 `seekdb ^1.4.0`；浏览器侧运行时从 CDN 加载（离线方案见 §5.3）

## 11. 参考

- seekdb 混合检索：<https://docs.seekdb.ai/seekdb/zh-CN/seekdb-js-hybrid-search-sample/>
- seekdb 向量索引参数：<https://docs.seekdb.ai/seekdb/zh-CN/vector-index-of-seekdb-js/>
- refresh_index：<https://docs.seekdb.ai/seekdb/zh-CN/collection-refresh-index-of-seekdb-js/>
- Transformers.js WebGPU 指南：<https://huggingface.co/docs/transformers.js/guides/webgpu>
- Transformers.js dtype/量化指南：<https://huggingface.co/docs/transformers.js/guides/dtypes>
- 模型页：<https://huggingface.co/Xenova/bge-small-zh-v1.5>
