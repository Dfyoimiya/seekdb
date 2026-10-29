# 工业化实践调研（route 2）：CAGRA 构建 / 容器线程 / 基准稳定性 / 合法技巧

日期 2026-10-29 · 只查公开文档与本地证据，未改代码、未跑 GPU。所有"官方时间"来自 RULES.md；"本机"指 16 核配额实例。

## 0. 结论（先看）

1. **CAGRA 内核不是 250K 构建的全部**。本机 C11：SIFT 3.88 s / Hidden 13.43 s；而 standalone CAGRA（gd64/igd64/n100）100k=1.20 s、1M=3.71 s。官方基线 23 s / 30 s 中 CAGRA 占比更小。→ 3.0× 必须同时打 **固定开销（扫描+H2D+序列化+写盘）** 和 **hidden 图参数**，只调 gd/niter 到不了。
2. 文档默认 gd64/igd128/ivf_pq/niter20 + 规则"igd 取 gd 的 1.5–2×、32 的倍数"。我们 hidden 的 256/256 是"高召回重配置"，是 60% 权重数据集上唯一的大杠杆，但 @10 余量已很薄（本地合成数据 gd224 就 -0.018）。
3. **OMP**：libgomp 只看 affinity、**完全忽略 cgroup quota**（GCC PR127651：`docker run --cpus 3` 仍起 12 线程）。工业界修法（vLLM #61833/#34462）= `min(affinity, floor(cpu.max))`，且**优先 `omp_set_num_threads()` 而非全局 env**（vLLM 实测全局 env 让 serving 掉 6–11%）。
4. **稳定性**：RDNA3（W7900）支持 HIGH/MANUAL 锁频，但**不支持** perf-determinism（AMD SMI 支持矩阵）。评测机不可控 → 只能同轮配对 + 交替 + 中位 + 记录 throttling；锁频只在自家 A/B 时用。
5. 合法加速只剩两类：**少写字节/去重复拷贝（可并行化）** 与 **换初始图算法（tuned IVF-PQ + refinement_rate）**。"子集建图再 extend/merge"在 hipVS 里有明确召回警告，不建议。

## 1. 时间预算（本地 evidence，非官方）

| 口径 | SIFT250K×128 | Hidden250K×256 | 来源 |
|---|---|---|---|
| C11 DDL（官方流程） | 3.88 s | 13.43 s | SUBMISSION §37.1 |
| 其中 `build_us`（CAGRA+快照序列化） | —（未落盘） | 8.41 s（C9） | §35.3 |
| 索引流写盘 | —（推断 1–2 s） | ~5.8 s（C9 写 768 MB） | §35.3 |
| standalone CAGRA 100k / 1M | 1.20 / 3.71 s（gd64/igd64/n100） | 无 256d 同口径 | bench_small*.log |

推断：SIFT 的 CAGRA 段约 0.5–1.5 s，其余是固定开销；hidden 的 gd256 图段约 6–8 s。
→ **先要一份计时窗口内的分段打点**（scan / H2D / build / serialize / write），否则调参是盲调；这一步不改语义、不动路径。

## 2. Q1 — hipVS 25.10 C API 实际可用的构建旋钮

| 参数 | 默认 | 文档语义（原文要点） | 时间 / 召回 | 250K–1M 建议 |
|---|---|---|---|---|
| `graph_degree` | 64 | "Larger values can improve recall, but use more memory and search work" | 主要影响图字节/搜索；prune 阶段 O(n·igd·gd) | 128d：32–64；256d：96–160（按 @10 门槛定） |
| `intermediate_graph_degree` | 128 | "Larger values can improve the final graph, but increase build time and memory use"；必须 ≥ gd，推荐 1.5–2×gd、32 倍数 | 构建时间第一驱动 | 128d：64（2×gd）；256d：1.0–1.25×gd（1.5× 会到 384，内存/写盘爆） |
| `nn_descent_niter` | 20 | NN-descent 轮数；新版默认带 1e-4 早停阈值（25.10 C API 未暴露） | 收益递减 | 128d：6–12；256d：12–20（本机 13 已踩相对召回线） |
| `build_algo` | `AUTO_SELECT` | 枚举：AUTO_SELECT / IVF_PQ / NN_DESCENT（"expected to be generally faster than ivf_pq"）/ ITERATIVE_CAGRA_SEARCH（experimental） | 实测与文档相反：SIFT-like 1M 上 IVF_PQ 20.8 s vs NN 7.1 s（IVF_PQ 用默认 n_probes=256 太贵） | 保持 NN_DESCENT；IVF_PQ 值得**公平重测**（见 §5.1） |
| `graph_build_params.refinement_rate` | — | 仅 IVF_PQ 建图：先取 `refine_ratio×k` 候选再用精确距离重排（IVF-PQ 搜索 doc: refine_ratio 默认 1–2） | 用 n_probes 降时间、用 refinement_rate 补召回 | 试验值 2–4 |
| `compression` | 无 | 构建后再压缩，不减构建时间 | 只改搜索/内存 | 不用于 build 加速 |

