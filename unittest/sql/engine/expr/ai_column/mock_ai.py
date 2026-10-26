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

"""Deterministic OpenAI-compatible mock with fault injection for AI COLUMN tests.

Drop-in replacement for the official
``tools/deploy/mysql_test/test_suite/ai_column/include/ai_column_mock.py``
(same deterministic completion/embedding contract and CLI), extended with:

* per-request fault injection: timeout, HTTP 429, HTTP 5xx, connection drop,
  "upstream completed but response lost", empty response, injected latency;
* rich JSONL event log (attempt, Authorization, system/user text, model,
  status, fault, duration, concurrency) used for call-count assertions;
* assertion CLI covering the official assertions plus call/order/fault checks.

Usage:
    mock_ai.py serve PORT [--timeout-seconds N]
    mock_ai.py start PORT
    mock_ai.py stop PORT
    mock_ai.py reset PORT
    mock_ai.py assert PORT NAME [N]
    mock_ai.py selftest PORT
    mock_ai.py stats PORT

Deterministic behaviour (identical to the official mock):
  * completion, system contains "valid JSON value" -> {"category","input"} JSON;
  * completion, system contains "base-10 integer"   -> "7";
  * completion otherwise                            -> "mock:<user text>";
  * embeddings: vec-zero -> [0,0,0,0], vec-ten -> [10,0,0,0],
    vec-twenty -> [20,0,0,0], everything else -> [index+1, 0.25, 0.5, 0.75];
  * "always-fail" in path -> HTTP 400;
  * "retry-once" in user text -> attempt 1 HTTP 400, attempt 2 success;
  * "slow-old" in user text -> 1.2 s server-side latency.

Fault injection is selected by deterministic markers so the SQL itself drives it:
  * user text contains  fault-timeout | fault-429 | fault-500 | fault-drop |
    fault-loss | fault-empty | fault-slow
  * or path contains    /timeout/ | /429/ | /500/ | /drop/ | /loss/ | /empty/
A request body field ``mock_fault`` (e.g. {"mock_fault":"429"}) also works when
the endpoint config forwards it (JSON config argument of AI_COMPLETE).
"""

import argparse
import json
import os
import signal
import socket
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse

STATE_ROOT = "/tmp/seekdb_aicol_mock"

FAULT_PREFIXES = (
    "fault-timeout",
    "fault-429",
    "fault-500",
    "fault-drop",
    "fault-loss",
    "fault-empty",
    "fault-slow",
)
PATH_FAULTS = {
    "/timeout/": "timeout",
    "/429/": "429",
    "/500/": "500",
    "/503/": "500",
    "/drop/": "drop",
    "/loss/": "loss",
    "/empty/": "empty",
    "/slow/": "slow",
}
FAULTS = {"timeout", "429", "500", "503", "drop", "loss", "empty", "slow", "none"}


# ---------------------------------------------------------------------------
# state helpers
# ---------------------------------------------------------------------------

def state_dir(port):
    return os.path.join(STATE_ROOT, str(port))


def state_path(port, name):
    return os.path.join(state_dir(port), name)


def ensure_state_dir(port):
    os.makedirs(state_dir(port), exist_ok=True)


def read_events(port):
    events = []
    path = state_path(port, "events.jsonl")
    if not os.path.exists(path):
        return events
    with open(path, "r", encoding="utf-8") as stream:
        for line in stream:
            line = line.strip()
            if not line:
                continue
            try:
                events.append(json.loads(line))
            except ValueError:
                continue
    return events


def reset_events(port):
    ensure_state_dir(port)
    with open(state_path(port, "events.jsonl"), "w", encoding="utf-8"):
        pass


def stop_server(port, quiet=False):
    pid_path = state_path(port, "server.pid")
    if not os.path.exists(pid_path):
        return
    try:
        with open(pid_path, "r", encoding="ascii") as stream:
            pid = int(stream.read().strip())
        os.kill(pid, signal.SIGTERM)
        for _ in range(100):
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                break
            time.sleep(0.02)
    except (ValueError, ProcessLookupError):
        pass
    try:
        os.unlink(pid_path)
    except FileNotFoundError:
        pass
    if not quiet:
        print("mock stopped on port %d" % port)


