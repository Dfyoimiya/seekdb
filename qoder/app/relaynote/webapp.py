"""本地 Web 界面（只用标准库 http.server，评审机不需要装前端工具链）。

为什么不做成在线 demo：Qoder Sites 个人 Free 计划只支持静态站点、不提供数据库，
交互部分放在本机跑，站点上放截图与录屏。这也是 README 里写明的那条降级方案。
"""

from __future__ import annotations

import json
import mimetypes
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from .pc import PowerContextClient, PowerContextError
from .service import KINDS, RelayNote

WEB_DIR = Path(__file__).resolve().parent.parent / "web"


class Handler(BaseHTTPRequestHandler):
    server_version = "RelayNote/0.1.0"
    app: RelayNote

    # ---------- 输出 ----------

    def _send(self, status: int, body: bytes, content_type: str, extra: dict[str, str] | None = None) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for key, value in (extra or {}).items():
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def _json(self, status: int, payload: object) -> None:
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self._send(status, body, "application/json; charset=utf-8")

    def _file(self, path: Path) -> None:
        if not path.is_file():
            self._json(404, {"error": "not found", "path": str(path)})
            return
        content_type = mimetypes.guess_type(path.name)[0] or "application/octet-stream"
        if content_type.startswith("text/") or content_type in {"application/javascript", "application/json"}:
            content_type = f"{content_type}; charset=utf-8"
        self._send(200, path.read_bytes(), content_type)

    # ---------- 路由 ----------

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler 约定
        parsed = urlparse(self.path)
        route = parsed.path
        params = parse_qs(parsed.query)
        try:
            if route in {"/", "/index.html"}:
                self._file(WEB_DIR / "index.html")
                return
            if route.startswith("/static/"):
                name = route[len("/static/") :]
                candidate = (WEB_DIR / name).resolve()
                if WEB_DIR.resolve() not in candidate.parents:
                    self._json(403, {"error": "forbidden"})
                    return
                self._file(candidate)
                return
            if route == "/api/health":
                health = self.app.client.health()
                self._json(200, health)
                return
            if route == "/api/topics":
                self._json(200, {"topics": self._topics()})
                return
            if route == "/api/card":
                topic_key = (params.get("topic") or [""])[0]
                query = (params.get("query") or [""])[0]
                max_bytes = int((params.get("max_bytes") or ["4000"])[0])
                topic = self.app.resolve_topic(topic_key)
                self._json(200, self.app.build_card(topic, query, max_bytes=max_bytes))
                return
            if route == "/api/kinds":
                self._json(
                    200,
                    {"kinds": [{"key": key, "label": value[0], "icon": value[1], "hint": value[3]} for key, value in KINDS.items()]},
                )
                return
            self._json(404, {"error": f"未知路由 {route}"})
        except PowerContextError as error:
            self._json(503, {"error": str(error)})

    def do_POST(self) -> None:  # noqa: N802
        parsed = urlparse(self.path)
        if parsed.path != "/api/add":
            self._json(404, {"error": f"未知路由 {parsed.path}"})
            return
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b"{}"
        try:
            payload = json.loads(raw.decode("utf-8") or "{}")
        except json.JSONDecodeError:
            self._json(400, {"error": "请求体不是合法 JSON"})
            return
        try:
            topic = self.app.resolve_topic(str(payload.get("topic") or ""))
            result = self.app.add_record(
                topic,
                str(payload.get("kind") or "decision"),
                str(payload.get("title") or ""),
                str(payload.get("body") or ""),
                str(payload.get("source") or ""),
                allow_duplicate=bool(payload.get("allow_duplicate")),
            )
            self._json(200 if result["status"] == "saved" else 409, result)
        except PowerContextError as error:
            self._json(400, {"error": str(error)})

    # ---------- 辅助 ----------

    def _topics(self) -> list[dict[str, object]]:
        rows: list[dict[str, object]] = []
        for topic in self.app.list_topics():
            entries = self.app.client.list_entries(topic.scope_id)
            counts = {kind: 0 for kind in KINDS}
            for entry in entries:
                kind = str(entry.get("kind"))
                if kind in counts:
                    counts[kind] += 1
            rows.append({**topic.as_dict(), "counts": counts, "total": len(entries)})
        return rows

    def log_message(self, fmt: str, *args: object) -> None:  # 安静一点
        if self.server.verbose:  # type: ignore[attr-defined]
            super().log_message(fmt, *args)


def serve(base_url: str | None, host: str, port: int, open_browser: bool = False) -> int:
    client = PowerContextClient(base_url=base_url)
    app = RelayNote(client)
    health = client.health()
    if not health["live"]:
        print(f"⚠ PowerContext 未就绪：{health['base_url']}")
        print("  先执行：powercontext server run")
        return 2

    handler = type("RelayNoteHandler", (Handler,), {"app": app})
    server = ThreadingHTTPServer((host, port), handler)
    server.verbose = False  # type: ignore[attr-defined]
    url = f"http://{host}:{port}"
    print(f"RelayNote Web 已启动：{url}")
    print(f"PowerContext：{health['base_url']}")
    print("Ctrl+C 结束")
    if open_browser:
        threading.Timer(1.0, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n已停止")
    finally:
        server.server_close()
    return 0
