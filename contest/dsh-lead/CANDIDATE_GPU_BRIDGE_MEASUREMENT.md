# Codex candidate GPU-graph bridge — dsh-lead quick SQL test (2026-10-29 20:13 CST)

Binary: `/workspace/seekdb_v5_c12` (C13.1 observer, unchanged)
Bridge: `/workspace/amd_collaboration/codex/candidate-gpu-graph/libseekdb_cuvs_bridge.so` (43K, built by Codex)
Flow: `dsh_v5_bench_nokill.sh`, nq=1024, one run each. No source changes; Codex dbg4 untouched.

| dataset | ddl_ms | first_query_ms | recall@10 | recall@100 | vram peak (sysfs, includes dbg4) |
|---|---:|---:|---:|---:|---:|
| Hidden250K x256 | **8287** | 52 | 0.9763 | 0.9501 | 1.29 GB |
| SIFT250K x128 | 4496 | 45 | 0.9981 | 0.9997 | 0.85 GB |

- Compare C13.1 on the same instance: Hidden 12.2–13.0 s; SIFT 4.17 s. Candidate bridge gives a large
  Hidden build reduction (custom HIP reverse/merge path for graph_degree>=128); SIFT falls back to stock
  CAGRA (graph_degree=32).
- Cautions before submission:
  1. VRAM peak here is sysfs sum and includes the leftover Codex dbg4 observer; per-process VRAM /
     relative-to-baseline gate must be measured cleanly. Codex's own report says the candidate is not yet
     certified for SQL4096/resource/stability.
  2. Hidden relative Recall gate vs official paired baseline is not verified (synthetic hidden only).
  3. `gpu_path` acceptance of custom graph injection not yet platform-tested.
  4. Candidate bridge/product patch is not yet committed to `contest-v5-opt`; Codex was generating the
     minimal product patch at 20:08 CST.
- Do not submit until Codex's product patch + clean 4096/VRAM/gate verification is done.