def start_server(port, timeout_seconds=25.0, quiet=False):
    ensure_state_dir(port)
    stop_server(port, quiet=True)
    for name in ("events.jsonl", "server.out"):
        with open(state_path(port, name), "w", encoding="utf-8"):
            pass
    output = open(state_path(port, "server.out"), "a", encoding="utf-8")
    arguments = [
        sys.executable,
        os.path.abspath(__file__),
        "serve",
        str(port),
        "--timeout-seconds",
        str(timeout_seconds),
    ]
    process = subprocess.Popen(
        arguments,
        stdin=subprocess.DEVNULL,
        stdout=output,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    with open(state_path(port, "server.pid"), "w", encoding="ascii") as stream:
        stream.write(str(process.pid))
    deadline = time.time() + 15.0
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.05):
                if not quiet:
                    print("mock started on port %d pid=%d" % (port, process.pid))
                return
        except OSError:
            if process.poll() is not None:
                break
            time.sleep(0.02)
    raise RuntimeError("mock did not start on port %d (see %s)"
                       % (port, state_path(port, "server.out")))


# ---------------------------------------------------------------------------
# server
# ---------------------------------------------------------------------------

def _pick_fault(path, body_messages, user_text, body, attempt=1):
    explicit = body.get("mock_fault")
    if isinstance(explicit, str) and explicit.lower() in FAULTS:
        return explicit.lower()
    lowered = user_text.lower()
    for marker in FAULT_PREFIXES:
        once = "fault-once-" + marker[len("fault-"):]
        if once in lowered:
            return marker[len("fault-"):] if attempt == 1 else None
    for marker in FAULT_PREFIXES:
        if marker in lowered:
            return marker[len("fault-"):]
    for marker, fault in PATH_FAULTS.items():
        if marker in path:
            return fault
    return None


def _completion_text(system_text, user_text):
    if "base-10 integer" in system_text:
        return "7"
    if "valid JSON value" in system_text:
        return json.dumps(
            {"category": "mock", "input": user_text}, ensure_ascii=False
        )
    return "mock:" + user_text


def _embedding(value, index):
    text = str(value)
    if "vec-zero" in text:
        return [0.0, 0.0, 0.0, 0.0]
    if "vec-ten" in text:
        return [10.0, 0.0, 0.0, 0.0]
    if "vec-twenty" in text:
        return [20.0, 0.0, 0.0, 0.0]
    # Deterministic but input-dependent: catches response/row misalignment.
    digest = sum(ord(ch) for ch in text) % 97
    return [float(digest), 0.25, float(len(text) % 13), 0.75]


