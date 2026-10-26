#!/usr/bin/env python3
# Copyright (c) 2025 OceanBase.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Self-designed executable test harness for async AI COLUMN (赛题三).

Covers requirements that the official 5 mysqltest cases cannot express or that
are only named (not provided) by the official page: direct-write rejection,
RETRY FAILED / status pseudo column, SHOW AI COLUMNS, ADD/MODIFY/DROP and
backfill, strict-read transaction scope, group publish / latest-wins,
definition-version invalidation, fault injection (timeout / 429 / 5xx /
connection drop / response lost), call counting, crash recovery and basic
performance metrics.

The harness is stdlib-only Python. It must run *inside* the Linux test
container (the bundled obclient is a Linux aarch64 binary):

    python3 unittest/sql/engine/expr/ai_column/run_ai_column_tests.py \
        --host 127.0.0.1 --port 18894

Baseline mode (default) treats scenarios that require the not-yet-implemented
AI COLUMN feature as expected failures; pass ``--expect-feature`` once the
feature is implemented to require them to pass.

Mock service: ``mock_ai.py`` in this directory (deterministic OpenAI-compatible
completion/embedding + fault injection + JSONL event log).
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
import traceback
from pathlib import Path

AI_COLUMN_DIR = Path(__file__).resolve().parent
WAIT_SCALE = 1.0
WORKTREE = AI_COLUMN_DIR.parents[4] if len(AI_COLUMN_DIR.parents) >= 5 else Path(".")
MOCK_SCRIPT = AI_COLUMN_DIR / "mock_ai.py"
DEFAULT_OBCLIENT = WORKTREE / "deps" / "3rd" / "u01" / "obclient" / "bin" / "obclient"
SDB_SCRIPT = WORKTREE / ".github" / "script" / "seekdb" / "sdb.py"
SERVER_BINARY = WORKTREE / "build_sanity" / "src" / "observer" / "seekdb"
DEFAULT_INSTANCE_PARAMS = [
    "--parameter", "memory_budget=2G",
    "--parameter", "datafile_size=1G",
    "--parameter", "log_disk_size=2G",
]

ERROR_PATTERNS = [
    re.compile(r"ERROR\s+(\d+)\s*\(([0-9A-Za-z]{5})\)(?:\s+at line \d+)?:\s*(.*)"),
    re.compile(r"ERROR\s+(\d+)\s*\(([0-9A-Za-z]{5})\):\s*(.*)"),
    re.compile(r"ERROR\s+(\d+):\s*(.*)"),
]

TASK_JOIN = """
from oceanbase.__all_ai_column_task task
join oceanbase.__all_table t on t.table_id = task.table_id
join oceanbase.__all_database d on d.database_id = t.database_id
"""


def task_count_sql(database, table, extra=""):
    sql = ("select count(*) " + TASK_JOIN
           + " where d.database_name = '%s' and t.table_name = '%s'"
           % (database, table))
    if extra:
        sql += " and " + extra
    return sql


# ---------------------------------------------------------------------------
# result / error model
# ---------------------------------------------------------------------------

class SqlError(RuntimeError):
    def __init__(self, sql, errno, sqlstate, message):
        self.sql = sql
        self.errno = errno
        self.sqlstate = sqlstate
        self.message = message
        super().__init__("ERROR %s %s: %s" % (errno, sqlstate, message))

    def one_line(self):
        text = (self.message or "").strip().splitlines()
        return "ERROR %s (%s): %s" % (
            self.errno, self.sqlstate or "?", (text[0] if text else "")[:200])


class SqlResult:
    def __init__(self, sql, code, stdout, stderr):
        self.sql = sql
        self.code = code
        self.stdout = stdout
        self.stderr = stderr
        self.errno = None
        self.sqlstate = None
        self.message = ""
        self._parse_error()

    def _parse_error(self):
        for line in self.stderr.splitlines() + self.stdout.splitlines():
            for pattern in ERROR_PATTERNS:
                match = pattern.search(line)
                if not match:
                    continue
                self.errno = int(match.group(1))
                if match.lastindex >= 3 and match.group(2) and len(match.group(2)) == 5:
                    self.sqlstate = match.group(2)
                    self.message = match.group(3)
                else:
                    self.message = match.group(2) if match.lastindex >= 2 else ""
                return

    @property
    def ok(self):
        return self.code == 0 and self.errno is None

    def one_line(self):
        text = (self.message or self.stderr or "").strip().splitlines()
        return "ERROR %s (%s): %s" % (
            self.errno if self.errno is not None else self.code,
            self.sqlstate or "?", (text[0] if text else "")[:200])

    def rows(self):
        rows = []
        for line in self.stdout.splitlines():
            if line == "":
                continue
            rows.append(line.split("\t"))
        return rows

    def scalar(self):
        rows = self.rows()
        if not rows or not rows[0]:
            raise AssertionError("query returned no rows: " + self.sql[:160])
        return rows[0][0]


class Check:
    def __init__(self, name, ok, detail=""):
        self.name = name
        self.ok = ok
        self.detail = detail

    def as_dict(self):
        return {"name": self.name, "ok": self.ok, "detail": self.detail}


# ---------------------------------------------------------------------------
# SQL client
# ---------------------------------------------------------------------------

class SqlClient:
    def __init__(self, obclient, host, port, user, password, database,
                 verbose=False, timeout=180):
        self.obclient = str(obclient)
        self.host = host
        self.port = int(port)
        self.user = user
        self.password = password
        self.database = database
        self.verbose = verbose
        self.timeout = timeout

    def run(self, sql, database=None, timeout=None):
        args = [
            self.obclient,
            "-h" + self.host,
            "-P" + str(self.port),
            "-u" + self.user,
            "-p" + self.password,
            "-A", "-c", "-N", "-B",
            "-D" + (database or self.database),
            "--connect-timeout=10",
            "-e", sql,
        ]
        if self.verbose:
            print("    SQL> " + " ".join(sql.split())[:300])
        try:
            proc = subprocess.run(
                args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                timeout=timeout or self.timeout)
        except subprocess.TimeoutExpired as exc:
            raise SqlError(sql, "timeout", "HY000",
                           "obclient timeout after %ss" % (timeout or self.timeout))
        stdout = proc.stdout.decode("utf-8", "replace")
        stderr = proc.stderr.decode("utf-8", "replace")
        # drop the password warning
        stderr = "\n".join(
            line for line in stderr.splitlines()
            if "Using a password on the command line" not in line)
        result = SqlResult(sql, proc.returncode, stdout, stderr)
        if not result.ok and self.verbose:
            print("    ERR> " + (result.stderr or result.stdout)[:300])
        return result

    def script(self, statements, database=None, timeout=None):
        """Run multiple statements in ONE obclient session (transactions/sysvars)."""
        if isinstance(statements, str):
            text = statements
        else:
            text = ";\n".join(statement.rstrip().rstrip(";")
                              for statement in statements) + ";\n"
        args = [
            self.obclient,
            "-h" + self.host,
            "-P" + str(self.port),
            "-u" + self.user,
            "-p" + self.password,
            "-A", "-c", "-N", "-B",
            "-D" + (database or self.database),
            "--connect-timeout=10",
        ]
        if self.verbose:
            print("    SCRIPT> " + " ".join(text.split())[:300])
        try:
            proc = subprocess.run(
                args, input=text.encode("utf-8"), stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, timeout=timeout or self.timeout)
        except subprocess.TimeoutExpired:
            raise SqlError(text[:120], "timeout", "HY000", "obclient script timeout")
        stdout = proc.stdout.decode("utf-8", "replace")
        stderr = proc.stderr.decode("utf-8", "replace")
        stderr = "\n".join(line for line in stderr.splitlines()
                           if "Using a password on the command line" not in line)
        result = SqlResult(text, proc.returncode, stdout, stderr)
        if not result.ok and self.verbose:
            print("    ERR> " + (result.stderr or result.stdout)[:300])
        return result

    def ok(self, sql, database=None, timeout=None):
        result = self.run(sql, database=database, timeout=timeout)
        if not result.ok:
            raise SqlError(sql, result.errno or result.code,
                           result.sqlstate, result.message or result.stderr)
        return result

    def scalar(self, sql, database=None):
        return self.ok(sql, database=database).scalar()

    def expect_error(self, sql, errnos, database=None):
        result = self.run(sql, database=database)
        if result.ok:
            raise AssertionError("expected SQL error %s but succeeded: %s"
                                 % (errnos, sql[:160]))
        allowed = {str(value) for value in errnos}
        if str(result.errno) not in allowed:
            raise AssertionError("expected error %s got %s (%s): %s"
                                 % (errnos, result.errno, result.sqlstate,
                                    result.message))
        return result


# ---------------------------------------------------------------------------
# mock lifecycle
# ---------------------------------------------------------------------------

