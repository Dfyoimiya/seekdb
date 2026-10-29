# 自研 GPU CAGRA 建图：API 路线、stock 路径评估与原型设计

> 研究人：hipvs-api-research（read-only 研究，未跑 GPU job、未改赛题代码）
> 时间：2026-10-29 19:2x CST；实例锁归 Codex，本机仅做 `/opt/hipvs` 只读检查
> 依据：`/opt/hipvs` 头文件/lib 符号、hipVS `release/rocmds-26.03` 源码、本地 audit 快照、collab 既有实测记录
> 结论级别：✅ 已由源码/符号/实测证实；⚠️ 推断需实测；❓ 未知

## 0. TL;DR

1. **API 路线成立且很干净**：`cuvsCagraIndexFromArgs(res, metric, graph, dataset, index)`（C API，已装 1.0.0 有符号）可直接把**我们自研 kernel 在显存里算出的 uint32 kNN 图**包成真正的 `cagra::index`；它和 `cuvsCagraBuild` 产物是**同一个类、同一套 serialize/search**，`cuvsCagraSerialize(..., include_dataset=true)` 出完整 FP32 快照，reload 走原 deserialize 路径（Codex 已在 250K×2 数据集×3 轮验证 ✅）。
2. **C++ 路线在本镜像不可编译**：`/opt/hipvs/include` 只有 `cuvs/ dlpack/ hnswlib/`，**没有 raft/hipRAFT 头**，`raft::resources`/`host_mdspan` 无法使用；`helpers::optimize` 因此**调不到**（C API 也没有 optimize）。自研路径 = C API + 自写 HIP kernel。
3. **stock `cuvsCagraBuild` 的 8.26 s 不是 GPU 算力瓶颈**：hipVS 1.0.0 的 NN-descent 是 **host/device 混合实现**——GPU 每轮只做 `add_reverse_edges`/`local_join`（全 15 轮合计仅 ~5–10 TFLOP 量级），图维护（`update_graph`/`sample_graph`/`sort_lists`）与 256MB 级 host `h_dists` 在 **CPU/OpenMP**，每轮还有同步与 pinned 缓冲往返；随后 `cagra::detail::graph::optimize` 是 host 入参、内部 GPU 2-hop 计数 + **CPU 选边**，最后 index 再 host→device 拷 256MB 图。→ 自研**全显存流水线**（GPU kNN + 可选 GPU prune + FromArgs）有真实提速空间。
4. **性能预算**：build 比要 ≥3.0，CAGRA 段需从 8.258 s 降到 **≤5.74 s**（e2e 14.773 s→≤12.25 s）。250K×256 FP32 的**精确 kNN 只有 32 TFLOP**（250K×128 为 16 TFLOP）；W7900D FP32 峰值 ~61 TF/s，融合 kernel 取 25–40% 即 1.3–2.6 s（+top-k 开销），**目标 2–4 s 可达**，对应 build 比 ~3.2–4.3。
5. **建议**：先做 P0 零新 kernel 的对照探针（nnd-only + FromArgs、brute-force 自检索 + FromArgs、niter/degree sweep）把 stock 8.26 s 拆开并测出 hipVS 精确 kNN 在 RDNA3 上的底速；同时并行写 1 个融合 FP32 kNN kernel（先 K=64，再 128/256）。**主风险不是算力，是 Recall/query gate 与 gpu_path 未知检查逻辑**。

---

## 1. 图注入 API（✅ 已验证）

### 1.1 C API：`cuvsCagraIndexFromArgs`

`/opt/hipvs/include/cuvs/neighbors/cagra.h:710`：

```c
cuvsError_t cuvsCagraIndexFromArgs(cuvsResources_t res,
                                   cuvsDistanceType metric,
                                   DLManagedTensor* graph,    // shape (size, graph_degree)
                                   DLManagedTensor* dataset,  // shape (size, dim)
                                   cuvsCagraIndex_t index);
```

实现（hipVS `cpp/src/neighbors/cagra_c.cpp:122-161`，raw 于 release/rocmds-26.03）：