def serve(port, timeout_seconds):
    ensure_state_dir(port)
    log_path = state_path(port, "events.jsonl")
    lock = threading.Lock()
    attempts = {}
    sequence = [0]
    active = [0]
    max_active = [0]

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            return

        def _write_json(self, status, response, extra_headers=None):
            payload = json.dumps(response, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            for key, value in (extra_headers or {}).items():
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(payload)

        def do_GET(self):
            parsed = urlparse(self.path)
            if parsed.path in ("/__stats", "/__health"):
                events = read_events(port)
                summary = summarize_events(events)
                self._write_json(200, {"ok": True, "port": port, "summary": summary})
                return
            self._write_json(404, {"error": "not found"})

        def do_POST(self):
            started = time.time()
            with lock:
                active[0] += 1
                max_active[0] = max(max_active[0], active[0])
            try:
                size = int(self.headers.get("Content-Length", "0") or "0")
                raw = self.rfile.read(size) if size else b""
                try:
                    body = json.loads(raw.decode("utf-8", "replace"))
                except ValueError:
                    body = {}
                parsed = urlparse(self.path)
                messages = body.get("messages", []) or []
                system_text = ""
                user_text = ""
                for message in messages:
                    role = message.get("role")
                    if role == "system":
                        system_text = str(message.get("content", ""))
                    elif role == "user":
                        user_text = str(message.get("content", ""))
                is_embeddings = parsed.path.endswith("/embeddings")
                if is_embeddings:
                    input_value = body.get("input", "")
                    if isinstance(input_value, list):
                        user_text = "|".join(str(value) for value in input_value)
                    else:
                        user_text = str(input_value)
                model = str(body.get("model", ""))
                key = parsed.path + "|" + user_text
                with lock:
                    attempts[key] = attempts.get(key, 0) + 1
                    attempt = attempts[key]
                    sequence[0] += 1
                    seq = sequence[0]

                fault = _pick_fault(parsed.path, messages, user_text, body, attempt)
                delay = 0.05
                if "slow-old" in user_text:
                    delay = 1.2
                if "fault-slower" in user_text:
                    delay = 3.0
                if fault == "slow":
                    delay = float(body.get("mock_delay", 1.0))
                if "fault-slower" in user_text:
                    delay = 3.0

                status = None
                response = None
                upstream_completed = False
                error_message = ""

                # --- injected transport faults -------------------------------
                if fault == "timeout":
                    # Accept + process, but answer far too late: client times out.
                    time.sleep(timeout_seconds)
                    upstream_completed = True
                    error_message = "server response too late"
                elif fault in ("429", "503"):
                    status = int(fault)
                    response = {"error": {"message": "injected %s" % fault,
                                          "type": "rate_limit_error"}}
                elif fault == "500":
                    status = 500
                    response = {"error": {"message": "injected 500",
                                          "type": "server_error"}}
                elif fault == "drop":
                    # connection drops before the request is served upstream.
                    self.close_connection = True
                    try:
                        self.connection.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                    self.connection.close()
                    self._record(seq, started, parsed.path, None, attempt,
                                 system_text, user_text, model, fault, False,
                                 max_active[0], body, error_message)
                    return
                elif fault == "loss":
                    # Upstream "finishes" (counted as a real call), response lost.
                    upstream_completed = True
                    time.sleep(delay)
                    self.close_connection = True
                    try:
                        self.connection.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                    self.connection.close()
                    self._record(seq, started, parsed.path, 200, attempt,
                                 system_text, user_text, model, fault, True,
                                 max_active[0], body, "response lost after upstream")
                    return
                elif fault == "empty":
                    upstream_completed = True
                    status = 200
                    if is_embeddings:
                        response = {"data": []}
                    else:
                        response = {"choices": [
                            {"message": {"role": "assistant", "content": ""}}]}
                # --- deterministic contract ----------------------------------
                if status is None:
                    time.sleep(delay)
                    fail = "always-fail" in parsed.path or (
                        "retry-once" in user_text and attempt == 1
                    )
                    if fail:
                        status = 400
                        response = {"error": {"message": "injected failure"}}
                    elif is_embeddings:
                        values = body.get("input", [])
                        if not isinstance(values, list):
                            values = [values]
                        status = 200
                        response = {
                            "data": [
                                {"index": index,
                                 "embedding": _embedding(value, index)}
                                for index, value in enumerate(values)
                            ]
                        }
                        upstream_completed = True
                    else:
                        status = 200
                        response = {"choices": [
                            {"message": {"role": "assistant",
                                         "content": _completion_text(
                                             system_text, user_text)}}]}
                        upstream_completed = True

                self._record(seq, started, parsed.path, status, attempt,
                             system_text, user_text, model, fault,
                             upstream_completed, max_active[0], body,
                             error_message)
                extra = {"X-Mock-Attempt": str(attempt)}
                if status == 429:
                    extra["Retry-After"] = "1"
                self._write_json(status, response, extra)
            except (BrokenPipeError, ConnectionResetError, OSError):
                # client went away mid-response: still a real upstream call
                pass
            finally:
                with lock:
                    active[0] -= 1

        def _record(self, seq, started, path, status, attempt, system_text,
                    user_text, model, fault, upstream_completed, max_active,
                    body, error_message):
            event = {
                "seq": seq,
                "ts": round(started, 6),
                "duration_ms": round((time.time() - started) * 1000.0, 1),
                "path": path,
                "status": status,
                "attempt": attempt,
                "authorization": self.headers.get("Authorization", ""),
                "model": model,
                "system": system_text,
                "user": user_text,
                "fault": fault,
                "upstream_completed": upstream_completed,
                "max_concurrency": max_active,
                "request_id": self.headers.get("X-Request-Id", ""),
                "input_count": len(body.get("input", []))
                if isinstance(body.get("input"), list) else 1,
                "error": error_message,
            }
            with lock:
                with open(log_path, "a", encoding="utf-8") as stream:
                    stream.write(json.dumps(event, ensure_ascii=False) + "\n")

    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    server.daemon_threads = True
    server.serve_forever()


# ---------------------------------------------------------------------------
# assertions / stats
# ---------------------------------------------------------------------------

def summarize_events(events):
    summary = {
        "calls": len(events),
        "upstream_calls": sum(1 for event in events
                              if event.get("upstream_completed")),
        "paths": {},
        "models": {},
        "faults": {},
        "statuses": {},
        "inputs": [],
        "max_concurrency": max([event.get("max_concurrency", 0)
                                for event in events] or [0]),
    }
    for event in events:
        summary["paths"][event.get("path", "")] = (
            summary["paths"].get(event.get("path", ""), 0) + 1)
        model = event.get("model", "")
        summary["models"][model] = summary["models"].get(model, 0) + 1
        fault = event.get("fault") or "none"
        summary["faults"][fault] = summary["faults"].get(fault, 0) + 1
        status = event.get("status")
        key = str(status)
        summary["statuses"][key] = summary["statuses"].get(key, 0) + 1
        summary["inputs"].append(event.get("user", ""))
    summary["distinct_inputs"] = len(set(summary["inputs"]))
    return summary


def _check(condition, message, events):
    if not condition:
        raise AssertionError("%s (events=%s)" % (
            message, json.dumps(events[-8:], ensure_ascii=False)))
    return True


def assert_events(port, assertion, argument=None):
    events = read_events(port)
    summary = summarize_events(events)
    if assertion == "no-requests":
        _check(not events, "expected no requests", events)
    elif assertion == "no-rollback-value":
        _check(not any("rollback-value" in event.get("user", "")
                       for event in events),
               "rollback-value reached upstream", events)
    elif assertion == "json-prompt":
        _check(any("valid JSON value" in event.get("system", "")
                   and event.get("authorization", "").startswith("Bearer ")
                   for event in events),
               "no JSON type prompt with bearer auth", events)
    elif assertion == "typed-prompts":
        has_json = any("valid JSON value" in event.get("system", "")
                       for event in events)
        has_integer = any("base-10 integer" in event.get("system", "")
                          for event in events)
        has_auth = events and all(
            event.get("authorization", "").startswith("Bearer ")
            for event in events)
        _check(has_json and has_integer and has_auth,
               "typed prompts missing (json=%s integer=%s auth=%s)"
               % (has_json, has_integer, has_auth), events)
    elif assertion == "retry-once":
        retry_events = [event for event in events
                        if "retry-once" in event.get("user", "")]
        _check(len(retry_events) == 2
               and [event.get("status") for event in retry_events] == [400, 200],
               "retry-once expected exactly [400, 200]", retry_events)
    elif assertion == "stale-guard":
        _check(any("slow-old" in event.get("user", "") for event in events)
               and any("fast-new" in event.get("user", "") for event in events),
               "both slow-old and fast-new must reach upstream", events)
    elif assertion == "embedding":
        _check(any(event.get("path", "").endswith("/embeddings")
                   for event in events), "no embedding request", events)
    elif assertion in ("calls", "call-count", "total-calls"):
        expected = int(argument)
        _check(len(events) == expected,
               "expected %d calls got %d" % (expected, len(events)), events)
    elif assertion == "calls-lte":
        expected = int(argument)
        _check(len(events) <= expected,
               "expected <=%d calls got %d" % (expected, len(events)), events)
    elif assertion == "calls-gte":
        expected = int(argument)
        _check(len(events) >= expected,
               "expected >=%d calls got %d" % (expected, len(events)), events)
    elif assertion == "upstream-calls":
        expected = int(argument)
        _check(summary["upstream_calls"] == expected,
               "expected %d upstream calls got %d"
               % (expected, summary["upstream_calls"]), events)
    elif assertion == "distinct-inputs":
        expected = int(argument)
        _check(summary["distinct_inputs"] == expected,
               "expected %d distinct inputs got %d"
               % (expected, summary["distinct_inputs"]), events)
    elif assertion == "fault":
        _check(any((event.get("fault") or "none") == argument
                   for event in events),
               "no event with fault=%s" % argument, events)
    elif assertion == "no-faults":
        _check(all((event.get("fault") or "none") == "none"
                   for event in events),
               "unexpected injected fault", events)
    elif assertion == "auth-present":
        _check(events and all(event.get("authorization", "").startswith("Bearer ")
                              for event in events),
               "missing bearer authorization", events)
    elif assertion == "max-concurrency-lte":
        expected = int(argument)
        _check(summary["max_concurrency"] <= expected,
               "max concurrency %d > %d"
               % (summary["max_concurrency"], expected), events)
    elif assertion == "request-ids-unique":
        ids = [event.get("request_id", "") for event in events]
        non_empty = [value for value in ids if value]
        _check(len(non_empty) == len(set(non_empty)),
               "duplicate request ids", events)
    else:
        raise ValueError("unknown assertion: " + assertion)
    print("mock_%s=ok" % assertion.replace("-", "_"))


# ---------------------------------------------------------------------------
# self test
# ---------------------------------------------------------------------------

def _http_post(port, path, body, timeout=5.0):
    """Minimal HTTP POST returning (status, body_text) or raising OSError."""
    conn = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    payload = json.dumps(body).encode("utf-8")
    request = (
        "POST %s HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Authorization: Bearer test-key\r\nContent-Type: application/json\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n" % (path, len(payload))
    ).encode("ascii") + payload
    try:
        conn.sendall(request)
        chunks = []
        while True:
            try:
                data = conn.recv(65536)
            except socket.timeout:
                raise OSError("socket timeout")
            if not data:
                break
            chunks.append(data)
        raw = b"".join(chunks).decode("utf-8", "replace")
        if not raw:
            raise OSError("empty response / connection dropped")
        head, _, rest = raw.partition("\r\n\r\n")
        status = int(head.split(" ")[1])
        return status, rest
    finally:
        conn.close()


def selftest(port):
    start_server(port, timeout_seconds=1.0)
    results = []
    try:
        # contract
        status, body = _http_post(port, "/v1/chat/completions", {
            "model": "mock-complete",
            "messages": [{"role": "user", "content": "hello"}]})
        results.append(("completion-200", status == 200 and '"mock:hello"' in body))
        status, body = _http_post(port, "/v1/chat/completions", {
            "model": "mock-complete",
            "messages": [
                {"role": "system", "content": "Return exactly one valid JSON value"},
                {"role": "user", "content": "classify"}]})
        results.append(("json-prompt", status == 200 and "category" in body))
        status, body = _http_post(port, "/v1/chat/completions", {
            "model": "mock-complete",
            "messages": [
                {"role": "system", "content": "return a base-10 integer"},
                {"role": "user", "content": "score"}]})
        results.append(("integer-prompt", status == 200 and '"7"' in body))
        status, body = _http_post(port, "/v1/embeddings", {
            "model": "mock-embed", "input": ["vec-zero", "vec-ten"]})
        results.append(("embedding", status == 200 and "10.0" in body))
        # faults
        status, _ = _http_post(port, "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "fault-429"}]})
        results.append(("fault-429", status == 429))
        status, _ = _http_post(port, "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "fault-500"}]})
        results.append(("fault-500", status == 500))
        status, _ = _http_post(port, "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "fault-empty"}]})
        results.append(("fault-empty", status == 200))
        try:
            _http_post(port, "/v1/chat/completions", {
                "messages": [{"role": "user", "content": "fault-drop"}]})
            results.append(("fault-drop", False))
        except OSError:
            results.append(("fault-drop", True))
        try:
            _http_post(port, "/v1/chat/completions", {
                "messages": [{"role": "user", "content": "fault-loss"}]})
            results.append(("fault-loss", False))
        except OSError:
            results.append(("fault-loss", True))
        started = time.time()
        try:
            _http_post(port, "/v1/chat/completions", {
                "messages": [{"role": "user", "content": "fault-timeout"}]},
                timeout=0.3)
            results.append(("fault-timeout", False))
        except OSError:
            results.append(("fault-timeout", time.time() - started < 1.0))
        deadline = time.time() + 3.0
        events = read_events(port)
        while len(events) < 10 and time.time() < deadline:
            time.sleep(0.05)
            events = read_events(port)
        results.append(("event-count", len(events) == 10))
        summary = summarize_events(events)
        results.append(("faults-recorded",
                        summary["faults"].get("429") == 1
                        and summary["faults"].get("drop") == 1
                        and summary["faults"].get("loss") == 1))
        failed = [name for name, ok in results if not ok]
        for name, ok in results:
            print("selftest %-20s %s" % (name, "PASS" if ok else "FAIL"))
        if failed:
            raise AssertionError("mock selftest failed: " + ", ".join(failed))
        print("mock selftest PASS (%d checks)" % len(results))
    finally:
        stop_server(port, quiet=True)


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode",
                        choices=["serve", "start", "stop", "reset", "assert",
                                 "selftest", "stats"],
                        help="operation mode")
    parser.add_argument("port", type=int)
    parser.add_argument("name", nargs="?", help="assertion name / argument")
    parser.add_argument("value", nargs="?", help="assertion numeric argument")
    parser.add_argument("--timeout-seconds", type=float, default=25.0,
                        help="server-side hang duration for fault-timeout")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    if args.mode == "serve":
        serve(args.port, args.timeout_seconds)
    elif args.mode == "start":
        start_server(args.port, args.timeout_seconds, quiet=args.quiet)
    elif args.mode == "stop":
        stop_server(args.port, quiet=args.quiet)
    elif args.mode == "reset":
        reset_events(args.port)
        if not args.quiet:
            print("mock events reset on port %d" % args.port)
    elif args.mode == "assert":
        if not args.name:
            raise SystemExit("usage: mock_ai.py assert PORT NAME [N]")
        assert_events(args.port, args.name, args.value)
    elif args.mode == "stats":
        print(json.dumps(summarize_events(read_events(args.port)),
                         ensure_ascii=False, indent=2))
    elif args.mode == "selftest":
        selftest(args.port)
    return 0


if __name__ == "__main__":
    sys.exit(main())
