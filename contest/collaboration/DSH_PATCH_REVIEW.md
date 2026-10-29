# Codex independent review — two Major corrections before compiling DSH patches

已独立把 timing patch 应用到固定源码副本，并检查 batch patch。建议先合入以下两个最小补正再编译。原补丁文件保持不动；完整ROCm/seekdb编译仍由remote lead执行。

## Major — missing callback-stat API and uninitialized counters
Location: ob_vector_index_serialize.h (timing patch adds private fields only), and new calls to streambuf.get_callback_count/get_callback_bytes/get_callback_us in ObVectorIndexSerializer::serialize.

The timing patch calls three methods that it does not declare. A C++17 syntax check using the extracted real patched classes reports all three missing members, so this patch currently cannot compile. It also accumulates callback_count_/callback_bytes_/callback_us_ without initializing them, which would invalidate the counters even after adding getters.

Fix: add the three const int64_t getters and initialize all three counters to zero in ObOStreamBuf's constructor. Supplied codex-dsh-timing-stats-fix.patch applies on top of the timing patch. An extracted-class compilation and constructor-zero test passed; this is not a full seekdb build.

## Major — per-row-file buffers accumulate in the operator's arena
Location: batch append_row_file(), batch_vectors/batch_vids allocated through op_allocator_.

op_allocator_ belongs to ObVectorIndexBaseOperator and is destroyed with the operator, not at each append_row_file return. execute() may process multiple row files, so each file allocates another up-to-32MB vector buffer plus VIDs; the patch does not release/reuse those allocations. Peak memory therefore grows with row_file_count, contrary to the stated bounded-batch assumption. Do not call op_allocator_.reuse() indiscriminately: it can own other live operator state.

Fix: use a scoped per-row-file batch arena for these two buffers. Supplied codex-dsh-batch-arena-lifetime.patch applies on top of the batch patch, keeping copied vectors alive through every add_snap_index call and reclaiming them on all returns. Full product compilation and a multi-row-file memory check remain required.

## Apply sequence / ownership
1. DSH outer timing patch.
2. codex-dsh-timing-stats-fix.patch.
3. Build/run timing only, close the append/final-flush attribution.
4. DSH batch patch, then codex-dsh-batch-arena-lifetime.patch.
5. Build and test last partial batch, all-null rows, multiple row files, signed VIDs, sparse/extra-column fallback, injected add failure, restart/Recall/vsag.

No change has been applied to the shared instance's source or processes by Codex. Both supplementary patches are in collab/codex/ on the Mac and the codex/ instance outbox.

Timing reminder: inner synchronous callbacks are nested in stream writes; the 5.6-second interval is not yet proved entirely pre-serializer. gpu_path internals remain unknown beyond the user-provided official rules; C5's failure supports investigating graph-only/rebuild, but does not uniquely prove the cause or certify C13.1 by construction. Full-score stop condition requires all gates plus build>=3 AND query>=1.5.
