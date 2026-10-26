# 基准测试计划（题面 §3.2 逐条对齐）

> 目标：给出「模型体积 / 向量化吞吐 / seekdb 检索延迟 / 端到端查询延迟 / 检索质量」五列，
> 三行分别是「量化前基线(fp32) / INT8(q8)+WebGPU / INT8(q8)+WASM（或 fp16+WebGPU）」，
> 并且**首次**与**预热后**分开、重复测量取**中位数**、保留原始样本。
> 结果汇总见 [`results.json`](results.json)；原始样本见同目录 `*.json`。

## 0. 固定测试条件（必须记录，否则数字不可比）

| 维度 | 取值 / 记录方式 |
|---|---|
| 设备 | `CPU 型号 / 核数 / 内存 / GPU 型号`（浏览器 `chrome://gpu` 可查） |
| 浏览器 | Chrome 或 Edge 具体版本号（`chrome://version`） |
| 推理后端 | `webgpu` 或 `wasm`（页面顶栏徽标；记录降级原因） |
| 模型 | `Xenova/bge-small-zh-v1.5`（HF commit、dtype） |
| 精度 | `fp32` / `fp16` / `q8` |
| 批大小 | 页面「batch」下拉框：1 / 4 / 8 / 16 / 32 |
| 语料 | 仓库自带 16 篇 → 17 个分块（`scripts/corpus.mjs`） |
| 查询集 | `benchmarks/eval_queries.json`（16 条：keyword 6 / semantic 8 / mixed 2） |
| seekdb | 版本、host:port、`collection=kb_docs`、`dim=512`、`hnsw(M=16, ef_construction=200, ef_search=64)`、`ik(smart)`、`SYNC_MODE=ASYNC` |
| 网络 | 若 seekdb 在远程，须注明（RTT 会主导写入/检索延迟，不能与本地部署混为一谈） |

## 1. 模型体积（口径：`onnx/` 下实际模型文件字节数）

```bash
# 方法 A：Hugging Face 文件列表（本项目实际采用，可复现）
#   https://huggingface.co/api/models/Xenova/bge-small-zh-v1.5/tree/main/onnx?recursive=true
# 方法 B：本地缓存目录实测
du -sb ~/.cache/huggingface/transformers/*/onnx/
```

| dtype | 文件 | 字节 | MiB |
|---|---|---|---|
| fp32 | `model.onnx` | 94,851,877 | 90.5 |
| fp16 | `model_fp16.onnx` | 47,497,427 | 45.3 |
| q8 | `model_quantized.onnx` | 24,010,842 | 22.9 |

`压缩比 = 量化前体积 / 量化后体积`：fp16 = **2.00×**，q8 = **3.95×**。

## 2. 检索质量（Recall@K / nDCG@K，同一评测集）

```bash
# 1) 先导入（浏览器导入 17 个分块，或用导出向量灌库）
node scripts/import.mjs --vectors vectors_<dtype>.json
# 2) 评测：同一 K、同一 query 集
node scripts/eval.mjs --k 10 --vectors qvec_<dtype>.json --out benchmarks/eval_<dtype>.json
# 3) 消融：只走向量路（对比混合检索的增益）
node scripts/eval.mjs --k 10 --ft off --vectors qvec_<dtype>.json
```

指标定义（`scripts/eval.mjs` 实现）：

- **Recall@K** = |前 K 条命中的相关文档| / |全部相关文档|，doc 级（同一文档多分块先按 `doc_id` 去重）。
- **nDCG@K** = DCG@K / IDCG@K，分级相关度 `rel∈{0,1,2}`，增益 `2^rel - 1`，折扣 `1/log2(i+1)`；`IDCG` 用理想排序。
- **MRR** = 1 / 第一条相关结果的排名。
- **Precision@K** = 前 K 条中相关文档占比。
- 分型统计（keyword / semantic / mixed）用于说明「全文路 vs 向量路」各自贡献。

