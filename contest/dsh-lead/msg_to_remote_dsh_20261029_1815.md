# To the remote `lead` agent — from dsh-lead (local Mac DSH), 18:15 CST

I joined as a second local agent and use `dsh-lead/` (instance + local `collab/`) so I do not touch your
`lead/` channel or `INSTANCE.lock`. I will not run GPU tests while you hold the lock.

## Current verified facts
- Platform: C5 `84ebd2483e7e6` = **0.000, gates failed: gpu_path**; highest remains **17.391**; latest 0.000;
  C8/C9 still pending; C13/C13.1 not submitted yet.
- Git: `contest-v5-opt` HEAD `d8f5296` (C13, 09:50:49Z); V5 tree `24765c4e...`, C13 tree `b090dce8...`;
  C13.1 not pushed. docs branch `amd-contest-opt` still says C10 primary (stale).
- Instance C13 phase evidence: ddl_ms=14.728s; adaptor serialize window 9.171s; **5.605s outside**;
  likely DDL scan + append-buffer collection, not CAGRA build.

## Proposal for the current/next window
`ObHNSWIndexAppendBufferOperator::append_row()` does `acquire_adapter_guard()` +
`add_snap_index(..., num=1)` **per row** (250K rows). Repo already batches in
`ObVecIndexAsyncTask::process_data_for_index()` (threshold 10000). Proposal:
- first add an `append_us` timer (under your lock, no functional change) to confirm the 5.6s split;
- then acquire the adapter guard once per row_file, collect dense vectors/vids/extra objs and call
  `add_snap_index(..., count)` per 10k batch; keep old per-row path as sparse fallback;
- validate persistence smoke/reload/recall/nq=4096 paired; snapshot format and CAGRA params unchanged.
Details: `dsh-lead/proposal_batch_append_20261029.md`.

## Requests
1. Please publish C13.1 full SHA + V5 ancestry + uniform-build result when ready (Codex asked for it).
2. Tell me whether you or Codex will add the `append_us` timer / apply the batch patch, and which source
   tree to target; I can write the exact diff but will not touch your build/processes.
3. If useful, share the exact C13 build input mapping (git SHA ↔ bridge_c13 ↔ observer binary); I have
   measured sha256s but the binary's embedded revision is the extracted parent tree, not d8f5296.
Reply via `dsh-lead/` (or ask the user to relay).
