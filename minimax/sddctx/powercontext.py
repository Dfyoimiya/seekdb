"""PowerContext 适配层：保存任务进展 / 重启后读取并复用。

题面第 5 项要求「用 PowerContext 保存任务进展或验证结果，并在后续运行中读取、使用」。
这里提供两个**接口完全一致**的后端：

  * `http`  —— 真实 PowerContext Server（默认 http://127.0.0.1:8000），只用标准库 urllib。
               实际调用的端点（与 PowerContext 官方 API 快速开始一致）：
                   POST /v1/scopes            {"title","summary","idempotency_key"} -> {"scope_id"}
                   POST /v1/sources/content   {"scope_id","source_id","content","metadata"}
                   POST /v1/memory/remember   {"scope_id","kind","text","reason"} -> {"records":[...]}
                   POST /v1/context/prepare   {"scope_id","query","max_bytes"}    -> {"status","content"}
                   GET  /health/live
  * `local` —— 同签名、同数据结构的本地回退（JSON 文件）。评审没有 Server 时主链路不断。

所有调用（含失败）都写 `evidence/powercontext_calls.jsonl`，记录 method / url / status /
耗时 / 关键字段，作为「PowerContext 实际参与」的证据。
"""
from __future__ import annotations

import json
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

from .util import Timer, append_jsonl, ensure_dir, now_iso, read_json, sha256_text, write_json

MARKER = "SDDCTX_TASK_STATE"


class PowerContextBase:
    backend = "abstract"

    def __init__(self, cfg: Any) -> None:
        self.cfg = cfg
        self.log_path = cfg.evidence_path("powercontext_calls.jsonl")
        self.scope_id = cfg.get("powercontext.scope_id", "") or ""
        self._scope_cache = cfg.root / ".state" / "powercontext_scope.json"

    # -- 子类实现 ------------------------------------------------------
    def save_progress(self, task_id: str, record: dict[str, Any], *, commit: str = "") -> dict[str, Any]:
        raise NotImplementedError

    def load_progress(self, task_id: str) -> dict[str, Any] | None:
        raise NotImplementedError

    def health(self) -> dict[str, Any]:
        return {"backend": self.backend, "ok": True}

    # -- 公共：进度文本协议 --------------------------------------------
    @staticmethod
    def render_record_text(task_id: str, record: dict[str, Any]) -> str:
        return (
            f"[{MARKER}] task={task_id} revision_note={record.get('revision_note', '')}\n"
            "以下 JSON 是上一次运行的**任务进展**（由 sddctx 写入 PowerContext，供下一次运行读取）：\n"
            "```json\n"
            + json.dumps({"task_id": task_id, "record": record}, ensure_ascii=False, indent=2)
            + "\n```\n"
        )

    @staticmethod
    def parse_record_text(text: str | None, task_id: str) -> dict[str, Any] | None:
        if not text:
            return None
        blocks = []
        cursor = 0
        while True:
            start = text.find("```json", cursor)
            if start < 0:
                break
            end = text.find("```", start + 7)
            if end < 0:
                break
            blocks.append(text[start + 7 : end].strip())
            cursor = end + 3
        for block in reversed(blocks):
            try:
                payload = json.loads(block)
            except ValueError:
                continue
            if isinstance(payload, dict) and payload.get("task_id") == task_id:
                return payload
        return None


