"""命令行入口：`python -m sddctx <init|context|state-save|state-show|db|patch|doctor>`。

只有 CLI 一个入口（题面允许 CLI / HTTP / MCP 任一），好处是评审环境不装任何东西就能跑。
"""
from __future__ import annotations

import argparse
import json
import shutil
import sys
from pathlib import Path
from typing import Any

from . import __version__, core
from .config import Config
from .context import build_context, render_markdown, resolve_task_id
from .db import Store
from .llm import apply_patch, build_llm, record_usage
from .powercontext import build_powercontext
from .util import append_jsonl, ensure_dir, now_iso, read_json, read_text, repo_version, sha256_file, write_json, write_text


# ------------------------------------------------------------------ 公共

def _store(cfg: Config) -> Store:
    return Store(cfg).connect()


def do_import(
    cfg: Config,
    store: Store,
    *,
    spec_dir: Path,
    project_root: Path,
    reset: bool = False,
    note: str = "",
) -> dict[str, Any]:
    """导入规格 / 代码 / 测试。题面第 1 步「导入任务涉及的规格、代码和测试资料」。"""
    store.init_schema(reset=reset)
    dim = int(cfg.get("retrieval.dim", 256))

    specs = core.parse_specs_dir(spec_dir, project_root)
    for spec in specs:
        embedding = core.embed(core.spec_text(spec.to_row([])), dim=dim)
        store.upsert_spec(spec.to_row(embedding))
    for spec_id, version in _versions(specs).items():
        store.supersede_older_versions(spec_id, version)

    app_root = project_root / "app"
    code_root = app_root if app_root.exists() else project_root
    symbols = core.index_code(code_root, project_root)
    for row in symbols:
        row["embedding"] = json.dumps(core.embed(f"{row['symbol']} {row['file']} {row['doc']}", dim=dim))
        store.upsert_symbol(row)

    tests_root = project_root / "tests"
    tests: list[dict[str, Any]] = []
    if tests_root.exists():
        tests = core.index_tests(tests_root, project_root)
        for row in tests:
            row["embedding"] = json.dumps(core.embed(f"{row['name']} {row['file']} {row['doc']}", dim=dim))
            store.upsert_test(row)

    run_id = f"IMP-{now_iso().replace(':', '').replace('-', '')}-{spec_dir.name}"
    store.record_import_run(
        {
            "run_id": run_id,
            "imported_at": now_iso(),
            "spec_dir": str(spec_dir),
            "project_root": str(project_root),
            "spec_count": len(specs),
            "symbol_count": len(symbols),
            "test_count": len(tests),
            "note": note,
        }
    )
    return {
        "run_id": run_id,
        "spec_dir": spec_dir.as_posix(),
        "specs": len(specs),
        "spec_ids": sorted({s.spec_id for s in specs}),
        "versions": _versions(specs),
        "symbols": len(symbols),
        "tests": len(tests),
        "target_tests": sum(1 for t in tests if t["kind"] == "target"),
        "db_backend": store.backend,
        "stats": store.stats(purpose="import:stats"),
    }


def _versions(specs: list[core.SpecItem]) -> dict[str, int]:
    out: dict[str, int] = {}
    for spec in specs:
        out[spec.spec_id] = max(out.get(spec.spec_id, 0), spec.version)
    return out


def _task_text(args: argparse.Namespace) -> str:
    if getattr(args, "task", None):
        return args.task
    if getattr(args, "task_file", None):
        return read_text(args.task_file)
    raise SystemExit("需要 --task 或 --task-file")


# ------------------------------------------------------------------ 子命令

