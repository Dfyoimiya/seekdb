#!/usr/bin/env python3
"""Deterministic AI SQL integration tests; Python standard library + obclient only.

Run INSIDE the database's container so its endpoints can reach 127.0.0.1:
  python3.11 unittest/sql/engine/expr/run_ai_function_enhancement.py \
    --client deps/3rd/u01/obclient/bin/obclient --port 18882
Use --filter embed, --list, or --serve-mock (for mysqltest). No external requests.
The fixture's default dimension is 3; this is deliberately not a model contract.
"""
import argparse
import json
import os
import socket
import subprocess
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def literal(value):
    """Hex literals avoid SQL mode dependent quoting, NUL and Unicode corruption."""
    return "CONVERT(X'%s' USING utf8mb4)" % value.encode("utf-8").hex()


def vector(text, dimension=3):
    # Independent deterministic fingerprint: every test row has a distinct vector.
    seed = [sum(map(ord, text)), len(text), sum((i + 1) * ord(c) for i, c in enumerate(text))]
    return [seed[i % 3] + (i // 3) for i in range(dimension)]


class Fixture(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, host, port, default_dimension=3):
        super().__init__((host, port), Handler)
        self.default_dimension = default_dimension
        self.lock = threading.Lock()
        self.reset()

    def reset(self, mode="normal"):
        with self.lock:
            self.mode, self.calls = mode, []

    def snapshot(self):
        with self.lock:
            return list(self.calls)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == "/requests":
            self.reply(200, self.server.snapshot())
        else:
            self.reply(200, {"fixture": "ai_function_enhancement"})

    def reply(self, status, body, raw=False):
        data = body.encode() if raw else compact(body).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        except (ValueError, KeyError):
            self.reply(400, {"error": "invalid fixture request"})
            return
        with self.server.lock:
            mode = self.path.rsplit("/", 1)[-1]
            if mode in ("embed", "complete", "generate", "rerank"):
                mode = self.server.mode
            self.server.calls.append({"path": self.path, "body": body,
                                      "authorization": self.headers.get("Authorization"),
                                      "content_type": self.headers.get("Content-Type")})
            attempt = len(self.server.calls)
        native_ollama = ("ollama" in self.path or self.path.endswith("/api/embed") or
                         self.path.endswith("/api/generate"))
        if mode == "disconnect":
            self.connection.shutdown(socket.SHUT_RDWR)
            self.connection.close()
            return
        if mode == "timeout":
            time.sleep(3)
        if mode in ("http500", "http429") or (mode == "retry" and attempt == 1):
            self.reply(429 if mode == "http429" else 500, {"error": "fixture failure"})
            return
        if mode == "invalid_json":
            self.reply(200, '{"truncated":', raw=True)
            return
        if mode == "root_array":
            self.reply(200, [])
            return
        if "embed" in self.path:
            inputs = body.get("input", [])
            if isinstance(inputs, str):
                inputs = [inputs]
            default_dimension = 7 if mode == "dimension_7" else self.server.default_dimension
            dimension = body.get("dimensions", default_dimension)
            if dimension < 0 or dimension > 4096:
                self.reply(413, {"error": "fixture dimension exceeds resource limit"})
                return
            embeddings = [vector(t, dimension) for t in inputs]
            if mode == "empty_vector":
                embeddings[0] = []
            if mode == "wrong_dimension":
                embeddings[0].append(99)
            if mode in ("string_vector", "bool_vector", "null_vector", "nested_vector", "nonfinite_vector"):
                embeddings[0][0] = {"string_vector": "1", "bool_vector": True,
                                    "null_vector": None, "nested_vector": [], "nonfinite_vector": "OVERFLOW"}[mode]
            items = [{"object": "embedding", "index": i, "embedding": v}
                     for i, v in enumerate(embeddings)]
            if mode == "later_failure" and attempt > 1:
                items = []
            if mode == "reverse":
                items.reverse()
            if mode == "missing_count":
                items = items[:-1]
            if mode == "extra_count":
                items.append({"index": len(items), "embedding": [1, 2, 3]})
            if mode == "duplicate_index":
                if len(items) > 1:
                    items[0]["index"] = items[1]["index"]
                else:
                    items.append(dict(items[0]))
            if mode in ("negative_index", "large_index", "float_index", "missing_index"):
                if mode == "missing_index":
                    items[0].pop("index")
                else:
                    items[0]["index"] = {"negative_index": -1, "large_index": 9999, "float_index": 0.5}[mode]
            if mode == "wrong_shape":
                items = "bad"
            result = {"embeddings": embeddings} if native_ollama else {"data": items}
            if native_ollama and mode == "missing_count":
                result["embeddings"] = embeddings[:-1]
        elif "rerank" in self.path:
            # Scores deliberately repeat across batch boundaries; integer score is legal.
            # Empty document text is legal baseline input, so it needs a deterministic score too.
            def score(text):
                suffix = text.rsplit("-", 1)[-1]
                return int(suffix) % 5 if suffix.isdigit() else 0
            documents = body.get("documents", [])
            items = [{"index": i, "relevance_score": score(t)} for i, t in enumerate(documents)]
            items.reverse()  # Do not let SQL rely on provider sorting or response order.
            if mode == "missing_count":
                items = items[:-1]
            if mode == "duplicate_index" and len(items) > 1:
                items[0]["index"] = items[1]["index"]
            if mode in ("negative_index", "large_index", "float_index"):
                items[0]["index"] = {"negative_index": -1, "large_index": 9999, "float_index": 0.5}[mode]
            if mode == "wrong_score":
                items[0]["relevance_score"] = "0.5"
            if mode == "wrong_shape":
                items = [None]
            result = {"results": items}
        else:
            prompt = body.get("prompt")
            if prompt is None:
                prompt = next((m["content"] for m in reversed(body.get("messages", []))
                               if m.get("role") == "user"), "")
            content = "echo:" + prompt
            if mode in ("empty_content", "null_content", "number_content"):
                content = {"empty_content": "", "null_content": None, "number_content": 12}[mode]
            if mode == "space_content":
                content = " "
            result = {"response": content} if native_ollama else {"choices": [{"message": {"content": content}}]}
            if mode == "wrong_shape":
                result = {"choices": []}
            if mode == "missing_choices":
                result = {}
            if mode == "missing_message":
                result = {"choices": [{}]}
            if mode == "missing_content":
                result = {"choices": [{"message": {}}]}
        if mode == "nonfinite_vector":
            self.reply(200, compact(result).replace('"OVERFLOW"', '1e400'), raw=True)
        else:
            self.reply(200, result)


class SQL:
    def __init__(self, args):
        self.argv = [args.client, "--host=" + args.host, "--port=" + str(args.port),
                     "--user=" + args.user, "--batch", "--raw", "--skip-column-names",
                     "--default-character-set=utf8mb4", "--connect-timeout=5", "--database=" + args.database]
        if args.password:
            self.argv.append("--password=" + args.password)
        self.timeout = args.sql_timeout

    def run(self, sql, error=False):
        proc = subprocess.run(self.argv, input="SET ob_query_timeout=15000000;\n" + sql + ";\n",
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=self.timeout)
        if error:
            if proc.returncode == 0:
                raise AssertionError("SQL unexpectedly succeeded: " + sql[:180] + " => " + proc.stdout[:180])
        elif proc.returncode:
            raise AssertionError("SQL failed: " + sql[:180] + "\n" + proc.stderr[-1800:])
        return proc.stdout.strip()

    def value(self, expression):
        value = self.run("SELECT HEX(CAST((%s) AS CHAR))" % expression)
        return None if value == "NULL" else bytes.fromhex(value).decode("utf-8")

    def ddl(self, sql, attempts=6):
        """Retry schema commands that lost a schema-refresh race (OB_EAGAIN)."""
        for attempt in range(attempts):
            try:
                return self.run(sql)
            except AssertionError as exc:
                if attempt == attempts - 1 or "ERROR 4023" not in str(exc):
                    raise
                time.sleep(0.2 * (attempt + 1))
        raise AssertionError("unreachable")

    def session_recovery(self, failing_sql, recovery_expression):
        # --force keeps THIS connection alive after the intentional error.
        sql = ("SET ob_query_timeout=15000000;\n%s;\nSELECT 'RECOVERY_SQL',1+2;\n"
               "SELECT 'RECOVERY_AI',HEX(%s);\n") % (failing_sql, recovery_expression)
        proc = subprocess.run(self.argv + ["--force"], input=sql, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=self.timeout)
        if "ERROR " not in proc.stderr or "RECOVERY_SQL\t3" not in proc.stdout:
            raise AssertionError("same-session error/recovery missing: " + proc.stdout + proc.stderr[-1000:])
        for line in proc.stdout.splitlines():
            if line.startswith("RECOVERY_AI\t"):
                return json.loads(bytes.fromhex(line.split("\t")[1]).decode())
        raise AssertionError("AI recovery failed in original session: " + proc.stderr[-1000:])


class AIEnhancement(unittest.TestCase):
    fixture = None
    sql = None
    sequence = 0

    def setUp(self):
        AIEnhancement.sequence += 1
        self.prefix = "aie_%d_%d_" % (os.getpid(), self.sequence)
        self.models, self.endpoints, self.tables = [], [], []
        self.fixture.reset()
        self.addCleanup(self.cleanup)

    def cleanup(self):
        errors = []
        for table in self.tables:
            try:
                self.sql.ddl("DROP TABLE IF EXISTS " + table)
            except AssertionError as exc:
                errors.append(exc)
        for endpoint in reversed(self.endpoints):
            try:
                self.sql.ddl("CALL DBMS_AI_SERVICE.DROP_AI_MODEL_ENDPOINT(%s)" % literal(endpoint))
            except AssertionError as exc:
                errors.append(exc)
        for model in reversed(self.models):
            try:
                self.sql.ddl("CALL DBMS_AI_SERVICE.DROP_AI_MODEL(%s)" % literal(model))
            except AssertionError as exc:
                errors.append(exc)
        if errors:
            raise errors[0]

    def model(self, kind="dense_embedding", provider="openai", key=True, request_model="fixture-model"):
        name = self.prefix + str(len(self.models))
        self.sql.ddl("CALL DBMS_AI_SERVICE.CREATE_AI_MODEL(%s,%s)" %
                     (literal(name), literal(compact({"type": kind, "model_name": "schema-model"}))))
        self.models.append(name)
        purpose = {"dense_embedding": "embed", "completion": "complete", "rerank": "rerank"}[kind]
        url = "http://127.0.0.1:%d/%s/%s" % (self.fixture.server_port, provider.lower(), purpose)
        config = {"ai_model_name": name, "url": url, "provider": provider}
        if request_model is not None:
            config["request_model_name"] = request_model
        if key:
            config["access_key"] = "fixture-key"
        endpoint = name + "_ep"
        self.sql.ddl("CALL DBMS_AI_SERVICE.CREATE_AI_MODEL_ENDPOINT(%s,%s)" %
                     (literal(endpoint), literal(compact(config))))
        self.endpoints.append(endpoint)
        return name

    def call(self, function, model, *arguments):
        return self.sql.value("%s(%s,%s)" % (function, literal(model), ",".join(arguments)))

    def embed(self, model, text, dimension=None):
        arguments = [literal(text)] + ([] if dimension is None else [str(dimension)])
        return json.loads(self.call("AI_EMBED", model, *arguments))

    def table(self, count=30):
        name = self.prefix + "rows"
        self.sql.ddl("CREATE TABLE %s(id INT PRIMARY KEY, text LONGTEXT, model VARCHAR(128), dimension INT)" % name)
        self.tables.append(name)
        rows = ["(%d,%s,NULL,3)" % (i, "NULL" if i % 7 == 0 else literal("row-%04d" % i)) for i in range(count)]
        for start in range(0, count, 100):
            self.sql.ddl("INSERT INTO %s VALUES %s" % (name, ",".join(rows[start:start + 100])))
        return name

    def recover(self, model):
        self.assertEqual(self.sql.value("1+2"), "3")
        self.assertEqual(json.loads(self.sql.value("AI_PROMPT('{0}','ok')")),
                         {"template": "{0}", "args": ["ok"]})
        self.fixture.reset()
        self.assertEqual(self.embed(model, "ok"), [218, 2, 325])

    def test_prompt_envelope_json(self):
        actual = json.loads(self.sql.value("AI_PROMPT('{0}:{1}',JSON_OBJECT('x',1),JSON_ARRAY(2,'中'))"))
        self.assertEqual(actual, {"template": "{0}:{1}", "args": [{"x": 1}, [2, "中"]]})

    def test_prompt_long_text_and_nested(self):
        model = self.model("completion")
        table = self.table(1)
        text = ('中"\\\n\x00' * 1024) + "{0}"
        template = "{0}|{0}|{1}"
        self.sql.run("UPDATE %s SET text=%s WHERE id=0" % (table, literal(text)))
        envelope = "AI_PROMPT(%s,text,AI_PROMPT('nested {0}','世界'))" % literal(template)
        actual = self.sql.run("SELECT HEX(AI_COMPLETE(%s,%s)) FROM %s" % (literal(model), envelope, table))
        # AI_COMPLETE preserves LONGTEXT: the SQL value is the provider's raw body text, not JSON-quoted.
        self.assertEqual(bytes.fromhex(actual).decode(), "echo:" + text + "|" + text + "|nested 世界")
        self.assertEqual(self.fixture.snapshot()[-1]["body"]["model"], "fixture-model")
        raw = self.sql.run("SELECT HEX(AI_PROMPT(text,text)) FROM %s" % table)
        self.assertEqual(json.loads(bytes.fromhex(raw).decode()), {"template": text, "args": [text]})

    def test_prompt_render_structured_and_indices(self):
        model = self.model("completion")
        actual = self.call("AI_COMPLETE", model, "AI_PROMPT('{0}|{1}',JSON_OBJECT('a',1),JSON_ARRAY('中',2))")
        left, right = actual.removeprefix("echo:").split("|")
        self.assertEqual(json.loads(left), {"a": 1})
        self.assertEqual(json.loads(right), ["中", 2])
        # Non-numeric / unbalanced braces stay literal text; only ASCII {digits} are placeholders.
        self.assertEqual(self.call("AI_COMPLETE", model, "AI_PROMPT(%s,'v')" % literal('{"a":1} {0} {')), 'echo:{"a":1} v {')
        for template in ("{1}", "{999999999999999999999999999999999}"):
            with self.subTest(template=template):
                self.sql.run("SELECT AI_COMPLETE(%s,AI_PROMPT(%s,'x'))" % (literal(model), literal(template)), error=True)

    def test_complete_config_and_contract(self):
        model = self.model("completion")
        for config in ("NULL", "JSON_OBJECT('temperature',0.25,'max_tokens',17)",
                       literal('{"temperature":0.25,"max_tokens":17}')):
            with self.subTest(config=config):
                result = self.call("AI_COMPLETE", model, literal('中"\n\\'), config)
                self.assertEqual(result, 'echo:中"\n\\')
                body = self.fixture.snapshot()[-1]["body"]
                self.assertEqual(body["model"], "fixture-model")
                if config != "NULL":
                    self.assertEqual(body["temperature"], 0.25)
                    self.assertEqual(body["max_tokens"], 17)
        table = self.table(1)
        config = compact({"temperature": 0.5, "max_tokens": 11, "fixture_padding": "x" * 10000})
        self.sql.run("UPDATE %s SET text=%s" % (table, literal(config)))
        value = self.sql.run("SELECT HEX(AI_COMPLETE(%s,'long',text)) FROM %s" % (literal(model), table))
        self.assertEqual(bytes.fromhex(value).decode(), "echo:long")
        # Non-empty does not mean non-blank: a whitespace-only content is still a legal response.
        self.fixture.reset("space_content")
        self.assertEqual(self.call("AI_COMPLETE", model, "'p'"), " ")
        self.fixture.reset()
        for config in ("JSON_ARRAY(1)", "JSON_OBJECT('temperature','bad')", "JSON_OBJECT('max_tokens',0)"):
            with self.subTest(invalid_config=config):
                self.sql.run("SELECT AI_COMPLETE(%s,'x',%s)" % (literal(model), config), error=True)
        reserved = "JSON_OBJECT('model','override','messages',JSON_ARRAY(),'stream',true)"
        self.assertEqual(self.call("AI_COMPLETE", model, "'bound prompt'", reserved), "echo:bound prompt")
        body = self.fixture.snapshot()[-1]["body"]
        self.assertEqual(body["model"], "fixture-model")
        self.assertIsNot(body.get("stream"), True)
        fallback = self.model("completion", request_model=None)
        self.assertEqual(self.call("AI_COMPLETE", fallback, "'fallback'"), "echo:fallback")
        self.assertEqual(self.fixture.snapshot()[-1]["body"]["model"], "schema-model")

    def test_complete_invalid_responses(self):
        model = self.model("completion")
        for mode in ("empty_content", "null_content", "number_content", "wrong_shape", "missing_choices",
                     "missing_message", "missing_content", "root_array", "invalid_json"):
            with self.subTest(mode=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_COMPLETE(%s,'x')" % literal(model), error=True)
                self.fixture.reset()
                self.assertEqual(self.call("AI_COMPLETE", model, "'recovered'"), "echo:recovered")

    def test_embed_scalar_defaults_dimensions_and_null(self):
        model = self.model()
        self.assertEqual(self.embed(model, "a"), [97, 1, 97])
        self.assertNotIn("dimensions", self.fixture.snapshot()[-1]["body"])
        self.assertEqual(self.embed(model, "ab", 5), [195, 2, 293, 196, 3])
        # With no SQL dimension, use the provider's response dimension rather than
        # assuming the fixture's usual dimension or a model-specific constant.
        self.fixture.reset("dimension_7")
        self.assertEqual(self.embed(model, "a"), vector("a", 7))
        self.assertNotIn("dimensions", self.fixture.snapshot()[-1]["body"])
        self.fixture.reset()
        # Text-like content (CHAR, not just VARCHAR) is accepted and materialized as real text.
        self.assertEqual(json.loads(self.sql.value("AI_EMBED(%s,CAST('ab' AS CHAR(2)),3)" % literal(model))),
                         vector("ab", 3))
        # Baseline compatibility: every non-text content type is implicitly cast to VARCHAR
        # (BINARY/BLOB and numeric included); only a NULL content propagates SQL NULL.
        for expression, expected in (("AI_EMBED(%s,CAST('a' AS BINARY),3)" % literal(model), [97, 1, 97]),
                                     ("AI_EMBED(%s,1,3)" % literal(model), [49, 1, 49])):
            with self.subTest(content=expression):
                self.assertEqual(json.loads(self.sql.value(expression)), expected)
        before = len(self.fixture.snapshot())
        for expression in ("AI_EMBED(%s,NULL)" % literal(model), "AI_EMBED(NULL,'a')", "AI_EMBED(NULL,'a',NULL)"):
            with self.subTest(expression=expression):
                self.assertIsNone(self.sql.value(expression))
        self.assertEqual(len(self.fixture.snapshot()), before)

    def test_embed_invalid_dimensions(self):
        model = self.model()
        for dimension in ("0", "-1", "1.5", "1e0", "NULL", "18446744073709551615", "'3'"):
            with self.subTest(dimension=dimension):
                self.fixture.reset()
                self.sql.run("SELECT AI_EMBED(%s,'a',%s)" % (literal(model), dimension), error=True)
                self.assertEqual(self.fixture.snapshot(), [])
        self.recover(model)

    def test_embed_invalid_responses_and_recovery(self):
        model = self.model()
        for mode in ("root_array", "wrong_shape", "missing_count", "extra_count", "duplicate_index", "negative_index",
                     "large_index", "float_index", "missing_index", "empty_vector", "string_vector", "bool_vector",
                     "null_vector", "nested_vector", "nonfinite_vector", "wrong_dimension", "invalid_json"):
            with self.subTest(mode=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_EMBED(%s,'a',3)" % literal(model), error=True)
                self.recover(model)

    def test_ollama_native_and_endpoint_switch(self):
        embed = self.model(provider="OlLaMa", key=False)
        complete = self.model("completion", provider="OLLAMA", key=False)
        self.assertEqual(self.embed(embed, "a"), [97, 1, 97])
        self.assertEqual(self.call("AI_COMPLETE", complete, "'hello'", "NULL"), "echo:hello")
        for request in self.fixture.snapshot():
            self.assertIsNone(request["authorization"])
            self.assertIn("application/json", request["content_type"])
        self.assertIs(self.fixture.snapshot()[-1]["body"]["stream"], False)
        # A user config must not be able to turn Ollama's required stream:false into streaming mode.
        self.assertEqual(self.call("AI_COMPLETE", complete, "'hi'", "JSON_OBJECT('stream',true)"), "echo:hi")
        self.assertIs(self.fixture.snapshot()[-1]["body"]["stream"], False)
        for mode in ("empty_content", "null_content", "number_content", "wrong_shape", "root_array", "invalid_json"):
            with self.subTest(ollama_complete_invalid=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_COMPLETE(%s,'x')" % literal(complete), error=True)
                self.fixture.reset()
                self.assertEqual(self.call("AI_COMPLETE", complete, "'recovered'"), "echo:recovered")
        ep = self.endpoints[0]
        self.sql.run("CALL DBMS_AI_SERVICE.ALTER_AI_MODEL_ENDPOINT(%s,%s)" %
                     (literal(ep), literal('{"provider":"openai"}')), error=True)
        patch = {"provider": "OpEnAi", "access_key": "fixture-key",
                 "url": "http://127.0.0.1:%d/openai/embed" % self.fixture.server_port,
                 "request_model_name": "switched"}
        self.sql.ddl("CALL DBMS_AI_SERVICE.ALTER_AI_MODEL_ENDPOINT(%s,%s)" % (literal(ep), literal(compact(patch))))
        self.assertEqual(self.embed(embed, "b"), [98, 1, 98])
        self.assertEqual(self.fixture.snapshot()[-1]["body"]["model"], "switched")
        patch = {"provider": "ollama", "access_key": "",
                 "url": "http://127.0.0.1:%d/ollama/embed" % self.fixture.server_port}
        self.sql.ddl("CALL DBMS_AI_SERVICE.ALTER_AI_MODEL_ENDPOINT(%s,%s)" % (literal(ep), literal(compact(patch))))
        self.assertEqual(self.embed(embed, "c"), [99, 1, 99])
        self.assertIsNone(self.fixture.snapshot()[-1]["authorization"])
        self.assertEqual(self.sql.value("(SELECT COUNT(*) FROM oceanbase.DBA_OB_AI_MODEL_ENDPOINTS WHERE ENDPOINT_NAME=%s)" % literal(ep)), "1")
        for mode in ("empty_vector", "missing_count", "null_vector", "root_array"):
            with self.subTest(ollama_invalid=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_EMBED(%s,'a',3)" % literal(embed), error=True)
        self.fixture.reset()
        self.sql.ddl("CALL DBMS_AI_SERVICE.DROP_AI_MODEL_ENDPOINT(%s)" % literal(ep))
        self.endpoints.remove(ep)
        self.assertEqual(self.sql.value("(SELECT COUNT(*) FROM oceanbase.DBA_OB_AI_MODEL_ENDPOINTS WHERE ENDPOINT_NAME=%s)" % literal(ep)), "0")

    def test_rerank_boundaries_ties_and_originals(self):
        model = self.model("rerank", "siliconflow")
        for count in (1, 19, 20, 21, 39, 40, 41, 61):
            for objects in (False, True):
                with self.subTest(count=count, objects=objects):
                    docs = [{"id": 9000 + i * 7, "text": "doc-%d" % i, "extra": [i]} if objects else "doc-%d" % i for i in range(count)]
                    args = ["'query'", literal(compact(docs))] + (["'text'"] if objects else [])
                    self.fixture.reset()
                    result = json.loads(self.call("AI_RERANK", model, *args))
                    order = sorted(range(count), key=lambda i: (-(i % 5), i))
                    self.assertEqual(len(result), count)
                    for item, index in zip(result, order):
                        if objects:
                            self.assertEqual(item, dict(docs[index], _model_score=index % 5))
                        else:
                            self.assertEqual(item["index"], index)
                            self.assertEqual(item["relevance_score"], index % 5)
                    self.assertEqual([len(c["body"]["documents"]) for c in self.fixture.snapshot()],
                                     [min(20, count - start) for start in range(0, count, 20)])

    def test_rerank_invalid_responses(self):
        model = self.model("rerank", "cohere")
        for mode in ("missing_count", "duplicate_index", "negative_index", "large_index", "float_index", "wrong_score", "wrong_shape"):
            with self.subTest(mode=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_RERANK(%s,'q','[\"doc-0\",\"doc-1\"]')" % literal(model), error=True)
                self.fixture.reset()
                self.assertEqual(len(json.loads(self.call("AI_RERANK", model, "'q'", "'[\"doc-0\"]'"))), 1)
        self.assertEqual(json.loads(self.call("AI_RERANK", model, "'q'", "'[\"doc-0\"]'", "NULL"))[0]["index"], 0)
        # Baseline compatibility: empty document text is legal in both branches, but the
        # object branch still requires a present, string-typed doc_key field on every doc.
        self.fixture.reset()
        strings = json.loads(self.call("AI_RERANK", model, "'q'", literal(compact(["", "doc-1"]))))
        self.assertEqual([r["index"] for r in strings], [1, 0])
        self.assertEqual([r["relevance_score"] for r in strings], [1, 0])
        objects = json.loads(self.call("AI_RERANK", model, "'q'", literal(compact([{"text": ""}, {"text": "doc-1"}])), "'text'"))
        self.assertEqual([r["text"] for r in objects], ["doc-1", ""])
        self.assertEqual([r["_model_score"] for r in objects], [1, 0])
        # An empty doc_key argument itself is still a deterministic error (unchanged baseline).
        self.sql.run("SELECT AI_RERANK(%s,'q',%s,%s)" %
                     (literal(model), literal('["doc-0"]'), literal("")), error=True)
        for docs in ([{"id": 1}], [{"text": 2}], ["doc-0", {"text": "doc-1"}]):
            with self.subTest(invalid_docs=docs):
                self.sql.run("SELECT AI_RERANK(%s,'q',%s,'text')" % (literal(model), literal(compact(docs))), error=True)

    def batch_rows(self, table, model_sql, dimension_sql="3", suffix="", verify_batch=True):
        self.fixture.reset("reverse")
        # Project AI_EMBED directly: wrapping it in another function (HEX/CAST) makes the
        # engine evaluate the expression row by row, which bypasses the batch evaluator.
        result = self.sql.run("SELECT id,AI_EMBED(%s,text,%s) FROM %s %s" %
                              (model_sql, dimension_sql, table, suffix))
        rows = []
        for line in result.splitlines():
            row_id, encoded = line.split("\t")
            row_id = int(row_id)
            actual = None if encoded == "NULL" else json.loads(encoded)
            dimension = 3 if dimension_sql == "3" else 3 + row_id % 2
            self.assertEqual(actual, None if row_id % 7 == 0 else vector("row-%04d" % row_id, dimension))
            rows.append(row_id)
        calls = self.fixture.snapshot()
        self.assertTrue(calls, "no HTTP request was sent for non-NULL rows")
        inputs = [text for c in calls for text in c["body"]["input"]]
        self.assertNotIn(None, inputs)
        self.assertTrue(all(int(t.rsplit("-", 1)[1]) % 7 != 0 for t in inputs))
        # Every non-NULL SQL row is sent exactly once: no duplicates, no missing rows.
        self.assertEqual(sorted(inputs),
                         sorted("row-%04d" % i for i in rows if i % 7 != 0))
        if verify_batch:
            self.assertTrue(any(len(c["body"]["input"]) >= 2 for c in calls), "no HTTP request carried multiple SQL rows")
        print("request accounting: rows=%d requests=%d max_inputs=%d" %
              (len(rows), len(calls), max([len(c["body"]["input"]) for c in calls] or [0])), flush=True)
        return rows, inputs

    def test_embed_batch_filter_reverse_and_limit(self):
        model = self.model()
        table = self.table(67)
        rows, inputs = self.batch_rows(table, literal(model), suffix="WHERE MOD(id,3)<>1 ORDER BY id")
        self.assertEqual(rows, [i for i in range(67) if i % 3 != 1])
        self.assertTrue(all(int(t.rsplit("-", 1)[1]) % 3 != 1 for t in inputs))
        rows, _ = self.batch_rows(table, literal(model), suffix="WHERE MOD(id,3)<>1 ORDER BY id LIMIT 9 OFFSET 5")
        self.assertEqual(rows, [i for i in range(67) if i % 3 != 1][5:14])

    def test_embed_multibatch_models_dimensions_and_nulls(self):
        first, second = self.model(), self.model(request_model="second-model")
        table = self.table(1201)
        self.sql.run("UPDATE %s SET model=CASE WHEN MOD(id,2)=0 THEN %s ELSE %s END,dimension=3+MOD(id,2)" %
                     (table, literal(first), literal(second)))
        rows, _ = self.batch_rows(table, "model", "dimension", suffix="ORDER BY id")
        self.assertEqual(rows, list(range(1201)))
        pairs = {(c["body"]["model"], c["body"]["dimensions"]) for c in self.fixture.snapshot()}
        self.assertEqual(pairs, {("fixture-model", 3), ("second-model", 4)})
        for call in self.fixture.snapshot():
            parity = 0 if call["body"]["model"] == "fixture-model" else 1
            self.assertTrue(all(int(t.rsplit("-", 1)[1]) % 2 == parity for t in call["body"]["input"]))
        self.sql.run("UPDATE %s SET model=NULL WHERE MOD(id,5)=0" % table)
        self.fixture.reset("reverse")
        raw = self.sql.run("SELECT id,AI_EMBED(model,text,dimension) FROM %s ORDER BY id" % table)
        for line in raw.splitlines():
            index, value = line.split("\t")
            index = int(index)
            self.assertEqual(None if value == "NULL" else json.loads(value),
                             None if index % 5 == 0 or index % 7 == 0 else vector("row-%04d" % index, 3 + index % 2))
        self.assertTrue(self.fixture.snapshot(), "no request sent for rows with non-NULL model/content")
        self.assertTrue(all(int(t.rsplit("-", 1)[1]) % 5 != 0
                            for c in self.fixture.snapshot() for t in c["body"]["input"]))
        self.sql.run("UPDATE %s SET text=NULL" % table)
        self.fixture.reset()
        self.assertEqual(self.sql.value("(SELECT COUNT(*) FROM %s WHERE AI_EMBED(%s,text) IS NULL)" % (table, literal(first))), "1201")
        self.assertEqual(self.fixture.snapshot(), [])

    def test_network_failures_retry_and_recovery(self):
        model = self.model()
        for mode in ("http500", "http429", "disconnect", "invalid_json"):
            with self.subTest(mode=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_EMBED(%s,'a')" % literal(model), error=True)
                self.recover(model)
        self.fixture.reset("retry")
        self.assertEqual(self.embed(model, "a"), [97, 1, 97])
        self.assertGreaterEqual(len(self.fixture.snapshot()), 2)

    def test_embed_later_batch_failure_and_recovery(self):
        model = self.model()
        table = self.table(1201)
        self.fixture.reset("later_failure")
        self.sql.run("SELECT AI_EMBED(%s,text,3) FROM %s" % (literal(model), table), error=True)
        self.assertGreaterEqual(len(self.fixture.snapshot()), 2)
        self.recover(model)

    def test_embed_batch_malformed_responses(self):
        model = self.model()
        table = self.table(67)
        for mode in ("duplicate_index", "missing_count", "wrong_dimension", "negative_index", "string_vector"):
            with self.subTest(mode=mode):
                self.fixture.reset(mode)
                self.sql.run("SELECT AI_EMBED(%s,text,3) FROM %s WHERE text IS NOT NULL" % (literal(model), table), error=True)
                self.assertTrue(any(len(c["body"]["input"]) >= 2 for c in self.fixture.snapshot()),
                                "malformed-response case never reached the multi-row batch evaluator")
                self.recover(model)

    def test_embed_batch_duplicates_and_case_skip(self):
        model = self.model()
        table = self.table(16)
        self.sql.run("UPDATE %s SET text=CASE WHEN MOD(id,2)=0 THEN 'duplicate' ELSE CONCAT('skip-',id) END" % table)
        self.fixture.reset("reverse")
        raw = self.sql.run("SELECT id,CASE WHEN MOD(id,2)=0 THEN AI_EMBED(%s,text,3) ELSE NULL END FROM %s ORDER BY id" %
                           (literal(model), table))
        for line in raw.splitlines():
            index, value = line.split("\t")
            self.assertEqual(None if value == "NULL" else json.loads(value),
                             None if int(index) % 2 else [955, 9, 4737])
        inputs = [t for c in self.fixture.snapshot() for t in c["body"]["input"]]
        self.assertEqual(inputs, ["duplicate"] * 8)
        self.assertTrue(any(len(c["body"]["input"]) >= 2 for c in self.fixture.snapshot()))

    def test_network_timeout_and_recovery(self):
        model = self.model()
        self.fixture.reset("timeout")
        self.sql.run("SET ob_query_timeout=1000000; SELECT AI_EMBED(%s,'a')" % literal(model), error=True)
        self.recover(model)

    def test_failure_same_session_recovery(self):
        failing, healthy = self.model(), self.model()
        patch = {"url": "http://127.0.0.1:%d/openai/embed/normal" % self.fixture.server_port}
        self.sql.ddl("CALL DBMS_AI_SERVICE.ALTER_AI_MODEL_ENDPOINT(%s,%s)" %
                     (literal(self.endpoints[1]), literal(compact(patch))))
        for mode in ("missing_count", "invalid_json", "http500"):
            with self.subTest(mode=mode):
                self.fixture.reset(mode)
                self.assertEqual(self.sql.session_recovery("SELECT AI_EMBED(%s,'bad',3)" % literal(failing),
                                                          "AI_EMBED(%s,'ok',3)" % literal(healthy)), [218, 2, 325])


class FixtureContract(unittest.TestCase):
    """Can run without a database; exercises real HTTP serialization and accounting."""
    def test_protocols_and_faults(self):
        with Fixture("127.0.0.1", 0) as fixture:
            thread = threading.Thread(target=fixture.serve_forever, daemon=True)
            thread.start()
            try:
                def post(path, payload):
                    request = Request("http://127.0.0.1:%d/%s" % (fixture.server_port, path),
                                      data=compact(payload).encode(), headers={"Content-Type": "application/json"})
                    with urlopen(request, timeout=5) as response:
                        return json.load(response)
                result = post("openai/embed/reverse", {"input": ["a", "b"], "model": "m"})
                self.assertEqual(result["data"], [{"object": "embedding", "index": 1, "embedding": [98, 1, 98]},
                                                 {"object": "embedding", "index": 0, "embedding": [97, 1, 97]}])
                self.assertEqual(post("ollama/embed", {"input": ["a"], "model": "m"}), {"embeddings": [[97, 1, 97]]})
                self.assertEqual(post("ollama/generate", {"prompt": "中"}), {"response": "echo:中"})
                self.assertEqual(post("cohere/rerank", {"documents": ["doc-3", "doc-8"]}),
                                 {"results": [{"index": 1, "relevance_score": 3}, {"index": 0, "relevance_score": 3}]})
                self.assertEqual(post("openai/embed/root_array", {"input": ["x"]}), [])
                self.assertEqual(fixture.snapshot()[0]["body"]["input"], ["a", "b"])
            finally:
                fixture.shutdown()
                thread.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=18882, help="SQL port")
    parser.add_argument("--client", default="obclient")
    parser.add_argument("--user", default="root")
    parser.add_argument("--password", default="")
    parser.add_argument("--database", default="test")
    parser.add_argument("--mock-port", type=int, default=8000)
    parser.add_argument("--mock-default-dimension", type=int, default=3,
                        help="provider default dimension simulated by the fixture")
    parser.add_argument("--sql-timeout", type=int, default=60)
    parser.add_argument("--filter", default="", help="comma-separated test name substrings")
    parser.add_argument("--serve-mock", action="store_true")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--self-test-mock", action="store_true")
    args = parser.parse_args()
    if args.self_test_mock:
        result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(FixtureContract))
        return 0 if result.wasSuccessful() else 1
    names = unittest.defaultTestLoader.getTestCaseNames(AIEnhancement)
    names = [n for n in names if not args.filter or any(f in n for f in args.filter.split(","))]
    if args.list:
        print("\n".join(names))
        return 0
    if not names:
        parser.error("no tests matched --filter")
    with Fixture("127.0.0.1", args.mock_port, args.mock_default_dimension) as fixture:
        if args.serve_mock:
            print("Mock ready on 127.0.0.1:%d; GET /requests records requests" % fixture.server_port, flush=True)
            try:
                fixture.serve_forever()
            except KeyboardInterrupt:
                pass
            return 0
        thread = threading.Thread(target=fixture.serve_forever, daemon=True)
        thread.start()
        AIEnhancement.fixture, AIEnhancement.sql = fixture, SQL(args)
        try:
            AIEnhancement.sql.run("SELECT 1")
            result = unittest.TextTestRunner(verbosity=2).run(unittest.TestSuite(AIEnhancement(n) for n in names))
            return 0 if result.wasSuccessful() else 1
        finally:
            fixture.shutdown()
            thread.join()


if __name__ == "__main__":
    raise SystemExit(main())