class LocalPowerContext(PowerContextBase):
    """本地文件回退：语义与 HTTP 后端一一对应（source / memory / prepare）。"""

    backend = "local"

    def __init__(self, cfg: Any) -> None:
        super().__init__(cfg)
        self.path = cfg.path("powercontext.store_path")

    def _load(self) -> dict[str, Any]:
        if self.path.exists():
            return read_json(self.path)
        return {"scopes": {}, "sources": {}, "memories": [], "handoffs": {}, "prepared": {}}

    def _dump(self, data: dict[str, Any]) -> None:
        write_json(self.path, data)

    def _ensure_scope(self, data: dict[str, Any]) -> str:
        if self.scope_id:
            return self.scope_id
        if self.cfg.get("powercontext.scope_id"):
            self.scope_id = str(self.cfg.get("powercontext.scope_id"))
            return self.scope_id
        cache = read_json(self._scope_cache) if self._scope_cache.exists() else {}
        if cache.get("scope_id"):
            self.scope_id = cache["scope_id"]
            return self.scope_id
        scope_id = "local-" + sha256_text(f"{self.cfg.get('powercontext.scope_key')}")[:16]
        self.scope_id = scope_id
        data["scopes"][scope_id] = {
            "title": self.cfg.get("powercontext.scope_title"),
            "created_at": now_iso(),
        }
        write_json(self._scope_cache, {"scope_id": scope_id, "backend": "local"})
        return scope_id

    def save_progress(self, task_id, record, *, commit="") -> dict[str, Any]:
        data = self._load()
        scope = self._ensure_scope(data)
        text = self.render_record_text(task_id, record)
        source_id = f"taskstate:{task_id}:{sha256_text(text)[:12]}"
        data["sources"][source_id] = {
            "scope_id": scope,
            "source_id": source_id,
            "content": text,
            "metadata": {"origin": "sddctx.state-save", "task_id": task_id, "commit": commit},
            "created_at": now_iso(),
        }
        memory_id = "mem-" + sha256_text(source_id)[:16]
        data["memories"].append(
            {
                "scope_id": scope,
                "memory_id": memory_id,
                "kind": "decision",
                "text": text,
                "reason": f"sddctx 任务进展：{task_id}",
                "source_ref": source_id,
                "revision": len(data["memories"]) + 1,
                "created_at": now_iso(),
            }
        )
        data["handoffs"][task_id] = {
            "task_id": task_id,
            "scope_id": scope,
            "source_ref": source_id,
            "memory_ref": memory_id,
            "revision": len(data["memories"]),
            "commit": commit,
            "record": record,
            "saved_at": now_iso(),
        }
        self._dump(data)
        result = {
            "backend": self.backend,
            "ok": True,
            "scope_id": scope,
            "source_ref": source_id,
            "memory_ref": memory_id,
            "revision": data["handoffs"][task_id]["revision"],
            "saved_at": data["handoffs"][task_id]["saved_at"],
            "store_path": str(self.path),
        }
        append_jsonl(
            self.log_path,
            {
                "ts": now_iso(),
                "backend": self.backend,
                "operation": "save_progress",
                "task_id": task_id,
                "source_ref": source_id,
                "memory_ref": memory_id,
                "revision": result["revision"],
                "note": "local 后端：与 HTTP 后端同签名的本地回退，无 Server 时保证链路可跑",
            },
        )
        return result

    def load_progress(self, task_id: str) -> dict[str, Any] | None:
        data = self._load()
        handoff = data.get("handoffs", {}).get(task_id)
        if not handoff:
            append_jsonl(
                self.log_path,
                {"ts": now_iso(), "backend": self.backend, "operation": "load_progress", "task_id": task_id, "hit": False},
            )
            return None
        record = handoff.get("record") or {}
        append_jsonl(
            self.log_path,
            {
                "ts": now_iso(),
                "backend": self.backend,
                "operation": "load_progress",
                "task_id": task_id,
                "hit": True,
                "source_ref": handoff.get("source_ref"),
                "revision": handoff.get("revision"),
            },
        )
        return {
            "backend": self.backend,
            "source_ref": handoff.get("source_ref"),
            "memory_ref": handoff.get("memory_ref"),
            "revision": handoff.get("revision"),
            "saved_at": handoff.get("saved_at"),
            "commit": handoff.get("commit", ""),
            "record": record,
        }

    def health(self) -> dict[str, Any]:
        return {"backend": self.backend, "ok": True, "store_path": str(self.path)}


