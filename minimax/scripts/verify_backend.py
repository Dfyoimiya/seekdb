#!/usr/bin/env python
"""在有 seekdb / OceanBase 实例的机器上验证"数据库实际参与"（验收第 4 项）。

    # 1) 起一个 seekdb（任选其一）
    docker run -d --name seekdb -p 2881:2881 oceanbase/seekdb:latest
    # 或使用已有 OceanBase：设置 SDDCTX_SEEKDB_HOST / PORT / PASSWORD

    # 2) 装驱动（只有 seekdb 后端需要）
    python -m pip install pymysql

    # 3) 验证：建表 → 导入 → 生成上下文 → 断言写库与查询日志都来自 seekdb
    python scripts/verify_backend.py --backend seekdb

脚本会用**同一批断言**跑一遍（与 sqlite 后端等价），退出码 0 表示 seekdb 链路通。
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EVID = ROOT / "evidence"
TASK_ID = "TASK-EXPORT-V2"


def run(cmd: list[str], cwd: Path, env: dict[str, str]) -> tuple[int, str]:
    proc = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--backend", choices=["sqlite", "seekdb"], default="seekdb")
    parser.add_argument("--host", default=os.environ.get("SDDCTX_SEEKDB_HOST", "127.0.0.1"))
    parser.add_argument("--port", default=os.environ.get("SDDCTX_SEEKDB_PORT", "2881"))
    parser.add_argument("--password", default=os.environ.get("SDDCTX_SEEKDB_PASSWORD", ""))
    args = parser.parse_args(argv)

    env = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
    env["SDDCTX_DB_BACKEND"] = args.backend
    env["SDDCTX_SEEKDB_HOST"] = args.host
    env["SDDCTX_SEEKDB_PORT"] = str(args.port)
    env["SDDCTX_SEEKDB_PASSWORD"] = args.password

    lines = [f"# verify_backend backend={args.backend} host={args.host}:{args.port}",
             f"# time={datetime.now().astimezone().isoformat(timespec='seconds')}"]

    if args.backend == "seekdb":
        code, out = run([sys.executable, "-c", "import pymysql; print('pymysql', pymysql.__version__)"], ROOT, env)
        lines.append(f"# pymysql check exit_code={code}: {out.strip()}")
        if code != 0:
            lines.append("[FAIL] 缺少 pymysql：python -m pip install pymysql")
            (EVID / "verify_backend.txt").write_text("\n".join(lines), encoding="utf-8")
            print("\n".join(lines))
            return 2

    steps = [
        ("init --reset", [sys.executable, "-m", "sddctx", "init", "--specs", "demo_project/specs",
                          "--reset", "--note", f"verify_backend:{args.backend}"]),
        ("db stats", [sys.executable, "-m", "sddctx", "db", "stats"]),
        ("context", [sys.executable, "-m", "sddctx", "context", "--task-file", "samples/task.md",
                     "--task-id", TASK_ID, "--json", f"evidence/context_{args.backend}.json"]),
    ]
    ok = True
    for label, cmd in steps:
        code, out = run(cmd, ROOT, env)
        lines.append(f"\n## {label}  exit_code={code}\n{out.strip()}")
        print(f"[{label}] exit_code={code}")
        if code != 0:
            ok = False
            break

    # 断言：最近一次导入/查询日志的 backend 字段必须是 seekdb
    log_path = EVID / "db_query_log.jsonl"
    if ok and log_path.exists():
        tail = [json.loads(line) for line in log_path.read_text(encoding="utf-8").splitlines()[-30:]]
        backends = {entry.get("backend") for entry in tail}
        lines.append(f"\n## 断言：最近 30 条查询的 backend 集合 = {sorted(backends)}")
        if backends != {args.backend}:
            lines.append("[FAIL] 查询日志里的 backend 与请求不一致")
            ok = False
        ctx_path = EVID / f"context_{args.backend}.json"
        if ctx_path.exists():
            ctx = json.loads(ctx_path.read_text(encoding="utf-8"))
            used = ctx["index"]["db"]["backend"]
            lines.append(f"## 断言：上下文记录的数据库后端 = {used}")
            if used != args.backend:
                lines.append("[FAIL] 上下文没有用 %s 生成" % args.backend)
                ok = False
            lines.append(f"## 来源条数 = {len(ctx['sources'])}；目标测试 = {[t['nodeid'] for t in ctx['tests']['target']]}")

    lines.append(f"\n# RESULT {'PASS' if ok else 'FAIL'}")
    (EVID / "verify_backend.txt").write_text("\n".join(lines), encoding="utf-8")
    print("\n".join(lines[-12:]))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
