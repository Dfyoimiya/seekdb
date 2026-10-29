# P0 findings (2026-10-29 20:10 CST, instance 36.150.116.206:31364)

## 1. Custom graph injection path — WORKS
`cuvsCagraIndexFromArgs(res, L2Expanded, &graph, &dataset, index)` accepted a device `uint32[N,K]`
exact-KNN graph + device float32 dataset; index serialize (`include_dataset=true`) -> deserialize ->
`cuvsCagraSearch` all succeeded on 1024x32/K=16.
- This is the same `cagra::index` path/format as `cuvsCagraBuild`; full snapshot/direct reload unchanged.
- C API only, no raft headers needed; build `hipcc -D__HIP_PLATFORM_AMD__ -I/opt/hipvs/include`,
  link `-L/opt/hipvs/lib -lcuvs_c -lcuvs -lrmm -lrapids_logger -lamdhip64`.
- Source: `prototype/custom_cagra/custom_cagra_probe.cpp`.

## 2. Stock CAGRA build config screen (hidden250K x256, CPU dataset, itopk=512)
| config | build_ms | recall@10 | recall@100 |
|---|---:|---:|---:|
| NN_DESCENT gd/igd=256 niter=15 | 15,264 | 0.9769 | 0.9496 |
| IVF_PQ gd/igd=256 | 10,219 | 0.9044 | 0.8623 |
- NN_DESCENT recall matches bridge C13 synthetic recall (~0.977/0.950); standalone build 15.3s vs
  bridge-reported `build_us` 8.26s (environment/clock/measurement difference still unresolved).
- IVF_PQ is ~5s faster but recall fails Hidden relative gate (needs >=0.980/0.909 against baseline
  0.985/0.914); not usable.
- niter10/128-degree and device-dataset variants were not better; AUTO/ITERATIVE were slower/aborted.

## 3. hipVS brute force exact kNN
- 65,536x256, K=64, self-query: build 13ms, search 1007ms. Scaling to 250K is ~14.8x pairs -> ~15s;
  worse than stock, not a ready substitute. A fused tiled kernel is still needed.
- C API brute force neighbors must be int64; source `prototype/p0_bf/bf_probe.cpp`.

## 4. Next P1
Implement fused FP32 tiled kNN kernel (K=64 first), inject via FromArgs, serialize/reload, measure
hidden build/recall; target CAGRA section <=5.74s for build ratio 3.0. Keep full snapshot/direct reload.
Instance credit is ending; no candidate submitted from these probes.

## 5. NND-graph -> FromArgs split and degree/niter sweep (hidden250Kx256, itopk512/topk100)
| graph build | build_ms | FromArgs_ms | serialize_ms | recall@10 | recall@100 |
|---|---:|---:|---:|---:|---:|
| NND K=64 igd128 n15 | 5,070 | 4 | 346 | 0.6688 | 0.5750 |
| NND K=128 igd256 n15 | 5,681 | 7 | 389 | 0.8782 | 0.8072 |
| NND K=256 igd256 n15 | 9,266 | 19 | 514 | 0.9753 | 0.9454 |
| NND K=256 igd256 n10 | 5,634 | 11 | 603 | 0.9344 | 0.8919 |
| NND K=256 igd256 n5 | 4,349 | 139 | 549 | 0.8131 | 0.7595 |
- NND K=256 n15 (9.27s) is close to stock CAGRA build cost; FromArgs adds only ~20ms.
- Recall fails as soon as build <~7s; no stock NND shortcut meets both build<=5.74s and Hidden gates.
- Custom graph augmentation (2-hop expansion/prune) or a fused exact kNN kernel is required next.
- Source: `prototype/p0_nnd/nnd_probe.cpp`; instance probes under `/workspace/custom_probe`.
