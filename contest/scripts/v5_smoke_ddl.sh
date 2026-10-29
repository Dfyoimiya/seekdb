#!/bin/bash
# V5 offline-DDL + GPU-snapshot persistence smoke (no docker).
#   LOAD DATA -> CREATE INDEX lib=cuvs -> first query == exact -> flush/checkpoint -> restart
#   -> query == exact (snapshot reload) -> delete/insert correctness -> lib=vsag path.
#
# usage: v5_smoke_ddl.sh <observer_bin> <bridge_so> <base_f32> <dim> <port> [nrows]
set -u
BIN=${1:?observer}; BRIDGE=${2:?bridge}; DATA=${3:?base f32}; DIM=${4:?dim}; PORT=${5:?port}
N=${6:-10000}
TAG=ddl_smoke
BASE=/workspace/run/v5_$TAG
WORK=/workspace/data
export LD_LIBRARY_PATH="$(dirname "$BRIDGE"):/opt/hipvs/lib:/opt/rocm/lib"
MYSQL=(mysql --local-infile=1 -h127.0.0.1 -P"$PORT" -uroot)
sql() { "${MYSQL[@]}" -ANB -e "set ob_query_timeout=300000000; $1"; }
sqlq() { "${MYSQL[@]}" -ANB vec -e "set ob_query_timeout=300000000; $1"; }
FAILED=0
chk() { if [ "$1" != "$2" ]; then echo "FAIL $3: got[$1] want[$2]"; FAILED=1; else echo "ok   $3"; fi; }

pkill -f 'seekdb_v[0-9].*--base-dir=' 2>/dev/null || true; sleep 2
rm -rf "$BASE"; mkdir -p "$BASE"
start_observer() {
  ( cd "$BASE" && setsid nohup "$BIN" --base-dir="$BASE" --port="$PORT" --nodaemon --log-level INFO >> "$BASE.out" 2>&1 < /dev/null & )
  for i in $(seq 1 180); do sql 'select 1' >/dev/null 2>&1 && return 0; sleep 2; done
  return 1
}
start_observer || { echo "BOOT_FAIL"; tail -5 "$BASE.out"; exit 1; }

TSV=$WORK/smoke10k.tsv
if [ ! -f "$TSV" ]; then
  /opt/venv/bin/python /workspace/amd_scripts/prep_tsv.py "$DATA" "$N" "$DIM" "$TSV" || exit 1
fi

sql "create database if not exists vec;"
sql "use vec; drop table if exists items; create table items(id bigint primary key, v vector($DIM));"
"${MYSQL[@]}" vec -e "set ob_query_timeout=900000000; set ob_trx_timeout=900000000; load data local infile '$TSV' into table items fields terminated by '\t' lines terminated by '\n' (id,v);" || { echo "LOAD_FAIL"; exit 1; }
CNT=$(sqlq "select count(*) from items;")
[ "$CNT" -ge "$N" ] || { echo "need >= $N rows, got $CNT"; exit 1; }
PROBE=$(head -n 1 "$TSV" | cut -f2)
FIRST_ID=$(head -n 1 "$TSV" | cut -f1)

OFFSET=$(wc -c < "$BASE/log/seekdb.log")
sqlq "create vector index idx on items(v) with (distance=l2,type=hnsw,lib=cuvs,m=16,ef_construction=200,ef_search=64);" >/dev/null
sqlq "select id from items order by l2_distance(v,$PROBE) approximate limit 10;" > /tmp/smoke_first.ids
sqlq "select id from items order by l2_distance(v,$PROBE) limit 10;" > /tmp/smoke_exact.ids
chk "$(wc -l < /tmp/smoke_first.ids)" "10" "first query returns 10 rows"
diff -q /tmp/smoke_exact.ids /tmp/smoke_first.ids >/dev/null && echo "ok   first query == exact" || { echo "FAIL first != exact"; FAILED=1; }
tail -c +$((OFFSET + 1)) "$BASE/log/seekdb.log" > /tmp/smoke_lifecycle.log
grep -aq 'serialized GPU CAGRA snapshot' /tmp/smoke_lifecycle.log && grep -a ' serialized GPU CAGRA snapshot' /tmp/smoke_lifecycle.log | grep -aq 'built=true' && echo "ok   snapshot serialized built=true" || { echo "FAIL snapshot serialize"; FAILED=1; }

