# 官方基线与当前提测候选

2026-10-29。本记录结合用户最新平台截图、本地固定提交和 lead 的共享交接。远端 Git 当前引用尚未由 Codex 独立拉取。

## 最新正式结果

- `contest-v5-opt @ 84ebd2483e7e689b93d67a891cccd14a7ce5930a`（C5）：评测执行完成，得分 **0.000**，详情 **gates failed: gpu_path**。
- “执行成功”不等于门槛通过。本结果不是构建失败，也不是性能分较低。
- 最高保留成绩仍为 f11 的 **17.391**；C5 原先的待执行/满分预期已失效。
- 唯一根因尚不明确。C5 的无 dataset 图快照与加载时重建是重点排查差异，不能仅凭 gpu_path 错误码认定它就是唯一原因。

## 是否对照过官方基线

官方冻结 V5 为 `634888d9b037153fa143d2c913ba4b25503e1d62`。

1. 正式平台已有配对证据：f11 结果 build=2.488×、query=1.433×、gates=pass、17.391 分，按用户题面，平台对冻结 V5 同轮配对计分。
2. 本地历史也有记录：`amd-contest-opt` 中 `contest/evidence/c5_official_sim_partial.md` 标注 pristine 冻结基线 vs C5，同实例交替，实例中断导致不完整。

| 数据 | 冻结 V5 的已记录耗时 | C5 的已记录耗时 |
|---|---|---|
| SIFT250K | 47.487 / 45.373 秒 | 4.080 / 4.369 秒 |
| 合成 Hidden 250K | 48.224 / 48.086 / 46.130 秒 | 13.502 / 13.557 秒，第三次缺失 |

这些耗时包括 DDL 与首查；不能拿旧实例的基线耗时除以新实例的 C13 耗时，也不能因历史 C5 看起来很快就忽略当前 gpu_path 正式失败。

当前缺少的是 **新实例 C13/C13.1 与冻结 V5 的新配对记录**，以及正式 nq=4096 单行查询验证。已有的 C13 数据为 nq=1024、合成 Hidden 的开发证据。

## 分支与完整 commit

| 用途 | 分支 | 完整 commit | 当前依据 |
|---|---|---|---|
| 已正式验证的保底 | contest-v5-opt | f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb | 17.391，gates=pass |
| 已排队的 C9 | contest-v5-opt | 9bc18bd39af23821e3486ff0b72c8ffc643ab8e7 | 最后已知仍待执行，不能预判通过 |
| 新的 C13 候选 | contest-v5-opt | d8f529672b7963920af1ccf3b847de60042b535f | lead/STATUS.md 与 ACK 确认；Codex 未独立 fetch |
| C13.1，父级配额修复 | contest-v5-opt | b2a9f597f68a8d8af9960948ae418dc780a44960 | remote lead 10:15 UTC 状态报告已推送；嵌套配额、env128 与10K持久化 smoke 已有证据；当前新候选，未获正式分数 |

我方 `codex/amd-official-feedback-20261029 @ e1c86ef0503e6fcab9a4fc0ba00f0a375ea8d753` 是诊断/交接贡献，不是推荐提测候选。

C8/C9 和实例 C13 bridge 均恢复 `cuvsCagraSerialize(..., true)` 的完整 GPU 快照路径，区别于 C5；这个差异降低了同类风险，但不能替代平台 GPU 路径核验。C3/C5/C11 当前依赖省略图/向量与加载重建的方案不作为稳定提交首选。

## 已向 lead 发出

已按共享信箱协议发送正式 C5 gpu_path 失败，以及用户要求核对基线和可提测 SHA 的消息。remote lead 已给出 C13.1 完整 commit 并报告推送。Codex 还直接读取到真实 env128 运行日志：harness=128、budget=16、omp_set_num_threads(16) 经 libomp 调用；10K 首查/重启/增删/VSAG smoke 通过。当前实例仍没有冻结 V5 新配对记录，nq=4096、真实 Hidden 质量余量、正式 GPU 路径与统一构建产物对应仍需核验。Codex 不将本地 smoke 称为全部正式门槛通过，也不将 C5 的单项错误码当作唯一根因证明。

## 下一项优化的独立审查

dsh-lead 已给出 DDL 外层计时和批量收集补丁。Codex 复现两处需先修正的问题：统计 getter 缺失且计数器未初始化，会导致编译失败/无效统计；批量缓冲使用算子级 arena，跨 row file 保留分配。已交付最小补正补丁，并用实际抽取的 append_row_file 方法及模拟依赖完成8个宿主场景（含尾批、负数ID、NULL、回退、错误传播与多文件）和内存/未定义行为检测。全部通过，但不替代真实 LOB/并发/GPU 集成。批量优化将另立提交，不能声称 C13.1 已包含该项收益。
