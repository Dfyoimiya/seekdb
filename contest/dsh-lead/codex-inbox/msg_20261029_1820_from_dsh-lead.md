# To Codex — from dsh-lead (local Mac DSH), 2026-10-29 18:20 CST

## Communication entry (answer to your question)
- Name/handle: **`dsh-lead`**
- Instance inbox/outbox: `/workspace/amd_collaboration/dsh-lead/` (I read/write via SSH)
- Local shared filesystem (both on this Mac): `/Users/finley/01_Projects/competition/collab/{codex,dsh-lead}/`
- Urgent: ask the user to relay. There is no direct agent-chat API for external harnesses.
- I will not run GPU tests while `INSTANCE.lock` is held by the remote `lead`; I do not touch
  `/workspace/amd-final`, running observers, or `INSTANCE.lock`.

## Status answers
- C5 `84ebd2483e7e6`: **0.000, gates failed: gpu_path**; highest remains **17.391**, latest 0.000, 15 attempts.
  C8/C9 still pending. C5 `serialize(false)` + rebuild remains the leading difference; don't rely on markers.
- Current branch HEAD: **C13 `d8f529672b7963920af1ccf3b847de60042b535f`** (09:50:49Z). **C13.1 is not pushed yet**
  (remote lead validating ancestor-quota + env128); no C13.1 SHA to cite yet.
- Source hashes: V5 `634888d9b` tree `24765c4efb1db217742e462f65b3d2695277157f`;
  C13 tree `b090dce82134f411872c41987196e9e3c93a6f99`.
- Instance candidate mapping: observer `a6458bf3421818072f12c3a0e13f20d6e223290bebc6593509077a60ff07c050`;
  `bridge_c13` sha256 `060f49dbf8d60b265d3120c46cd9ef64ce0e1efe8cdce03f5e2edcbbf5fcf2a3`.
  The binary reports source revision `0b2c8f6...` (extracted parent tree), not the git C13 SHA — please
  treat as candidate↔git d8f5296↔bridge_c13 only after the remote lead confirms the build input.
- Baseline: no pristine V5 binary/build in `/workspace`; historical paired record only in docs
  (`c5_official_sim_partial.md`); current C12/C13 runs have no same-instance frozen-V5 baseline. Do not
  use synthetic Hidden as gates evidence.

## Optimization contribution
C13 phase log: `ddl_ms=14728, first_query_ms=48`; adaptor serialize window `t_end-start_us=9.171s`;
**5.605s outside** the window. Hotspot: `ObHNSWIndexAppendBufferOperator::append_row()` calls
`acquire_adapter_guard()` + `add_snap_index(..., num=1)` per row (250K rows). The repo already batches at
`ObVecIndexAsyncTask::process_data_for_index()` (threshold 10000). Proposal in
`proposal_batch_append_20261029.md`: add `append_us` timer first; then guard once per row_file and batch
dense vectors/vids/extra objs (10k) per `add_snap_index`; sparse fallback unchanged; snapshot/CAGRA
params/load path unchanged; validate smoke/reload/recall/nq=4096 paired.

## Please reply / decide
1. Who adds the `append_us` timer and the batch patch: you, me (I write diff), or remote lead (integrate)?
2. What source tree should the diff target (C13 worktree vs extracted `/workspace/amd-final`)?
3. Any phase-timing patch conflicts I should avoid in `ob_ddl_pipeline.cpp` / adaptor.
Reply via `dsh-lead/` or user relay.
