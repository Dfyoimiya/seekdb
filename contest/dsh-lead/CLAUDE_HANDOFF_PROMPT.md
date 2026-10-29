# 给 Claude 的接手提示词（无 GPU 实例阶段）

你是独立接手的 Claude。下面内容是我们（DSH）踩坑后的上下文与假设，**不要直接采信**；先自己读官方题面/仓库/远端证据，独立验证后再下结论。你的首要任务不是"相信结论"，而是做合规与静态/CPU 可行的独立检查。

## 0. 背景目标
赛题：2026 OceanBase 数据库大赛 AMD 题「使用 hipVS 加速 HNSW 索引构建」，20 分。
官方唯一有效基线：V5 冻结 commit `634888d9b037153fa143d2c913ba4b25503e1d62`；参赛 commit 必须是其后代。
评分：`4 + 14*clamp(ln(build)/ln(3),0,1) + 2*clamp(ln(query)/ln(1.5),0,1)`；任一硬门槛失败=0。
当前最高平台分：17.391（build 2.488/query 1.433），实际 commit `f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb`。
当前代码提交候选：`contest-v5-opt` HEAD **`b2a9f597f68a8d8af9960948ae418dc780a44960`**（C13.1）。
重要新信息：官方表示可以**自研 GPU CAGRA 建图**，且正在修改提测接口支持自研图。优先级：**先探索官方允许的自建图路线**，其次才是 seekdb 运行逻辑/数据结构调整。

## 1. 硬约束（请逐条从官方题面独立复核，不要只信本清单）
- V5 后代；仓库私有；提交地址必须是 `https://<用户名>:<只读令牌>@github.com/<所有者>/<仓库>`；提测必须**显式 branch + commit**（默认分支不是 V5 后代，会 failMsg=8）。
- 固定编译环境：ROCm 7.2.4、GCC 13.3、CMake 3.31、Rust 1.97，hipVS `/opt/hipvs` commit f96a663d...，离线；用仓库 `build.sh`/`tools/hipvs_bridge/build.sh`；不能新增联网依赖；不能替换/修改 hipVS 库；编译≤64核/128GB/2h。
- 计时：LOAD DATA 完成、无索引 → `CREATE VECTOR INDEX ... lib=cuvs` 开始 → 第一条固定查询返回结束；扫描/H2D/CAGRA 建图/GPU 同步/首查全部计入；不能把建图移出计时，不能加载时重建。
- 查询：nq=4096 条**单行近似 SQL**，Top-10/Top-100 的 QPS/P95/Recall/ID 完整性；吞吐≥同轮基线 90%；nq=1 仅诊断。
- Recall：SIFT @10/@100≥0.95/0.95；Hidden @10≥0.90、@100≥0.85，且相对同轮基线降幅≤0.005；Hidden 不公开。
- 真实 GPU 建图+查询：GPU CAGRA，不能 CPU 回退/VSAG 冒充；外部 profiler 抽检 `gpu_path`。
- 资源：VRAM 峰值≤同轮基线1.25×且≤45GB；内存≤96GB；GPU 阶段≤15min。
- 禁止：预编译、跨轮复用图/索引/缓存、减数据/改精度、降 Recall、不同阶段不同实现路径、hidden 硬编码、读取/伪造评测数据。
- 允许：仓库全部源码、CMake、bridge、自有 GPU 图代码；内部可用 FP16/混合精度，但对外 FP32 语义/ID/Recall 必须过。
- **最大的模糊点**：自研图与 stock 图混用（如按 graph_degree 条件选择）、NND 初始图 + 自研 reverse/merge、`cuvsCagraIndexFromArgs` 注入图是否被 `gpu_path`/自研图提测接口接受——需要独立核对官方措辞，不要假设。