- **25.10 C API 没有**（26.x C++ 才有，别为它们升级/冒险）：`nn_descent_termination_threshold`、`nn_descent_intermediate_graph_degree`（新版默认 1.5×igd）、`build_quality`、`guarantee_connectivity`（MST，便宜的召回保险）。
- 文档**不给按规模的参数表**，只有一套默认值 + 上述经验规则；250K 属于"小"（CAGRA 论文最小 benchmark 是 1M），默认值安全但明显过配。
- 反向推断：官方基线 hidden @10=0.985 是在基线自己的（低配）参数下拿到的，说明**真实 hidden 比我们随机合成的好得多**，我们为合成数据升到 gd256 很可能过配；值得用"聚类/真实感"代理数据复测 gd128/160，再决定是否押平台轮次。
- 时间模型（按文档+papers 推导）：`T ≈ n·igd·niter`（初始图）+ `n·igd·gd`（prune/optimize）+ 固定 I/O。所以 **igd 是最贵的旋钮，gd 次之，niter 只在前两项固定时有效**——与本机 1M 扫描（igd128→64 省 27%）一致。

## 3. Q2 — 容器里 OMP 线程预算（本轮最重要）

证据链：
- **GCC libgomp PR127651**（2026-09）：默认线程数=核数，`taskset` 生效、cgroup 不生效；`systemd-run CPUQuota=200%` 和 `docker run --cpus 3` 都仍打印 12 → 原文"oversaturation and slowness"。
- **vLLM #61833**：容器有 CPU limit 而 affinity 仍是整机 → 每核一个 spinning OMP 线程 → "spends most CFS periods throttled"；修法 `available_cpu_count() = min(affinity, floor(quota))`；5.5 CPU → 5；实测 4 线程/4CPU 配额 22.0 tok/s（46% 周期 throttled）vs 3 线程 19.8（9%）→ **按配额取整即可，别低于配额太多**。
- **vLLM #34462**：`os.cpu_count()` 在容器返回宿主核数；读 cgroup v2 `cpu.max`/v1 `cpu.cfs_quota_us`；明确"全局设 `OMP_NUM_THREADS` 伤 GPU serving 6–11%，因为它影响进程内所有 OpenMP 消费者"；quota 进程内不变可缓存。
- **FAISS**：线程数由 env 或 `omp_set_num_threads` 决定，后者**线程局部**（A 线程设置对 B 线程无效）；`OMP_NUM_THREADS` 只在 libgomp 初始化时读一次。
- **Numba**：默认 `len(os.sched_getaffinity(0))`——生态普遍只做 affinity，quota 要自己补。

正确算法：
```
q = read cpu.max (v2) or cfs_quota/period (v1)   # "max" → 无限制
budget = q>0 ? min(nproc_affinity, max(1, floor(q))) : nproc_affinity
```
落地顺序：① 在真正执行并行区的线程里 `omp_set_num_threads(budget); omp_set_dynamic(0);`（最可靠）；② 同时在**任何 OpenMP 区之前** `setenv(..., overwrite=1)` 兜底——dlopen 的 `.so` constructor 里 setenv 可能太晚（宿主可能已初始化 libgomp），这与 c48 只有 +1.2% 的现象吻合；③ 只有看到 `cpu.stat` 的 `nr_throttled` 增长，才加 `OMP_WAIT_POLICY=PASSIVE`/`GOMP_SPINCOUNT=0`（libgomp 默认自旋 300k 次）。