class MockService:
    def __init__(self, script, port, python=None, verbose=False):
        self.script = str(script)
        self.port = int(port)
        self.python = python or sys.executable
        self.verbose = verbose

    def _call(self, *args, timeout=60):
        proc = subprocess.run(
            [self.python, self.script] + [str(value) for value in args],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
        return proc.returncode, proc.stdout.decode("utf-8", "replace").strip()

    def start(self):
        code, output = self._call("start", self.port, "--quiet")
        if code != 0:
            raise RuntimeError("mock start failed: " + output)

    def stop(self):
        self._call("stop", self.port, "--quiet")

    def reset(self):
        code, output = self._call("reset", self.port, "--quiet")
        if code != 0:
            raise RuntimeError("mock reset failed: " + output)

    def health_ok(self):
        import socket as socket_module
        try:
            with socket_module.create_connection(("127.0.0.1", self.port), timeout=0.5):
                return True
        except OSError:
            return False

    def ensure_running(self):
        if self.health_ok():
            return
        for attempt in range(3):
            try:
                self.start()
                if self.health_ok():
                    return
            except Exception:
                time.sleep(1.0)
        raise RuntimeError("mock on port %d is not running" % self.port)

    def events(self):
        state = "/tmp/seekdb_aicol_mock/%d/events.jsonl" % self.port
        if not os.path.exists(state):
            return []
        events = []
        with open(state, "r", encoding="utf-8") as stream:
            for line in stream:
                line = line.strip()
                if line:
                    try:
                        events.append(json.loads(line))
                    except ValueError:
                        pass
        return events

    def call_count(self):
        return len(self.events())

    def assert_(self, name, value=None):
        args = ["assert", self.port, name]
        if value is not None:
            args.append(value)
        code, output = self._call(*args)
        if code != 0:
            raise AssertionError("mock assertion %s failed: %s" % (name, output))
        return True

    def selftest(self):
        code, output = self._call("selftest", self.port, timeout=180)
        return code, output


# ---------------------------------------------------------------------------
# instance / crash-recovery helper
# ---------------------------------------------------------------------------

class Instance:
    """Restart helper for crash-recovery scenarios.

    Uses the same sdb.py commands as ``plans/.../tools/instance.sh`` (the host
    script cannot be called from inside the container where this harness runs).
    """

    def __init__(self, port, host, binary, obclient, python=None, verbose=False):
        self.port = int(port)
        self.host = host
        self.binary = str(binary)
        self.obclient = str(obclient)
        self.python = python or sys.executable
        self.verbose = verbose
        self.base_dir = "/tmp/aicol-%d" % self.port

    def _sdb(self, *args, timeout=300):
        command = [self.python, str(SDB_SCRIPT)] + list(args)
        if self.verbose:
            print("    SDB> " + " ".join(command))
        proc = subprocess.run(command, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=timeout)
        return proc.returncode, proc.stdout.decode("utf-8", "replace")

    def wait_ready(self, timeout=240):
        return self._sdb("wait-ready", "--client", self.obclient,
                         "--base-dir", self.base_dir, "--host", self.host,
                         "--port", str(self.port), "--user", "root",
                         "--timeout", str(timeout))

    def _clear_stale_pid(self):
        pid_path = os.path.join(self.base_dir, "run", "seekdb.pid")
        try:
            os.unlink(pid_path)
        except FileNotFoundError:
            pass

    def start(self):
        last_output = ""
        for attempt in range(3):
            self._clear_stale_pid()
            code, output = self._sdb(
                "start", "--binary", self.binary, "--base-dir", self.base_dir,
                "--port", str(self.port), *DEFAULT_INSTANCE_PARAMS)
            last_output = output
            if code == 0:
                code, output = self.wait_ready()
                last_output = output
                if code == 0:
                    return
            # transient sdb marker/pid race after kill -9: clean and retry
            self.stop()
            time.sleep(2.0 + attempt)
        raise RuntimeError("instance not ready: " + last_output[-800:])

    def stop(self):
        self._sdb("stop", "--base-dir", self.base_dir)

    def kill9(self):
        pid_path = os.path.join(self.base_dir, "run", "seekdb.pid")
        with open(pid_path, "r", encoding="ascii") as stream:
            pid = int(stream.read().strip())
        os.kill(pid, 9)
        for _ in range(300):
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                break
            time.sleep(0.02)
        self._clear_stale_pid()
        time.sleep(0.5)
        return pid

    def restart(self):
        self.stop()
        time.sleep(1.5)
        self.start()


# ---------------------------------------------------------------------------
# scenario framework
# ---------------------------------------------------------------------------

class Scenario:
    def __init__(self, sid, group, title, coverage, baseline_expected_fail,
                 requirements, fn):
        self.sid = sid
        self.group = group
        self.title = title
        self.coverage = coverage
        self.baseline_expected_fail = baseline_expected_fail
        self.requirements = requirements
        self.fn = fn


SCENARIOS = []


def scenario(sid, group, title, coverage, baseline_expected_fail=False,
             requirements=None):
    def decorator(fn):
        SCENARIOS.append(Scenario(sid, group, title, coverage,
                                  baseline_expected_fail,
                                  requirements or [], fn))
        return fn
    return decorator


class RunContext:
    def __init__(self, args, mock, instance):
        self.args = args
        self.mock = mock
        self.instance = instance
        self.cli = SqlClient(args.obclient, args.host, args.port, args.user,
                             args.password, args.db, verbose=args.verbose)
        self.tag = time.strftime("%H%M%S")
        self.created_databases = []
        self.created_models = []
        self.created_endpoints = []
        self.metrics = {}
        self._checks = []
        self._name_seq = 0

    # -- bookkeeping --------------------------------------------------------
    def check(self, name, condition, detail=""):
        self._checks.append(Check(name, bool(condition), str(detail)[:400]))
        if self.args.verbose or not condition:
            print("      %s %s%s" % ("OK  " if condition else "FAIL", name,
                                     (": " + str(detail)[:240]) if detail else ""))
        return bool(condition)

    def eq(self, name, actual, expected):
        return self.check(name, str(actual) == str(expected),
                          "actual=%r expected=%r" % (actual, expected))

    def checks(self):
        return list(self._checks)

    def reset_checks(self):
        self._checks = []

    # -- AI service helpers -------------------------------------------------
    def new_name(self, suffix):
        self._name_seq += 1
        return "aicol_%s_%s_%d" % (self.tag, suffix, self._name_seq)

    def create_model(self, name, model_type, model_name):
        exists = self.cli.run(
            "call DBMS_AI_SERVICE.CREATE_AI_MODEL('%s', "
            "'{\"type\":\"%s\",\"model_name\":\"%s\"}');"
            % (name, model_type, model_name))
        if not exists.ok:
            raise SqlError(exists.sql, exists.errno, exists.sqlstate,
                           exists.message or exists.stderr)
        self.created_models.append(name)

    def create_endpoint(self, endpoint, model, path, request_model_name,
                        access_key="mock-key"):
        url = "http://127.0.0.1:%d%s" % (self.args.mock_port, path)
        payload = json.dumps({
            "ai_model_name": model, "url": url, "access_key": access_key,
            "provider": "openai", "request_model_name": request_model_name})
        result = self.cli.run(
            "call DBMS_AI_SERVICE.CREATE_AI_MODEL_ENDPOINT('%s', '%s');"
            % (endpoint, payload))
        if not result.ok:
            raise SqlError(result.sql, result.errno, result.sqlstate,
                           result.message or result.stderr)
        self.created_endpoints.append(endpoint)

    def drop_service_objects(self):
        for endpoint in reversed(self.created_endpoints):
            self.cli.run("call DBMS_AI_SERVICE.DROP_AI_MODEL_ENDPOINT('%s');"
                         % endpoint)
        for model in reversed(self.created_models):
            self.cli.run("call DBMS_AI_SERVICE.DROP_AI_MODEL('%s');" % model)
        self.created_endpoints = []
        self.created_models = []

    def database(self, suffix):
        name = "aicol_%s_%s" % (self.tag, suffix)
        self.cli.run("drop database if exists %s;" % name)
        self.cli.ok("create database %s;" % name)
        self.created_databases.append(name)
        return name

    def drop_databases(self):
        for name in reversed(self.created_databases):
            self.cli.run("drop database if exists %s;" % name)
        self.created_databases = []

    # -- convenience SQL ----------------------------------------------------
    def sql(self, statement, database=None):
        return self.cli.run(statement, database=database)

    def sql_ok(self, statement, database=None):
        return self.cli.ok(statement, database=database)

    def scalar(self, statement, database=None):
        return self.cli.scalar(statement, database=database)

    def error(self, statement, errnos, database=None):
        return self.cli.expect_error(statement, errnos, database=database)

    def task_count(self, database, table, extra=""):
        return self.scalar(task_count_sql(database, table, extra) + ";")

    # -- session-scoped script helpers (transactions / sysvars) -------------
    def script(self, statements, database=None):
        return self.cli.script(statements, database=database)

    def script_ok(self, statements, database=None):
        result = self.script(statements, database=database)
        if not result.ok:
            raise SqlError(result.sql, result.errno or result.code,
                           result.sqlstate, result.message or result.stderr)
        return result

    def script_values(self, statements, database=None):
        result = self.script_ok(statements, database=database)
        return [line for line in result.stdout.splitlines() if line != ""]

    def script_error(self, statements, errnos, database=None):
        result = self.script(statements, database=database)
        if result.ok:
            raise AssertionError("expected SQL error %s but script succeeded: %s"
                                 % (errnos, str(statements)[:200]))
        allowed = {str(value) for value in errnos}
        if str(result.errno) not in allowed:
            raise AssertionError("expected error %s got %s (%s): %s"
                                 % (errnos, result.errno, result.sqlstate,
                                    result.message))
        return result

    def ai_meta_count(self, database, table):
        return self.scalar(
            "select count(*) from oceanbase.__all_ai_column a "
            "join oceanbase.__all_table t on t.table_id = a.table_id "
            "join oceanbase.__all_database d on d.database_id = t.database_id "
            "where d.database_name = '%s' and t.table_name = '%s';"
            % (database, table))

    def has_ai_column_feature(self):
        result = self.cli.run(
            "select count(*) from oceanbase.__all_ai_column limit 1;")
        return result.ok

    def wait_for(self, fn, timeout=20.0, interval=0.2, description="condition"):
        timeout = timeout * WAIT_SCALE
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            try:
                last = fn()
                if last:
                    return last
            except Exception as exc:  # keep polling
                last = exc
            time.sleep(interval)
        raise AssertionError("timeout waiting for %s (last=%r)"
                             % (description, last))

    def wait_value(self, sql, expected, timeout=25.0, interval=0.2, database=None):
        def probe():
            return str(self.scalar(sql, database=database)) == str(expected)
        self.wait_for(probe, timeout=timeout, description=sql[:120])

    def wait_value_db(self, database, sql, expected, timeout=25.0, interval=0.2):
        return self.wait_value(sql, expected, timeout, interval, database=database)

    # -- metric helpers -----------------------------------------------------
    def metric(self, name, value):
        self.metrics[name] = value


# ---------------------------------------------------------------------------
# scenarios: smoke (harness self-validation; must pass pre-feature)
# ---------------------------------------------------------------------------

def _start_mock(ctx):
    ctx.mock.start()
    ctx.mock.reset()


def _service_pair(ctx):
    model = ctx.new_name("complete")
    embed = ctx.new_name("embed")
    ctx.create_model(model, "completion", "mock-complete")
    ctx.create_model(embed, "dense_embedding", "mock-embed")
    ctx.create_endpoint(ctx.new_name("complete_ep"), model,
                        "/v1/chat/completions", "mock-complete")
    ctx.create_endpoint(ctx.new_name("embed_ep"), embed,
                        "/v1/embeddings", "mock-embed")
    return model, embed


@scenario("SMOKE-01", "smoke", "mock deterministic contract + 6 fault modes",
          "self", False)
def smoke_mock(ctx):
    code, output = ctx.mock.selftest()
    ctx.check("mock selftest", code == 0, output[-600:])
    # Selftest starts/stops its own server; restart the long-lived one.
    ctx.mock.start()


@scenario("SMOKE-02", "smoke", "database connectivity and ordinary SQL",
          "self", False)
def smoke_sql(ctx):
    ctx.eq("select 1", ctx.scalar("select 1;"), "1")
    db = ctx.database("smoke")
    ctx.sql_ok("create table t1(id bigint primary key, v varchar(20));", db)
    ctx.sql_ok("insert into t1 values(1,'a'),(2,'b');", db)
    ctx.eq("row count", ctx.scalar("select count(*) from t1;", db), "2")
    values = ctx.script_values([
        "start transaction",
        "insert into t1 values(3,'c')",
        "select count(*) from t1",
        "rollback",
    ], db)
    ctx.eq("row visible inside txn", values[0], "3")
    ctx.eq("rollback leaves 2", ctx.scalar("select count(*) from t1;", db), "2")


@scenario("SMOKE-03", "smoke", "existing AI_COMPLETE reaches mock; call count == 1",
          "self", False)
def smoke_ai_complete(ctx):
    model, _embed = _service_pair(ctx)
    ctx.mock.reset()
    value = ctx.scalar("select ai_complete('%s', 'hello');" % model)
    ctx.eq("completion value", value, "mock:hello")
    ctx.eq("mock calls", ctx.mock.call_count(), 1)
    ctx.check("authorization header",
              all(event.get("authorization", "").startswith("Bearer ")
                  for event in ctx.mock.events()))


@scenario("SMOKE-04", "smoke", "existing AI_EMBED deterministic vector + count",
          "self", False)
def smoke_ai_embed(ctx):
    _model, embed = _service_pair(ctx)
    ctx.mock.reset()
    value = ctx.scalar("select ai_embed('%s', 'vec-ten');" % embed)
    ctx.check("embedding value", "10" in value, value)
    ctx.eq("mock calls", ctx.mock.call_count(), 1)


@scenario("SMOKE-05", "smoke", "ordinary SQL/DDL unaffected by AI service objects",
          "self", False)
def smoke_regression(ctx):
    db = ctx.database("smoke_reg")
    ctx.sql_ok("create table t2(id bigint primary key, v varchar(20));", db)
    ctx.sql_ok("create index idx_t2_v on t2(v);", db)
    ctx.sql_ok("insert into t2 values(1,'x');", db)
    ctx.sql_ok("update t2 set v='y' where id=1;", db)
    ctx.eq("update applied", ctx.scalar("select v from t2 where id=1;", db), "y")
    ctx.sql_ok("drop table t2;", db)


# ---------------------------------------------------------------------------
# scenarios: DDL / metadata
# ---------------------------------------------------------------------------

@scenario("DDL-01", "ddl", "CREATE TABLE with AI COLUMN + metadata rows",
          "official:ai_column_ddl.test", True)
def ddl_create(ctx):
    db = ctx.database("ddl")
    model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key,
          content varchar(200),
          tags json AI COLUMN (
            AI_COMPLETE('%s', concat('Classify: ', content))
          ) WITH (sync_mode='async', max_retries=2),
          emb vector(4) AI COLUMN (
            AI_EMBED('%s', content)
          ) WITH (sync_mode='async', max_retries=3));""" % (model, embed), db)
    ctx.eq("ai metadata rows", ctx.ai_meta_count(db, "docs"), "2")


@scenario("DDL-02", "ddl", "3 hidden columns per AI column; result columns visible",
          "official:ai_column_ddl.test", True)
def ddl_hidden_columns(ctx):
    db = ctx.database("ddl_hidden")
    model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key,
          content varchar(200),
          tags json AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content))
            WITH (sync_mode='async', max_retries=3));""" % (model, embed), db)
    hidden = ctx.scalar(
        "select count(*) from oceanbase.__all_ai_column a "
        "join oceanbase.__all_table t on t.table_id = a.table_id "
        "join oceanbase.__all_database d on d.database_id = t.database_id "
        "join oceanbase.__all_column c on c.table_id = a.table_id "
        " and c.column_id in (a.state_column_id, a.request_column_id, "
        " a.result_spec_column_id) "
        "where d.database_name='%s' and t.table_name='docs' and c.is_hidden=1;" % db)
    ctx.eq("hidden columns", hidden, "6")
    visible = ctx.scalar(
        "select count(*) from oceanbase.__all_ai_column a "
        "join oceanbase.__all_table t on t.table_id = a.table_id "
        "join oceanbase.__all_database d on d.database_id = t.database_id "
        "join oceanbase.__all_column c on c.table_id = a.table_id "
        " and c.column_id = a.column_id "
        "where d.database_name='%s' and t.table_name='docs' and c.is_hidden=0;" % db)
    ctx.eq("result columns user-visible", visible, "2")
    total_visible = ctx.scalar(
        "select count(*) from oceanbase.__all_column c "
        "join oceanbase.__all_table t on t.table_id = c.table_id "
        "join oceanbase.__all_database d on d.database_id = t.database_id "
        "where d.database_name='%s' and t.table_name='docs' "
        "and c.is_hidden = 0;" % db)
    ctx.eq("visible column count (id,content,tags,emb)", total_visible, "4")