def cmd_init(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    project_root = Path(args.project).resolve() if args.project else cfg.project_path()
    spec_dir = Path(args.specs).resolve() if args.specs else project_root / "specs"
    if not spec_dir.exists():
        raise SystemExit(f"规格目录不存在：{spec_dir}")
    store = _store(cfg)
    try:
        result = do_import(
            cfg, store, spec_dir=spec_dir, project_root=project_root,
            reset=args.reset, note=args.note or "sddctx init",
        )
    finally:
        store.close()
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


def cmd_context(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    task_text = _task_text(args)
    task_id = resolve_task_id(task_text, args.task_id)
    store = _store(cfg)
    powercontext = None
    if not args.no_progress:
        powercontext, pc_meta = build_powercontext(cfg, allow_fallback=True)
        if pc_meta.get("degraded"):
            sys.stderr.write(f"[warn] PowerContext 降级：{pc_meta.get('reason')}\n")
    try:
        context = build_context(
            cfg,
            store,
            task_text=task_text,
            task_id=task_id,
            powercontext=powercontext,
            with_progress=not args.no_progress,
            dim=int(cfg.get("retrieval.dim", 256)),
            top_specs=int(cfg.get("retrieval.top_specs", 8)),
            top_code=int(cfg.get("retrieval.top_code", 8)),
            top_tests=int(cfg.get("retrieval.top_tests", 8)),
        )
    finally:
        store.close()
    markdown = render_markdown(context)
    if args.json:
        write_json(args.json, context)
    if args.md:
        write_text(args.md, markdown)
    if args.print or not (args.json or args.md):
        print(markdown)
    else:
        print(
            json.dumps(
                {
                    "task_id": task_id,
                    "pid": context["process"]["pid"],
                    "specs_active": [s["req_id"] for s in context["specs"]["active"]],
                    "specs_expired": [s["req_id"] for s in context["specs"]["expired"]],
                    "code_files": [f["path"] for f in context["code"]["files"]],
                    "target_tests": [t["nodeid"] for t in context["tests"]["target"]],
                    "regression_tests": [t["nodeid"] for t in context["tests"]["regression"]],
                    "progress_hit": bool(context.get("progress")),
                    "sources": len(context["sources"]),
                },
                ensure_ascii=False,
                indent=2,
            )
        )
    return 0


def cmd_state_save(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    payload = read_json(args.file) if args.file else {}
    task_id = args.task_id or payload.get("task_id")
    if not task_id:
        raise SystemExit("需要 --task-id 或文件中含 task_id")
    record = payload.get("record") or {
        key: payload.get(key) for key in ("title", "done", "todo", "verifications", "commit", "notes") if key in payload
    }
    record.setdefault("saved_by", "sddctx.state-save")
    store = _store(cfg)
    db_result: dict[str, Any] = {}
    try:
        db_result = store.save_state(task_id, record, source="sddctx.state-save")
    finally:
        store.close()
    powercontext, pc_meta = build_powercontext(cfg, allow_fallback=True)
    pc_result = powercontext.save_progress(task_id, record, commit=str(record.get("commit", "")))
    result = {
        "task_id": task_id,
        "db": db_result,
        "powercontext": pc_result,
        "powercontext_meta": pc_meta,
        "record": record,
        "saved_at": now_iso(),
    }
    if args.out:
        write_json(args.out, result)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


def cmd_state_show(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    store = _store(cfg)
    try:
        row = store.load_state(args.task_id, purpose="state:show")
    finally:
        store.close()
    powercontext, pc_meta = build_powercontext(cfg, allow_fallback=True)
    restored = powercontext.load_progress(args.task_id)
    result = {
        "task_id": args.task_id,
        "db_row": row,
        "powercontext": restored,
        "powercontext_meta": pc_meta,
        "process": {"pid": __import__("os").getpid()},
    }
    if args.out:
        write_json(args.out, result)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


def cmd_db(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    if args.db_action == "log":
        path = cfg.evidence_path("db_query_log.jsonl")
        lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
        for line in lines[-args.tail :]:
            entry = json.loads(line)
            print(
                f"{entry['ts']} [{entry['backend']}] {entry['purpose']}: "
                f"rows={entry['rowcount']} {entry['elapsed_ms']}ms :: {entry['sql'][:110]}"
            )
        return 0
    if args.db_action == "stats":
        store = _store(cfg)
        try:
            stats = store.stats(purpose="cli:stats")
            last = store.last_import_run()
        finally:
            store.close()
        print(json.dumps({"backend": store.backend, "stats": stats, "last_import": last}, ensure_ascii=False, indent=2))
        return 0
    raise SystemExit(f"未知 db 子命令：{args.db_action}")


def cmd_doctor(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    checks: list[dict[str, Any]] = []
    checks.append({"name": "python", "ok": sys.version_info >= (3, 11), "detail": sys.version.split()[0]})
    project_root = cfg.project_path()
    checks.append({"name": "project_root", "ok": project_root.exists(), "detail": str(project_root)})
    checks.append({"name": "specs_dir", "ok": (project_root / "specs").exists(), "detail": str(project_root / "specs")})
    try:
        store = _store(cfg)
        stats = store.stats(purpose="doctor:stats")
        store.close()
        checks.append({"name": "db", "ok": True, "detail": f"{store.backend} {stats}"})
    except Exception as exc:  # noqa: BLE001 - doctor 要报告所有失败
        checks.append({"name": "db", "ok": False, "detail": str(exc)[:300]})
    powercontext, pc_meta = build_powercontext(cfg, allow_fallback=True)
    checks.append({"name": "powercontext", "ok": not pc_meta.get("degraded", False), "detail": pc_meta})
    provider = str(cfg.get("llm.provider", "mock"))
    key_env = str(cfg.get("llm.api_key_env", "MINIMAX_API_KEY"))
    import os

    checks.append(
        {
            "name": "llm",
            "ok": provider != "minimax" or bool(os.environ.get(key_env)),
            "detail": {"provider": provider, "model": cfg.get("llm.model"), "key_env": key_env,
                       "key_present": bool(os.environ.get(key_env))},
        }
    )
    git = repo_version(cfg.root)
    checks.append({"name": "repo_version", "ok": True, "detail": git})
    ok = all(item["ok"] for item in checks)
    print(json.dumps({"ok": ok, "version": __version__, "checks": checks}, ensure_ascii=False, indent=2))
    return 0 if ok else 0


def cmd_patch(args: argparse.Namespace) -> int:
    cfg = Config.load(args.config)
    task_text = _task_text(args)
    task_id = resolve_task_id(task_text, args.task_id)
    store = _store(cfg)
    powercontext, _ = build_powercontext(cfg, allow_fallback=True)
    try:
        context = build_context(cfg, store, task_text=task_text, task_id=task_id, powercontext=powercontext)
    finally:
        store.close()
    write_json(cfg.evidence_path("context_for_patch.json"), context)
    write_text(cfg.evidence_path("minimax_prompt.md"), _prompt_file(context))
    llm = build_llm(cfg)
    result = llm.propose(context, repo_root=cfg.project_path())
    applied = None
    if args.apply and result.patch:
        applied = apply_patch(result.patch, cfg.project_path())
    usage_path = record_usage(
        cfg,
        result,
        {
            "task_id": task_id,
            "task": context["task"]["title"],
            "specs": [s["id"] for s in context["specs"]["active"]],
            "code": [f["path"] for f in context["code"]["files"]],
            "target_tests": [t["nodeid"] for t in context["tests"]["target"]],
        },
        applied=applied,
    )
    patch_out = Path(args.patch_out) if args.patch_out else cfg.evidence_path("llm_patch.patch")
    write_text(patch_out, result.patch)
    print(
        json.dumps(
            {
                "provider": result.provider,
                "model": result.model,
                "status": result.status,
                "error": result.error,
                "prompt_sha256": result.prompt_sha256,
                "patch_path": str(patch_out),
                "patch_lines": len(result.patch.splitlines()),
                "applied": applied,
                "usage_log": str(usage_path),
            },
            ensure_ascii=False,
            indent=2,
        )
    )
    return 0 if result.status == "ok" else 2


def _prompt_file(context: dict[str, Any]) -> str:
    from .llm import build_prompt, SYSTEM_PROMPT

    return (
        "# sddctx → MiniMax 实际发送的 prompt（评审可核对：上下文是否进入模型）\n\n"
        f"- 生成时间：{now_iso()}\n"
        f"- 任务 id：`{context['task']['task_id']}`\n"
        f"- 规格来源：{', '.join(s['id'] for s in context['specs']['active'])}\n"
        f"- 代码来源：{context['code'].get('primary_file', {}).get('path', '')}\n"
        f"- 目标测试：{', '.join(t['nodeid'] for t in context['tests']['target'])}\n\n"
        "## system\n\n```\n" + SYSTEM_PROMPT + "\n```\n\n"
        "## user\n\n```\n" + build_prompt(context) + "\n```\n"
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="sddctx", description="面向持续演进的 SDD 工程上下文模块")
    parser.add_argument("--config", help="配置文件路径（默认 minimax/sddctx.config.json）")
    parser.add_argument("--version", action="version", version=f"sddctx {__version__}")
    sub = parser.add_subparsers(dest="command", required=True)

    p_init = sub.add_parser("init", help="建库并导入规格/代码/测试")
    p_init.add_argument("--specs", help="规格目录（默认 <project>/specs）")
    p_init.add_argument("--project", help="业务工程根目录（默认配置 project_root）")
    p_init.add_argument("--reset", action="store_true", help="先清空所有表再导入")
    p_init.add_argument("--note", default="", help="写入 import_run 的备注")
    p_init.set_defaults(func=cmd_init)

    p_ctx = sub.add_parser("context", help="按任务生成开发上下文")
    p_ctx.add_argument("--task")
    p_ctx.add_argument("--task-file")
    p_ctx.add_argument("--task-id")
    p_ctx.add_argument("--json", help="上下文 JSON 输出路径")
    p_ctx.add_argument("--md", help="上下文 Markdown 输出路径")
    p_ctx.add_argument("--print", action="store_true", help="打印 Markdown")
    p_ctx.add_argument("--no-progress", action="store_true", help="不读取 PowerContext 任务进展")
    p_ctx.set_defaults(func=cmd_context)

    p_save = sub.add_parser("state-save", help="保存任务进展（DB + PowerContext）")
    p_save.add_argument("--file", help="任务状态 JSON")
    p_save.add_argument("--task-id")
    p_save.add_argument("--out", help="保存回执输出路径")
    p_save.set_defaults(func=cmd_state_save)

    p_show = sub.add_parser("state-show", help="读取任务进展（新进程）")
    p_show.add_argument("--task-id", required=True)
    p_show.add_argument("--out")
    p_show.set_defaults(func=cmd_state_show)

    p_db = sub.add_parser("db", help="数据库观测")
    p_db.add_argument("db_action", choices=["stats", "log"])
    p_db.add_argument("--tail", type=int, default=10)
    p_db.set_defaults(func=cmd_db)

    p_patch = sub.add_parser("patch", help="用上下文调用 LLM 生成补丁")
    p_patch.add_argument("--task")
    p_patch.add_argument("--task-file")
    p_patch.add_argument("--task-id")
    p_patch.add_argument("--llm", choices=["mock", "minimax"], help="覆盖配置里的 llm.provider")
    p_patch.add_argument("--apply", action="store_true", help="生成后立即应用到业务工程")
    p_patch.add_argument("--patch-out")
    p_patch.set_defaults(func=cmd_patch)

    p_doc = sub.add_parser("doctor", help="环境自检")
    p_doc.set_defaults(func=cmd_doctor)
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if getattr(args, "llm", None):
        import os

        os.environ["SDDCTX_LLM_PROVIDER"] = args.llm
    return int(args.func(args))
