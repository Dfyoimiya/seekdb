"""PowerContext HTTP 客户端（仅用 Python 标准库，评审机无需额外 pip 依赖）。

对应 PowerContext 1.2.0 的 HTTP API：
  POST /v1/scopes                      创建/复用课题 Scope
  GET  /v1/scopes                      列出 Scope
  POST /v1/memory/remember             显式写入一条 Memory（本项目四类记录都走这里）
  POST /v1/memory/search               相似检索（写前查重 / 卡片排序都用它）
  POST /v1/memory/entries/list         取回 Scope 内全部有效条目（含 kind）
  POST /v1/context/prepare             官方 PreparedContext 召回（有界历史上下文）
  POST /v1/sources/content             留痕原始材料（证据出处）
"""

from __future__ import annotations

import json
import os
import urllib.error
import urllib.parse
import urllib.request
from typing import Any

DEFAULT_BASE_URL = "http://127.0.0.1:8000"


class PowerContextError(RuntimeError):
    """PowerContext 返回非 2xx，或连接失败。"""


class PowerContextClient:
    def __init__(
        self,
        base_url: str | None = None,
        token: str | None = None,
        timeout: float = 20.0,
    ) -> None:
        self.base_url = (
            base_url or os.environ.get("POWERCONTEXT_URL") or DEFAULT_BASE_URL
        ).rstrip("/")
        self.token = token if token is not None else os.environ.get("POWERCONTEXT_TOKEN")
        self.timeout = timeout

    # ---------- 底层 ----------

    def _headers(self) -> dict[str, str]:
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        if self.token:
            headers["Authorization"] = f"Bearer {self.token}"
        return headers

    def _request(
        self,
        method: str,
        path: str,
        payload: dict[str, Any] | None = None,
        params: dict[str, Any] | None = None,
    ) -> Any:
        url = f"{self.base_url}{path}"
        if params:
            url = f"{url}?{urllib.parse.urlencode(params)}"
        data = None if payload is None else json.dumps(payload).encode("utf-8")
        request = urllib.request.Request(url, data=data, headers=self._headers(), method=method)
        try:
            with urllib.request.urlopen(request, timeout=self.timeout) as response:
                body = response.read().decode("utf-8")
        except urllib.error.HTTPError as error:
            detail = error.read().decode("utf-8", errors="replace")
            raise PowerContextError(
                f"PowerContext {method} {path} -> HTTP {error.code}: {detail[:600]}"
            ) from error
        except urllib.error.URLError as error:
            raise PowerContextError(
                f"连不上 PowerContext：{self.base_url}（{error.reason}）。"
                "请先启动 Server：powercontext server run"
            ) from error
        if not body:
            return None
        return json.loads(body)

    def post(self, path: str, payload: dict[str, Any]) -> Any:
        return self._request("POST", path, payload=payload)

    def get(self, path: str, params: dict[str, Any] | None = None) -> Any:
        return self._request("GET", path, params=params)

    # ---------- 健康检查 ----------

    def health(self) -> dict[str, Any]:
        """返回 {'live': bool, 'base_url': str}。"""
        try:
            self.get("/health/live")
        except PowerContextError:
            return {"live": False, "base_url": self.base_url}
        return {"live": True, "base_url": self.base_url}

    # ---------- Scope ----------

    def create_scope(self, title: str, summary: str, idempotency_key: str) -> str:
        data = self.post(
            "/v1/scopes",
            {"title": title, "summary": summary, "idempotency_key": idempotency_key},
        )
        scope_id = None
        if isinstance(data, dict):
            scope_id = data.get("scope_id") or (data.get("scope") or {}).get("scope_id")
        if not scope_id:
            raise PowerContextError(f"创建 Scope 未拿到 scope_id：{json.dumps(data)[:400]}")
        return str(scope_id)

    def find_scope(self, idempotency_key: str) -> dict[str, Any] | None:
        for scope in self.list_scopes():
            external = scope.get("external_references") or []
            keys = {str(ref.get("id") or ref.get("value") or "") for ref in external if isinstance(ref, dict)}
            if idempotency_key in keys or scope.get("idempotency_key") == idempotency_key:
                return scope
        return None

    def ensure_scope(self, title: str, summary: str, idempotency_key: str) -> str:
        """幂等建 Scope：已存在则复用（靠 idempotency_key）。"""
        return self.create_scope(title, summary, idempotency_key)

    def list_scopes(self) -> list[dict[str, Any]]:
        data = self.get("/v1/scopes")
        if isinstance(data, dict):
            scopes = data.get("scopes") or data.get("items") or []
        else:
            scopes = data or []
        return [scope for scope in scopes if isinstance(scope, dict)]

    def get_scope(self, scope_id: str) -> dict[str, Any]:
        data = self.get(f"/v1/scopes/{urllib.parse.quote(scope_id)}")
        if isinstance(data, dict) and isinstance(data.get("scope"), dict):
            return data["scope"]
        return data if isinstance(data, dict) else {}

    # ---------- Memory ----------

    def remember(
        self,
        scope_id: str,
        kind: str,
        text: str,
        reason: str | None = None,
    ) -> dict[str, Any]:
        payload: dict[str, Any] = {"scope_id": scope_id, "kind": kind, "text": text}
        if reason:
            payload["reason"] = reason
        return self.post("/v1/memory/remember", payload)

    def search(self, scope_id: str, query: str, limit: int = 10) -> list[dict[str, Any]]:
        data = self.post(
            "/v1/memory/search",
            {"scope_id": scope_id, "query": query, "limit": max(1, min(limit, 50))},
        )
        if isinstance(data, dict):
            hits = data.get("hits") or data.get("results") or []
        else:
            hits = data or []
        return [hit for hit in hits if isinstance(hit, dict)]

    def list_entries(self, scope_id: str) -> list[dict[str, Any]]:
        data = self.post("/v1/memory/entries/list", {"scope_id": scope_id})
        entries = data.get("entries") if isinstance(data, dict) else data
        return [entry for entry in (entries or []) if isinstance(entry, dict)]

    def retire_entry(self, scope_id: str, citation: dict[str, Any], reason: str = "") -> dict[str, Any]:
        """撤销一条记错/记重的记忆（PowerContext 保留历史版本，不做物理删除）。"""
        payload: dict[str, Any] = {"scope_id": scope_id, "citation": citation}
        if reason:
            payload["reason"] = reason
        return self.post("/v1/memory/entries/retire", payload)

    def prepare_context(
        self,
        scope_id: str,
        query: str,
        max_bytes: int = 8000,
    ) -> dict[str, Any]:
        """官方 PreparedContext 召回。

        只发 1.2.0 已发布的三个字段：不同小版本对额外字段校验较严
        （例如 `evidence_selection` 在 1.2.0 会被 422 拒绝），因此不发送可选增强字段。
        """
        data = self.post(
            "/v1/context/prepare",
            {
                "scope_id": scope_id,
                "query": query,
                "max_bytes": max(512, min(max_bytes, 32768)),
            },
        )
        return data if isinstance(data, dict) else {}

    # ---------- Source（证据留痕） ----------

    def add_source(
        self,
        scope_id: str,
        source_id: str,
        content: str,
        metadata: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        return self.post(
            "/v1/sources/content",
            {
                "scope_id": scope_id,
                "source_id": source_id,
                "content": content,
                "metadata": metadata or {},
            },
        )