陷阱：用 `/proc/cpuinfo`/`os.cpu_count()`（=128）当线程数（最坏，8× 超订）；用 cpuset 的 128 而 quota=16（仍超订）；低于配额太多（白丢并行度）；全局 env 殃及同进程其他 OpenMP 消费者。
**边界**：CAGRA 的 NN-descent 在 GPU 上跑，OMP 只作用于 host 段（拷贝/序列化/vsag），别期待 >10–20%；C6→C8 的 21.4→14.5 s 更像"128 可见核 → 16 线程"的悬崖，官方机是否复现取决于它是否也是大 cpuset + 小 quota。

## 4. Q3 — 低方差基准实践

- **AMD SMI 文档**：RDNA3 支持 `AUTO/LOW/HIGH/MANUAL/STABLE_*`，**不支持** `--perf-determinism`（MI200 才全支持）。开发机锁频：`amd-smi set --perf-level HIGH`（或 `MANUAL` + `--clk-limit`），旧接口 `rocm-smi --setperflevel high` / `--setsclk`；跑完 `amd-smi reset`。同一批 A/B 必须同锁或同不锁。
- 协议：≥5 轮、交替 A/B、报中位数 + IQR；每轮记录 `cpu.stat nr_throttled/nr_periods`、GPU sclk/温度/功耗、VRAM 峰值。30% 的批次波动会吞掉 <10% 的改动（SUBMISSION §36.2 已证）。
- **分配器**：cuVS 内存文档原文——pool "avoids repeated cudaMalloc and cudaFree calls, which can synchronize the device"。但 `cuvsRMMPoolMemoryResourceEnable(pct, pct, managed)` 按**百分比**预分配，会抬高 VRAM 峰值（gate ≤1.25×基线）→ 小百分比 + 实测；不要为"预热"在计时外建 dummy 图（规则禁止把惰性建图移出计时）。
- **页缓存/文件**：CAGRA 论文的构建计时"including memory allocation, dataset file load, and data movement"——公开数字本身含 I/O；我们的 DDL 也要分冷/热两种口径记录，别把页缓存差异当优化。
- 观测优先：先有 `amd-smi`/`rocm-smi` 采样与 `cpu.stat`，再谈调参。

## 5. Q4 — 合法加速技巧（按证据强度）

1. **tuned IVF-PQ 初始图 + refinement_rate**（文档支持，我们从未公平测过）：`ivf_pq_build.n_lists≈sqrt(n)`、`kmeans_n_iters` 25→10、`kmeans_trainset_fraction` 1/10→1/20、`ivf_pq_search.n_probes` 256→32–64，再用 `refinement_rate=2–4` 补召回。文档原话："Recall does not need to be very high, since CAGRA further optimizes the kNN neighbor graph." 风险：召回/方差需重测；hidden 段潜在 1.3–2×。
2. **igd 规则化**：32/32 与 256/256 都在文档规则的边界外/下沿。hidden 只能降 gd；SIFT 可 A/B `gd32/igd64`（更合文档），可能同召回更快。
3. **少写盘 / 去二次拷贝 / 并行化**：C10/C11 已把 hidden 768→384 MB；下一步是 host 线程写 payload 与 GPU 建图**重叠**（双 stream），并去掉 tmpfile→索引文件二次拷贝（SUBMISSION P2）。零召回风险，最稳。
4. `cuvsRMMHostAlloc` pinned staging：250K×256=256 MB 的 H2D 可省几十 ms，顺手。
5. （若升级 hipVS）`guarantee_connectivity`：MST 提升连通性→召回保险，不是加速。
6. **不建议**：`cuvsCagraExtend`（chunk 内不加边，"can degrade recall"）、`cuvsCagraMerge`（跨子图无边，除非 REBUILD 全量）、"子集建图再 refine"（hipVS 无此 API，等价 extend）、多 GPU（不可用）。

## 6. 推荐改动排序（gain / risk / gate）