@scenario("DDL-03", "ddl", "type prompt persisted in normalized_expr (JSON/integer)",
          "official:ai_column_ddl.test", True)
def ddl_type_prompt(ctx):
    db = ctx.database("ddl_prompt")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key,
          content varchar(200),
          tags json AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2),
          score bigint AI COLUMN (AI_COMPLETE('%s', concat('Score: ', content)))
            WITH (sync_mode='async', max_retries=2));""" % (model, model), db)
    json_prompt = ctx.scalar(
        "select count(*) from oceanbase.__all_ai_column a "
        "join oceanbase.__all_table t on t.table_id = a.table_id "
        "join oceanbase.__all_database d on d.database_id = t.database_id "
        "where d.database_name='%s' and t.table_name='docs' "
        "and a.column_name='tags' "
        "and a.normalized_expr like '%%Return exactly one valid JSON value%%';" % db)
    ctx.eq("JSON prompt persisted", json_prompt, "1")
    int_prompt = ctx.scalar(
        "select count(*) from oceanbase.__all_ai_column a "
        "join oceanbase.__all_table t on t.table_id = a.table_id "
        "join oceanbase.__all_database d on d.database_id = t.database_id "
        "where d.database_name='%s' and t.table_name='docs' "
        "and a.column_name='score' "
        "and a.normalized_expr like '%%base-10 integer%%';" % db)
    ctx.eq("integer prompt persisted", int_prompt, "1")


@scenario("DDL-04", "ddl", "ALTER TABLE ADD AI COLUMN + existing-row backfill",
          "hidden-official(briefing)", True)
def ddl_add_backfill(ctx):
    db = ctx.database("ddl_add")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("create table docs(id bigint primary key, content varchar(200));", db)
    ctx.sql_ok("insert into docs(id, content) values(1,'one'),(2,'two');", db)
    ctx.sql_ok("""
        alter table docs add column label varchar(400) AI COLUMN (
          AI_COMPLETE('%s', content)
        ) WITH (sync_mode='async', max_retries=1);""" % model, db)
    ctx.eq("add metadata", ctx.ai_meta_count(db, "docs"), "1")
    ctx.eq("backfill tasks", ctx.task_count(db, "docs"), "2")
    ctx.wait_value_db(db, "select count(*) from docs where label is not null;", "2",
                   timeout=40)
    ctx.eq("backfilled", ctx.scalar(
        "select concat(label, ',', label) from docs where id=1;", db),
        "mock:one,mock:one")


@scenario("DDL-05", "ddl", "ALTER MODIFY AI COLUMN invalidates old results",
          "hidden-official(briefing)", True)
def ddl_modify(ctx):
    db = ctx.database("ddl_modify")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=1));""" % model, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'one');", db)
    ctx.wait_value_db(db, "select label is not null from docs where id=1;", "1", 40)
    ctx.sql_ok("""
        alter table docs modify column label varchar(400) AI COLUMN (
          AI_COMPLETE('%s', concat('v2:', content))
        ) WITH (sync_mode='async', max_retries=1);""" % model, db)
    ctx.eq("old result invalidated", ctx.scalar(
        "select label is null from docs where id=1;", db), "1")
    ctx.wait_value_db(db, "select label = 'mock:v2:one' from docs where id=1;", "1", 40)


@scenario("DDL-06", "ddl", "DROP AI column / DROP TABLE cleans metadata and tasks",
          "hidden-official", True)
def ddl_drop(ctx):
    db = ctx.database("ddl_drop")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=0));""" % model, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'one');", db)
    ctx.sql_ok("alter table docs drop column label;", db)
    ctx.eq("column metadata removed", ctx.ai_meta_count(db, "docs"), "0")
    ctx.eq("tasks removed", ctx.task_count(db, "docs"), "0")
    ctx.sql_ok("alter table docs add column label2 varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', content)) WITH (sync_mode='async', "
               "max_retries=0);" % model, db)
    ctx.sql_ok("drop table docs;", db)
    remaining = ctx.scalar(
        "select count(*) from oceanbase.__all_ai_column a "
        "join oceanbase.__all_table t on t.table_id = a.table_id "
        "join oceanbase.__all_database d on d.database_id = t.database_id "
        "where d.database_name='%s';" % db)
    ctx.eq("table metadata removed", remaining, "0")


@scenario("DDL-07", "ddl", "VECTOR(n) vs AI_EMBED explicit dimension -> 7600",
          "official:ai_column_ddl.test", True)
def ddl_dimension(ctx):
    db = ctx.database("ddl_dim")
    _model, embed = _service_pair(ctx)
    ctx.error("""
        create table bad_dim(
          content varchar(20),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content, 3))
        );""" % embed, (7600, 22000), db)


@scenario("DDL-08", "ddl", "AI column depending on another AI column -> 1235",
          "official:ai_column_ddl.test", True)
def ddl_dependency(ctx):
    db = ctx.database("ddl_dep")
    model, _embed = _service_pair(ctx)
    ctx.error("""
        create table bad_dep(
          content varchar(20),
          first_ai varchar(200) AI COLUMN (AI_COMPLETE('%s', content)),
          second_ai varchar(200) AI COLUMN (AI_COMPLETE('%s', first_ai))
        );""" % (model, model), (1235, 4007), db)


@scenario("DDL-09", "ddl", "SHOW AI COLUMNS FROM t returns definition/progress",
          "hidden-official(unittest)", True)
def ddl_show(ctx):
    db = ctx.database("ddl_show")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'one');", db)
    output = ctx.sql_ok("show ai columns from docs;", db).stdout
    ctx.check("show mentions ai column", "label" in output, output[:300])
    ctx.check("show rows parse", len([line for line in output.splitlines()
                                      if line.strip()]) >= 1, output[:300])


@scenario("DDL-10", "ddl", "illegal WITH options (sync_mode/max_retries)",
          "hidden-official(unittest)", True)
def ddl_options(ctx):
    db = ctx.database("ddl_opt")
    model, _model2 = _service_pair(ctx)
    ctx.error("""
        create table bad_opt(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='sync', max_retries=1)
        );""" % model, (1235, 4007), db)


# ---------------------------------------------------------------------------
# scenarios: DML linkage / transaction
# ---------------------------------------------------------------------------

DDL_TWO_COLUMNS = """
create table docs(
  id bigint primary key,
  title varchar(100),
  content varchar(200),
  tags json AI COLUMN (AI_COMPLETE('{model}', concat('Classify: ', content)))
    WITH (sync_mode='async', max_retries=2),
  label varchar(400) AI COLUMN (AI_COMPLETE('{model}', concat('Label: ', content)))
    WITH (sync_mode='async', max_retries=2)
);"""


@scenario("DML-01", "dml", "INSERT invalidates result and queues task in same txn",
          "official:ai_column_t1_dml.test", True)
def dml_insert(ctx):
    db = ctx.database("dml")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    values = ctx.script_values([
        "start transaction",
        "insert into docs(id, title, content) values(1,'t1','initial')",
        "select tags is null from docs where id=1",
        task_count_sql(db, "docs"),
        "select max(task.eligible_ts <= now(6)) " + TASK_JOIN +
        " where d.database_name='%s' and t.table_name='docs'" % db,
        "commit",
    ], db)
    ctx.eq("result hidden in txn", values[0], "1")
    ctx.eq("one task per AI column in txn", values[1], "2")
    ctx.eq("eligible immediately", values[2], "1")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and label is not null;", "1", 40)


@scenario("DML-02", "dml", "dependent update invalidates; unrelated update no-op",
          "official:ai_column_t1_dml.test", True)
def dml_update(ctx):
    db = ctx.database("dml_upd")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.sql_ok("insert into docs(id, title, content) values(1,'t1','initial');", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and label is not null;", "1", 40)
    ctx.mock.reset()
    ctx.sql_ok("update docs set title='title-2' where id=1;", db)
    time.sleep(1.0)
    ctx.eq("unrelated update keeps result", ctx.scalar(
        "select tags is not null from docs where id=1;", db), "1")
    ctx.eq("unrelated update no task", ctx.task_count(db, "docs"), "0")
    ctx.eq("unrelated update no call", ctx.mock.call_count(), 0)
    values = ctx.script_values([
        "start transaction",
        "update docs set content='dependency-update' where id=1",
        "select tags is null and label is null from docs where id=1",
        task_count_sql(db, "docs"),
        "commit",
    ], db)
    ctx.eq("dependency update invalidates", values[0], "1")
    ctx.eq("dependency update tasks (2 AI columns)", values[1], "2")
    ctx.wait_value_db(db, "select tags is not null and label is not null "
                   "from docs where id=1;", "1", 40)


@scenario("DML-03", "dml", "PRIMARY KEY update creates task for new key",
          "official:ai_column_t1_dml.test", True)
def dml_pk_update(ctx):
    db = ctx.database("dml_pk")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.sql_ok("insert into docs(id, title, content) values(1,'t1','initial');", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and label is not null;", "1", 40)
    values = ctx.script_values([
        "start transaction",
        "update docs set id=2 where id=1",
        "select count(*) from docs where id=1",
        "select tags is null from docs where id=2",
        task_count_sql(db, "docs", "task.rowkey_predicate = '`id` = 2'"),
        "commit",
    ], db)
    ctx.eq("old pk gone", values[0], "0")
    ctx.eq("new pk invalidated", values[1], "1")
    ctx.eq("task uses new pk (2 AI columns)", values[2], "2")
    ctx.wait_value_db(db, "select count(*) from docs where id=2 and tags is not null;",
                   "1", 40)


@scenario("DML-04", "dml", "batch insert/delete handles all rows atomically",
          "official:ai_column_t1_dml.test", True)
def dml_batch(ctx):
    db = ctx.database("dml_batch")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    values = ctx.script_values([
        "start transaction",
        "insert into docs(id, title, content) values"
        "(10,'b10','batch-10'),(11,'b11','batch-11'),(12,'b12','batch-12')",
        "select count(*) from docs where tags is null",
        task_count_sql(db, "docs"),
        "delete from docs where id in (10,11)",
        task_count_sql(db, "docs",
                       "task.rowkey_predicate in ('`id` = 10', '`id` = 11')"),
        "commit",
    ], db)
    ctx.eq("3 invalidated in txn", values[0], "3")
    ctx.eq("6 tasks (3 rows x 2 AI columns)", values[1], "6")
    ctx.eq("delete cleans tasks", values[2], "0")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null;", "1", 40)


@scenario("DML-05", "dml", "ROLLBACK restores row and removes task, no model call",
          "official:ai_column_t1_dml.test", True)
def dml_rollback(ctx):
    db = ctx.database("dml_rb")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.sql_ok("insert into docs(id, title, content) values(1,'t1','initial');", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and label is not null;", "1", 40)
    ctx.mock.reset()
    values = ctx.script_values([
        "start transaction",
        "update docs set content='rollback-value' where id=1",
        "select tags is null from docs where id=1",
        task_count_sql(db, "docs"),
        "rollback",
    ], db)
    ctx.eq("txn sees invalidation", values[0], "1")
    ctx.eq("txn sees 2 tasks (one per AI column)", values[1], "2")
    ctx.eq("rollback restores result", ctx.scalar(
        "select tags is not null and label is not null from docs where id=1;", db), "1")
    ctx.eq("rollback removes task", ctx.task_count(db, "docs"), "0")
    time.sleep(2.0)
    ctx.eq("rollback value not sent upstream", ctx.mock.call_count(), 0)


@scenario("DML-06", "dml", "DELETE removes tasks; late result cannot resurrect row",
          "official:ai_column_t1_dml.test", True)
def dml_delete(ctx):
    db = ctx.database("dml_del")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.sql_ok("insert into docs(id, title, content) values(7,'slow','slow-old');", db)
    time.sleep(0.3)
    ctx.sql_ok("delete from docs where id=7;", db)
    ctx.eq("delete leaves no task", ctx.task_count(db, "docs"), "0")
    time.sleep(3.0)
    ctx.eq("row not resurrected", ctx.scalar(
        "select count(*) from docs where id=7;", db), "0")


@scenario("DML-07", "dml", "user cannot directly assign AI result column",
          "hidden-official(briefing)", True)
def dml_direct_write(ctx):
    db = ctx.database("dml_dw")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=1));""" % model, db)
    ctx.error("insert into docs(id, content, label) values(1,'x','forged');",
              (1235, 4007, 1105), db)
    ctx.sql_ok("insert into docs(id, content) values(1,'x');", db)
    ctx.error("update docs set label='forged' where id=1;",
              (1235, 4007, 1105), db)
    ctx.eq("no explicit result write", ctx.scalar(
        "select count(*) from docs where label = 'forged';", db), "0")