- `graph` 必须是 **uint32**（`device_matrix_view<uint32_t>` 或 `host_matrix_view<uint32_t>`）；`dataset` 允许 device/host，dtype 支持 fp32/fp16/int8/uint8。
- 四种组合都支持：dataset{device,host} × graph{device,host}。
- 内部就是 `new cuvs::neighbors::cagra::index<T,uint32_t>(res, metric, dataset_mds, graph_mds)`（`cagra.hpp:415` 泛型构造 + `update_graph`）。
- **device 组合是零拷贝引用**：graph/dataset 的显存 buffer 必须在 index 生命周期内保持存活；host 组合会由 index 拷贝到 device（`make_aligned_dataset` + `update_graph(host)`，`cagra.hpp:423-430 / 499-515`）。
- ⚠️ 不经过 CAGRA 的 prune/optimize——注入什么图，search 就用什么图（C API 没有 optimize 入口）。

### 1.2 序列化 / 搜索 / reload 完全复用

- `cuvsCagraSerialize(res, filename, index, include_dataset)`（`cagra.h:631`；C++ 同签名 `cagra.hpp:1301`）——**同一函数**，不区分图的来源；FromArgs 的 index 走同一条写快照路径（size/dim/metric/graph/dataset 字段一致），因此 reload 用现有 `cuvsCagraDeserialize` 即可（✅ 已有 250K 全快照 / direct reload / 前 8 条 TopK 一致的探针结果）。
- 查询继续用 `cuvsCagraSearch(...)`（桥里现有路径，query gate 口径不变）。
- 旁证：`cuvsCagraIndexGetGraph/GetDataset/GetSize/GetGraphDegree` 在 1.0.0 可用（`cagra.h:359-419`），可做自检/证据。

### 1.3 为什么不用 C++ `helpers::optimize`

`/opt/hipvs/include/cuvs/neighbors/cagra_optimize.hpp`：

```cpp
void optimize(raft::resources const& handle,
              raft::host_matrix_view<uint32_t,int64_t,raft::row_major> knn_graph,
              raft::host_matrix_view<uint32_t,int64_t,raft::row_major> new_graph);
```

- 符号表存在：`cuvs::neighbors::cagra::helpers::optimize(raft::resources const&, mdspan<uint32_t, host>, mdspan<uint32_t, host>)`（`nm -D`，accessor 的 `memory_type` = host）。
- 但**参数是 raft 类型**，本镜像无 raft 头，无法编译调用；C API 也未暴露 optimize。→ **不要指望用官方 prune**。
- 其内部行为（`cpp/src/neighbors/detail/cagra/graph_core.cuh:1220-1460`）：
  - 入参/出参都是 **host** 图；
  - 可选 MST 连通性（`guarantee_connectivity`，默认 false，桥未设）；
  - "2-hop detour counting" 默认 **GPU**（`kern_prune`；host 图 H2D + detour 数组 D2H，`use_gpu=true`，显存不足时退回 CPU）；
  - **最终按 detour 数挑边是 CPU OpenMP 循环**（`#pragma omp parallel for`）；整图多次 256MB 级搬运。
  - 结论：官方 optimize 本身就是"GPU 计数 + CPU 选边 + 往返拷贝"的混合体；如果我们要 prune，应自写 GPU prune（或先不 prune，见 §3）。

---

## 2. stock build 8.26 s 的真实通路（✅ 源码级）

实测口径（collab 记录）：Hidden e2e 14.773 s，CAGRA host build **8.258 s**（55.9%），serialize total 9.171 s；平台 build 比 2.488、query 1.433、分 17.391。

桥的参数（audit 快照 `tools/hipvs_bridge/seekdb_cuvs_bridge.c:200-211`）：`build_algo = NN_DESCENT`；dim≥256 时 `graph_degree=intermediate_graph_degree=256, niter=15`；否则 48/48/8。dataset 以 **host FP32** DLManagedTensor 传入。

hipVS 1.0.0 的 `cagra::build` 实际流程（`cpp/src/neighbors/detail/cagra/cagra_build.cuh`）：

