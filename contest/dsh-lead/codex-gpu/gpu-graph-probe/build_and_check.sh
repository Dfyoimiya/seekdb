#!/usr/bin/env bash
# Standalone experimental library. Never use this as a production bridge without review.
set -euo pipefail
cd "$(dirname "$0")"
/opt/rocm/bin/hipcc -shared -fPIC -O2 -D__HIP_PLATFORM_AMD__ --offload-arch=gfx1100 \
 -I/opt/hipvs/include -I/opt/rocm/include bridge_gpumerge_probe.c graph_reverse_merge.hip \
 -L/opt/hipvs/lib -Wl,-rpath,/opt/hipvs/lib:/opt/rocm/lib -lcuvs_c -o libprobe_gpumerge.so
export OMP_NUM_THREADS=16 OPENBLAS_NUM_THREADS=1 LD_LIBRARY_PATH=/opt/hipvs/lib:/opt/rocm/lib
# OMP16 matches this instance's actual quota, not an intended product limit.
timeout 60 /opt/venv/bin/python test_graph_kernel.py
timeout 60 /opt/venv/bin/python run_probe.py --precision gpumerge --dataset sift --n 10000 --nq 32
timeout 90 /opt/venv/bin/python run_probe.py --precision gpumerge --dataset hidden --n 250000 --nq 256
timeout 90 /opt/venv/bin/python run_probe.py --precision gpumerge --dataset sift --n 250000 --nq 256