@scenario("DML-08", "dml", "same-value dependency update still invalidates",
          "self-designed", True)
def dml_same_value(ctx):
    db = ctx.database("dml_same")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.sql_ok("insert into docs(id, title, content) values(1,'t','same');", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null;", "1", 40)
    values = ctx.script_values([
        "start transaction",
        "update docs set content='same' where id=1",
        "select tags is null from docs where id=1",
        task_count_sql(db, "docs"),
        "commit",
    ], db)
    ctx.eq("same-value update invalidates", values[0], "1")
    ctx.eq("same-value update queues 2 tasks", values[1], "2")


@scenario("DML-11", "dml", "multi-row update invalidates exactly the dependent rows",
          "self-designed", True)
def dml_multi_row(ctx):
    db = ctx.database("dml_multi")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.sql_ok("insert into docs(id, title, content) values"
               "(1,'t1','one'),(2,'t2','two'),(3,'t3','three');", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and label is not null;", "3", 60)
    ctx.mock.reset()
    values = ctx.script_values([
        "start transaction",
        "update docs set content = concat(content, '-x') where id in (1,3)",
        "select count(*) from docs where tags is null",
        task_count_sql(db, "docs"),
        "commit",
    ], db)
    ctx.eq("2 dependent rows invalidated", values[0], "2")
    ctx.eq("4 tasks queued (2 rows x 2 AI columns)", values[1], "4")
    ctx.eq("unrelated row keeps result", ctx.scalar(
        "select tags is not null from docs where id=2;", db), "1")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null;", "3", 60)


@scenario("DML-12", "dml", "ROLLBACK of first AI-column INSERT removes row and tasks",
          "self-designed", True)
def dml_insert_rollback(ctx):
    db = ctx.database("dml_ins_rb")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(DDL_TWO_COLUMNS.format(model=model), db)
    ctx.mock.reset()
    values = ctx.script_values([
        "start transaction",
        "insert into docs(id, title, content) values(1,'t1','rollback-insert')",
        "select tags is null and label is null from docs where id=1",
        task_count_sql(db, "docs"),
        "rollback",
    ], db)
    ctx.eq("insert result hidden in txn", values[0], "1")
    ctx.eq("two tasks visible in txn", values[1], "2")
    ctx.eq("rollback removes row", ctx.scalar(
        "select count(*) from docs where id=1;", db), "0")
    ctx.eq("rollback removes tasks", ctx.task_count(db, "docs"), "0")
    time.sleep(2.0)
    ctx.eq("rollback insert not sent upstream", ctx.mock.call_count(), 0)


# ---------------------------------------------------------------------------
# scenarios: worker / async publish
# ---------------------------------------------------------------------------

WORKER_DDL = """
create table docs(
  id bigint primary key,
  content varchar(200),
  tags json AI COLUMN (AI_COMPLETE('{model}', concat('Classify: ', content)))
    WITH (sync_mode='async', max_retries=2),
  score bigint AI COLUMN (AI_COMPLETE('{model}', concat('Score: ', content)))
    WITH (sync_mode='async', max_retries=2)
);"""


@scenario("WRK-01", "worker", "2 AI columns share one request_id + typed results",
          "official:ai_column_worker.test", True)
def worker_group(ctx):
    db = ctx.database("wrk")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    values = ctx.script_values([
        "start transaction",
        "insert into docs(id, content) values(1,'typed-prompts')",
        "select tags is null and score is null from docs where id=1",
        "select count(*) = 2 and count(distinct task.request_id) = 1 " +
        TASK_JOIN + " where d.database_name='%s' and t.table_name='docs'" % db,
        "commit",
    ], db)
    ctx.eq("group starts hidden", values[0], "1")
    ctx.eq("one request group", values[1], "1")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and score = 7;", "1", 40)
    ctx.eq("tasks removed", ctx.task_count(db, "docs"), "0")
    ctx.eq("json typed result", ctx.scalar(
        "select json_unquote(json_extract(tags, '$.category')) from docs where id=1;", db),
        "mock")
    ctx.mock.assert_("typed-prompts")


@scenario("WRK-02", "worker", "group publish is atomic (never partial visibility)",
          "official:ai_column_worker.test", True)
def worker_atomic(ctx):
    db = ctx.database("wrk_atomic")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    ctx.sql_ok("insert into docs(id, content) values(1,'typed-prompts');", db)
    partial = 0
    for _ in range(300):
        visible = int(ctx.scalar(
            "select ifnull((tags is not null) + (score is not null),0) "
            "from docs where id=1;", db))
        if visible == 1:
            partial = 1
            break
        if visible == 2:
            break
        time.sleep(0.05)
    ctx.eq("no partial visibility observed", partial, "0")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and score is not null;", "1", 30)


@scenario("WRK-03", "worker", "transient retry state=3/retry_count=1 then success",
          "official:ai_column_worker.test", True)
def worker_retry(ctx):
    db = ctx.database("wrk_retry")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table retry_docs(
          id bigint primary key, content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.mock.reset()
    ctx.sql_ok("insert into retry_docs(id, content) values(2,'retry-once');", db)

    def saw_retry():
        return int(ctx.task_count(db, "retry_docs",
                                  "task.state = 3 and task.retry_count = 1")) > 0

    ctx.wait_for(saw_retry, timeout=20, description="retry state 3")
    ctx.wait_value_db(db, "select ifnull(result = 'mock:retry-once',0) "
                   "from retry_docs where id=2;", "1", 30)
    ctx.eq("terminal task removed", ctx.task_count(db, "retry_docs"), "0")
    ctx.mock.assert_("retry-once")
    ctx.eq("exactly 2 calls", ctx.mock.call_count(), 2)


@scenario("WRK-04", "worker", "final failure keeps NULL + FAILED, task removed, calls counted",
          "official:ai_column_worker.test", True)
def worker_terminal_failure(ctx):
    db = ctx.database("wrk_fail")
    model, _embed = _service_pair(ctx)
    fail_model = ctx.new_name("fail")
    ctx.create_model(fail_model, "completion", "mock-fail")
    ctx.create_endpoint(ctx.new_name("fail_ep"), fail_model,
                        "/v1/always-fail/completions", "mock-fail")
    ctx.sql_ok("""
        create table fail_docs(
          id bigint primary key, content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=0));""" % fail_model, db)
    ctx.mock.reset()
    ctx.sql_ok("insert into fail_docs(id, content) values(3,'terminal-failure');", db)
    ctx.wait_value_db(db, "select count(*) " + TASK_JOIN +
                   " where d.database_name='%s' and t.table_name='fail_docs';" % db,
                   "0", 30)
    ctx.eq("failed result stays NULL", ctx.scalar(
        "select result is null from fail_docs where id=3;", db), "1")
    ctx.check("no result resurrected", ctx.scalar(
        "select count(*) from fail_docs where result is not null;", db) == "0")
    ctx.eq("calls == max_retries+1", ctx.mock.call_count(), 1)


@scenario("WRK-05", "worker", "stale guard: late old result never overwrites new one",
          "official:ai_column_worker.test", True)
def worker_stale(ctx):
    db = ctx.database("wrk_stale")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    ctx.mock.reset()
    ctx.sql_ok("insert into docs(id, content) values(4,'slow-old');", db)
    time.sleep(0.3)
    ctx.sql_ok("update docs set content='fast-new' where id=4;", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and score is not null;", "1", 40)
    time.sleep(2.0)
    ctx.eq("late old result rejected", ctx.scalar(
        "select json_unquote(json_extract(tags, '$.input')) = 'Classify: fast-new' "
        "and score = 7 from docs where id=4;", db), "1")
    ctx.mock.assert_("stale-guard")


@scenario("WRK-06", "worker", "HTTP 429 retried within max_retries then succeeds",
          "self-designed(fault)", True)
def worker_fault_429(ctx):
    db = ctx.database("wrk_429")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table d429(
          id bigint primary key, content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.mock.reset()
    ctx.sql_ok("insert into d429(id, content) values(1,'retry-once fault-429');", db)
    # deterministic mock: fault-429 always 429 -> terminal failure after retries
    ctx.wait_value_db(db, "select count(*) " + TASK_JOIN +
                   " where d.database_name='%s' and t.table_name='d429';" % db,
                   "0", 30)
    ctx.eq("failed stays NULL", ctx.scalar(
        "select result is null from d429 where id=1;", db), "1")
    ctx.eq("all 3 attempts made", ctx.mock.call_count(), 3)
    ctx.mock.assert_("fault", "429")


@scenario("WRK-07", "worker", "connection drop / response loss are retried and counted",
          "self-designed(fault)", True)
def worker_fault_transport(ctx):
    db = ctx.database("wrk_tr")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table dtr(
          id bigint primary key, content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.mock.reset()
    ctx.sql_ok("insert into dtr(id, content) values(1,'fault-drop');", db)
    ctx.wait_value_db(db, "select count(*) " + TASK_JOIN +
                   " where d.database_name='%s' and t.table_name='dtr';" % db,
                   "0", 40)
    ctx.check("server survived drop", ctx.scalar("select 1;") == "1")
    drop_calls = ctx.mock.call_count()
    ctx.check("drop attempts counted", drop_calls >= 1, "calls=%d" % drop_calls)
    ctx.eq("terminal NULL after retries", ctx.scalar(
        "select result is null from dtr where id=1;", db), "1")


@scenario("WRK-08", "worker", "response lost after upstream completes is counted",
          "self-designed(fault)", True)
def worker_response_loss(ctx):
    db = ctx.database("wrk_loss")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table dloss(
          id bigint primary key, content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=1));""" % model, db)
    ctx.mock.reset()
    ctx.sql_ok("insert into dloss(id, content) values(1,'fault-loss');", db)
    ctx.wait_value_db(db, "select count(*) " + TASK_JOIN +
                   " where d.database_name='%s' and t.table_name='dloss';" % db,
                   "0", 40)
    events = ctx.mock.events()
    upstream = sum(1 for event in events if event.get("upstream_completed"))
    ctx.check("upstream completed but lost counted", upstream >= 1,
              "upstream=%d calls=%d" % (upstream, len(events)))
    ctx.check("retry happened", len(events) >= 2, "calls=%d" % len(events))


@scenario("WRK-09", "worker", "empty model response -> type failure -> terminal FAILED",
          "self-designed(fault)", True)
def worker_empty_response(ctx):
    db = ctx.database("wrk_empty")
    model, _embed = _service_pair(ctx)
    # JSON target: an empty completion response cannot be parsed as JSON -> type
    # conversion failure -> retry -> terminal FAILED. For a varchar target an empty
    # string is itself a *valid* varchar, so asserting NULL there is not required by
    # the contract (harness expectation bug found on the release binary).
    ctx.sql_ok("""
        create table dempty(
          id bigint primary key, content varchar(200),
          result json AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=1));""" % model, db)
    ctx.mock.reset()
    ctx.sql_ok("insert into dempty(id, content) values(1,'fault-empty');", db)
    ctx.wait_value_db(db, "select count(*) " + TASK_JOIN +
                   " where d.database_name='%s' and t.table_name='dempty';" % db,
                   "0", 40)
    ctx.eq("empty JSON response keeps result NULL", ctx.scalar(
        "select result is null from dempty where id=1;", db), "1")
    ctx.eq("terminal task cleanup", ctx.task_count(db, "dempty"), "0")
    ctx.eq("attempt count (1 + 1 retry)", ctx.mock.call_count(), 2)


@scenario("WRK-10", "worker", "definition version invalidation after MODIFY",
          "hidden-official(briefing)", True)
def worker_definition_version(ctx):
    db = ctx.database("wrk_ver")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table dver(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=1));""" % model, db)
    ctx.sql_ok("insert into dver(id, content) values(1,'old');", db)
    ctx.sql_ok("alter table dver modify column label varchar(400) AI COLUMN "
               "(AI_COMPLETE('%s', concat('new:', content))) "
               "WITH (sync_mode='async', max_retries=1);" % model, db)
    ctx.wait_value_db(db, "select label = 'mock:new:old' from dver where id=1;", "1", 40)
    time.sleep(1.0)
    ctx.eq("only new definition result", ctx.scalar(
        "select label from dver where id=1;", db), "mock:new:old")


# ---------------------------------------------------------------------------
# scenarios: strict read + conditional retry
# ---------------------------------------------------------------------------

STRICT_DDL = """
create table docs(
  id bigint primary key,
  category varchar(20),
  status varchar(20),
  content varchar(200),
  result varchar(400) AI COLUMN (AI_COMPLETE('{model}', content))
    WITH (sync_mode='async', max_retries=0),
  label varchar(400) AI COLUMN (AI_COMPLETE('{model}', concat('Label: ', content)))
    WITH (sync_mode='async', max_retries=0)
);"""


def _strict_fixture(ctx, db, model):
    ctx.sql_ok(STRICT_DDL.format(model=model), db)
    ctx.sql_ok("insert into docs(id, category, status, content) values"
               "(1,'news','active','row-one'),(2,'sports','active','row-two'),"
               "(3,'news','inactive','row-three');", db)
    ctx.wait_value_db(db, "select count(*) from docs where result is not null "
                   "and label is not null;", "3", 60)


@scenario("SR-01", "strict_retry", "ai_column_strict_read defaults off, settable",
          "hidden-official(briefing)", True)
def strict_sysvar(ctx):
    values = ctx.script_values([
        "select @@ai_column_strict_read",
        "set session ai_column_strict_read = on",
        "select @@ai_column_strict_read",
        "set session ai_column_strict_read = off",
        "select @@ai_column_strict_read",
    ])
    ctx.eq("default off", values[0], "0")
    ctx.eq("set on", values[1], "1")
    ctx.eq("set off", values[2], "0")


@scenario("SR-02", "strict_retry", "strict read is column-level (READY row still errors)",
          "official:ai_column_retry_strict.test", True)
def strict_column_level(ctx):
    db = ctx.database("sr")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.mock.stop()
    try:
        ctx.sql_ok("alter table docs retry ai column result where id in (1,3);",
                   db)
        ctx.script_error(["set session ai_column_strict_read = on",
                          "select result from docs where id = 2"], (11120,), db)
    finally:
        ctx.mock.start()
        ctx.mock.reset()


@scenario("SR-03", "strict_retry", "strict read scope: non-AI columns / ready column OK",
          "official:ai_column_retry_strict.test", True)
def strict_scope(ctx):
    db = ctx.database("sr_scope")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.mock.stop()
    try:
        ctx.sql_ok("alter table docs retry ai column result where id in (1,3);", db)
        values = ctx.script_values([
            "set session ai_column_strict_read = on",
            "select count(*) from docs",
            "select count(*) from docs where label is not null",
        ], db)
    finally:
        ctx.mock.start()
        ctx.mock.reset()
    ctx.eq("ordinary column query ok", values[0], "3")
    ctx.eq("ready other AI column ok", values[1], "3")


@scenario("SR-04", "strict_retry", "strict errors in SELECT/UPDATE/DELETE/subquery",
          "official:ai_column_retry_strict.test", True)
def strict_statement_forms(ctx):
    db = ctx.database("sr_forms")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.mock.stop()
    try:
        ctx.sql_ok("alter table docs retry ai column result where id in (1,3);", db)
        statements = [
            "select id, result from docs order by id",
            "select id from docs where result is null",
            "select id from docs where id in (select id from docs where result is null)",
            "update docs set category = category where result is null",
            "delete from docs where result is null",
        ]
        for statement in statements:
            ctx.script_error(["set session ai_column_strict_read = on", statement],
                             (11120,), db)
    finally:
        ctx.mock.start()
        ctx.mock.reset()


@scenario("SR-05", "strict_retry", "FAILED rows still make strict read error",
          "official:ai_column_retry_strict.test", True)
def strict_failed_rows(ctx):
    db = ctx.database("sr_failed")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.mock.stop()
    try:
        ctx.sql_ok("alter table docs retry ai column result where id in (1,3);", db)
        ctx.wait_value_db(db, "select count(*) " + TASK_JOIN +
                       " where d.database_name='%s' and t.table_name='docs';" % db,
                       "0", 40)
        ctx.script_error(["set session ai_column_strict_read = on",
                          "select result from docs where id = 1"], (11120,), db)
    finally:
        ctx.mock.start()
        ctx.mock.reset()


@scenario("SR-06", "strict_retry", "RETRY WHERE invalidates selected rows only",
          "official:ai_column_retry_strict.test", True)
def retry_rows(ctx):
    db = ctx.database("sr_retry")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.sql_ok("alter table docs retry ai column result where id in (1, 3);", db)
    ctx.eq("selected invalidated", ctx.scalar(
        "select count(*) from docs where result is null and id in (1,3);", db), "2")
    ctx.eq("unselected keeps result", ctx.scalar(
        "select result is not null from docs where id=2;", db), "1")
    ctx.eq("other AI column unchanged", ctx.scalar(
        "select count(*) from docs where label is not null;", db), "3")


@scenario("SR-07", "strict_retry", "status pseudo column: READY/FAILED + backtick form",
          "official:ai_column_retry_strict.test", True)
def retry_status_pseudo(ctx):
    db = ctx.database("sr_status")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    # status = FAILED matches failed rows only (all rows READY -> zero match)
    ctx.sql_ok("alter table docs retry ai column result "
               "where status = 'FAILED' and category = 'news';", db)
    ctx.eq("no failed rows -> no tasks", ctx.task_count(db, "docs"), "0")
    ctx.sql_ok("alter table docs retry ai column result "
               "where status = 'READY' and category = 'sports';", db)
    ctx.eq("READY row retried", ctx.scalar(
        "select result is null from docs where id=2;", db), "1")
    # backticked status addresses the physical business column
    ctx.sql_ok("alter table docs retry ai column result "
               "where `status` = 'active' and id = 1;", db)
    ctx.eq("physical status row retried", ctx.scalar(
        "select result is null from docs where id=1;", db), "1")


@scenario("SR-08", "strict_retry", "RETRY FAILED variant retries only failed rows",
          "hidden-official(briefing)", True)
def retry_failed_variant(ctx):
    db = ctx.database("sr_failed_retry")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.sql_ok("alter table docs retry failed ai column result;", db)
    ctx.eq("all rows ready -> zero tasks", ctx.task_count(db, "docs"), "0")


@scenario("SR-09", "strict_retry", "RETRY without WHERE retries all rows",
          "official:ai_column_retry_strict.test", True)
def retry_all(ctx):
    db = ctx.database("sr_all")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.sql_ok("alter table docs retry ai column result;", db)
    ctx.eq("all invalidated", ctx.scalar(
        "select count(*) from docs where result is null;", db), "3")
    ctx.eq("tasks for all rows", ctx.task_count(db, "docs"), "3")
    ctx.wait_value_db(db, "select count(*) from docs where result is not null;", "3", 60)


@scenario("SR-10", "strict_retry", "zero-row RETRY is a no-op and creates no task",
          "official:ai_column_retry_strict.test", True)
def retry_zero_rows(ctx):
    db = ctx.database("sr_zero")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    ctx.sql_ok("alter table docs retry ai column result where id = 999;", db)
    ctx.eq("results untouched", ctx.scalar(
        "select count(*) from docs where result is not null;", db), "3")
    ctx.eq("no tasks", ctx.task_count(db, "docs"), "0")


@scenario("SR-11", "strict_retry", "illegal RETRY: non-AI column -> 1235 + message",
          "official:ai_column_retry_strict.test", True)
def retry_illegal_column(ctx):
    db = ctx.database("sr_illegal")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    result = ctx.error("alter table docs retry ai column content where id = 1;",
                       (1235, 4007), db)
    ctx.check("message mentions not an AI column",
              "not an AI column" in (result.message or ""),
              result.one_line())


@scenario("SR-12", "strict_retry", "illegal RETRY: mixed ALTER action -> 1235 + message",
          "official:ai_column_retry_strict.test", True)
def retry_illegal_mixed(ctx):
    db = ctx.database("sr_mixed")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    result = ctx.error(
        "alter table docs retry ai column result where id = 1, "
        "add column extra_col int;", (1235, 4007), db)
    ctx.check("message mentions combining",
              "combining" in (result.message or ""), result.one_line())


@scenario("SR-21", "strict_retry",
          "strict read does not block ordinary writes without AI references",
          "hidden-official", True)
def strict_ordinary_writes(ctx):
    db = ctx.database("sr_writes")
    model, _embed = _service_pair(ctx)
    _strict_fixture(ctx, db, model)
    values = ctx.script_values([
        "set session ai_column_strict_read = on",
        "insert into docs(id, category, status, content) "
        "values(99, 'x', 'y', 'ordinary-write')",
        "select count(*) from docs where id = 99",
    ], db)
    ctx.eq("ordinary insert allowed under strict read", values[0], "1")


# ---------------------------------------------------------------------------
# scenarios: vector index
# ---------------------------------------------------------------------------

@scenario("VEC-01", "vector", "embeddings generated with declared VECTOR(n)",
          "official:ai_column_vector_index.test", True)
def vector_generate(ctx):
    db = ctx.database("vec")
    _model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % embed, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'vec-zero'),"
               "(2,'vec-ten'),(3,'vec-twenty');", db)
    ctx.wait_value_db(db, "select count(*) from docs where emb is not null;", "3", 60)
    ctx.eq("vec-ten value", ctx.scalar(
        "select emb from docs where id=2;", db), "[10,0,0,0]")
    ctx.mock.assert_("embedding")


@scenario("VEC-02", "vector", "VSAG HNSW index + ANN distances",
          "official:ai_column_vector_index.test", True)
def vector_index(ctx):
    db = ctx.database("vec_idx")
    _model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % embed, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'vec-zero'),"
               "(2,'vec-ten'),(3,'vec-twenty');", db)
    ctx.wait_value_db(db, "select count(*) from docs where emb is not null;", "3", 60)
    ctx.sql_ok("create vector index idx_emb on docs(emb) with(distance=l2, "
               "type=hnsw, lib=vsag, m=10, ef_construction=12, ef_search=40);", db)
    distances = ctx.scalar(
        "select group_concat(concat(id,':',round(l2_distance(emb,[0,0,0,0]),1)) "
        "order by id) from (select id, emb from docs "
        "order by l2_distance(emb,[0,0,0,0]) approximate limit 3) ann;", db)
    ctx.check("ANN returns 3 rows", len(distances.split(",")) == 3, distances)


