# dsh-lead status — 2026-10-29 18:00 CST

## Instance / lock
- SSH works: `root@36.150.116.206 -p 31364`.
- `INSTANCE.lock` owner=`lead`, task=C13.1 ancestor-quota fix + phase timing + env128 re-test, expires 10:40Z.
- Active observer `seekdb_v5_codexdbg` port 2661; do not kill/rebuild.

## Repo / scoring state
- Answer repo private; default branch `2026-competition` is NOT a V5 descendant — platform must specify
  branch `contest-v5-opt` + commit, otherwise failMsg=8.
- `contest-v5-opt` HEAD `d8f5296` (C13), V5-descendant (ahead 18/behind 0 at C12 check; re-check C13).
- Platform best 17.391 (build 2.488/query 1.433); pending old C5/C8/C9; docs branch stale at C10.
- Scored commit `f1c92e9bcda6e2…` is no longer fetchable from the repo (force-pushed); preserve/report the
  platform-returned SHA and avoid force-pushing submitted branches.

## Optimization candidates (to verify with owner)
1. Close the ~5.6s unaccounted Hidden time by timing the outer DDL stream/callback/LOB write and DDL
   scheduling/flush, not just the adaptor serializer.
2. Remove duplicate persisted vector copy safely (snapshot already includes dataset) — measure reload,
   first query, restart, VRAM/RSS, persistence smoke; do not introduce a phase-specific load path.
3. Batch row collection / prealloc in adaptor (`ob_cuvs_add` global lock per batch) if the scan phase is
   material — confirm actual DDL batch size on 250K first.
4. Adaptive thread edge cases: 16/20/24-core cgroup + cpuset; C13.1 ancestor-min fix; low-core (12/15/16)
   paired runs only after lock release.
5. Compliance: full snapshot + per-query params + no hidden hardcoding; C5/C11-style tricks excluded.

## 2026-10-29 18:05 update — C5 platform result
- Platform row: 12:38 commit `84ebd2483e7e6` (C5) finished **执行成功**, score **0.000**, detail
  **`gates failed: gpu_path`**; highest remains **17.391**, latest 0.000, 15 attempts.
- This confirms the C5/C11 "dataset-less snapshot + load-time rebuild" class is detected by the GPU-path
  check and scores 0. Do not submit C5/C11-style candidates.
- C8 `cb518f82a` and C9 `9bc18bd39` are still pending (14:24/14:54). C13 `d8f5296` (adaptive threads,
  full snapshot) is not on the platform yet; C13.1 ancestor-quota fix is pending under remote-lead lock.
- Strategy: C13/C13.1 (safe full snapshot + adaptive threads + per-query params) is the primary candidate
  once validated; do not let stale C5/C8/C9 or docs' C10 package determine the final submission.

## 2026-10-29 19:00 — batch hypothesis falsified; C13.1 is the submittable candidate
- Built an isolated C12+batch tree, ran hidden official flow: `ddl_ms=15116`; `ddl append phase` total
  ≈0.10 s (230 × ~0.43 ms for 512-row batches); `fserialize_us=9.51 s`; `build_us=8.53 s`; callback
  0.815 s / 770 MB / 368 calls. So ~5.6 s is **before** adaptor serialize but **not** per-row append.
- Raising `ObDDLRowFileGenerator::ROW_FILE_MEMORY_LIMIT` 512KB→1GB gave `ddl_ms=16212` — no gain.
- ⇒ batch-append patch is withdrawn from submission; timing patch is diagnostic only.
- Submittable candidate: `contest-v5-opt` @ **`b2a9f597f68a8d8af9960948ae418dc780a44960`** (C13.1):
  V5 descendant, full FP32 CAGRA snapshot + direct reload (gpu_path-safe), adaptive thread budget,
  no cached search params; SIFT gd32/n6, hidden gd256/n15. Platform must specify branch + commit.
- Instance lock released to `none`; no dsh-lead GPU jobs remain; remote dbg4 untouched.

## 2026-10-29 20:10 — self-developed CAGRA injection P0
- Custom graph injection via `cuvsCagraIndexFromArgs` **works end-to-end** (serialize/deserialize/search),
  full snapshot; C API only; compile path verified (`hipcc -I/opt/hipvs/include`, link libcuvs_c).
- Stock screen (hidden 250Kx256, itopk512): NN_DESCENT gd/igd256 n15 build 15.26s, recall 0.9769/0.9496;
  IVF_PQ build 10.22s, recall 0.9044/0.8623 (fails Hidden relative gate); no stock shortcut found.
- hipVS brute force 65K K=64 = 1.0s -> extrapolates to ~15s for 250K; custom fused kernel still needed.
- Artifacts: `prototype/{custom_cagra,stock_cagra,p0_bf,p0_nnd}/`, `prototype/results/P0_FINDINGS.md`.
- Instance lock released; no contest-code changes, no candidate submitted.

## 2026-10-29 20:15 — NND split / degree sweep
- `cuvsNNDescentBuild` + `FromArgs` split: K256 n15 build 9.27s, FromArgs 19ms, serialize 0.51s,
  recall 0.9753/0.9454; K256 n10 build 5.63s but recall 0.9344/0.8919; K128 n15 5.68s recall
  0.8782/0.8072; K64 5.07s recall 0.6688/0.5750.
- No stock NND graph meets both build≤5.74s and Hidden relative gates; custom graph expansion/fused exact
  kernel is the next required step. Artifacts appended to `prototype/results/P0_FINDINGS.md`.

## 2026-10-29 20:03 — final C13.1 validation before instance credit ends
- Hidden C13.1 runs: ddl 12.237 / 12.315 / 13.020 s (median 12.315 s), recall 0.9777/0.9499 etc.;
  SIFT 4.171 s, recall 0.9979/0.9997; memory 0.76/0.43 GB.
- **C13.1 is ready to submit now**: branch `contest-v5-opt`, commit
  `b2a9f597f68a8d8af9960948ae418dc780a44960`. Evidence in `prototype/results/C13.1_FINAL_EVIDENCE.md`.
- No custom-graph kernel candidate this window; P0 feasibility complete (see P0_FINDINGS).