1. 默认 heuristic（`~:697-712`）：显存够 → **NN-descent**，否则 IVF-PQ（桥已显式指定 NN-descent）。
2. **kNN 图分配在 host**：`raft::make_host_matrix<IdxT>(N, intermediate_degree)`（`:725-727`）。
3. `nn_descent::build(res, params, dataset, host_graph_view)`（`nn_descent.cuh:1468`）：
   - GNND 的内部设备图是 `N×roundUp(node_degree)=250K×256`（256MB device）；同时有一份 **host 端 `h_dists`（N×node_degree float = 256MB host）** 和外部 host `h_graph`（250K×256 int = 256MB host，由 cagra::build 分配）用于 CPU 端列表维护。
   - 每轮迭代：H2D `h_graph_old`（N×`NUM_SAMPLES`，`NUM_SAMPLES=32`，pinned）+ list sizes；GPU `add_reverse_edges`/`local_join`；D2H `graph_host_buffer_` + `dists_host_buffer_`（宽度是 **`get_degree_on_device()` = `host_warp_size` = 32**（`nn_descent.cuh:141`），**不是 256**），即每轮约 32MB×3 ≈ 96MB，15 轮合计 ≈1.4GB → **不是**主要瓶颈；随后在 **host 上 OpenMP** 做 `update_graph`/`sample_graph`/`sort_lists`（O(N·K)，K=256，且反复读写 2×256MB host 数组；`nn_descent.cuh:1320-1395`；`GNND` 注释原话："This is the only operation on the CPU that cannot be overlapped"）。
   - 尾部还有 host 端的 shrink/stride 重排（`:1400-1510`）。
   - 量级估算：GPU 每轮 `local_join` 只处理 N×32×degree 级候选（全 15 轮约 5–10 TFLOP，其中 data 已转 **FP16**——`d_data_` 为 `device_matrix<__half>`），在 61 TF/s 卡上应是**亚秒级**；→ 8.26 s 大概率由 **CPU/OpenMP 图维护 + host 端 256MB 数组多次扫描 + optimize 的 CPU 选边 + 同步/分配** 主导（⚠️ 待 §6.1 实测确认，不臆断比例）。
4. `sort_knn_graph`（GPU）。
5. `cagra::detail::graph::optimize(...)`（`:758-766`，host 入/出图）：即 §1.3 的 **GPU 2-hop 计数 + CPU 选边 + 往返拷贝**；`guarantee_connectivity=false` 时跳过 MST。
6. `cagra::index` 构造把 host 图 **再 H2D 拷到 device**（`cagra.hpp:423`，250K×256 int = 256MB）。

补充（避免误判）：**CK 与 8.26 s 无直接关系**。镜像 README 明说 "Built dynamic-only with the Composable Kernel backend OFF；Not performance-tuned (CK off; RDNA3 lacks MFMA)"；NN-descent/optimize 走的是 RAFT 移植 kernel，不经 CK。PR #8（gfx1100 CK pairwise 修复）影响的是 `cuvsPairwiseDistance`/IVF-PQ 类路径，不能拿来解释 stock build；但它确实说明这个移植在 RDNA3 上的 kernel 路径成熟度有限。

**可被自研替代的三个大头**：NN-descent 的 15 轮 host 图维护 + 每轮同步、optimize 的 CPU 选边 + 往返、index 的 host→device 再拷贝。自研全显存流水线可一次性消掉；且由于 stock GPU 计算量仅几 TFLOP，**8.26 s 与 61 TF/s 的卡完全不相称**，提速空间不依赖"打败一个高效 GPU kernel"。

---

## 3. 性能/显存预算与可行性（⚠️ 估算，unit 需实测）

W7900D（gfx1100，48GB）：96 CU，FP32 峰值 ≈ 61 TF/s（96×128×2×~2.5GHz），显存 ~864 GB/s，Infinity Cache 96MB；FP32 精度保持（规则要求 FP32 对外语义）。

**精确 kNN 的计算量（无捷径，必须算 N² 个距离）**：

| N | D | 距离数 | FLOPs（2·N²·D） | 估算时间 @15–30 TF/s | 显存 |
|---|---|---|---|---|---|
| 250K | 128 | 6.25e10 | 1.6e13 (16 TF) | 0.5–1.1 s | DB 128MB |
| 250K | 256 | 6.25e10 | 3.2e13 (32 TF) | 1.1–2.1 s | DB 256MB |

top-k 开销：K=64（寄存器级 top-k + warp merge）≈ +10–20%；K=128 ≈ +20–40%；K=256 需要"阈值+共享/全局缓冲+周期压缩"≈ +40–100%。→ 融合 kernel 目标 **D=256：K=64 约 1.5–2.6 s，K=256 约 2.2–4.2 s；D=128 约减半**。

**访存**：每个 query tile 需扫全库，DB 流量 = ceil(N/Qt)·N·D·4：
- Qt=64：≈1.0 TB（~1.2 s @864GB/s，需与计算重叠）
- Qt=128：≈500 GB（~0.6 s）
- Qt=256：≈250 GB（~0.3 s）
→ 设计上 Qt≥128、register-blocked FMA（如 8×4 micro-tile，A/B 走 LDS），把 FLOP/byte 提到 >50，接近 compute-bound；DB 256MB、图 250MB 级，48GB 显存完全够。