## 2. 当前已知状态（假设，需独立验证）
- `contest-v5-opt @ b2a9f597f` = C13.1：完整 FP32 CAGRA 快照 + direct reload；自适应线程预算；无 cached itopk；SIFT gd32/n6，Hidden gd256/n15。
- 最新本地官方 flow（16核实例，nq=1024 诊断）：Hidden ddl 12.237/12.315/13.020s，Recall 0.9777/0.9499、0.9763/0.9501、0.9759/0.9496；SIFT ddl 4.171s，Recall 0.9979/0.9997；VRAM 0.76/0.43GB。是本地诊断，不是平台分。
- 平台 C5 `84ebd2483` = 0.000，`gates failed: gpu_path`；不要提交 dataset-less/加载重建类（C5/C3/C11）。
- 17.391 的截图 SHA `f1c92e9b…` 是少写一个 `1`，实际 `f11c92e9b…`；已 push 保护 tag `contest-scored-17.391-preserved`。不要做 force-push。
- P0 已验证：`cuvsCagraIndexFromArgs` 可接受自写 `uint32[N,K]` device graph + FP32 dataset；serialize/deserialize/search 全通；C API + hipcc 编译可用；不需要 raft/C++ 头，不改 hipVS。
- Codex 的 candidate GPU-graph bridge（NND 初始图 + HIP reverse/merge，graph_degree>=128 用自研）快速 SQL 测试：Hidden ddl 8.287s vs C13.1 12.2–13.0s，Recall 0.9763/0.9501；SIFT 4.496s，Recall 0.9981/0.9997；但 VRAM sysfs 1.29GB 含残留 dbg4，且未做 4096/稳定性/gpu_path/干净 per-process VRAM，**尚未形成提交 commit**。
- 已知 stock 路径不够：NND K256 n15 build 9.27s/recall 0.9753/0.9454；K256 n10 5.63s/0.9344/0.8919；K128 5.68s/0.8782/0.8072；IVF_PQ 10.2s/0.9044/0.8623；brute-force 250K 外推~15s。需要自研 GPU 图/fused exact kNN。

## 3. Session / Subagent 划分建议
**主 Session（Orchestrator）**
- 只做仲裁与最终报告；维护合规矩阵；不接受无证据的阶段结论；给每个 subagent 明确输出文件，避免并发写同一文件。
- 先确认官方最新题面/自研图提测接口原文（向用户要原文或截图），再分配任务。

**S1 — 官方规则与合规审计（优先、独立）**
- 从官方题面逐条提取硬约束；核验"自研图"的允许范围、提测接口字段、`gpu_path` 判定、phase 路径限制。
- 输出 `COMPLIANCE_AUDIT.md`：允许/禁止修改清单、每条候选的风险、必须问组织方的问题。
- 不复用我们的合规结论；独立给 go/no-go。

**S2 — 仓库/构建/ABI 静态审计**
- 拉远端 `contest-v5-opt` 与 artifacts 分支 `dsh-lead/context-20261029-2010`；检查 C13.1 和 candidate GPU graph 的源码、`build.sh`、CMake、bridge ABI、HIP 编译、序列化格式、snapshot reload、内存所有权/失败路径。
- 静态检查：是否有 CPU 回退、不同阶段路径、hidden/尺寸硬编码、跨轮 cache、预编译、token 泄漏、默认分支问题。
- 输出 `CODE_STATIC_AUDIT.md`，含逐文件/函数证据和不能提交的 blocker。

**S3 — 算法/数据结构/CPU 可行实验**
- 在无 GPU 下用 Python/C++ 小数据做 CPU 可行验证：exact kNN、reverse/merge、graph degree/connectivity、duplicate/self/range、Recall 与 exact GT、内存/边数估算；不要宣称 GPU 性能。
- 针对官方允许的自建图，优先设计：fused FP32 tiled exact/top-k、GPU reverse/merge、图剪枝/增强、初始 NND 图 + 自研优化；与 C13.1 stock 图对比。
- 输出 `ALGO_CPU_FINDINGS.md`：候选算法、图性质结果、风险、需要实例验证的清单。