| # | 改动 | 预期 build 收益 | 召回风险 | 门槛风险 | 备注 |
|---|---|---|---|---|---|
| 1 | host 线程预算健壮化（quota+affinity、`omp_set_num_threads`、可选 PASSIVE） | 0–30%（看官方机 cpuset/quota） | 无 | 无 | C8/C9 已有；修 setenv 时序 + 补 v1/嵌套 cgroup |
| 2 | 建图 ∥ 序列化写盘 + 去二次拷贝 | 10–25%（hidden 更明显） | 无 | 无 | 纯工程，最稳 |
| 3 | hidden gd 256→128/160（itopk 保持 512） | 20–40%（hidden 段） | 中–高 | **相对召回门槛** | 必须官方口径/聚类数据验证，随机合成不可信 |
| 4 | tuned IVF-PQ + refinement_rate | 未知，可能 1.3–2× | 中 | 中 | 唯一"换算法"空间 |
| 5 | RMM pool（小百分比） | 3–10% | 无 | VRAM 1.25× | 需实测峰值 |
| 6 | pinned H2D | 1–3% | 无 | 无 | 顺手 |

## 7. Do-not-do（合规红线）

- 不要预热/预建图把初始化搬出计时（规则 §6 明文；v5 warm-up 已有争议）——含 constructor 建 dummy 图、后台线程提前建图。
- 不要跨轮复用图/快照/缓存；不要用非计时窗口持久化的图直接 serve。
- 不要"不同阶段不同实现路径"（如 DDL 用 GPU、查询回退 CPU vsag）来卡计时。
- 不要改对外精度/语义：fp16 只用于**持久化**、加载反量化可以；查询距离改 fp16 不行。
- 不要用 extend/merge/子集建图冒充全量图；不要硬编码 hidden 参数/分布。
- 不要把锁频/绑核/改 governor 写进产品代码（评测机状态不可控，且属改环境）；产品代码最多读 cgroup/affinity 自适应。
- 不要把 OMP 线程数设成 1 或极小来"减少争抢"——会拖慢 host 段并可能拉低 query 吞吐（gate ≥90%）。

## 8. 引用

1. hipVS CAGRA Python API（默认值、build_algo 语义）：https://rocm.docs.amd.com/projects/hipVS/en/docs-25.10/reference/python_api/neighbors_cagra.html
2. cuVS CAGRA indexing guide（参数表、调优顺序、内存公式）：https://docs.nvidia.com/cuvs/user-guide/api-guides/indexing-guide/cagra
3. cuVS Bench 参数调优指南（IVF-PQ 子参数/refine_ratio/早停阈值/"recall 不必高"）：https://docs.nvidia.com/cuvs/user-guide/benchmarking-guide/cu-vs-bench-tool/cu-vs-bench-parameter-tuning-guide
4. cuVS 25.10 C API `cagra.h`（枚举、refinement_rate、extend/merge/fromArgs）：https://github.com/rapidsai/cuvs/blob/branch-25.10/cpp/include/cuvs/neighbors/cagra.h
5. cuVS 内存管理（pool 避免 cudaMalloc 同步）：https://docs.nvidia.com/cuvs/user-guide/api-guides/core-types/memory-management
6. CAGRA 论文（构建比 HNSW 快 2.2–27×；计时含 alloc/load/copy）：https://arxiv.org/abs/2308.15136
7. GCC libgomp PR127651（忽略 cgroup 配额）：https://gcc.gnu.org/bugzilla/show_bug.cgi?id=127651
8. vLLM #61833（按 quota 封顶 OMP，实测 throttling）：https://github.com/vllm-project/vllm/pull/61833
9. vLLM #34462（CFS-aware 线程数；全局 env 伤吞吐）：https://github.com/vllm-project/vllm/pull/34462
10. FAISS FAQ（OMP 线程局部）：https://github.com/facebookresearch/faiss/wiki/FAQ
11. libgomp `OMP_WAIT_POLICY` / `GOMP_SPINCOUNT`：https://gcc.gnu.org/onlinedocs/libgomp/OMP_005fWAIT_005fPOLICY.html
12. Numba threading（默认=sched_getaffinity）：https://numba.readthedocs.io/en/stable/user/threading-layer.html
13. AMD SMI 性能级别/确定性支持矩阵：https://github.com/ROCm/rocm-systems/blob/develop/projects/amdsmi/docs/conceptual/perf-determinism.md
14. rocm-smi 手册（--setperflevel/--setsclk/--setperfdeterminism）：https://manpages.ubuntu.com/manpages/noble/man1/rocm-smi.1.html
15. hnswlib ALGO_PARAMS（M×efc 常数积的经验规则，类比 gd×niter）：https://github.com/nmslib/hnswlib/blob/master/ALGO_PARAMS.md