# flush the DDL/index before restarting (graceful checkpoint), then restart
sql "alter system major freeze;" >/dev/null 2>&1 || true
sleep 5
pkill -TERM -f "seekdb_v[0-9].*--base-dir=$BASE" 2>/dev/null || true
for i in $(seq 1 30); do pgrep -f "seekdb_v[0-9].*--base-dir=$BASE" >/dev/null 2>&1 || break; sleep 1; done
pkill -KILL -f "seekdb_v[0-9].*--base-dir=$BASE" 2>/dev/null || true
sleep 2
ROFF=$(wc -c < "$BASE/log/seekdb.log")
start_observer || { echo "RESTART_BOOT_FAIL"; exit 1; }
sleep 2
sqlq "select id from items order by l2_distance(v,$PROBE) approximate limit 10;" > /tmp/smoke_restart.ids
sqlq "select id from items order by l2_distance(v,$PROBE) limit 10;" > /tmp/smoke_restart_exact.ids
diff -q /tmp/smoke_restart_exact.ids /tmp/smoke_restart.ids >/dev/null && echo "ok   restart query == exact" || { echo "FAIL restart != exact"; FAILED=1; }
# reload is asynchronous: poll for the deserialize marker (functional query check already passed)
RELOAD_OK=0
for i in $(seq 1 30); do
  if tail -c +$((ROFF + 1)) "$BASE/log/seekdb.log" 2>/dev/null | grep -aq 'deserialized GPU CAGRA snapshot'; then RELOAD_OK=1; break; fi
  sleep 1
done
if [ "$RELOAD_OK" = "1" ]; then echo "ok   snapshot deserialized on reload"; else echo "FAIL snapshot reload log"; FAILED=1; fi

# delete + insert correctness
sqlq "delete from items where id=$FIRST_ID;" >/dev/null
sqlq "select id from items order by l2_distance(v,$PROBE) approximate limit 10;" > /tmp/smoke_deleted.ids
sqlq "select id from items order by l2_distance(v,$PROBE) limit 10;" > /tmp/smoke_deleted_exact.ids
diff -q /tmp/smoke_deleted_exact.ids /tmp/smoke_deleted.ids >/dev/null && echo "ok   deleted query == exact" || { echo "FAIL deleted != exact"; FAILED=1; }
grep -qx -- "$FIRST_ID" /tmp/smoke_deleted.ids && { echo "FAIL deleted id still returned"; FAILED=1; } || echo "ok   deleted id absent"
sqlq "insert into items values(900000000000,$PROBE);" >/dev/null
sqlq "select id from items order by l2_distance(v,$PROBE) approximate limit 10;" > /tmp/smoke_inserted.ids
sqlq "select id from items order by l2_distance(v,$PROBE) limit 10;" > /tmp/smoke_inserted_exact.ids
diff -q /tmp/smoke_inserted_exact.ids /tmp/smoke_inserted.ids >/dev/null && echo "ok   inserted query == exact" || { echo "FAIL inserted != exact"; FAILED=1; }
grep -qx '900000000000' /tmp/smoke_inserted.ids && echo "ok   inserted id returned" || { echo "FAIL inserted id missing"; FAILED=1; }

# lib=vsag path still works
sql "use vec; drop table if exists cpu_items; create table cpu_items(id bigint primary key, v vector($DIM));"
"${MYSQL[@]}" vec -e "load data local infile '$TSV' into table cpu_items fields terminated by '\t' lines terminated by '\n' (id,v);" >/dev/null 2>&1 || true
sqlq "create vector index idx_cpu on cpu_items(v) with (distance=l2,type=hnsw,lib=vsag,m=16,ef_construction=200,ef_search=200);" >/dev/null
VROWS=$(sqlq "select id from cpu_items order by l2_distance(v,$PROBE) approximate limit 10;" | wc -l)
chk "$VROWS" "10" "lib=vsag query returns 10 rows"

pkill -f "seekdb_v[0-9].*--base-dir=$BASE" 2>/dev/null || true
if [ "$FAILED" -eq 0 ]; then echo "PASS ddl_persistence_smoke"; else echo "FAIL ddl_persistence_smoke"; fi
exit $FAILED
