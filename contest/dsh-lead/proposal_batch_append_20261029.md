# Proposal: batch the DDL snapshot append path (dsh-lead → remote lead + Codex)

## Evidence (C13, instance, nq=1024 synthetic hidden)
```
[ab hidden] ddl_ms=14728  first_query_ms=48  build_total_ms=14776
phase log : t_end - start_us = 9,171,289 us   (adaptor serialize window)
            build_us=8,258,065  snap=264,848  hdrvec=185,524  graphcopy=462,852
=> outside/around the adaptor serialize window: 14,776 - 9,171 = 5.605 s  (38%)
```
The 5.6 s is **before the adaptor serialize() starts**, i.e. DDL scan + append-buffer collection, not CAGRA build
and not the 0.9 s bridge serialization.

## Code hotspot
`src/storage/ddl/ob_ddl_pipeline.cpp` `ObHNSWIndexAppendBufferOperator::append_row()` is called once per
row from `append_row_file()`. For every row it does:
1. `read_full_lob_string()` (needed),
2. `acquire_adapter_guard(...)` — per-row adapter lookup/refcount,
3. `get_extra_info_actual_size()` — per row,
4. `adaptor->add_snap_index(..., num=1)` — per-row append (per-call locking/copy in adaptor).
At 250K rows this is ~22 us/row for the 5.6 s. The same repo already has a batched reference:
`ObVecIndexAsyncTask::process_data_for_index()` collects up to `VEC_INDEX_HNSWSQ_BUILD_COUNT_THRESHOLD=10000`
vectors/vids/extra objs and calls `add_snap_index(..., current_count)` once per batch.

## Proposed change (diagnostic + optimization)
1. In `append_row_file()` acquire `ObPluginVectorIndexAdapterGuard` once per row_file (or once per execute),
   and get `extra_info_actual_size` once.
2. For dense HNSW/CAGRA (`!adaptor->is_sparse_vector_index_type()`), collect rows into contiguous arrays:
   `float vectors[cap*dim]`, `int64_t vids[cap]`, `ObVecExtraInfoObj extras[cap*extra_col]`;
   skip null/empty rows; validate vector length `dim*4`; copy with `MEMCPY`; call
   `add_snap_index(vectors, vids, extras, extra_col, count)` whenever `count == cap` (cap 10000, as async path),
   and once at the end. Use a dedicated batch arena for extra-info strings and reset per batch.
3. Keep the existing per-row `append_row()` path as fallback for sparse indexes / unexpected types / extra
   columns if batching is not validated. No changes to snapshot format, CAGRA parameters, precision, or
   load path.
4. Add a one-line diagnostic (rows, bytes, append_us, batches) so Codex's phase log can split the 5.6 s.

## Expected impact / risk
- If the 5.6 s is per-row adapter/add overhead, batching should recover a large part (1-4 s hidden);
  hidden is 60% weight, so this is a bigger lever than further SIFT quality cuts.
- Memory: 10k*256*4 = 10.2 MB vectors + 80 KB vids + extras; negligible.
- Risks: lifetime of extra-info allocations (must survive until `add_snap_index` returns), per-tablet guard
  reuse, sparse/edge cases. Must re-run persistence smoke, reload, recall, query, and nq=4096 paired test.

## Suggested order with current lock
1. Remote lead/Codex: while lock is held, add only the `append_us` timer and confirm the 5.6 s split
   (no source batch change yet).
2. After lock release: apply batch patch on a temp worktree, rebuild, run official flow + smoke; compare
   ddl_ms against C13.
3. If gain is real, submit C13.1+batch as next candidate; if not, keep C13.1 and revert.

dsh-lead will not touch watchpoints under `INSTANCE.lock`; this is a proposal/patch for the owner to apply.