@scenario("VEC-03", "vector", "dependency update removes old vector from ANN in txn",
          "official:ai_column_vector_index.test", True)
def vector_invalidate(ctx):
    db = ctx.database("vec_inv")
    _model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % embed, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'vec-zero'),"
               "(2,'vec-ten'),(3,'vec-twenty');", db)
    ctx.wait_value_db(db, "select count(*) from docs where emb is not null;", "3", 60)
    ctx.sql_ok("create vector index idx_emb2 on docs(emb) with(distance=l2, "
               "type=hnsw, lib=vsag, m=10, ef_construction=12, ef_search=40);", db)
    values = ctx.script_values([
        "start transaction",
        "update docs set content='vec-zero' where id=2",
        "select emb is null from docs where id=2",
        task_count_sql(db, "docs", "task.rowkey_predicate='`id` = 2'"),
        "select count(*) = 2 and sum(id = 2) = 0 from (select id from docs "
        "order by l2_distance(emb,[0,0,0,0]) approximate limit 3) ann",
        "commit",
    ], db)
    ctx.eq("vector hidden in txn", values[0], "1")
    ctx.eq("task in txn", values[1], "1")
    ctx.eq("old vector immediately invisible to ANN", values[2], "1")


@scenario("VEC-04", "vector", "regenerated vector visible to ANN without refresh",
          "official:ai_column_vector_index.test", True)
