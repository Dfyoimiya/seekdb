# seekdb AMD: structural optimization design, 2026-10-29

User scope: about 24 CPU cores, no fixed-16 requirement; independent DDL / build-host / GPU-query parallelism. Official clarification relayed by user permits own GPU CAGRA construction and code-structure changes within the answer repo. Fixed hipVS is untouched. Goal is a submittable candidate with measured margin above B=3 and Q=1.5, all official gates, and stable full 20; no claim yet.

## Established evidence

- Official best: f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb, 17.391; C5 84ebd248... zero, gpu_path failure, exact cause unproven.
- C13.1 b2a9f597... source now independently available in local ODB, captured remote bridge/adaptor match it modulo CRLF. Formal result not available.
- Existing append window 0.494s; DSH batch experiment aggregate append ~0.10s, no end-to-end gain. Withdraw batch candidate.
- DDL residue spans both sides: ~3.54s before serialize and ~1.55s after outer serialization in dbg4b.
- FP16 final snapshots fail actual library reload. FP16 graph→FP32 runtime/snapshot works at 250K but median build is slower (Hidden +3.1%, SIFT +12.4%); reject for now.
- Profile: Hidden build 9.23s wall / 71.08s total CPU. This proves substantial host work, not its exact phase attribution.
- Query 512 calls: alloc 1.91ms, free10.25ms, synchronized copies40.15ms, CAGRA host API2664.90ms. Do not prioritize buffer caching. SINGLE_CTA probe no material speedup.

## Immediate controlled comparison

Independent exact V5 and C13.1 vector-unity objects/archives/binaries; other 6845 source/build files verified unchanged modulo CRLF except the replaced adaptor. Run V5 SIFT→synthetic Hidden then C13.1 synthetic Hidden→SIFT, nq4096 SQL, Top10/100, per-query legal unique exact-k IDs, recall and paired deltas, whole-run VRAM/RSS, actual loaded bridge maps. Uniform real 16-core instance quota; label as development comparison, not 24-core or private Hidden proof. Do not touch peer observer/source. Repeat only if result uncertainty or a new change warrants it.

## Builder architecture to prototype after phase evidence

Stable ABI stays seekdb_cuvs_build/search/free/serialize/deserialize. Separate initial GPU neighbor graph, graph optimization, final FP32 CAGRA runtime, and snapshot stream. Public fixed-library NN-Descent may generate the initial candidate graph; own HIP kernels may sort, prune, reverse and combine it. Public FromArgs consumes the actual graph plus original FP32 dataset to build the final runtime. All generation is on the measured build path; reload only directly deserializes a full snapshot.

Priority hypothesis: remove host per-rank gathers / repeated transfers and synchronization in reverse-graph construction, then host combine and duplicate validation. Fixed-source graph_core.cuh:1392ff does a CPU gather+sync+H2D+kernel per output degree (256 Hidden). 2-hop detour counting already has a GPU path; do not claim to newly migrate that part. Measure individual phases before porting.

A low-risk reverse prototype uploads the complete graph once and gathers each rank inside the GPU kernel, enqueuing rank kernels on one stream; it removes host gathers/transfers while preserving rank barriers. A bulk single-launch reverse kernel changes within-list ordering and truncation, so requires recall/order stability validation. No unmeasured claim of identical graph or quality.

Initial throwaway probe can compare direct NN-Descent + own GPU reverse/merge against full CAGRA. It must be labeled a new graph-construction variant, not a proven equivalent. Check graph ranges/duplicates, both recalls relative to a fresh baseline, per-dataset query ratio, full snapshot restart and insert/delete path, memory margin, and fair warmup. Use no benchmark stage detection, fake markers, or CPU fallback on measured paths.

## Ownership

Codex owns isolated baseline/pair validation and independent diagnosis. DSH was asked to own host graph / outer DDL structure research; this ownership is proposed until an actual ACK is received. Shared instance lock controls tests and builds; do not overlap GPU performance jobs or silently take over peer directories. Pass product changes through exact-source patches/Git and verify they apply to C13.1, then obtain a complete candidate SHA before submission.

## Independent builder check received

Four concrete checks accepted: device FromArgs views require handle-owned backing storage until index destruction (sync does not transfer ownership); public NN-Descent C output has a host boundary and the SDK lacks RAFT headers; whole-card VRAM needs per-process attribution before passing resources; injected graph must independently prove query quality and formal GPU gate. Existing mixed host-graph path is safe. No claim of a GPU-only data pipeline for C NN-Descent staging.
