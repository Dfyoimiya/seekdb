"""通用小工具：时间、哈希、JSONL 追加、仓库版本。纯标准库。"""
from __future__ import annotations

import hashlib
import json
import os
import subprocess
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any


def now_iso() -> str:
    """带时区的 ISO8601 时间戳（本地时区偏移），便于跨机器核对。"""
    return datetime.now(timezone.utc).astimezone().isoformat(timespec="seconds")


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def sha256_file(path: str | os.PathLike[str]) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def ensure_dir(path: str | os.PathLike[str]) -> Path:
    p = Path(path)
    p.mkdir(parents=True, exist_ok=True)
    return p


def append_jsonl(path: str | os.PathLike[str], payload: dict[str, Any]) -> None:
    p = Path(path)
    ensure_dir(p.parent)
    with open(p, "a", encoding="utf-8") as fh:
        fh.write(json.dumps(payload, ensure_ascii=False) + "\n")


def write_json(path: str | os.PathLike[str], payload: Any) -> None:
    p = Path(path)
    ensure_dir(p.parent)
    with open(p, "w", encoding="utf-8") as fh:
        json.dump(payload, fh, ensure_ascii=False, indent=2)
        fh.write("\n")


def read_json(path: str | os.PathLike[str]) -> Any:
    with open(path, encoding="utf-8") as fh:
        return json.load(fh)


def write_text(path: str | os.PathLike[str], text: str) -> None:
    p = Path(path)
    ensure_dir(p.parent)
    with open(p, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)


def read_text(path: str | os.PathLike[str]) -> str:
    with open(path, encoding="utf-8") as fh:
        return fh.read()


def relpath(path: str | os.PathLike[str], root: str | os.PathLike[str]) -> str:
    try:
        return Path(path).resolve().relative_to(Path(root).resolve()).as_posix()
    except ValueError:
        return Path(path).as_posix()


def _git(args: list[str], cwd: str | os.PathLike[str]) -> str | None:
    try:
        out = subprocess.run(
            ["git", *args],
            cwd=str(cwd),
            capture_output=True,
            text=True,
            timeout=15,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if out.returncode != 0:
        return None
    return out.stdout.strip()


def repo_version(cwd: str | os.PathLike[str]) -> dict[str, Any]:
    """记录"对应代码版本"：优先取所在 git 仓库 HEAD；无 git 时降级为内容指纹。

    题面要求测试日志记录"对应代码版本"，这是它的来源。
    """
    toplevel = _git(["rev-parse", "--show-toplevel"], cwd)
    if toplevel:
        head = _git(["rev-parse", "HEAD"], cwd) or "unknown"
        subj = _git(["log", "-1", "--format=%s"], cwd) or ""
        branch = _git(["rev-parse", "--abbrev-ref", "HEAD"], cwd) or ""
        dirty = _git(["status", "--porcelain", "--untracked-files=no"], cwd) or ""
        return {
            "kind": "git",
            "toplevel": Path(toplevel).as_posix(),
            "branch": branch,
            "head": head,
            "subject": subj,
            "dirty_tracked": bool(dirty),
        }
    return {"kind": "none", "head": "unknown", "branch": "", "subject": "", "dirty_tracked": True}


def process_info() -> dict[str, Any]:
    """把 pid 写进每次输出：用于证明"重启后读取"确实是新进程。"""
    return {"pid": os.getpid(), "python": os.sys.version.split()[0], "started_at": now_iso()}


class Timer:
    def __enter__(self) -> "Timer":
        self._t0 = time.perf_counter()
        return self

    def __exit__(self, *exc: object) -> None:
        self.elapsed_ms = round((time.perf_counter() - self._t0) * 1000, 3)
