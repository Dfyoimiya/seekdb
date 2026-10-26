"""配置加载：`sddctx.config.json`（提交示例 + 占位值）+ 环境变量覆盖。

所有路径相对**配置文件所在目录**（即 minimax/），因此整个 minimax/ 目录可整体拷走。
环境变量优先级最高，便于评审不改文件直接切换后端：
    SDDCTX_DB_BACKEND=sqlite|seekdb
    SDDCTX_DB_PATH=<path>
    SDDCTX_POWERCONTEXT_BACKEND=local|http
    POWERCONTEXT_URL / POWERCONTEXT_SCOPE / POWERCONTEXT_TOKEN
    SDDCTX_LLM_PROVIDER=mock|minimax
    MINIMAX_API_KEY / MINIMAX_BASE_URL / MINIMAX_MODEL
"""
from __future__ import annotations

import copy
import json
import os
from pathlib import Path
from typing import Any

DEFAULT_CONFIG: dict[str, Any] = {
    "_comment": "占位值示例；不要提交真实凭据。环境变量覆盖见 sddctx/config.py 顶部说明。",
    "project_root": "demo_project",
    "db": {
        "backend": "sqlite",
        "path": "build/ctx.sqlite3",
        "seekdb": {
            "host": "127.0.0.1",
            "port": 2881,
            "user": "root",
            "password": "",
            "database": "sddctx",
            "charset": "utf8mb4",
        },
    },
    "evidence_dir": "evidence",
    "retrieval": {"dim": 256, "top_specs": 8, "top_code": 8, "top_tests": 8},
    "powercontext": {
        "backend": "local",
        "base_url": "http://127.0.0.1:8000",
        "scope_id": "",
        "scope_title": "600077 SDD context",
        "scope_key": "sddctx-600077",
        "token": "",
        "store_path": ".state/powercontext_local.json",
        "timeout": 10,
    },
    "llm": {
        "provider": "mock",
        "style": "openai",
        "base_url": "https://api.minimax.chat/v1",
        "model": "MiniMax-M3",
        "api_key_env": "MINIMAX_API_KEY",
        "temperature": 0.2,
        "max_tokens": 4096,
        "timeout": 120,
    },
}


def _deep_merge(base: dict[str, Any], extra: dict[str, Any]) -> dict[str, Any]:
    out = copy.deepcopy(base)
    for key, value in extra.items():
        if isinstance(value, dict) and isinstance(out.get(key), dict):
            out[key] = _deep_merge(out[key], value)
        else:
            out[key] = value
    return out


class Config:
    def __init__(self, data: dict[str, Any], root: Path, source: Path | None = None) -> None:
        self.data = data
        self.root = root
        self.source = source

    @classmethod
    def load(cls, path: str | os.PathLike[str] | None = None) -> "Config":
        explicit = path or os.environ.get("SDDCTX_CONFIG")
        if explicit:
            src = Path(explicit).resolve()
        else:
            src = Path(__file__).resolve().parent.parent / "sddctx.config.json"
        data = copy.deepcopy(DEFAULT_CONFIG)
        if src.exists():
            data = _deep_merge(data, json.loads(src.read_text(encoding="utf-8")))
        cfg = cls(data, src.parent, src if src.exists() else None)
        cfg._apply_env()
        return cfg

    def _apply_env(self) -> None:
        env = os.environ
        if "SDDCTX_DB_BACKEND" in env:
            self.data["db"]["backend"] = env["SDDCTX_DB_BACKEND"]
        if "SDDCTX_DB_PATH" in env:
            self.data["db"]["path"] = env["SDDCTX_DB_PATH"]
        if "SDDCTX_SEEKDB_HOST" in env:
            self.data["db"]["seekdb"]["host"] = env["SDDCTX_SEEKDB_HOST"]
        if "SDDCTX_SEEKDB_PORT" in env:
            self.data["db"]["seekdb"]["port"] = int(env["SDDCTX_SEEKDB_PORT"])
        if "SDDCTX_SEEKDB_PASSWORD" in env:
            self.data["db"]["seekdb"]["password"] = env["SDDCTX_SEEKDB_PASSWORD"]
        if "SDDCTX_POWERCONTEXT_BACKEND" in env:
            self.data["powercontext"]["backend"] = env["SDDCTX_POWERCONTEXT_BACKEND"]
        if env.get("POWERCONTEXT_URL"):
            self.data["powercontext"]["base_url"] = env["POWERCONTEXT_URL"]
        if env.get("POWERCONTEXT_SCOPE"):
            self.data["powercontext"]["scope_id"] = env["POWERCONTEXT_SCOPE"]
        if env.get("POWERCONTEXT_TOKEN"):
            self.data["powercontext"]["token"] = env["POWERCONTEXT_TOKEN"]
        if "SDDCTX_LLM_PROVIDER" in env:
            self.data["llm"]["provider"] = env["SDDCTX_LLM_PROVIDER"]
        if env.get("MINIMAX_BASE_URL"):
            self.data["llm"]["base_url"] = env["MINIMAX_BASE_URL"]
        if env.get("MINIMAX_MODEL"):
            self.data["llm"]["model"] = env["MINIMAX_MODEL"]

    def get(self, dotted: str, default: Any = None) -> Any:
        cur: Any = self.data
        for part in dotted.split("."):
            if not isinstance(cur, dict) or part not in cur:
                return default
            cur = cur[part]
        return cur

    def path(self, dotted: str) -> Path:
        """把配置里的相对路径解析为相对 minimax/ 的绝对路径。"""
        raw = self.get(dotted)
        assert raw, f"配置项 {dotted} 未设置"
        p = Path(raw)
        return p if p.is_absolute() else (self.root / p)

    def project_path(self) -> Path:
        p = Path(self.get("project_root", "demo_project"))
        return p if p.is_absolute() else (self.root / p)

    def evidence_path(self, name: str) -> Path:
        base = Path(self.get("evidence_dir", "evidence"))
        base = base if base.is_absolute() else (self.root / base)
        return base / name
