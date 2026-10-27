#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)
server_bin=${SEEKDB_BIN:-"$repo_root/build_sanity/src/observer/seekdb"}
mysqltest_bin=${MYSQLTEST_BIN:-"$repo_root/deps/3rd/u01/obclient/bin/mysqltest"}
obclient_bin=${OBCLIENT_BIN:-"$repo_root/deps/3rd/u01/obclient/bin/obclient"}
port=${FILE_SQL_TEST_PORT:-3892}
suite_dir="$repo_root/tools/deploy/mysql_test/test_suite/file_sql"
base_dir=$(mktemp -d /tmp/seekdb-file-sql.XXXXXX)
secure_dir="$base_dir/secure_file_priv"
server_pid=""

cleanup()
{
  local status=$?
  if [[ -n "$server_pid" ]] && kill -0 "$server_pid" 2>/dev/null; then
    kill -TERM "$server_pid" 2>/dev/null || true
    for _ in $(seq 1 30); do
      kill -0 "$server_pid" 2>/dev/null || break
      # seekdb daemonizes; in minimal containers the terminated daemon can
      # remain a zombie under PID 1, for which kill -0 still succeeds.
      if [[ -r "/proc/$server_pid/stat" ]] && [[ "$(awk '{print $3}' "/proc/$server_pid/stat")" == Z ]]; then
        break
      fi
      sleep 1
    done
  fi
  if [[ $status -eq 0 ]]; then
    rm -rf "$base_dir"
  else
    echo "FileSQL test failed; keeping logs and data at $base_dir" >&2
  fi
}
trap cleanup EXIT INT TERM

for executable in "$server_bin" "$mysqltest_bin" "$obclient_bin"; do
  if [[ ! -x "$executable" ]]; then
    echo "required executable is unavailable: $executable" >&2
    exit 2
  fi
done

mkdir -p "$secure_dir"
"$server_bin" --base-dir="$base_dir" --port="$port" \
  --parameter memory_budget=2G --parameter datafile_size=1G --parameter log_disk_size=2G \
  >"$base_dir/server.stdout.log" 2>&1 &
for _ in $(seq 1 180); do
  if [[ -s "$base_dir/run/seekdb.pid" ]]; then
    server_pid=$(cat "$base_dir/run/seekdb.pid")
  fi
  if "$obclient_bin" --no-defaults --socket="$base_dir/run/sql.sock" --user=root \
      --database=test --execute='SELECT 1' >/dev/null 2>&1; then
    break
  fi
  sleep 1
done
if [[ ! -S "$base_dir/run/sql.sock" ]] || ! "$obclient_bin" --no-defaults \
    --socket="$base_dir/run/sql.sock" --user=root --database=test --execute='SELECT 1' >/dev/null 2>&1; then
  echo "seekdb did not become ready; see $base_dir/server.stdout.log and $base_dir/log/seekdb.log" >&2
  exit 1
fi
"$obclient_bin" --no-defaults --socket="$base_dir/run/sql.sock" --user=root \
  --database=test --execute="SET GLOBAL secure_file_priv='$secure_dir'" >/dev/null

stage_fixtures()
{
  local data_dir="$secure_dir/data_for_mysqltest_file_sql"
  rm -rf "$data_dir"
  mkdir -p "$data_dir"
  cp "$suite_dir"/data/* "$data_dir/"
  base64 -d "$data_dir/simple.parquet.b64" >"$data_dir/simple.parquet"
  rm "$data_dir/simple.parquet.b64"
  printf '%s\n' "$data_dir"
}

run_test()
{
  local name=$1
  local data_dir
  local test_copy="$base_dir/$name.test"
  local -a record_option=()
  data_dir=$(stage_fixtures)
  if [[ "$name" == file_sql_security ]]; then
    ln -s /etc/passwd "$data_dir/outside.csv"
  elif [[ "$name" == file_sql_basic ]]; then
    ln -s missing-target "$data_dir/export_dangling.csv"
  fi
  python3 - "$suite_dir/t/$name.test" "$test_copy" "$base_dir" "$data_dir" "$name" "$port" <<'PY'
from pathlib import Path
import sys

source, target, observer_dir, data_dir, name, port = sys.argv[1:]
text = Path(source).read_text()
for include in (
    "--source mysql_test/test_suite/file_sql/include/copy_file_sql_data.inc\n",
    "--source mysql_test/test_suite/file_sql/include/remove_file_sql_data.inc\n",
):
    text = text.replace(include, "")
if name == "file_sql_security":
    for line in (
        "let $FILE_SQL_HOST = query_get_value('select host_ip()',host_ip(), 1);\n",
        "let $FILE_SQL_LINK_CMD = ssh $FILE_SQL_HOST 'ln -s /etc/passwd \"$FILE_SQL_DATA_DIR/outside.csv\"';\n",
        "exec $FILE_SQL_LINK_CMD;\n",
    ):
        text = text.replace(line, "")
elif name == "file_sql_basic":
    for line in (
        "let $FILE_SQL_DANGLING_LINK_CMD = ssh $FILE_SQL_HOST 'ln -s missing-target \"$FILE_SQL_DATA_DIR/export_dangling.csv\"';\n",
        "exec $FILE_SQL_DANGLING_LINK_CMD;\n",
        "let $FILE_SQL_CHECK_DANGLING_LINK_CMD = ssh $FILE_SQL_HOST 'test -L \"$FILE_SQL_DATA_DIR/export_dangling.csv\"';\n",
        "exec $FILE_SQL_CHECK_DANGLING_LINK_CMD;\n",
    ):
        text = text.replace(line, "")
text = text.replace("$OBSERVER_DIR/data_for_mysqltest_file_sql", data_dir)
text = text.replace("$OBSERVER_DIR/run/sql.sock", f"{observer_dir}/run/sql.sock")
text = text.replace("$OBMYSQL_PORT", port)
Path(target).write_text(text)
PY
  echo "Running $name against isolated seekdb on port $port"
  if [[ "${FILE_SQL_TEST_RECORD:-0}" == "1" ]]; then
    record_option+=(--record)
  fi
  "$mysqltest_bin" --no-defaults --host=127.0.0.1 --port="$port" --user=root \
    --database=test --logdir="$base_dir" "${record_option[@]}" \
    --result-file="$suite_dir/r/mysql/$name.result" <"$test_copy"
  if [[ "$name" == file_sql_basic ]]; then
    if [[ ! -L "$data_dir/export_dangling.csv" ]]; then
      echo "dangling symlink fixture was unexpectedly replaced or removed" >&2
      return 1
    fi
    echo "Verified that the dangling symlink target remains a symlink"
  fi
}

run_test file_sql_security
run_test file_sql_basic