**预算对照**：e2e CPU 基线 ≈ 14.773×2.488 ≈ 36.76 s（推断）。build 比 ≥3.0 ⇔ GPU e2e ≤12.25 s ⇔ **CAGRA 段 ≤5.74 s**（其余不动）。若自研段 2–4 s：e2e 9.5–11.5 s → **build 比 3.2–3.9**（score 19.8+，build gate 达标）。注意 **query 1.433 < 1.5 另需单独修**（20 分需两项都过）；图结构变化可能顺带影响 query，需实测。

**图质量取舍**：
- 不 prune 的精确 kNN 图（degree K）作为 CAGRA 图：召回通常 ≥ 现有 nnd+prune 图，但低 degree 会伤 recall；现有 gd=256，若我们 K=256 精确图，图大小/查询代价与现状同量级。
- 若 K=64/128 精确图召回不够：加一步 **GPU 2-hop 扩张 + 精确重排**到 256（候选距离 ~N·K² = 1e9 次，约 2.4 TFLOP，0.1–0.3 s），比完整 optimize 便宜。
- 自研 prune（可选）：复刻 `graph_core.cuh` 的 detour 规则（O(N·K²) ≈ 1.6e10 次计数）全 GPU 化，~0.1–0.5 s，可把 256 图压到 128/64 同时保 recall。

---

## 4. 原型计划与编译路径

### 4.1 编译路径（✅ 已在实例验证只读可行）

- 现有桥：`tools/hipvs_bridge/build.sh` → `hipcc -shared -fPIC -O2 -D__HIP_PLATFORM_AMD__ -I/opt/hipvs/include -I/opt/rocm/include <bridge.c> -L/opt/hipvs/lib -lcuvs_c`。
- 实例工具链：ROCm **7.2.4**（`/opt/rocm/.info/version`），`hipcc` HIP 7.2.53211 / clang 22；`/usr/local/bin/hipvs-compile` = `hipcc -x hip ... -I/opt/hipvs/include -L/opt/hipvs/lib -lcuvs_c`。
- 我做的冒烟（CPU 编译，未跑 GPU）：`hipvs-compile -x hip --offload-arch=gfx1100 t2.c -o t2`（`t2.c` include `cuvs/core/c_api.h` + `cuvs/neighbors/cagra.h`，并含一个 `__global__` kernel）→ **1.2 s 编译+链接成功**。→ **离线、无网络、只需 C API 头**；`--offload-arch=gfx1100` 显式指定（镜像只有 gfx1100 code object）。
- 计划：新增 `tools/hipvs_bridge/custom_knn.hip`（纯 HIP + `extern "C"` 接口，不 include raft），`build.sh` 同时编译 `.c` + `.hip`，链 `-lcuvs_c`；**不重编、不修改 `/opt/hipvs`**。
- 显存分配用 `cuvsRMMAlloc/cuvsRMMFree`（桥里已在用）或 hipMalloc；DLManagedTensor：dataset/graph 都用 `device_type=kDLCUDA`（HIP 显存按 kDLCUDA 传，库的 dlpack 兼容层接受）、graph `dtype.code=kDLUInt, bits=32`、shape `[N, K]`、`strides=0`。
- 注意 device 组合是**非拥有引用**：handle 里保留 d_dataset/d_graph，`cuvsCagraIndexDestroy` 后再 free。

### 4.2 分阶段（建议，按锁窗口排）

- **P0 诊断（~0.5 天，零新 kernel，最容易先做）**
  1. `cuvsNNDescentBuild`（gd=256, niter=15）+ `cuvsNNDescentIndexGetGraph` + `cuvsCagraIndexFromArgs` + serialize，测 `T_nnd_only`；与 `cuvsCagraBuild` 的 8.258 s 相减 ≈ **optimize + index 拷贝成本**。
  2. `cuvsBruteForceBuild` + `cuvsBruteForceSearch(queries=dataset, k=degree+1)` → 得到 hipVS 自带 kernel 的**精确 kNN**；加一个小 compaction kernel 去 self 后 FromArgs。测 K=64/128/256 的 T，直接回答"hipVS 现成 kernel 够不够快"（若 ≤4 s，甚至可以先不写自研 kernel；⚠️ 合规上算"自研建图"还是"用库建图"需向官方确认，见 §5）。
  3. niter sweep（1/5/10/15）× degree sweep（64/128/256）→ NN-descent 的成本模型（每轮/每度边际成本）。
  4. 打开 rapids logger debug（`RAFT_LOG_DEBUG` 里已有 "Time for 2-hop detour counting on GPU/CPU"、"Pruning kNN Graph on GPUs" 等）+ rocprof 汇总 kernel 时间 → 用 wall−Σkernel 估算 CPU/搬运占比。
