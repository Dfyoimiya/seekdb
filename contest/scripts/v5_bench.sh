#!/bin/bash
# V5 official-flow benchmark on the AMD instance:
#   LOAD DATA 250K -> timed CREATE VECTOR INDEX (lib=cuvs, m=16/efc=200/efs=64) -> timed first query
#   -> nq Top-10 and Top-100 approximate SQL queries (QPS) -> Recall@10/@100 vs exact GT -> peak VRAM.
#
# usage: v5_bench.sh <observer_bin> <bridge_so> <base_f32> <n> <dim> <query_f32> <gt_npy> <port> <tag> [nq] [cpus]
set -u
BIN=${1:?observer}; BRIDGE=${2:?bridge so}; DATA=${3:?base f32}; N=${4:?n}; DIM=${5:?dim}
QF=${6:?query f32}; GT=${7:?gt npy}; PORT=${8:?port}; TAG=${9:?tag}
NQ=${10:-4096}; CPUS=${11:-}; EXTRA=${12:-}
BASE=/workspace/run/v5_$TAG
WORK=/workspace/data
MYSQL=(mysql --local-infile=1 -h127.0.0.1 -P"$PORT" -uroot)
run_mysql() { "${MYSQL[@]}" "$@"; }
export LD_LIBRARY_PATH="$(dirname "$BRIDGE"):/opt/hipvs/lib:/opt/rocm/lib"

pkill -f 'seekdb_v[0-9].*--base-dir=' 2>/dev/null || true; sleep 2
rm -rf "$BASE"; mkdir -p "$BASE"

echo "[$TAG] preparing TSV"
TSV=$WORK/$TAG.tsv
if [ ! -f "$TSV" ]; then
  /opt/venv/bin/python /workspace/amd_scripts/prep_tsv.py "$DATA" "$N" "$DIM" "$TSV" || exit 1
fi

echo "[$TAG] starting observer"
PREFIX=""
if [ -n "$CPUS" ]; then PREFIX="taskset -c $CPUS"; fi
( cd "$BASE" && $PREFIX env $EXTRA setsid nohup "$BIN" --base-dir="$BASE" --port="$PORT" --nodaemon --log-level INFO > "$BASE.out" 2>&1 < /dev/null & )
for i in $(seq 1 180); do run_mysql -e 'select 1' >/dev/null 2>&1 && break; sleep 2; done
run_mysql -e 'select 1' >/dev/null 2>&1 || { echo "[$TAG] BOOT_FAIL"; tail -5 "$BASE.out"; exit 1; }

run_mysql -e "create database if not exists vec;" 2>/dev/null
run_mysql vec -e "drop table if exists items;" 2>/dev/null
run_mysql vec -e "create table items(id bigint primary key, v vector($DIM));" 2>/dev/null

echo "[$TAG] LOAD DATA"
"${MYSQL[@]}" vec -e "set ob_query_timeout=900000000; set ob_trx_timeout=900000000; load data local infile '$TSV' into table items fields terminated by '\t' lines terminated by '\n' (id,v);" || { echo "[$TAG] LOAD_FAIL"; exit 1; }
CNT=$(run_mysql vec -N -e "select count(*) from items;")
[ "$CNT" = "$N" ] || { echo "[$TAG] row count mismatch: $CNT != $N"; exit 1; }

# peak VRAM sampler (sysfs)
# [vram-delta] sum VRAM of the AMD cards visible in this container; report peak minus idle
# (the container is given an exclusive GPU set, so the delta is this process's usage).
vram_sum() {
  local s=0
  for d in /sys/class/drm/card*/device; do
    [ -f "$d/vendor" ] || continue
    [ "$(cat "$d/vendor" 2>/dev/null)" = "0x1002" ] || continue
    u=$(cat "$d/mem_info_vram_used" 2>/dev/null)
    [ -n "$u" ] && s=$((s + u))
  done
  echo "$s"
}
VRAM_IDLE=$(vram_sum)
rm -f /tmp/vram_$TAG.txt
touch /tmp/vram_run_$TAG
( while [ -f /tmp/vram_run_$TAG ]; do
    vram_sum >> /tmp/vram_$TAG.txt
    sleep 0.2
  done ) &