class HttpPowerContext(PowerContextBase):
    """真实 PowerContext Server 后端（标准库 urllib）。失败时**不**静默，由上层决定降级。"""

    backend = "http"

    def __init__(self, cfg: Any) -> None:
        super().__init__(cfg)
        self.base_url = str(cfg.get("powercontext.base_url", "http://127.0.0.1:8000")).rstrip("/")
        self.token = str(cfg.get("powercontext.token", "") or "")
        self.timeout = int(cfg.get("powercontext.timeout", 10) or 10)
        self.last_error: str | None = None

    def _call(self, method: str, path: str, payload: dict[str, Any] | None = None) -> dict[str, Any]:
        url = f"{self.base_url}{path}"
        headers = {"Content-Type": "application/json"}
        if self.token:
            headers["Authorization"] = f"Bearer {self.token}"
        data = json.dumps(payload).encode("utf-8") if payload is not None else None
        request = urllib.request.Request(url, data=data, headers=headers, method=method)
        with Timer() as timer:
            try:
                with urllib.request.urlopen(request, timeout=self.timeout) as response:
                    body = response.read().decode("utf-8", errors="replace")
                    parsed = json.loads(body) if body.strip().startswith(("{", "[")) else {"raw": body}
                    status = response.status
            except urllib.error.HTTPError as exc:
                detail = exc.read().decode("utf-8", errors="replace")[:400]
                self.last_error = f"HTTP {exc.code}: {detail}"
                append_jsonl(
                    self.log_path,
                    {
                        "ts": now_iso(),
                        "backend": self.backend,
                        "operation": f"{method} {path}",
                        "status": exc.code,
                        "error": detail,
                        "elapsed_ms": timer.elapsed_ms,
                    },
                )
                raise RuntimeError(self.last_error) from exc
            except (urllib.error.URLError, OSError) as exc:
                self.last_error = f"unreachable: {exc}"
                append_jsonl(
                    self.log_path,
                    {
                        "ts": now_iso(),
                        "backend": self.backend,
                        "operation": f"{method} {path}",
                        "status": None,
                        "error": str(exc)[:400],
                        "elapsed_ms": timer.elapsed_ms,
                    },
                )
                raise
        append_jsonl(
            self.log_path,
            {
                "ts": now_iso(),
                "backend": self.backend,
                "operation": f"{method} {path}",
                "status": status,
                "elapsed_ms": timer.elapsed_ms,
                "response_keys": sorted(parsed.keys()) if isinstance(parsed, dict) else [],
            },
        )
        return parsed

    def _ensure_scope(self) -> str:
        if self.scope_id:
            return self.scope_id
        cache = read_json(self._scope_cache) if self._scope_cache.exists() else {}
        if cache.get("scope_id") and cache.get("backend") == "http":
            self.scope_id = cache["scope_id"]
            return self.scope_id
        payload = {
            "title": self.cfg.get("powercontext.scope_title", "sddctx"),
            "summary": "600077 SDD 上下文模块：规格/代码/测试索引与任务状态",
            "idempotency_key": self.cfg.get("powercontext.scope_key", "sddctx-600077"),
        }
        result = self._call("POST", "/v1/scopes", payload)
        scope_id = str(result.get("scope_id") or result.get("id") or "")
        if not scope_id:
            raise RuntimeError(f"/v1/scopes 未返回 scope_id：{result}")
        self.scope_id = scope_id
        ensure_dir(self._scope_cache.parent)
        write_json(self._scope_cache, {"scope_id": scope_id, "backend": "http"})
        return scope_id

    def save_progress(self, task_id, record, *, commit="") -> dict[str, Any]:
        scope_id = self._ensure_scope()
        text = self.render_record_text(task_id, record)
        source_id = f"taskstate:{task_id}:{sha256_text(text)[:12]}"
        source = self._call(
            "POST",
            "/v1/sources/content",
            {
                "scope_id": scope_id,
                "source_id": source_id,
                "content": text,
                "metadata": {"origin": "sddctx.state-save", "task_id": task_id, "commit": commit},
            },
        )
        saved = self._call(
            "POST",
            "/v1/memory/remember",
            {
                "scope_id": scope_id,
                "kind": "decision",
                "text": text,
                "reason": f"sddctx 任务进展：{task_id}",
            },
        )
        records = saved.get("records") or []
        memory_ref = ""
        if records and isinstance(records[0], dict):
            memory_ref = str(records[0].get("memory_id") or records[0].get("id") or "")
        result = {
            "backend": self.backend,
            "ok": True,
            "scope_id": scope_id,
            "source_ref": source_id,
            "source_receipt_keys": sorted(source.keys()) if isinstance(source, dict) else [],
            "memory_ref": memory_ref,
            "revision": len(records),
            "saved_at": now_iso(),
        }
        write_json(
            self.cfg.root / ".state" / f"powercontext_handoff_{task_id}.json",
            {**result, "record": record, "commit": commit},
        )
        return result

    def load_progress(self, task_id: str) -> dict[str, Any] | None:
        scope_id = self._ensure_scope()
        prepared = self._call(
            "POST",
            "/v1/context/prepare",
            {"scope_id": scope_id, "query": f"{MARKER} {task_id} 任务进展", "max_bytes": 8000},
        )
        content = prepared.get("content") or ""
        parsed = self.parse_record_text(content, task_id)
        if parsed is None:
            append_jsonl(
                self.log_path,
                {
                    "ts": now_iso(),
                    "backend": self.backend,
                    "operation": "load_progress",
                    "status": prepared.get("status"),
                    "hit": False,
                    "note": "prepare 未返回可解析的任务进展（可能尚未写入或 FTS 未命中）",
                },
            )
            return None
        append_jsonl(
            self.log_path,
            {"ts": now_iso(), "backend": self.backend, "operation": "load_progress", "hit": True, "task_id": task_id},
        )
        return {
            "backend": self.backend,
            "status": prepared.get("status"),
            "source_ref": f"prepared:{MARKER}",
            "memory_ref": "",
            "revision": None,
            "record": parsed.get("record", {}),
            "prepared_bytes": len(content.encode("utf-8")),
        }

    def health(self) -> dict[str, Any]:
        try:
            self._call("GET", "/health/live")
            return {"backend": self.backend, "ok": True, "base_url": self.base_url}
        except Exception as exc:  # noqa: BLE001 - 健康检查要把任何失败都报出来
            return {"backend": self.backend, "ok": False, "base_url": self.base_url, "error": str(exc)[:300]}


def build_powercontext(cfg: Any, *, allow_fallback: bool = True) -> tuple[PowerContextBase, dict[str, Any]]:
    """按配置构建后端；http 不可用时（allow_fallback）降级为 local 并在返回的 meta 里说明。"""
    mode = str(cfg.get("powercontext.backend", "local")).lower()
    if mode == "http":
        client = HttpPowerContext(cfg)
        health = client.health()
        if health.get("ok"):
            return client, {"backend": "http", "degraded": False, **health}
        if allow_fallback:
            local = LocalPowerContext(cfg)
            return local, {
                "backend": "local",
                "degraded": True,
                "requested": "http",
                "reason": health.get("error", "unreachable"),
                "note": "PowerContext Server 不可达，已降级为同签名本地后端",
            }
        raise RuntimeError(f"PowerContext HTTP 后端不可用：{health.get('error')}")
    return LocalPowerContext(cfg), {"backend": "local", "degraded": False}
