# GPU graph v1 — development evidence, 2026-10-29

Based on C13.1 b2a9f597f68a8d8af9960948ae418dc780a44960. Dense graphs use fixed hipVS NN-Descent followed by own HIP reverse-edge construction, protected-neighbor merge and full graph validation. Low-degree graphs retain C13.1 stock CAGRA for recall margin. Both paths use original FP32 vectors, GPU CAGRA search, full snapshots and direct reload. Fixed hipVS is not modified.

The graph device allocation is owned by the bridge handle and remains live until after CAGRA index destruction. NN-Descent temporary index and GPU reverse scratch are released before the final index is created. No dataset IDs, filenames, benchmark stages or prebuilt graph are used to select a path.

The normal bridge build.sh compiled successfully on gfx1100 with ROCm7.2.4 and the installed fixed-library C API. Seven graph oracle/property/error tests passed against the production library. Execute the standalone test with SEEKDB_CUVS_BRIDGE_LIB pointing to the built bridge and the existing GPU Python environment; ordinary import does not execute GPU work.

Using the exact unchanged C13.1 adaptor binary and newly built bridge, both 250K datasets completed 4096 single-row Top10/100 SQL queries with every query returning exactly k legal unique IDs:

| Dataset | DDL + first query | QPS10 / QPS100 | Recall10 / Recall100 | Process VRAM vs measured V5 |
|---|---:|---|---|---:|
| SIFT250K |4.363s|335.7 /178.0|.9979 /.9996|.829x|
| Synthetic Hidden250K |7.856s|164.0 /162.8|.9783 /.9501|1.190x|

Earlier same-instance frozen V5 references were20.175s and24.181s, giving development ratios4.624x and3.078x. These were not fresh interleaved baselines for the new candidate. The instance quota was16 cores; the product retains adaptive CPU budgeting and is targeted at approximately24 cores. The synthetic Hidden baseline Recall100=.8335 demonstrates it does not represent the private official distribution.

Prototype full-snapshot serialization/direct reload preserved both top-k outputs and distances on the first8 queries of each250K dataset. The new integrated candidate has not yet completed restart/insert/delete/lib=vsag SQL lifecycle testing, repeated paired stability checks, a clean unified seekdb source build or official platform gates. No official score and no stable20-point claim. The original platform best remains17.391. Preserve both old and new commits; do not force-push assessed refs.
