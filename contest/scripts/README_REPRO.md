# Reproducible test method (V5 baseline + this submission)

All numbers in `contest/SUBMISSION.md` were produced with these scripts on a real AMD Radeon
instance (ROCm 7.2.4 + hipVS; 16-core cgroup quota). The official evaluation compiles from source
and uses its own harness; this directory only documents how to reproduce our measurements.

## 1. Build (official fixed commands, from the submission commit)

    # deps (once)
    apt-get install -y rpm2cpio cpio m4 binutils file
    (cd deps/init && bash dep_create.sh)          # ~7.4 GB, ~2 min
    export RUSTUP_HOME=/root/.rustup CARGO_HOME=/root/.cargo RUSTUP_TOOLCHAIN=1.98.1
    export PATH=/root/.cargo/bin:$PATH

    # GPU bridge
    mkdir -p /workspace/bridge_final
    tools/hipvs_bridge/build.sh /workspace/bridge_final/libseekdb_cuvs_bridge.so

    # observer (non-TRACE for measurements; TRACE for the GPU smoke)
    ./build.sh release -DOB_BUILD_CUVS=ON -DOB_BUILD_CUVS_TRACE=OFF \
      -DCUVS_BRIDGE_LIB=/workspace/bridge_final/libseekdb_cuvs_bridge.so --make -j24
    cp build_release/src/observer/seekdb /workspace/seekdb_final
    # TRACE variant: same with -DOB_BUILD_CUVS_TRACE=ON -> /workspace/seekdb_final_trace

Important: name the observer binary `seekdb_v5_final` (or any `seekdb_v[0-9]*`) because the scripts
stop observers with `pkill -f 'seekdb_v[0-9].*--base-dir='`.

## 2. Data

- SIFT250K: first 250K rows of SIFT1M, FP32, L2; queries: 4096 SIFT queries; GT: exact top-100.
  Raw files: `sift250k_base.f32`, `sift250k_query.f32`, `sift250k_gt100.npy`.
- Hidden-like 250K x 256 synthetic: `gen_hidden.py <outdir> 250000 256 4096 20261028`
  (produces `hidden250k_base.f32`, `hidden250k_query.f32`, `hidden250k_gt100.npy`).
- TSV for `LOAD DATA`: `prep_tsv.py <base.f32> <rows> <dim> <out.tsv>`.

## 3. Official-flow benchmark (build time incl. first query + nq=4096 Top-10/Top-100 QPS/Recall)

    v5_bench.sh <observer> <bridge_so> <base.f32> <rows> <dim> \
      <query.f32> <gt100.npy> <port> <tag> <nq> [cpus] [extra_env]

Logs: `ddl_ms` (CREATE INDEX + first query), `top10/top100 qps/recall`, `vram_peak_gb`
(GPU-specific delta sampling). Example tags/ports are arbitrary; use fresh ports and
`/workspace/run` has to have >25 GB free (observer default datafile).

## 4. DDL persistence smoke (GPU CAGRA snapshot reload)

    v5_smoke_ddl.sh <observer> <bridge_so> <base.f32> <dim> <port> [rows]

Checks: LOAD DATA -> CREATE INDEX lib=cuvs -> first query == exact -> major freeze + graceful
restart -> query == exact and `deserialized GPU CAGRA snapshot` appears -> delete/insert
correctness -> lib=vsag path. Note: logs rotate; grep `seekdb.log*` rather than byte offsets.

## 5. Official-style 3-round alternating build median + batch query (2-point metric)

    inst_official_sim.sh

Runs 3 alternating rounds per dataset (baseline-emulated bridge with V5 params
`SEEKDB_CUVS_GD=128 SEEKDB_CUVS_IGD=256 SEEKDB_CUVS_NITER=100` vs participant bridge),
records `build_ms` (DDL+first query), batch QPS for `dbms_vector.batch_knn` k=10/100,
and batch recall. `inst_batch_ab.sh` does the same focused on batch QPS with integrity checks
(GPU snapshot marker, CPU-fallback marker, recall).

## 6. Expected results (this submission, 16-core quota instance)

| Metric | V5 baseline | submission |
|---|---|---|
| SIFT250K build (median of 3) | 46.1 s | 5.0 s (9.2x) |
| Hidden-like 256d build (median of 3) | 49.5 s | 14.7 s (3.4x) |
| SIFT batch QPS k=10 / k=100 | 97 / 92 | 2047 / 1169 |
| Hidden batch QPS k=10 / k=100 | 95 / 89 | 431 / 389 |
| SIFT Recall@10/@100 | 1.0 / 1.0 | 0.9997 / 0.9999 |
| Hidden-like Recall@10/@100 | 0.905 / 0.834 | 0.980 / 0.956 |
| peak VRAM delta (hidden) | 0.72–0.77 GB | 0.76–0.83 GB |

Environment caveats: the local instance shares the GPU with other tenants, so VRAM sampling is
noisy; official evaluation runs on an exclusive GPU and measures with its own profiler.