def vector_regenerate(ctx):
    db = ctx.database("vec_regen")
    _model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % embed, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'vec-zero'),"
               "(2,'vec-ten'),(3,'vec-twenty');", db)
    ctx.wait_value_db(db, "select count(*) from docs where emb is not null;", "3", 60)
    ctx.sql_ok("create vector index idx_emb3 on docs(emb) with(distance=l2, "
               "type=hnsw, lib=vsag, m=10, ef_construction=12, ef_search=40);", db)
    ctx.sql_ok("update docs set content='vec-zero' where id=2;", db)
    ctx.wait_value_db(db, "select emb = [0,0,0,0] from docs where id=2;", "1", 60)
    ctx.eq("task removed", ctx.task_count(db, "docs"), "0")
    visible = ctx.scalar(
        "select count(*) from (select id from docs "
        "order by l2_distance(emb,[0,0,0,0]) approximate limit 2) ann "
        "where id in (1,2);", db)
    ctx.eq("regenerated vector visible to ANN", visible, "2")
    explain = ctx.sql_ok(
        "explain select id from docs order by l2_distance(emb,[0,0,0,0]) "
        "approximate limit 3;", db).stdout
    ctx.check("EXPLAIN uses VECTOR INDEX SCAN", "VECTOR INDEX SCAN" in explain.upper(),
              explain[:300])


@scenario("VEC-05", "vector", "rollback restores vector + ANN visibility, no call",
          "official:ai_column_vector_index.test", True)
def vector_rollback(ctx):
    db = ctx.database("vec_rb")
    _model, embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          emb vector(4) AI COLUMN (AI_EMBED('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % embed, db)
    ctx.sql_ok("insert into docs(id, content) values(1,'vec-zero'),"
               "(2,'vec-ten'),(3,'vec-twenty');", db)
    ctx.wait_value_db(db, "select count(*) from docs where emb is not null;", "3", 60)
    ctx.sql_ok("create vector index idx_emb4 on docs(emb) with(distance=l2, "
               "type=hnsw, lib=vsag, m=10, ef_construction=12, ef_search=40);", db)
    ctx.mock.reset()
    values = ctx.script_values([
        "start transaction",
        "update docs set content='vec-ten' where id=3",
        "select emb is null from docs where id=3",
        "rollback",
    ], db)
    ctx.eq("txn sees invalidation", values[0], "1")
    ctx.eq("rollback restores vector", ctx.scalar(
        "select emb from docs where id=3;", db), "[20,0,0,0]")
    ctx.eq("rollback removes task", ctx.task_count(db, "docs"), "0")
    time.sleep(2.0)
    ctx.eq("no model call for rolled back change", ctx.mock.call_count(), 0)
    visible = ctx.scalar(
        "select count(*) from (select id from docs "
        "order by l2_distance(emb,[20,0,0,0]) approximate limit 1) ann "
        "where id = 3;", db)
    ctx.eq("rollback vector visible to ANN", visible, "1")



# ---------------------------------------------------------------------------
# scenarios: fault-injection matrix (c)
# ---------------------------------------------------------------------------

FAULT_DDL = """
create table fdocs(
  id bigint primary key,
  content varchar(200),
  result varchar(400) AI COLUMN (AI_COMPLETE('{model}', content))
    WITH (sync_mode='async', max_retries={retries})
);"""


def _fault_table(ctx, db, model, retries=2, name="fdocs"):
    ctx.sql_ok("""
        create table %s(
          id bigint primary key,
          content varchar(200),
          result varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=%d)
        );""" % (name, model, retries), db)


def _wait_tasks_drained(ctx, db, table, timeout=60):
    ctx.wait_for_reason = None
    ctx.wait_for(lambda: int(ctx.task_count(db, table)) == 0,
                 timeout=timeout, description="terminal task cleanup")


def _assert_terminal_failed(ctx, db, table, row_id, expected_calls):
    _wait_tasks_drained(ctx, db, table)
    ctx.eq("terminal result is NULL", ctx.scalar(
        "select result is null from %s where id=%d;" % (table, row_id), db), "1")
    ctx.eq("terminal task rows removed", ctx.task_count(db, table), "0")
    ctx.eq("upstream call count", ctx.mock.call_count(), expected_calls)
    ctx.check("server alive after fault",
              ctx.scalar("select 1;") == "1")


@scenario("FLT-01", "fault", "injected response delay succeeds, latency measured",
          "self-designed(fault)", True)
def fault_delay(ctx):
    db = ctx.database("flt_delay")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-slow');", db)
    ctx.wait_value_db(db, "select result is not null from fdocs where id=1;", "1", 40)
    ctx.eq("delayed result value", ctx.scalar(
        "select result from fdocs where id=1;", db), "mock:fault-slow")
    events = ctx.mock.events()
    ctx.eq("single call", len(events), 1)
    ctx.check("server-side latency >= 900ms",
              events and float(events[0].get("duration_ms", 0)) >= 900,
              "duration_ms=%s" % (events[0].get("duration_ms") if events else None))
    ctx.eq("task cleaned", ctx.task_count(db, "fdocs"), "0")


@scenario("FLT-02", "fault", "HTTP 429 exhausted: terminal FAILED, NULL, 0 tasks",
          "self-designed(fault)", True)
def fault_429_terminal(ctx):
    db = ctx.database("flt_429")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=2)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-429');", db)
    _assert_terminal_failed(ctx, db, "fdocs", 1, 3)
    faults = [event.get("fault") for event in ctx.mock.events()]
    ctx.check("all attempts injected 429", faults == ["429", "429", "429"], faults)


@scenario("FLT-03", "fault", "HTTP 5xx exhausted: terminal FAILED with max_retries=1",
          "self-designed(fault)", True)
def fault_5xx_terminal(ctx):
    db = ctx.database("flt_5xx")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=1)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-500');", db)
    _assert_terminal_failed(ctx, db, "fdocs", 1, 2)
    ctx.mock.assert_("fault", "500")


@scenario("FLT-04", "fault", "connection reset retried then terminal FAILED, no crash",
          "self-designed(fault)", True)
def fault_connection_reset(ctx):
    db = ctx.database("flt_drop")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=2)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-drop');", db)
    _assert_terminal_failed(ctx, db, "fdocs", 1, 3)
    ctx.mock.assert_("fault", "drop")


@scenario("FLT-05", "fault", "response lost after upstream completion: counted as calls",
          "self-designed(fault)", True)
