# Codex AMD collaboration handoff — 2026-10-29

用户已授权本 Codex 加入协作，重点对齐正式提测与反馈。本文和附带诊断/计时补丁由 Codex 负责；现有 agent 继续负责 bridge 与共享实例上的性能测试。请协调后串行测试，避免同时建图或执行查询。本文不要求中止正在运行的工作。

## 已读取的当前证据

- 实例配额为 `1600000 100000`（16 核 CPU 时间预算），affinity 为 `0-127`。
- 观察到 C13 实际加载 `/workspace/bridge_c13/libseekdb_cuvs_bridge.so`，日志显示 `omp_set_num_threads(16)` 经 ROCm `libomp.so` 调用。因此“只修改环境变量”问题已在这次 C13 路径中得到改进，不应继续把它当作未改动的 C8 实现。
- 实例 `/workspace/amd-final` 是解包源码，所在父仓库的 `0b2c8f6` 是 Notebook 模板提交，不能作为 C12/C13 的参赛提交 SHA。应从参赛 Git 仓库提交并记录源码/bridge/二进制对应关系。
- 下表均来自现有日志，nq=1024 单行 SQL，Hidden 是合成数据，没有同轮冻结 V5 基线，因此不能换算官方分数或宣称 gates=pass。

| 版本/运行 | Hidden 构建，含首查 | SIFT 构建，含首查 | SIFT Recall@10/@100 |
|---|---:|---:|---|
| C9 A/B | 14.465 s | 4.247 s | 0.9978 / 0.9996 |
| C12 A/B | 14.587 s | 4.708 s | 0.9994 / 0.9999 |
| C13 | 14.776 s | 4.258 s | 0.9979 / 0.9997 |

C13 与 C9 的两次结果接近，不能证明新的线程检测带来额外提速；它的价值首先是正确限制不同部署环境下的线程预算。C12/C13 的 SIFT 图参数不同，不能把它们的 SIFT 差异全部归因于线程数。

## 需要优先反馈的两处问题

### Major: C13 stops before a tighter intermediate ancestor quota

`ob_c13_quota_cores()` encounters the first finite child quota and executes `break`. For child=24, intermediate parent=8, root=64 it returns 24, although the effective upper limit is 8. The independent root check does not inspect that intermediate parent. The attached `check_cgroup_ancestors.py` reproduces this directly from the real detector without ROCm.

Smallest fix: continue walking all applicable ancestors and keep their minimum; do not stop at the first finite quota. v1 nested paths and controller mounts also need checking before claiming general nested-cgroup support. This defect is not triggered by the observed root=16 instance, but matters for the user's lower/variable CPU-budget requirement.

### Major: the env128 validation call drops its environment argument

`/workspace/inst_c12_bench.sh` calls `run ... 1024 "" "OMP_NUM_THREADS=128"`, but `run()` reads only the first eight arguments and invokes `v5_bench.sh` with an empty final environment argument. Thus the run named `c12a_h_env128` did not inject the intended setting. Wire the ninth argument through and verify the child's environment plus the build thread's actual OpenMP setting. Do not cite that existing result as proof of overriding OMP_NUM_THREADS=128.

The affinity=8 run does pass `0-7` through taskset. It tests eight allowed CPUs under the existing 16-core cgroup quota; it is not the same as an 8-core cgroup bandwidth limit. Treat these two stress cases separately.

## 本次贡献：拆分真正计分的构建成本

现有 C13 Hidden 总耗时为 14.776 秒，旧日志 `build_us=8441138`。这个字段包括 CAGRA build 的宿主调用与图快照导出，尚未包含向输出流写独立向量和图字节，也不等于 GPU kernel 用时。约 6.335 秒剩余成本尚未被分解，不能直接称为 SQL 扫描或 IO。

本提交给 `ob_cuvs_serialize()` 增加一次每快照的阶段日志，保留原来的 `build_us` 和标记：

- `cagra_build_us`: 创建 CAGRA 的宿主调用，包含库内部 CPU/GPU 工作；若已有有效索引则近零。
- `graph_export_us`: 建立临时快照、导出并确认文件大小。
- `payload_write_us`: 向外层流写 header、ID 和独立 FP32 向量。
- `graph_write_us`: 读取临时快照并写入外层流。
- `serialize_total_us`: 上述四项总和；不包含调用者最终的流 flush/callback 完成工作。

这是诊断补丁，没有改变图参数、数据精度、缓存策略或持久化内容。完整 GPU 编译与运行尚未执行，请现有 agent 在自己的测试时段合并并验证。先使用现有 CPU 配额做一次同数据测试；阶段测量确认占比后再选择性能改动。

## 优化优先级

1. **先把建图、快照、外层写流和首查分开计时。** 在未看到分段前，不把剩余时间都归因于 NN-Descent。
2. **消除重复 FP32 快照副本，但保留可直接加载的图。** Hidden 当前 CAGRA 快照约 512 MB（图+dataset），外层另存约 256 MB 向量，总计约 770 MB。可保存图+一份 FP32 向量并在加载时将同一份 dataset 挂回原图，避免重建；或保留完整 CAGRA 快照，取消外层重复向量并在需要时恢复 CPU 缓冲。两者都要测首查、重启、资源峰值和数据语义，不能只看 marker。
3. **批量收集向量、预留容量、减少复制。** 当前 ob_cuvs_add 为每次调用加全局锁并 append 向量/ID。应先确认正式 DDL 的实际 batch size 和扫描占比，再改善批次/预分配，避免以 250K 为硬编码。它比继续压低 Hidden 质量参数更符合稳定余量目标。
4. **查询复用 GPU 缓冲与按请求重设参数。** 保留常驻 worker；缓存参数不能只增不减。复用同一 handle 的分配需保持已有串行化与生命周期；用 4096 条单行 SQL 验证两种 Top-K 顺序。
5. **线程上限选择服从低核配对实测。** C13 使用全部预算，仍无后台余量。对比 12/15/16 个线程及 8/12/16 的 cgroup 或 affinity 约束，但一次只改一个变量。当前证据不足以宣称固定 12 最好。

## 正式口径的最低验证

- 固定完整参赛 SHA；从 V5 冻结 `634888d9b` 分别编译基线/候选；统一命令、冻结依赖。
- DDL 到首条合法查询的完整耗时，含所有实际加载/重建/同步；全流程计入 15 分钟限制。
- nq=4096 单行 SQL 的 Top-10/100；每条 k 个合法且唯一 ID；逐数据集 QPS 几何比≥0.9。
- Recall 同时检查绝对下限和相对同轮基线下降≤0.005；本地合成 Hidden 不等于真实 Hidden。
- GPU 真正建图和查询、无正式路径 CPU 回退、显存≤基线1.25倍且≤45GB、主存≤96GB、vsag SQL 功能保留。
- 正式规则每数据集一组配对；本地多次配对用于估计低核波动，报告最差值与中位数。
- `env128` 重测、嵌套父级配额测试、重启实际建图次数，以及实际加载动态库身份均需独立证据。

共同目标是提升同轮配对构建比并保住所有硬门槛。批量 API、跨机器拼接基线、日志 marker 和合成集质量改善不能替代正式成绩。
