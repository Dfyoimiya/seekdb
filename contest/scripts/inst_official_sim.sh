#!/bin/bash
# Official-style simulation: per dataset 3 alternating rounds (baseline-emulated vs participant),
# median build time + batch query QPS (k=10/100) + batch recall@10 vs ground truth.
set -u
BIN=/workspace/seekdb_v5_c48
BR_OURS=/workspace/bridge_n20f/libseekdb_cuvs_bridge.so
BR_BASE=/workspace/bridge_knobs/libseekdb_cuvs_bridge.so
export PATH=/opt/venv/bin:$PATH
R=/workspace/results
LOG=$R/official_sim.log
NOTE=$R/official_sim_notes.log
: > "$NOTE"

gen_probes() { # qf dim out
  /opt/venv/bin/python - "$@" <<'PY'
import numpy as np, sys
qf, dim, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
q = np.fromfile(qf, dtype='<f4').reshape(-1, dim)[:4096]
with open(out, 'w') as f:
    for i, v in enumerate(q):
        f.write(str(i) + '\t[' + ','.join('%.6f' % float(x) for x in v) + ']\n')
PY
}
run_one() { # tag cfg dataset dim base_tsv probes_tsv gt port
  local tag=$1 CFG=$2 DS=$3 DIM=$4 TSV=$5 PROBES=$6 GT=$7 PORT=$8
  local BASE=/workspace/run/osim_$tag BR
  if [ "$CFG" = "ours" ]; then
    BR=$BR_OURS
    export SEEKDB_CUVS_GD=256 SEEKDB_CUVS_IGD=256 SEEKDB_CUVS_NITER=20
  else
    BR=$BR_BASE
    export SEEKDB_CUVS_GD=128 SEEKDB_CUVS_IGD=256 SEEKDB_CUVS_NITER=100
  fi
  export LD_LIBRARY_PATH="$(dirname $BR):/opt/hipvs/lib:/opt/rocm/lib"
  pkill -f 'seekdb_v[0-9].*--base-dir=' 2>/dev/null || true; sleep 4
  rm -rf "$BASE"; mkdir -p "$BASE"
  ( cd "$BASE" && setsid nohup "$BIN" --base-dir="$BASE" --port="$PORT" --nodaemon --log-level INFO > "$BASE.out" 2>&1 < /dev/null & )
  for i in $(seq 1 120); do mysql -h127.0.0.1 -P"$PORT" -uroot -e 'select 1' >/dev/null 2>&1 && break; sleep 2; done
  M(){ mysql --local-infile=1 -h127.0.0.1 -P"$PORT" -uroot "$@"; }
  M -e "create database if not exists vec;" 2>/dev/null
  M vec -e "drop table if exists items; create table items(id bigint primary key, v vector($DIM));" 2>/dev/null
  M vec -e "set ob_query_timeout=900000000; load data local infile '$TSV' into table items fields terminated by '\t' lines terminated by '\n' (id,v);" 2>/dev/null
  M vec -e "drop table if exists probes; create table probes(id bigint primary key, v vector($DIM));" 2>/dev/null
  M vec -e "set ob_query_timeout=900000000; load data local infile '$PROBES' into table probes fields terminated by '\t' lines terminated by '\n' (id,v);" 2>/dev/null
  local Q0=$(head -n 1 "$PROBES" | cut -f2)
  local T0=$(date +%s%N)
  M vec -e "set ob_query_timeout=900000000; create vector index idx on items(v) with (distance=l2,type=hnsw,lib=cuvs,m=16,ef_construction=200,ef_search=64);" >/dev/null 2>&1
  M vec -N -e "set ob_query_timeout=600000000; select id from items order by l2_distance(v,$Q0) approximate limit 10;" >/dev/null 2>&1
  local T1=$(date +%s%N)
  local BUILD_MS=$(awk -v a=$T0 -v b=$T1 'BEGIN{printf "%.0f",(b-a)/1e6}')
  M vec -e "drop table if exists batch_out; create table batch_out(probe_id bigint, neighbor_id bigint, distance float, rk int);" 2>/dev/null
  local BK10=0 BK100=0
  for K in 10 100; do
    M vec -e "truncate table batch_out;" 2>/dev/null
    local B0=$(date +%s%N)
    M vec -e "call dbms_vector.batch_knn('items','probes',$K,'batch_out');" >/dev/null 2>&1
    local B1=$(date +%s%N)
    local MS=$(awk -v a=$B0 -v b=$B1 'BEGIN{printf "%.0f",(b-a)/1e6}')
    local QPS=$(awk -v n=4096 -v m=$MS 'BEGIN{if(m<=0)m=1; printf "%.1f", n/(m/1000.0)}')
    if [ "$K" = "10" ]; then BK10=$QPS; else BK100=$QPS; fi
  done
  # batch recall@10 for the first 200 probes (ours only, sanity of the batch path)
  local REC="na"
  if [ "$CFG" = "ours" ]; then
    M vec -N -e "select probe_id,neighbor_id from batch_out where rk<=10 order by probe_id,rk;" > /tmp/osim_batch.tsv 2>/dev/null
    # note: batch_out currently holds k=100 result; re-run k=10 for recall
    M vec -e "truncate table batch_out;" 2>/dev/null
    M vec -e "call dbms_vector.batch_knn('items','probes',10,'batch_out');" >/dev/null 2>&1
    M vec -N -e "select probe_id,neighbor_id from batch_out where rk<=10 order by probe_id,rk;" > /tmp/osim_batch10.tsv 2>/dev/null
    REC=$(/opt/venv/bin/python - "$GT" /tmp/osim_batch10.tsv <<'PY'
import sys, numpy as np
gt = np.load(sys.argv[1])[:200]
rows = {}
for line in open(sys.argv[2]):
    a = line.split()
    if len(a) != 2: continue
    p, n = int(a[0]), int(a[1])
    if p < 200: rows.setdefault(p, []).append(n)
h = t = 0
for i in range(200):
    got = set(rows.get(i, []))
    truth = set(int(x) for x in gt[i][:10])
    h += len(got & truth); t += 10
print(round(h / t, 4))
PY
)
  fi
  echo "[$(date +%H:%M:%S)] $tag build_ms=$BUILD_MS batch_qps_k10=$BK10 batch_qps_k100=$BK100 recall10=$REC" >> "$LOG"
  pkill -f "seekdb_v[0-9].*--base-dir=$BASE" 2>/dev/null || true
  rm -rf "$BASE"
}

gen_probes /workspace/data/sift250k_query.f32 128 /workspace/data/batch_sift_probes.tsv
gen_probes /workspace/data/hidden250k_query.f32 256 /workspace/data/batch_hidden_probes.tsv
for ds in sift hidden; do
  if [ "$ds" = "sift" ]; then DIM=128; TSV=/workspace/data/sift250k.tsv; PROBES=/workspace/data/batch_sift_probes.tsv; GT=/workspace/data/sift250k_gt100.npy
  else DIM=256; TSV=/workspace/data/hidden250k.tsv; PROBES=/workspace/data/batch_hidden_probes.tsv; GT=/workspace/data/hidden250k_gt100.npy; fi
  for r in 1 2 3; do
    if [ $((r % 2)) -eq 1 ]; then order="base ours"; else order="ours base"; fi
    for cfg in $order; do
      tag="${ds}_r${r}_${cfg}"
      run_one "$tag" "$cfg" "$ds" "$DIM" "$TSV" "$PROBES" "$GT" "294$((RANDOM % 6))"
    done
  done
done
echo "[$(date +%H:%M:%S)] OFFICIAL_SIM_DONE" >> "$LOG"