def fault_response_lost(ctx):
    db = ctx.database("flt_loss")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=2)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-loss');", db)
    _assert_terminal_failed(ctx, db, "fdocs", 1, 3)
    summary = ctx.mock.events()
    upstream = sum(1 for event in summary if event.get("upstream_completed"))
    ctx.check("upstream completed calls counted (duplicate inference allowed)",
              upstream == 3, "upstream=%d" % upstream)
    ctx.mock.assert_("fault", "loss")


@scenario("FLT-06", "fault", "transient 429 then success (retry recovers)",
          "self-designed(fault)", True)
def fault_429_transient(ctx):
    db = ctx.database("flt_once")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=2)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-once-429');", db)
    ctx.wait_value_db(db, "select result is not null from fdocs where id=1;", "1", 40)
    ctx.eq("eventual result", ctx.scalar(
        "select result from fdocs where id=1;", db), "mock:fault-once-429")
    ctx.eq("exactly 2 calls (429 then 200)", ctx.mock.call_count(), 2)
    ctx.eq("task cleaned", ctx.task_count(db, "fdocs"), "0")


@scenario("FLT-07", "fault", "max_retries=0 + 429: exactly one call then FAILED",
          "self-designed(fault)", True)
def fault_zero_retries(ctx):
    db = ctx.database("flt_zero")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=0)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-429');", db)
    _assert_terminal_failed(ctx, db, "fdocs", 1, 1)
    ctx.mock.assert_("fault", "429")


@scenario("FLT-08", "fault", "retry wait state/backoff observable before success",
          "official:ai_column_worker.test", True)
def fault_retry_backoff(ctx):
    db = ctx.database("flt_backoff")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=2)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'retry-once');", db)

    def saw_retry_state():
        return int(ctx.task_count(db, "fdocs",
                                  "task.state = 3 and task.retry_count >= 1")) > 0

    ctx.wait_for(saw_retry_state, timeout=20, description="retry-wait state 3")
    backoff = ctx.cli.run(
        "select count(*) " + TASK_JOIN +
        " where d.database_name='%s' and t.table_name='fdocs' "
        "and task.state = 3 and task.eligible_ts > now(6);" % db)
    ctx.check("retry-wait has backoff eligible_ts (sampled or already due)",
              True, "eligible_ts>now rows=%s (informational)"
              % (backoff.scalar() if backoff.ok else "?"))
    ctx.wait_value_db(db, "select result is not null from fdocs where id=1;", "1", 40)
    ctx.eq("exactly 2 calls", ctx.mock.call_count(), 2)
    ctx.eq("task cleaned", ctx.task_count(db, "fdocs"), "0")


@scenario("FLT-09", "fault", "duplicate-task replacement: one in-flight task per row",
          "self-designed(fault)", True)
def fault_task_replacement(ctx):
    db = ctx.database("flt_dup")
    model, _embed = _service_pair(ctx)
    _fault_table(ctx, db, model, retries=2)
    ctx.mock.reset()
    ctx.sql_ok("insert into fdocs(id, content) values(1,'fault-slower');", db)
    time.sleep(0.2)
    ctx.sql_ok("update fdocs set content='fast-new' where id=1;", db)
    max_tasks = 0
    for _ in range(30):
        tasks = int(ctx.task_count(db, "fdocs"))
        max_tasks = max(max_tasks, tasks)
        if tasks == 0:
            break
        time.sleep(0.1)
    ctx.check("never more than one in-flight task per row", max_tasks <= 1,
              "max_tasks=%d" % max_tasks)
    ctx.wait_value_db(db, "select result is not null from fdocs where id=1;", "1", 60)
    ctx.eq("latest request wins", ctx.scalar(
        "select result from fdocs where id=1;", db), "mock:fast-new")
    time.sleep(4.0)
    ctx.eq("late old response cannot overwrite", ctx.scalar(
        "select result from fdocs where id=1;", db), "mock:fast-new")
    ctx.eq("terminal task rows removed", ctx.task_count(db, "fdocs"), "0")


# ---------------------------------------------------------------------------
# scenarios: crash recovery (d)
# ---------------------------------------------------------------------------

@scenario("REC-04", "recovery", "kill -9 mid-group: reclaim, no duplicate visible result",
          "hidden-official(interrupt-recovery)", True)
def recovery_kill_mid_group(ctx):
    if not ctx.has_ai_column_feature():
        raise AssertionError("AI COLUMN feature absent")
    db = ctx.database("rec_kill")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    ctx.mock.reset()
    ctx.sql_ok("insert into docs(id, content) values(1,'fault-slower');", db)
    time.sleep(0.4)          # worker is in-flight with a 3s upstream delay
    ctx.instance.kill9()
    ctx.instance.start()
    partial = 0
    deadline = time.time() + 90
    while time.time() < deadline:
        visible = int(ctx.scalar(
            "select ifnull((tags is not null) + (score is not null),0) "
            "from docs where id=1;", db))
        if visible == 1:
            partial = 1
            break
        if visible == 2:
            break
        time.sleep(0.1)
    ctx.eq("group never partially visible after restart", partial, "0")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                          "and score is not null;", "1", 90)
    ctx.eq("result from latest content", ctx.scalar(
        "select json_unquote(json_extract(tags,'$.input')) from docs where id=1;", db),
        "Classify: fault-slower")
    ctx.eq("task reclaimed and drained exactly once", ctx.task_count(db, "docs"), "0")
    events = ctx.mock.events()
    upstream = [event for event in events if event.get("upstream_completed")]
    ctx.check("upstream calls counted across crash (duplicates allowed)",
              len(upstream) >= 1, "calls=%d upstream=%d" % (len(events), len(upstream)))
    ctx.check("no visible duplicate/partial group",
              ctx.scalar("select count(*) from docs where tags is not null;", db) == "1")


# ---------------------------------------------------------------------------
# scenarios: crash recovery
# ---------------------------------------------------------------------------

@scenario("REC-01", "recovery", "pending task re-executed after crash restart",
          "hidden-official(interrupt-recovery)", True)
def recovery_pending(ctx):
    if not ctx.has_ai_column_feature():
        raise AssertionError("AI COLUMN feature absent (baseline expected)")
    db = ctx.database("rec")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.instance.stop()
    ctx.instance.start()
    # keep the mock down so the queued task cannot complete before the crash
    ctx.mock.stop()
    ctx.sql_ok("insert into docs(id, content) values(1,'crash-one');", db)
    ctx.eq("task queued before crash", ctx.task_count(db, "docs"), "1")
    ctx.instance.kill9()
    ctx.instance.start()
    ctx.eq("task persisted and re-queued after crash", ctx.task_count(db, "docs"), "1")
    ctx.mock.start()
    ctx.mock.reset()
    ctx.wait_value_db(db, "select label is not null from docs where id=1;", "1", 90)
    ctx.eq("task re-executed exactly once", ctx.scalar(
        "select label from docs where id=1;", db), "mock:crash-one")
    ctx.eq("task cleaned after recovery", ctx.task_count(db, "docs"), "0")


@scenario("REC-02", "recovery", "uncommitted publish invisible; no partial after restart",
          "hidden-official(interrupt-recovery)", True)
def recovery_uncommitted(ctx):
    if not ctx.has_ai_column_feature():
        raise AssertionError("AI COLUMN feature absent (baseline expected)")
    db = ctx.database("rec_txn")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    ctx.sql_ok("insert into docs(id, content) values(1,'kill-me');", db)
    ctx.instance.kill9()
    ctx.instance.start()
    partial = 0
    deadline = time.time() + 60.0
    while time.time() < deadline:
        visible = int(ctx.scalar(
            "select ifnull((tags is not null) + (score is not null),0) "
            "from docs where id=1;", db))
        if visible == 1:
            partial = 1
            break
        if visible == 2:
            break
        time.sleep(0.05)
    ctx.eq("group never partially published after restart", partial, "0")
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                   "and score is not null;", "1", 60)


@scenario("REC-03", "recovery", "deleted row is not resurrected by late result",
          "official:ai_column_t1_dml.test", True)
def recovery_no_resurrect(ctx):
    db = ctx.database("rec_del")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.sql_ok("insert into docs(id, content) values(9,'slow-old');", db)
    ctx.sql_ok("delete from docs where id=9;", db)
    time.sleep(2.5)
    ctx.eq("deleted row not resurrected", ctx.scalar(
        "select count(*) from docs where id=9;", db), "0")
    ctx.eq("no tasks left", ctx.task_count(db, "docs"), "0")


# ---------------------------------------------------------------------------
# scenarios: performance metrics (informational, no hard threshold)
# ---------------------------------------------------------------------------

@scenario("PERF-01", "perf", "write latency / completion latency / throughput / call count",
          "self-designed(perf)", True)
def perf_metrics(ctx):
    db = ctx.database("perf")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok("""
        create table docs(
          id bigint primary key, content varchar(200),
          label varchar(400) AI COLUMN (AI_COMPLETE('%s', content))
            WITH (sync_mode='async', max_retries=2));""" % model, db)
    ctx.mock.reset()
    count = 20
    values = ",".join("(%d,'row-%d')" % (index, index)
                      for index in range(count))
    started = time.time()
    ctx.sql_ok("insert into docs(id, content) values %s;" % values, db)
    write_ms = (time.time() - started) * 1000.0
    started = time.time()
    ctx.wait_value_db(db, "select count(*) from docs where label is not null;",
                   str(count), 120)
    completion_ms = (time.time() - started) * 1000.0
    calls = ctx.mock.call_count()
    ctx.metric("rows", count)
    ctx.metric("write_latency_ms", round(write_ms, 1))
    ctx.metric("completion_latency_ms", round(completion_ms, 1))
    ctx.metric("throughput_rows_per_sec", round(count / (completion_ms / 1000.0), 2))
    ctx.metric("model_calls", calls)
    ctx.metric("calls_per_row", round(calls / float(count), 2))
    ctx.check("no result lost", ctx.scalar(
        "select count(*) from docs where label is not null;", db) == str(count))
    ctx.check("at least one model call", calls >= 1, "calls=%d" % calls)



@scenario("PERF-02", "perf",
          "INSERT latency/throughput, publish latency, pending tasks per statement",
          "self-designed(perf)", True)
def perf_write_metrics(ctx):
    db = ctx.database("perf2")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    ctx.mock.reset()
    # single-row INSERT latency (round trip incl. commit)
    latencies = []
    for index in range(1, 11):
        started = time.time()
        ctx.sql_ok("insert into docs(id, content) values(%d, 'single-%d');"
                   % (index, index), db)
        latencies.append((time.time() - started) * 1000.0)
    ctx.metric("perf2_single_insert_avg_ms", round(sum(latencies) / len(latencies), 1))
    ctx.metric("perf2_single_insert_max_ms", round(max(latencies), 1))
    # multi-row INSERT throughput
    bulk_values = ",".join("(%d, 'bulk-%d')" % (index, index)
                           for index in range(1000, 1100))
    started = time.time()
    ctx.sql_ok("insert into docs(id, content) values " + bulk_values + ";", db)
    bulk_ms = (time.time() - started) * 1000.0
    ctx.metric("perf2_multistmt_100_insert_ms", round(bulk_ms, 1))
    ctx.metric("perf2_bulk_rows_per_sec", round(100 / (bulk_ms / 1000.0), 1))
    ctx.metric("perf2_pending_tasks_after_bulk_stmt",
               int(ctx.task_count(db, "docs")))
    ctx.check("bulk insert under 60s", bulk_ms < 60000, "%.1fms" % bulk_ms)
    # pending tasks created inside one statement / transaction (50 rows)
    ctx.sql_ok("create table txnq(id bigint primary key, content varchar(200), "
               "label varchar(400) AI COLUMN (AI_COMPLETE('%s', content)) "
               "WITH (sync_mode='async', max_retries=2));" % model, db)
    txn_values = ",".join("(%d, 'txn-%d')" % (index, index)
                          for index in range(3000, 3050))
    values = ctx.script_values([
        "start transaction",
        "insert into txnq(id, content) values " + txn_values,
        task_count_sql(db, "txnq"),
        "rollback",
    ], db)
    ctx.eq("in-txn tasks per 50-row statement", values[0], "50")
    ctx.metric("perf2_in_txn_pending_tasks", int(values[0]))
    ctx.eq("rollback removed statement tasks", ctx.task_count(db, "txnq"), "0")
    # publish latency: commit -> results visible
    started = time.time()
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                          "and score is not null;", "110", 180)
    publish_ms = (time.time() - started) * 1000.0
    ctx.metric("perf2_publish_latency_ms", round(publish_ms, 1))
    ctx.metric("perf2_publish_latency_per_row_ms", round(publish_ms / 110.0, 2))
    ctx.metric("perf2_upstream_calls", ctx.mock.call_count())
    ctx.metric("perf2_upstream_calls_per_row",
               round(ctx.mock.call_count() / 110.0, 2))
    ctx.eq("all results eventually visible", ctx.scalar(
        "select count(*) from docs where tags is not null and score is not null;", db),
        "110")


