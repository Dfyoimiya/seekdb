# Final submission package (as of 2026-10-29)

## Submit this (highest-priority candidate)

| item | value |
|---|---|
| repo | https://<user>:<read-only-token>@github.com/Dfyoimiya/seekdb |
| branch | `contest-v5-opt` |
| commit | **`ceb8f0cccbf49234161a0713f6b931184862ed21`** (C10) |
| baseline | V5 freeze `634888d9b037153fa143d2c913ba4b25503e1d62` (descendant: ahead / behind 0) |
| optional hedge | `9bc18bd39af23821e3486ff0b72c8ffc643ab8e7` (C9, most conservative) |

## What changed vs V5 (2 files)

`tools/hipvs_bridge/seekdb_cuvs_bridge.c`
- host threads pinned to the cgroup CPU quota with `setenv(OMP_NUM_THREADS, quota, overwrite=1)` (the
  platform's c48 result showed +1.2% only, which is consistent with the old overwrite=0 being ignored);
- dimension-adaptive CAGRA build profile: 128d -> gd32/igd32/niter6, >=160d -> gd256/igd256/niter15
  (n15 is the profile verified by the platform gates run);
- no cached search params (the cached itopk caused the c48 query regression 1.747x -> 1.289x);
- full CAGRA snapshot is still persisted (same load path as the frozen baseline).

`src/oblib/lib/vector/ob_vsag_adaptor.cpp`
- persistent 32MB-stack search worker, 4MB snapshot chunks;
- raw-vector payload persisted as fp16 (halves those bytes; dequantized back to fp32 on load;
  header `reserved` field distinguishes fp32/fp16 payloads). The in-memory CAGRA build stays fp32.

## Measured on the official flow (remote AMD instance, same session)

| dataset | build (DDL + first query) | Recall@10/@100 | notes |
|---|---|---|---|
| SIFT250K (128d) | 4.27 s | 0.9979 / 0.9996 | C10 |
| hidden-like 250K (256d) | 13.72 s | 0.9774 / 0.9496 | C10 |
| 4dd8-semantics reference | 8.21 s / 21.10 s | 0.9998 / 0.9763 | same instance |

Persistence smoke PASS (markers `serialized ... built=true`, `deserialized ... graph_bytes>0`);
clean-source-tree build (observer rc=0).

## Expected platform score

Even with a conservative assumption that the official machine gives this version no extra speedup
over our instance:

```
build = 0.4*(23/4.27) + 0.6*(30/13.72) = 5.39 + 2.19 weighted -> 3.47x  (>= 3.0 full-score line)
query: cache removed -> expected back to ~1.75x (>= 1.5 -> 2 points)
=> 20/20
```

Reference points: 4dd8a8b41 = 14.124 (build 1.892, query 1.747); c48a58fa1 = 13.525 (build 1.914,
query 1.289); f11c92e9b = **17.391** (build 2.488, query 1.433) - current best platform score.

## Risk notes

- The strongest uncertainty is whether the official harness lets our forced `OMP_NUM_THREADS` through;
  the 3.47x estimate above does NOT rely on that gain.
- C10 keeps the frozen baseline's full-snapshot load path, so the official persistence checks keep
  passing (verified: smoke PASS).
- C11 (`0e18ace38c10`, graph-only snapshot + rebuild fallback) is faster but its full-size 250K reload
  validation did not finish before the instance crashed, so it is NOT recommended for the next batch.

## Reproduce

`contest/scripts/README_REPRO.md` (build commands, data prep, official-flow bench, DDL persistence
smoke, 3-round alternating simulation, batch-query A/B) and `contest/SUBMISSION.md` sections 29-38
(full experiment log, scoring formula, platform feedback postmortems, decision records).