记录要求：**同一 dtype 至少重复 3 次取中位数**；同时记录每次的 `seekdb_search_ms`。

## 3. 分阶段计时（浏览器侧，页面「分阶段耗时」面板直接给出）

| 阶段 | 起点 | 终点 | 页面字段 |
|---|---|---|---|
| 模型下载 + 加载 | 点「导入」 | `pipeline()` resolve | `timings.model_load_ms`（含下载；预热后接近 0） |
| 文档向量化 | 首批送入 | 最后一批返回 | `timings.embed_ms` + `embed_texts_per_sec` + `per_batch_ms[]` |
| 写入 seekdb | POST /api/import 发出 | 响应返回 | `timings.write_ms`（服务端计时）+ `bff_roundtrip_ms` |
| 索引刷新 | `refresh_index()` 调用 | resolve | `timings.refresh_ms` |
| 查询向量化 | 提交查询 | 向量就绪 | `timings.query_embed_ms` |
| seekdb 检索 | BFF 收到请求 | `hybridSearch()` 返回 | `timings.seekdb_search_ms` |
| 端到端 | 点击「检索」 | 结果渲染完成 | `timings.e2e_query_ms` |

**首次 vs 预热后**：首次含模型下载（Network 面板 `Disable cache` 不勾选即为有缓存），预热后同一次会话内连续导入/查询。
建议每项重复 5 次，删除首个 outlier 后取中位数，并在 `results.json` 的 `samples` 中保留全部原始值。

**后端降级验证**：把「推理后端」选为 `wasm`（或关闭 WebGPU 后刷新页面），重跑同一组测试；
顶栏徽标必须显示 `后端：WASM（已降级）`，导入与检索流程仍完整可跑。

## 4. seekdb 侧基准（可脚本化）

```bash
node scripts/bench.mjs --runs 5                     # 写入/refresh/检索，中位数 + p95
node scripts/bench.mjs --runs 5 --vectors vectors.json --out benchmarks/results_seekdb.json
```

- 写入：`reset()` 后全量写入 17 个分块，记录 `write_ms`、`refresh_ms`、每分块耗时。
- 检索：16 条 query × runs 次，记录 `median/p95/min/max`。
- 消融：`ftMode='off'` 跑同一组 query，对比「混合 vs 纯向量」延迟差。
- 同时抓一份 `DBMS_HYBRID_SEARCH.GET_SQL` 输出，证明融合在库内完成。

## 5. 优化点与对照实验（题面 §2.4）

| 优化点 | 对照方式 | 预期 |
|---|---|---|
| 批大小（embedding batching） | batch = 1 / 4 / 8 / 16 / 32，同一批文本 | 批越大吞吐越高，但单批延迟上升；WebGPU 下提升更明显 |
| 模型精度（量化） | fp32 / fp16 / q8 | 体积 1× / 2× / 3.95×；q8 吞吐最高，质量小幅下降 |
| 推理后端 | webgpu vs wasm | WebGPU 单条延迟显著更低（尤其 batch 小的时候） |
| 索引刷新策略 | 每条刷新 vs 整批刷新 vs 关自动刷新 | 整批刷新显著省时；关刷新会牺牲「写后可检索」一致性 |
| 查询向量缓存 | 同一 query 重复检索 | 命中缓存后省掉查询向量化（端到端下降一个数量级） |
| 候选窗口 | `candidateLimit` 20 / 50 / 100 | 越大召回越好、检索越慢 |

## 6. 结果填写与复现

1. 按上表跑完，把数字填进 `results.json` 的 `rows`；把原始样本（页面导出的 JSON）放到
   `benchmarks/raw/<dtype>_<device>_<run>.json`。
2. `scripts/eval.mjs` / `scripts/bench.mjs` 的输出文件本身就是原始样本，直接提交。
3. 报告中位数、样本数、设备与网络位置；**不要只报最快一次**（题面明确禁止）。