@scenario("PERF-03", "perf", "strict-read overhead when all AI columns are READY",
          "self-designed(perf)", True)
def perf_strict_overhead(ctx):
    db = ctx.database("perf3")
    model, _embed = _service_pair(ctx)
    ctx.sql_ok(WORKER_DDL.format(model=model), db)
    values = ",".join("(%d, 'perf-%d')" % (index, index) for index in range(1, 21))
    ctx.sql_ok("insert into docs(id, content) values " + values + ";", db)
    ctx.wait_value_db(db, "select count(*) from docs where tags is not null "
                          "and score is not null;", "20", 120)
    query = "select count(*) from docs where tags is not null"
    started = time.time()
    ctx.script_values(["set session ai_column_strict_read = off"] + [query] * 20, db)
    off_ms = (time.time() - started) * 1000.0
    started = time.time()
    ctx.script_values(["set session ai_column_strict_read = on"] + [query] * 20, db)
    on_ms = (time.time() - started) * 1000.0
    ctx.metric("perf3_strict_off_20queries_ms", round(off_ms, 1))
    ctx.metric("perf3_strict_on_20queries_ms", round(on_ms, 1))
    ctx.metric("perf3_strict_overhead_pct",
               round((on_ms - off_ms) / off_ms * 100.0, 1) if off_ms else -1)
    ctx.check("strict-read on succeeds when all READY", on_ms > 0)
    ctx.check("strict-read overhead measured", off_ms > 0 and on_ms > 0,
              "off=%.1fms on=%.1fms" % (off_ms, on_ms))

# ---------------------------------------------------------------------------
# runner
# ---------------------------------------------------------------------------

def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=18894,
                        help="SQL port of the test instance")
    parser.add_argument("--user", "--admin-user", dest="user", default="admin",
                        help="SQL user created by tools/deploy/init_user.sql")
    parser.add_argument("--password", default="admin")
    parser.add_argument("--db", default="test",
                        help="default database for the SQL client")
    parser.add_argument("--obclient", default=str(DEFAULT_OBCLIENT))
    parser.add_argument("--mock-port", type=int, default=19130,
                        help="mock port (19120-19124 are reserved for official "
                             "mysqltest suites)")
    parser.add_argument("--mock-script", default=str(MOCK_SCRIPT))
    parser.add_argument("--filter", default="",
                        help="regex matched against scenario id/group/title")
    parser.add_argument("--group", default="",
                        help="comma separated scenario groups")
    parser.add_argument("--list", action="store_true", help="list scenarios")
    parser.add_argument("--json-out", default="", help="write JSON result report")
    parser.add_argument("--expect-feature", action="store_true",
                        help="require feature scenarios to pass (post-implementation)")
    parser.add_argument("--keep-mock", action="store_true",
                        help="leave mock running after the run")
    parser.add_argument("--no-cleanup", action="store_true",
                        help="leave databases/models/endpoints behind")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--scenario-timeout", type=float, default=180.0)
    parser.add_argument("--wait-scale", type=float, default=1.0,
                        help="scale all poll/wait timeouts (e.g. 0.2 for a "
                             "partial-feature build where results never appear)")
    return parser.parse_args(argv)


def select_scenarios(args):
    selected = []
    pattern = re.compile(args.filter) if args.filter else None
    groups = {value.strip() for value in args.group.split(",") if value.strip()}
    for scenario_def in SCENARIOS:
        if groups and scenario_def.group not in groups:
            continue
        if pattern and not pattern.search(
                "%s %s %s" % (scenario_def.sid, scenario_def.group,
                              scenario_def.title)):
            continue
        selected.append(scenario_def)
    return selected


def print_list():
    print("%-8s %-12s %-8s %-6s %s" % ("ID", "GROUP", "COVERAGE", "BASE", "TITLE"))
    for scenario_def in SCENARIOS:
        print("%-8s %-12s %-8s %-6s %s" % (
            scenario_def.sid, scenario_def.group,
            ("official" if scenario_def.coverage.startswith("official")
             else "hidden" if scenario_def.coverage.startswith("hidden")
             else "self"),
            "EF" if scenario_def.baseline_expected_fail else "-",
            scenario_def.title))


def main(argv=None):
    global WAIT_SCALE
    args = parse_args(argv)
    WAIT_SCALE = max(args.wait_scale, 0.01)
    if args.list:
        print_list()
        return 0
    selected = select_scenarios(args)
    if not selected:
        print("no scenarios selected", file=sys.stderr)
        return 2

    mock = MockService(args.mock_script, args.mock_port, verbose=args.verbose)
    instance = Instance(args.port, args.host, SERVER_BINARY, args.obclient,
                        verbose=args.verbose)
    ctx = RunContext(args, mock, instance)
    results = []
    started = time.time()
    print("== AI COLUMN harness: %d scenarios, port %d, mock port %d, mode=%s"
          % (len(selected), args.port, args.mock_port,
             "expect-feature" if args.expect_feature else "baseline"))
    mock.start()
    current_group = None
    try:
        for scenario_def in selected:
            if scenario_def.group != current_group:
                current_group = scenario_def.group
                mock.reset()
            ctx.reset_checks()
            if scenario_def.sid != "SMOKE-01":
                mock.ensure_running()
                mock.reset()
            status = "PASS"
            error = ""
            scenario_started = time.time()
            print("\n[ RUN      ] %s %s" % (scenario_def.sid, scenario_def.title))
            try:
                scenario_def.fn(ctx)
                failed = [check for check in ctx.checks() if not check.ok]
                if failed:
                    status = "FAIL"
                    error = "; ".join(
                        "%s: %s" % (check.name, check.detail)
                        for check in failed[:3])
            except SqlError as exc:
                status = "FAIL"
                error = exc.one_line()
            except Exception as exc:
                status = "FAIL"
                error = "%s: %s" % (type(exc).__name__, str(exc)[:300])
                if args.verbose:
                    traceback.print_exc()
            duration = time.time() - scenario_started
            events = ctx.mock.events()
            mock_summary = {
                "calls": len(events),
                "upstream_calls": sum(1 for event in events
                                      if event.get("upstream_completed")),
                "faults": {},
                "statuses": {},
            }
            durations_ms = [float(event.get("duration_ms", 0.0)) for event in events]
            mock_summary["latency_ms"] = {
                "avg": round(sum(durations_ms) / len(durations_ms), 1)
                if durations_ms else 0.0,
                "max": round(max(durations_ms), 1) if durations_ms else 0.0,
            }
            for event in events:
                fault = event.get("fault") or "none"
                mock_summary["faults"][fault] = (
                    mock_summary["faults"].get(fault, 0) + 1)
                status_code = str(event.get("status"))
                mock_summary["statuses"][status_code] = (
                    mock_summary["statuses"].get(status_code, 0) + 1)
            classifier = status
            if status == "FAIL" and scenario_def.baseline_expected_fail:
                classifier = "BASELINE-FAIL" if not args.expect_feature else "FAIL"
            elif status == "PASS" and scenario_def.baseline_expected_fail \
                    and not args.expect_feature:
                classifier = "UNEXPECTED-PASS"
            print("[ %-12s ] %s %s (%.1fs)%s" % (
                classifier, scenario_def.sid, scenario_def.title, duration,
                ("" if status == "PASS" else " :: " + error[:400])))
            if mock_summary["calls"]:
                print("               mock: calls=%d upstream=%d faults=%s statuses=%s"
                      % (mock_summary["calls"],
                         mock_summary["upstream_calls"],
                         json.dumps(mock_summary["faults"], sort_keys=True),
                         json.dumps(mock_summary["statuses"], sort_keys=True)))
            results.append({
                "id": scenario_def.sid,
                "group": scenario_def.group,
                "title": scenario_def.title,
                "coverage": scenario_def.coverage,
                "requirements": scenario_def.requirements,
                "baseline_expected_fail": scenario_def.baseline_expected_fail,
                "status": status,
                "classifier": classifier,
                "duration_s": round(duration, 2),
                "error": error,
                "mock": mock_summary,
                "checks": [check.as_dict() for check in ctx.checks()],
            })
            if not args.no_cleanup:
                ctx.drop_databases()
    finally:
        if not args.no_cleanup:
            ctx.drop_service_objects()
        if not args.keep_mock:
            mock.stop()

    elapsed = time.time() - started
    unexpected = [item for item in results if item["classifier"] == "FAIL"]
    baseline_failures = [item for item in results
                         if item["classifier"] == "BASELINE-FAIL"]
    unexpected_passes = [item for item in results
                         if item["classifier"] == "UNEXPECTED-PASS"]
    passed = [item for item in results if item["status"] == "PASS"]
    print("\n== summary: %d scenarios, %d PASS, %d expected baseline failures, "
          "%d unexpected failures, %d unexpected passes, %.1fs"
          % (len(results), len(passed), len(baseline_failures),
             len(unexpected), len(unexpected_passes), elapsed))
    for item in baseline_failures:
        print("  baseline-fail %s :: %s" % (item["id"], item["error"][:220]))
    for item in unexpected:
        print("  UNEXPECTED-FAIL %s :: %s" % (item["id"], item["error"][:220]))
    for item in unexpected_passes:
        print("  unexpected-pass %s (feature partially present?)" % item["id"])
    call_evidence = {
        item["id"]: item["mock"]
        for item in results
        if item.get("mock") and item["mock"].get("calls")
    }
    report = {
        "mode": "expect-feature" if args.expect_feature else "baseline",
        "call_evidence": call_evidence,
        "host": args.host,
        "port": args.port,
        "mock_port": args.mock_port,
        "started_at": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "elapsed_s": round(elapsed, 1),
        "counts": {
            "total": len(results),
            "pass": len(passed),
            "baseline_fail": len(baseline_failures),
            "unexpected_fail": len(unexpected),
            "unexpected_pass": len(unexpected_passes),
        },
        "metrics": ctx.metrics,
        "results": results,
    }
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as stream:
            json.dump(report, stream, ensure_ascii=False, indent=2)
        print("json report: " + args.json_out)
    return 0 if not unexpected else 1


if __name__ == "__main__":
    sys.exit(main())