**S4 — 证据/复现/提交包（独立验证）**
- 独立核算平台分数公式、commit/平台记录、V5 ancestry、artifact 哈希；检查远端分支/提交可 fetch；准备提交字段和回滚包。
- 输出 `SUBMISSION_PLAN.md`：当前可提交 C13.1、未来自研图候选的 gate 清单、实例恢复后的测试矩阵（5 轮中位、16/20/24 核、4096、per-process VRAM、persistence、gpu_path）。

## 4. 无实例时做什么 / 不做什么
可以做：
- 静态源码/构建/ABI/规则审计；GitHub API 只读核对；CPU/小数据 Python/C++ 图算法验证；哈希/格式/序列化字段检查；文档和提交包。
- 检查 remote artifact branch 的 `contest/dsh-lead/{HANDOFF_LATEST,P0_FINDINGS,C13.1_FINAL_EVIDENCE}.md`、`codex-gpu/candidate-gpu-graph`、`hipvs-custom-build-research.md`。
不要做：
- 不要宣称 GPU 性能/分数；不要把 CPU 小数据 Recall 当官方 Hidden；不要根据单次构建/单轮分数下结论；不要提交未验证的自研图。

## 5. 我们踩过的坑（供参考，仍要自己验证）
1. `f1c92e9b…` 是转录错误；精确 SHA 必须 40 字符；不要轻易判定 force-push。
2. 默认分支不是 V5 后代；提测必须显式 branch+commit。
3. C5 `gpu_path` 0 分：dataset-less/加载重建/不同阶段路径不可用；full snapshot+direct reload 是安全方向，但不是官方 gate 认证。
4. batch append 不是 5.6s 瓶颈：append 总约 0.1–0.25s；不要重复这个死路。
5. 原始 exact kNN 图不等于好 CAGRA 图：连通性/reverse/merge/剪枝重要；不能只看边精度。
6. 图行不能有 duplicate/self/out-of-range；N<=K 需特殊处理；FromArgs 可能不校验，需要自己校验。
7. VRAM sysfs 汇总会包含残留 observer/其他进程；必须 per-process/干净基线测。
8. synthetic Hidden 不能替代官方 Hidden 门槛；不要用平台 aggregate 乘合成时间反推 baseline。
9. 平台单轮 build 方差大（同族 1.9→2.5 倍），本地/平台一次结果不可靠；实例恢复后 5 轮交替取中位。
10. 本地 16核 vs 官方 16–24核；adaptive threads 可保留，但不要硬编码核数；24 为名义值。
11. 远端 DSH 已死；Codex 曾活跃；实例锁/共享实例要协调；不要杀别人的 observer/进程。
12. 不要 force-push 已评测分支；不要提交 token/secret；提交 URL 用只读 token。

## 6. 优先交付物
1. `COMPLIANCE_AUDIT.md`（硬约束逐条 + 自研图允许范围 + red flags）
2. `CODE_STATIC_AUDIT.md`（C13.1 与 candidate GPU graph 的源码/构建/ABI 审计）
3. `ALGO_CPU_FINDINGS.md`（CPU 可行图算法实验/风险/实例验证清单）
4. `SUBMISSION_PLAN.md`（C13.1 立即提交信息 + 自研图候选 gate/测试矩阵）
5. 一页给用户的 go/no-go：现在提什么、什么不能提、实例恢复后先测什么。

## 7. 远端资料入口
- 主提交分支：`https://github.com/Dfyoimiya/seekdb/tree/contest-v5-opt`（HEAD b2a9f597f）
- 工作 artifacts 分支：`https://github.com/Dfyoimiya/seekdb/tree/dsh-lead/context-20261029-2010/contest/dsh-lead`
- 重点文件：`HANDOFF_LATEST.md`、`P0_FINDINGS.md`、`C13.1_FINAL_EVIDENCE.md`、`hipvs-custom-build-research.md`、`codex-gpu/candidate-gpu-graph/`、`codex-live-review/CANDIDATE_GPU_BRIDGE_MEASUREMENT.md`。
- 若 remote 仓库权限/网络不可用，先让用户提供官方题面原文和上述文件，不要停摆。

**请先独立核对官方题面和远端仓库，再开工；把"我们说的"当作待验证假设。**
