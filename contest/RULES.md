# 赛题规则与平台事实（运行时随时查看；来源：用户 2026-10-29 16:30 交接 + 官网/赛题文档）

## 0. 一句话
2026 OceanBase 数据库大赛 AMD 题 600072「使用 hipVS 加速 HNSW 索引构建」，20 分。
在 V5 冻结基线上改 C++ 源码，通过平台每日批量评测打分；目标 build≥3.0×、query≥1.5×。

## 1. 唯一有效基线
- 基线仓库：`zihaomu/seekdb`，tag `amd-cagra-contest-baseline-v5`
- 冻结 commit：**`634888d9b037153fa143d2c913ba4b25503e1d62`**
- 参赛 commit **必须是其后代**，否则 `failMsg=8`；V1–V4 血统无效。
- 提交 URL 严格格式：`https://<用户名>:<令牌>@github.com/<所有者>/<仓库>`（fine-grained token，Contents: Read-only，比赛结束 +11 天有效），否则 `failMsg=4`。

## 2. 数据集与权重
| 数据集 | 规模 | 维度 | 权重 | 官方基线 build | 官方基线 Recall@10/@100 | 官方基线 QPS Top10/100 |
|---|---|---|---|---|---|---|
| SIFT250K | 250K | 128 | 40% | ≈20–27 s（中位 23 s） | ≈1.000 / 1.000 | ≈147 / 143 |
| Hidden250K | 250K | 256 | 60% | ≈29–35 s（中位 30 s） | ≈0.985 / 0.914 | ≈87 / 85 |

hidden 内容/顺序/ID 不公开；FP32/L2。官方机器 W7900D / ROCm 7.2.4 / 约 24 核槽。

## 3. 计时与查询口径（关键）
- **计时**：`LOAD DATA` 完成（无索引）→ `CREATE VECTOR INDEX ... lib=cuvs` 开始 → **首条固定查询返回**结束。
  扫描 / H2D / CAGRA build / GPU 同步 / 首查全部计入。
- 每个数据集：基线/参赛各跑 1 次并交换顺序，波动 5–15%。
- **查询**：nq=4096 条**单行** SQL 近似查询（不是 batch_knn）；Top-10/Top-100 各测 QPS/P95/Recall/ID 完整性。
  吞吐门槛 ≥ 同轮基线 90%；查询分 = 每数据集 Top10/Top100 QPS 比的几何平均。

## 4. 计分
```
total = 4 + 14 * clamp(ln(build)/ln(3), 0, 1) + 2 * clamp(ln(query)/ln(1.5), 0, 1)
```
- build 3.0× → 14 分（2.0×≈8.8，1.5×≈5.2）；query 1.5× → 2 分。
- 任一硬门槛失败 = 0 分；平台保留历史最高分。

## 5. 硬门槛（缺一即 0）
1. 固定环境从源码编译（ROCm 7.2.4 / GCC 13.3 / CMake 3.31 / Rust 1.97，离线，≤64 核/128GB/2h）；
2. GPU 路径被 profiler 抽检到：真实 GPU CAGRA 建图 + 查询，无 CPU 回退；
3. Recall：SIFT @10/@100 ≥0.95/0.95；Hidden @10 ≥0.90、@100 ≥0.85，且相对基线降幅 ≤0.005；
4. query 吞吐 ≥ 同轮基线 90%；
5. VRAM 峰值 ≤ 基线 1.25× 且 ≤45GB。

## 5.5 gpu_path 门禁（2026-10-29 实测确认）
C5（graph-only 快照 + 加载时重建）平台评测结果 **0.000**，`failMsg=gates failed: gpu_path`。
→ 构建/加载必须使用**同一实现路径**；不得 dataset-less 快照 + 加载重建、不得完全不持久化图。
C13/C13.1 的 full snapshot 路径与 gates=pass 的 4dd8/c48/f11 相同，安全。

## 6. 禁止项
- 非 V5 后代；预编译二进制；跨轮复用图/索引/缓存；减数据/改精度（内部数值精度优化允许，但不得改变对外 FP32 语义）；降低 Recall；
- CPU 回退冒充 GPU；**不同评测阶段使用不同实现路径**；**把惰性建图移出计时**；对 hidden 硬编码。

## 7. 平台现实（重要）
- 平台机器核数**未知**，用户反馈实测在 **16–24 核**之间；集群 24h 处理 360 个任务，按实际认领任务划分核数。
- 单次提测平均等待 ~12 小时（每日批量）；平台有 3–5% 级别的机器波动，实际不同批次 build 波动可达 30%（见 f11 vs c48）。
- 因此：**每批最多 1–2 个候选**，必须有明确目的；优先"与硬件解耦/自适应"的实现，避免依赖单一核数假设。

## 8. 当前成绩与待执行
- 最高分 **17.391**（f11c92e9b，build 2.488 / query 1.433 / gates pass，2026-10-29 03:23）；此前 4dd8=14.124、c48=13.525。
- 待执行（截图 2026-10-29 16:35）：C5 `84ebd2483`（12:38）、C8 `cb518f82a`（14:24）、C9 `9bc18bd39`（14:54）。
- 代码分支：答题 `contest-v5-opt`；文档/策略 `amd-contest-opt`（不可提交）。

## 9. 本仓库关键文件
- 代码：`C:\Users\redwood\OceanBase\eco-work\amd-contest`（seekdb clone，分支 contest-v5-opt）
- 规则/证据/文档：`C:\Users\redwood\OceanBase\资料库\amd-hipvs\contest\`
  - `SUBMISSION.md`（§29–§38：计分反推、平台复盘、各版本实测与决策）
  - `SUBMISSION_FINAL.md`（最终提交包）
  - `evidence/`（各版本远程实测日志）
- 工具脚本：`C:\Users\redwood\OceanBase\eco-work\amd\`（bench/smoke/构建/恢复脚本）
