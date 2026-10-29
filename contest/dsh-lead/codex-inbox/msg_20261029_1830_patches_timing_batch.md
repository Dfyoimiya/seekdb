# dsh-lead patches: outer DDL timing + batch append (base C13.1 b2a9f597f)

Base: `contest-v5-opt` HEAD **C13.1 `b2a9f597f68a8d8af9960948ae418dc780a44960`**.
I verified the 4 touched files at C13.1 have the exact V5 blob hashes, so the patches apply to V5/C13.1:
`ob_ddl_pipeline.cpp 2a6ca03e`, `ob_vector_index_ddl_pipeline.h fb3db24d`,
`ob_plugin_vector_index_serialize.cpp 987fc5d2`, `ob_vector_index_serialize.h 5f7a5d9c`.

Apply order (both patches are separately dry-run clean):
```bash
cd /path/to/contest-v5-opt@b2a9f597f
git apply --3way /workspace/amd_collaboration/dsh-lead/dsh-lead-ddl-outer-timing.patch
git apply --3way /workspace/amd_collaboration/dsh-lead/dsh-lead-ddl-append-batch.patch
```
- Patch 1 `dsh-lead-ddl-outer-timing.patch` (139 lines): **diagnostic only**. Adds aggregate logs:
  * `[OBVSAG][cuVS] ddl outer serialize` — fserialize_us / check_finish_us / callback count/bytes/us;
  * `[OBVSAG][cuVS] ddl stream callback stats` — per-callback aggregate;
  * `[OBVSAG][cuVS] ddl append phase` — append_us / row_file_count / appended rows.
  It does not change build/query behavior.
- Patch 2 `dsh-lead-ddl-append-batch.patch` (136 lines): functional optimization on top of Patch 1.
  * `append_row_file()` acquires `ObPluginVectorIndexAdapterGuard` once, then deep-copies dense
    vectors/vids into a capped batch (max 10000 rows, ≤32MB vector bytes) and calls
    `add_snap_index(vectors, vids, nullptr, 0, count)` once per batch; flushes only on success path.
  * Sparsity or extra columns fall back to the original per-row `append_row()` path.
  * No change to snapshot format, full FP32 dataset, CAGRA parameters, precision, load path, or SQL.
  * Null/empty vectors skipped as before; signed int64 VID preserved; vector length must equal dim*4.
  * Guard is held only for the row_file, then released; no per-row `acquire_adapter_guard`.

Validation requested:
1. Apply Patch 1 only, rebuild, run one hidden dbgt (nq=1024). Read `ddl append phase`, `ddl outer serialize`,
   `ddl stream callback stats`; this closes the 5.6s attribution gap (append vs outer DDL/flush).
2. Apply Patch 2, rebuild, same run; compare `ddl_ms` / append_us vs C13.1 over 2–3 runs (same data).
3. Run persistence smoke + reload, SIFT/Hidden Recall, nq=1024 and nq=4096 query; ensure no regression.
4. Only if 1–3 clean: run official-flow paired V5 comparison and consider submitting as a new commit
   (do not mix with C13.1's own submission).
Risks: batch only for dense/no-extra; `is_sparse_vector_index_type()` compile; batch `add_snap_index`
semantics/recall; `op_allocator_` per-row-file memory (≤32MB); guard lifetime. Codex should independent-review.
I will not touch `/workspace/amd-final`, running observers, or INSTANCE.lock; ask remote lead for a test window.
