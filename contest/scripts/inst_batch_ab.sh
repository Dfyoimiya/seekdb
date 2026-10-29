#!/bin/bash
# Clean batch-query A/B with integrity checks: unique ports, verify observer PID/base,
# check GPU CAGRA markers, CPU-fallback markers, and batch recall vs ground truth.
set -u
BIN=/workspace/seekdb_v5_c48
BR_OURS=/workspace/bridge_n20f/libseekdb_cuvs_bridge.so
BR_BASE=/workspace/bridge_knobs/libseekdb_cuvs_bridge.so
R=/workspace/results
LOG=$R/batch_ab.log
: > "$LOG"

run_cfg() { # tag cfg dataset dim tsv probes gt port
  local tag=$1 CFG=$2 DS=$3 DIM=$4 TSV=$5 PROBES=$6 GT=$7 PORT=$8
  local BASE=/workspace/run/bab_$tag BR
  if [ "$CFG" = "ours" ]; then
    BR=$BR_OURS
    unset SEEKDB_CUVS_GD SEEKDB_CUVS_IGD SEEKDB_CUVS_NITER
  else
    BR=$BR_BASE
    export SEEKDB_CUVS_GD=128 SEEKDB_CUVS_IGD=256 SEEKDB_CUVS_NITER=100
  fi
  export LD_LIBRARY_PATH="$(dirname $BR):/opt/hipvs/lib:/opt/rocm/lib"
  pkill -f 'seekdb_v[0-9].*--base-dir=' 2>/dev/null || true; sleep 4
  rm -rf "$BASE"; mkdir -p "$BASE"
  ( cd "$BASE" && setsid nohup "$BIN" --base-dir="$BASE" --port="$PORT" --nodaemon --log-level INFO > "$BASE.out" 2>&1 < /dev/null & )
  for i in $(seq 1 120); do mysql -h127.0.0.1 -P"$PORT" -uroot -e 'select 1' >/dev/null 2>&1 && break; sleep 2; done
  local PID=$(pgrep -f "seekdb_v5_c48.*--base-dir=$BASE" | head -1)
  M(){ mysql --local-infile=1 -h127.0.0.1 -P"$PORT" -uroot "$@"; }
  M -e "create database if not exists vec;" 2>/dev/null
  M vec -e "drop table if exists items; create table items(id bigint primary key, v vector($DIM));" 2>/dev/null
  M vec -e "set ob_query_timeout=900000000; load data local infile '$TSV' into table items fields terminated by '\t' lines terminated by '\n' (id,v);" 2>/dev/null
  M vec -e "drop table if exists probes; create table probes(id bigint primary key, v vector($DIM));" 2>/dev/null
  M vec -e "set ob_query_timeout=900000000; load data local infile '$PROBES' into table probes fields terminated by '\t' lines terminated by '\n' (id,v);" 2>/dev/null
  local ROWS=$(M vec -N -e "select count(*) from items;" 2>/dev/null)
  M vec -e "set ob_query_timeout=900000000; create vector index idx on items(v) with (distance=l2,type=hnsw,lib=cuvs,m=16,ef_construction=200,ef_search=64);" >/dev/null 2>&1
  local GPU_SER=$(grep -ac 'serialized GPU CAGRA snapshot' "$BASE/log/seekdb.log" 2>/dev/null)
  M vec -e "drop table if exists batch_out; create table batch_out(probe_id bigint, neighbor_id bigint, distance float, rk int);" 2>/dev/null
  local Q10=0 Q100=0
  for K in 10 100; do
    M vec -e "truncate table batch_out;" 2>/dev/null
    local B0=$(date +%s%N)
    M vec -e "call dbms_vector.batch_knn('items','probes',$K,'batch_out');" >/dev/null 2>&1
    local B1=$(date +%s%N)
    local MS=$(awk -v a=$B0 -v b=$B1 'BEGIN{printf "%.0f",(b-a)/1e6}')
    local QPS=$(awk -v n=4096 -v m=$MS 'BEGIN{if(m<=0)m=1; printf "%.1f", n/(m/1000.0)}')
    if [ "$K" = "10" ]; then Q10=$QPS; else Q100=$QPS; fi
  done
  M vec -N -e "select probe_id,neighbor_id from batch_out order by probe_id,rk;" > "/tmp/bab_${tag}.tsv" 2>/dev/null
  local REC=$(/opt/venv/bin/python - "$GT" "/tmp/bab_${tag}.tsv" <<'PY'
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
    got = set(rows.get(i, [])[:10])
    truth = set(int(x) for x in gt[i][:10])
    h += len(got & truth); t += 10
print(round(h / t, 4))
PY
)
  local FALLBACK=$(grep -ac 'lazily built VSAG fallback' "$BASE/log/seekdb.log" 2>/dev/null)
  echo "[$(date +%H:%M:%S)] $tag cfg=$CFG ds=$DS rows=$ROWS pid=$PID gpu_serialize=$GPU_SER cpu_fallback=$FALLBACK batch_qps_k10=$Q10 k100=$Q100 recall10=$REC" >> "$LOG"
  pkill -f "seekdb_v5_c48.*--base-dir=$BASE" 2>/dev/null || true
  rm -rf "$BASE"
}

run_cfg sift_base base sift 128 /workspace/data/sift250k.tsv /workspace/data/batch_sift_probes.tsv /workspace/data/sift250k_gt100.npy 2955
run_cfg sift_ours ours sift 128 /workspace/data/sift250k.tsv /workspace/data/batch_sift_probes.tsv /workspace/data/sift250k_gt100.npy 2956
run_cfg hidden_base base hidden 256 /workspace/data/hidden250k.tsv /workspace/data/batch_hidden_probes.tsv /workspace/data/hidden250k_gt100.npy 2957
run_cfg hidden_ours ours hidden 256 /workspace/data/hidden250k.tsv /workspace/data/batch_hidden_probes.tsv /workspace/data/hidden250k_gt100.npy 2958
echo "[$(date +%H:%M:%S)] BATCH_AB_DONE" >> "$LOG"