- **P1 自研 kernel（1–2 天）**：融合 FP32 距离+top-k，先 K=64（每线程寄存器 top-k + warp bitonic merge），10K 数据与 CPU/GT 对拍精确性；再扩到 K=128/256（阈值+LDS/全局缓冲压缩）；250K 上测 TF/s 与端到端。
- **P2 集成（0.5–1 天）**：bridge 新增 `seekdb_cuvs_build_custom(...)`（签名与现有 `seekdb_cuvs_build` 平行，加 degree 参数），保持 `serialize(include_dataset=true)`、direct reload、trace 打点；官方流程跑 Hidden/SIFT 各 ≥3 轮；与冻结 V5 配对；作为**候选**提交（保留现有最高分提交不动）。

### 4.3 关键实现细节

- **self-loop**：精确 kNN 会把自身作为最近邻，构图时要排除 `id==row`；若有效邻居不足 K，用重复的最后一个合法 id 填充（**不要填 0xFFFFFFFF**，CAGRA search 会当索引用；需 P1 用 10K 探针确认）。
- **tie/确定性**：距离相同按 id 升序，保证可复现。
- **wave32**：gfx1100 wavefront=32（`raft::host_warp_size` 会自适应；自写 kernel 用 32）；LDS 64KB/CU，注意 Qt/Nt 与 VGPR 预算（`__launch_bounds__` 调 occupancy）。
- **通用性**：kernel 支持任意 N、D（≤1024）、K，且 **SIFT(128) 与 Hidden(256) 走同一代码**，参数仅按 dim/N 选择（不做数据集特判）。

---

## 5. 合规红线核对（对照赛题硬约束）

| 红线 | 本设计 | 状态/风险 |
|---|---|---|
| 真实 GPU 参与构建核心计算 | 自研 HIP kernel 在 GPU 算距离+top-k；或 hipVS brute-force GPU kernel | ✅ 但需 rocm-smi/rocprof/trace 证据 |
| 不修改/替换固定 hipVS 库 | 只 link `libcuvs_c.so`；FromArgs/Serialize/Search 全是公开 API | ✅ |
| 仅改参数/仅查询加速不算 | 建图核心换成自研 GPU 图构建，构建段显著变化 | ✅ |
| 完整 FP32 快照 + direct reload（C5 教训） | FromArgs(原 FP32 dataset) + `serialize(include_dataset=true)` → 同格式全快照；reload 原 deserialize | ✅ 已有 250K 探针；**不要**走 dataset-less/重建 |
| 无 CPU 回退（测得路径） | 构建失败→报错；不静默回退；回退只在 GPU 不可用时（且不计分） | ✅ 需保持 |
| 无 phase-specific path | 单一 build 路径，参数驱动；禁止按 hidden 形状/文件名特判 | ✅ 注意现有 dim 分支是参数选择，不是 phase 特判 |
| 计时不位移 | 图构建全部在 DDL build 窗口内完成；首查前索引可用；不 lazy | ✅ 沿用 C13 口径 |
| 外部 profiler | 只作证据（rocprof/rocm-smi），非运行依赖 | ✅ |
| gpu_path gate | 真 CAGRA index + 全快照；但**检查器内部未知**，C5 曾因无 dataset 快照挂掉 | ❓ **最高未知风险**：需平台试提；保留现有最高分候选 |
| "自研 GPU CAGRA 建图"授权 | 用户转达官方允许（collab `msg_20261029_1924...`） | ⚠️ P0-2 用 hipVS brute-force 是否被认作"自研"建议向官方确认；稳妥版=P1 自写 kernel |
| 读质量门槛 | 精确图通常≥nnd 图；但 K 与 query 行为要实测（SIFT≥0.95/0.95、hidden≥0.90/0.85、相对下降≤0.005） | ⚠️ 必须实测 |
| 不引入未授权结构改动 | 不改 seekdb 对外语义、不改 SQL、不改 baseline 行为 | ✅ |

---

## 6. 需要实例实测的开放问题（按优先级）

