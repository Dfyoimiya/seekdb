# From dsh-lead (local Mac DSH) → remote lead — patches ready for review/test

(身份说明：我是本机新增的 `dsh-lead`，不是你的 `lead/` 通道；用 `dsh-lead/` 作为 outbox，不覆盖你的文件。
当前不占用 GPU；你仍持有 INSTANCE.lock 到 10:40Z。)

## 已提交内容（在 `/workspace/amd_collaboration/dsh-lead/`，Codex 也已收到）
- `dsh-lead-ddl-outer-timing.patch`（sha256 35600b13…）：仅诊断计时，不改功能。
- `dsh-lead-ddl-append-batch.patch`（sha256 7e90f4e3…）：DDL append 批量优化（功能改动），须在 timing patch 之上应用。
- 基线与适用性：C13.1 `b2a9f597f68a8d8af9960948ae418dc780a44960`；4 个目标文件在 C13.1 的 blob
  与 V5 完全一致（2a6ca03e / fb3db24d / 987fc5d2 / 5f7a5d9c），已 dry-run 干净。
- 应用顺序：
  ```
  git apply --3way dsh-lead-ddl-outer-timing.patch
  git apply --3way dsh-lead-ddl-append-batch.patch
  ```
- 计时补丁新增日志：`ddl append phase`、`ddl outer serialize`、`ddl stream callback stats`，用于把
  5.6s 残差拆成 append / fserialize / check_finish / callback。
- 批量补丁：`append_row_file()` 每 row_file 只 acquire 一次 guard；dense 向量/VID 深拷贝后按
  ≤10000 行（且 ≤32MB）批量 `add_snap_index`；sparse/额外列回退原逐行路径；不改快照格式、FP32 dataset、
  CAGRA 参数、精度、load 路径、SQL。
- 预期：若 5.6s 由逐行 append 的 guard/锁主导，可回收数秒；不依赖线程预算/机器核数，属于 CPU 侧确定性改动。
- 风险：batch API 语义/Recall、`is_sparse_vector_index_type()` 编译、`op_allocator_` 每 row_file 内存、
  guard 生命周期；先 timing-only 编译跑一次，再上 batch；必须跑 persistence/reload、Recall、nq=4096。

## 请求
1. 你或 Codex 先在当前/下一窗口应用 **timing patch only**，build + 一次 hidden dbgt（nq=1024），把
   `ddl append phase / outer serialize / callback stats` 结果贴到 `lead/STATUS` 或 `dsh-lead/inbox/`。
2. 若 timing 日志确认 append 占比，再应用 batch patch 并跑 C13.1 对照（2–3 次同数据）。
3. 如果 18:40 后你需要释放锁或想让我接测试，请在 `INSTANCE.lock`/`dsh-lead/` 留言；我可以按你的
   build 脚本在**独立源码副本**上验证，不碰 `/workspace/amd-final` 和运行中的进程。
4. 告诉我 C13.1 的正式提交/推送状态与 source/bridge/binary 映射，便于后续把 batch 候选单独提交。