Q0=$(/opt/venv/bin/python -c "
import numpy as np
d=np.fromfile('$QF',dtype='<f4').reshape(-1,$DIM)
print('['+','.join('%.6f'%float(x) for x in d[0])+']')")

echo "[$TAG] timed CREATE INDEX + first query"
T0=$(date +%s%N)
run_mysql vec -e "create vector index idx on items(v) with (distance=l2,type=hnsw,lib=cuvs,m=16,ef_construction=200,ef_search=64);" >/tmp/ddl_$TAG.out 2>/tmp/ddl_$TAG.err
T1=$(date +%s%N)
run_mysql vec -N -e "set ob_query_timeout=600000000; select id from items order by l2_distance(v,$Q0) approximate limit 10;" >/tmp/first_$TAG.out 2>/tmp/first_$TAG.err
T2=$(date +%s%N)
rm -f /tmp/vram_run_$TAG
DDL_MS=$(awk -v a=$T0 -v b=$T1 'BEGIN{printf "%.0f",(b-a)/1e6}')
FIRST_MS=$(awk -v a=$T1 -v b=$T2 'BEGIN{printf "%.0f",(b-a)/1e6}')
BUILD_MS=$(awk -v a=$T0 -v b=$T2 'BEGIN{printf "%.0f",(b-a)/1e6}')
FIRST_ROWS=$(grep -c '^[0-9]' /tmp/first_$TAG.out)
VRAM_PEAK=$(sort -n /tmp/vram_$TAG.txt 2>/dev/null | tail -1)
[ -n "$VRAM_PEAK" ] || VRAM_PEAK=0
VRAM_GB=$(awk -v p=$VRAM_PEAK -v i=$VRAM_IDLE 'BEGIN{d=p-i; if(d<0)d=0; printf "%.2f",d/1073741824}')
VRAM_TOTAL_GB=$(awk -v v=$VRAM_PEAK 'BEGIN{printf "%.2f",v/1073741824}')
echo "[$TAG] ddl_ms=$DDL_MS first_query_ms=$FIRST_MS build_total_ms=$BUILD_MS first_rows=$FIRST_ROWS vram_peak_gb=$VRAM_GB vram_total_gb=$VRAM_TOTAL_GB"

# log markers written by V5: serialized snapshot line contains build_us/graph_bytes
grep -a 'serialized GPU CAGRA snapshot' "$BASE/log/seekdb.log" | tail -1 | cut -c1-260
grep -a 'deserialized GPU CAGRA snapshot' "$BASE/log/seekdb.log" | tail -1 | cut -c1-220
grep -a 'lazily built VSAG fallback' "$BASE/log/seekdb.log" | tail -1 | cut -c1-160 || true

# QPS + recall for Top-10 and Top-100
/opt/venv/bin/python - "$PORT" "$QF" "$GT" "$DIM" "$NQ" "$TAG" <<'PY'
import subprocess, sys, time, numpy as np
port, qf, gtf, dim, nq, tag = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5]), sys.argv[6]
qs = np.fromfile(qf, dtype='<f4').reshape(-1, dim)[:nq]
gt = np.load(gtf)[:nq]
def vecstr(v):
    return '[' + ','.join('%.6f' % float(x) for x in v) + ']'
results = {}
for topk in (10, 100):
    sqls = []
    for q in qs:
        sqls.append("set ob_query_timeout=600000000; select id from items order by l2_distance(v,%s) approximate limit %d;" % (vecstr(q), topk))
    t0 = time.time()
    r = subprocess.run(['mysql', '--local-infile=1', '-h127.0.0.1', '-P' + port, '-uroot', '-N', 'vec'],
                       input='\n'.join(sqls), capture_output=True, text=True)
    t1 = time.time()
    ids = [int(x) for x in r.stdout.split() if x.strip().isdigit()]
    el = t1 - t0
    rows = len(ids)
    ok = rows == nq * topk
    h = 0
    if ok:
        for i in range(nq):
            got = set(ids[i * topk:(i + 1) * topk])
            truth = set(int(x) for x in gt[i][:topk])
            h += len(got & truth)
    print(f"[{tag}] top{topk} nq={nq} qps={nq/el:.1f} rows={rows} ok={int(ok)} recall@{topk}={h/(nq*topk):.4f}")
    results[topk] = (nq / el, h / (nq * topk) if ok else 0.0)
if 10 in results and 100 in results:
    g = (results[10][0] / max(results[100][0], 1e-9)) ** 0.5
    print(f"[{tag}] qps_ratio_top10_over_top100={g:.3f}")

PY
pkill -f "seekdb --base-dir=$BASE" 2>/dev/null || true
echo "[$TAG] DONE"