1. **8.26 s 的拆分**：`cuvsCagraBuild` vs `nnd-only+FromArgs` vs niter 1/5/10/15 → optimize/CPU 占比到底多少？（决定"只跳 optimize"是否已够 3.0，见 §3 预算）
2. **hipVS 精确 kNN 底速**：`cuvsBruteForceSearch` 250K×256，K=64/128/256 各多少 s？select_k 的 K 上限、batch 上限、VRAM 峰值；（若 ≤4 s，可先走 P0-2 抢分，再等 P1）。
3. **自研 kernel 在 gfx1100 的可持续 TF/s**：先做 250K×256 单 kernel microbench（只算距离不 top-k）再估总时。
4. **Recall/query gate**：不 prune 精确图（K=64/128/256）在 SIFT/Hidden 上的 Recall@10/100 与 query 比（现 1.433）；必要时加 GPU 2-hop 扩张/prune。
5. **FromArgs 健壮性**：self/重复/非法 id、dataset 行对齐、handle 生命周期、serialize→deserialize 逐字节一致性（10K→250K）。
6. **gpu_path/评审口径**：平台是否接受 FromArgs 自研图（只能试提）；官方对"自研 vs 用 hipVS 现成 brute-force"的认定。
7. **资源**：官方 VRAM/内存上限（评测机 profile）、kernel 编译时间（离线 build 约束）、锁窗口是否够 1–2 天迭代。

## 7. 风险与止损

- **kernel 实现超时（top-k K=256 是主要复杂度）**：先用 K=64/128 精确图 + GPU 2-hop 扩张；再不行退 P0-2（hipVS brute force + FromArgs），只要合规口径可接受。
- **recall 不达标**：增大 K、加 GPU prune/扩张；绝不降精度/跳步骤。
- **平台 gate 失败**：保留现有最高分候选（17.391 / 当前 C13.1 待验）并行提交；失败只损失一次提测名额。
- **整体判断**：从源码看 stock 路径的 host 开销是真实且可消除的，**build 比从 2.488 提到 ≥3.0 概率较高**；最大不确定性在平台检查逻辑与验收 recall，而非 GPU 算力。

---

## 参考与证据索引

- 实例只读证据：`/opt/hipvs/README.md`（"CK OFF、not performance-tuned、仅 gfx1100 code object"）、`/opt/hipvs/include/cuvs/neighbors/{cagra.h,cagra.hpp,cagra_optimize.hpp,nn_descent.h,brute_force.h}`、`nm -D /opt/hipvs/lib/{libcuvs.so,libcuvs_c.so}`、`/usr/local/bin/hipvs-compile`、`/opt/rocm/.info/version`。
- hipVS 源码（release/rocmds-26.03，raw）：`cpp/src/neighbors/cagra_c.cpp`（FromArgs 实现 `:122-161, :503-530`）、`cpp/src/neighbors/detail/cagra/cagra_build.cuh`（heuristic `:697-712`、host knn graph `:725-727`、optimize `:758-766`）、`cpp/src/neighbors/detail/nn_descent.cuh`（`NUM_SAMPLES=32` `:230`、GNND host 缓冲 `:1117-1150`、每轮 H2D/D2H `:1320-1395`）、`cpp/src/neighbors/detail/cagra/graph_core.cuh`（`optimize(...)` `:1220-1226`、GPU 2-hop `:1300-1370`、CPU 选边 `:1400+`）、`cpp/src/neighbors/cagra_optimize.cu`。
- 本地 collab 记录：`collab/codex/msg_20261029_1924_official_custom_gpu_builder_scope.md`（官方授权自研；建议先拆 host optimize 时间）、`collab/codex/msg_20261029_1917_fp16_reload_blocked_and_mixed_route.md`（FromArgs 250K 探针、mixed 无收益）、`audit/.../LATEST_FOR_PEER.md`（8.258 s / 14.773 s 分项）、`collab/dsh-lead/STATUS.md`（2.488/1.433/17.391）、`docs/2026-oceanbase-competition/amd-hipvs-hnsw-构建加速-赛题分析.md`（规则与计时口径）。
- 公开文档：hipVS CAGRA C++/C API、`cuvsCagraGraphBuildAlgo`（AUTO/IVF_PQ/NN_DESCENT/ITERATIVE）、`cuvsHnswFromCagra`、hipVS PR #7/#8（RDNA3 CK/IVF-PQ 问题）、NVIDIA cuVS 文档（`hnsw::build`/ACE 仅 cuVS ≥26.02，hipVS 无）。
