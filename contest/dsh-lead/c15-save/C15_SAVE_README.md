# C15 save — 2026-10-29 22:55 CST

Branch: `c-v5-c15-gpu-knn` @ `43e8d906e6cdeb8e91a700d43c6a479e4072158d` (parent C13.1 b2a9f597f)

## Fixes applied before this save
1. `tools/hipvs_bridge/build.sh`: compile bridge C separately to `.o`, then link hipcc objects.
   Original command passed `-x c` to all inputs and treated `custom_knn.o` as C source -> bridge build failed.
2. `tools/hipvs_bridge/seekdb_cuvs_bridge.c`:
   - `SEEKDB_CUSTOM_KNN_DEFAULT 1` (was 0; otherwise platform never enables custom path);
   - default `Kout=256` (was 128; Kout128 Hidden recall@100 too low vs baseline).
3. C15 custom exact-kNN + CAGRA rank prune/reverse merge injected via `cuvsCagraIndexFromArgs`;
   full FP32 snapshot + direct reload; stock fallback remains.

## Official-hidden measurement (this instance, official data, nq=1024)
| run | ddl_ms | first_q | build_total | VRAM peak | recall@10 | recall@100 | QPS top10/top100 |
|---|---:|---:|---:|---:|---:|---:|---|
| C15 custom Kout=256 | 10604 | 197 | 10802 | 1.3017 GB | 0.9874 | 0.9670 | 148.8 / 140.1 |
| C15 stock path | 13609 | 208 | 13818 | 0.8442 GB | 0.9759 | 0.9504 | 159.0 / 146.2 |

Build_us: custom 4.77s vs stock 8.34s; total DDL improvement ~22%.

## Critical open issue
Custom VRAM 1.302 / stock 0.844 = **1.54x > 1.25x hard VRAM gate**. Need reduce Kout (160/192) and/or free
builder scratch before FromArgs, then retest VRAM + recall + query. Query QPS custom/stock ~0.94-0.96;
official gate >=0.90, likely passes but verify 4096 single-row.

## Saves
- Instance: `/workspace/SAVE_C15_20261029_2255/` (README, bridge_source, scripts, logs, results, c15build)
  full tar `/workspace/C15_SAVE_20261029_2255.tar.gz` sha256
  `186e067d88c447c1115eea53ad70f6ba1e5083fdf366aa445fadccf5407154ae`
- Local: `prototype/c15_save/C15_SOURCE_SAVE.tar.gz` sha256
  `ffc7b73d1f8f24021f8db00b6a3e3266cfddef874c7475f0d41e7ad79fbf3cd2`
