"""上下文组装：任务 → 有效规格 + 相关代码 + 相关测试 + 已失效决策 + 任务进展。

这是题面第 2 步「根据任务选择相关资料，形成开发上下文」的实现，也是第 3 项验收的落点：
  1. 先由 SQL 从库里取候选（标量过滤 + LIKE 词法召回）；
  2. 进程内做词法 + 向量 + 模块加成融合排序；
  3. 规格命中的模块反向给代码/测试加成（规格→代码→测试的传导）；
  4. 每条来源都带 locator（文件:行 / nodeid）与 db_row_id（回到 SQL 结果行）。
全程**不缓存**：同一任务在规格更新后重新导入，输出必须变化。
"""
from __future__ import annotations

from pathlib import Path
from typing import Any

from . import core
from .util import now_iso, process_info, read_text, relpath, sha256_text

MAX_PRIMARY_BYTES = 24000


def build_context(
    cfg: Any,
    store: Any,
    *,
    task_text: str,
    task_id: str,
    powercontext: Any | None = None,
    with_progress: bool = True,
    dim: int = 256,
    top_specs: int = 8,
    top_code: int = 8,
    top_tests: int = 8,
) -> dict[str, Any]:
    project_root = cfg.project_path()
    task_text = (task_text or "").strip()

    # ---------------------------------------------------------- 1. SQL 取候选
    active_rows = store.query_specs(status="active", purpose="context:spec_active")
    all_rows = store.query_specs(status=None, purpose="context:spec_all")
    expired_rows = [row for row in all_rows if row["status"] != "active"]
    symbols = store.query_symbols(purpose="context:code_symbols")
    tests = store.query_tests(purpose="context:test_cases")
    stats = store.stats(purpose="context:db_stats")

    task_terms = core.tokenize(task_text)
    recall_rows = store.recall_specs_like(task_terms, purpose="context:spec_recall_like")
    recalled_ids = {row["id"] for row in recall_rows}

    # ---------------------------------------------------------- 2. 规格排序
    ranked_specs = core.rank_rows(task_text, active_rows, text_fn=core.spec_text, vector_weight=0.4)
    selected_specs = [row for row in ranked_specs[:top_specs] if row["score"] > 0][:top_specs]
    if not selected_specs and ranked_specs:
        selected_specs = ranked_specs[:1]

    selected_modules = {row.get("module") for row in selected_specs if row.get("module")}
    module_boost = {module: 0.2 for module in selected_modules}

    # -------------------------------------------------- 3. 代码 / 测试 排序
    def symbol_text(row: dict[str, Any]) -> str:
        return f"{row.get('symbol', '')} {row.get('file', '')} {row.get('doc', '')}"

    def test_text(row: dict[str, Any]) -> str:
        return f"{row.get('name', '')} {row.get('file', '')} {row.get('doc', '')}"

    ranked_symbols = core.rank_rows(task_text, symbols, text_fn=symbol_text, module_boost=module_boost)
    ranked_tests = core.rank_rows(task_text, tests, text_fn=test_text, module_boost=module_boost)

    # 规格 covers 字段直接点名要改的文件（比纯相似度更硬）
    covered_paths: list[str] = []
    for spec in selected_specs:
        for path in str(spec.get("covers") or "").split(","):
            path = path.strip()
            if path and path not in covered_paths:
                covered_paths.append(path)

    files: dict[str, dict[str, Any]] = {}
    for row in ranked_symbols[:top_code]:
        entry = files.setdefault(
            row["file"],
            {"path": row["file"], "module": row.get("module"), "score": 0.0, "symbols": []},
        )
        entry["score"] = max(entry["score"], row["score"])
        entry["symbols"].append(
            {
                "symbol": row["symbol"],
                "kind": row["kind"],
                "lineno": row["lineno"],
                "end_lineno": row.get("end_lineno"),
                "score": row["score"],
                "source_ref": f"code:{row['id']}",
                "db_row_id": row["id"],
            }
        )
    file_list = sorted(files.values(), key=lambda item: (-item["score"], item["path"]))

    primary_path = next((path for path in covered_paths if (project_root / path).exists()), None)
    if primary_path is None and file_list:
        primary_path = file_list[0]["path"]
    primary = _primary_file(project_root, primary_path, covered_paths)

    selected_req_ids = {row["req_id"] for row in selected_specs}
    target_tests, regression_tests = _split_tests(ranked_tests, selected_req_ids, top_tests)

    # ---------------------------------------------------------- 4. 失效决策
    expired_selected = _select_expired(expired_rows, selected_modules, selected_specs, recalled_ids)
    superseded_by = {row["id"]: row["id"] for row in active_rows}
    for item in expired_selected:
        replacement = next(
            (
                row
                for row in selected_specs
                if str(row.get("supersedes") or "").strip() in (item["id"], item["req_id"])
            ),
            None,
        )
        item["superseded_by"] = replacement["id"] if replacement else (item.get("supersedes") or "")
    _ = superseded_by

    # ---------------------------------------------------------- 5. 任务进展
    progress = None
    pc_meta: dict[str, Any] = {"backend": None}
    if with_progress and powercontext is not None:
        loaded = powercontext.load_progress(task_id)
        pc_meta = {"backend": getattr(powercontext, "backend", None), "hit": bool(loaded)}
        if loaded:
            progress = {
                "resumed_from": {
                    "backend": loaded.get("backend"),
                    "source_ref": loaded.get("source_ref"),
                    "memory_ref": loaded.get("memory_ref"),
                    "revision": loaded.get("revision"),
                    "saved_at": loaded.get("saved_at"),
                    "commit": loaded.get("commit", ""),
                },
                "record": loaded.get("record", {}),
            }

    import_run = store.last_import_run() or {}

    context: dict[str, Any] = {
        "schema": "sddctx/context@1",
        "generated_at": now_iso(),
        "process": process_info(),
        "task": {"task_id": task_id, "title": _first_line(task_text), "description": task_text},
        "index": {
            "import_run": import_run,
            "db": {"backend": store.backend, "stats": stats, "query_log": "evidence/db_query_log.jsonl"},
        },
        "retrieval": {
            "mode": "sql_scalar + sql_like + lexical_tfidf + hashed_vector + module_boost",
            "task_terms": task_terms[:40],
            "recall_sql_rows": len(recall_rows),
            "recalled_spec_ids": sorted(recalled_ids),
            "selected_modules": sorted(m for m in selected_modules if m),
        },
        "specs": {
            "active": [_public_spec(row) for row in selected_specs],
            "expired": [_public_spec(row, expired=True) for row in expired_selected],
        },
        "constraints": [
            f"[{row['req_id']}] {row['title']}：{_squash(row['statement'])}" for row in selected_specs
        ],
        "code": {"primary_file": primary, "files": file_list, "covered_paths": covered_paths},
        "tests": {
            "target": [_public_test(row) for row in target_tests],
            "regression": [_public_test(row) for row in regression_tests],
            "commands": {
                "target": "python -m pytest " + " ".join(t["nodeid"] for t in target_tests) + " -q"
                if target_tests
                else "",
                "regression": "python -m pytest "
                + " ".join(sorted({t["file"] for t in regression_tests}))
                + " -q"
                if regression_tests
                else "",
            },
        },
        "progress": progress,
        "powercontext": pc_meta,
        "next_actions": _next_actions(selected_specs, target_tests, progress),
        "evidence": {
            "db_query_log": "evidence/db_query_log.jsonl",
            "powercontext_calls": "evidence/powercontext_calls.jsonl",
            "minimax_usage": "evidence/minimax_usage.jsonl",
        },
    }
    context["sources"] = _collect_sources(context)
    return context


def _primary_file(project_root: Path, path: str | None, covered_paths: list[str]) -> dict[str, Any] | None:
    if not path:
        return None
    abs_path = project_root / path
    if not abs_path.exists():
        return None
    content = read_text(abs_path)
    if len(content.encode("utf-8")) > MAX_PRIMARY_BYTES:
        content = content.encode("utf-8")[:MAX_PRIMARY_BYTES].decode("utf-8", "ignore")
    return {
        "path": path,
        "abs_path": str(abs_path),
        "content": content,
        "bytes": len(content.encode("utf-8")),
        "sha256": sha256_text(content),
        "selected_because": (
            "规格 covers 字段点名" if path in covered_paths else "符号检索得分最高"
        ),
        "source_ref": f"code:{path}",
    }


def _split_tests(
    ranked_tests: list[dict[str, Any]], selected_req_ids: set[str], top_tests: int
) -> tuple[list[dict[str, Any]], list[dict[str, Any]]]:
    target: list[dict[str, Any]] = []
    regression: list[dict[str, Any]] = []
    for row in ranked_tests:
        covers = {c.strip() for c in str(row.get("covers") or "").split(",") if c.strip()}
        is_target = row.get("kind") == "target" and bool(covers & selected_req_ids)
        if is_target:
            target.append(row)
        elif row.get("kind") in {"baseline", "regression"}:
            regression.append(row)
    return target[:top_tests], regression[:top_tests]


def _select_expired(
    expired_rows: list[dict[str, Any]],
    selected_modules: set[str],
    selected_specs: list[dict[str, Any]],
    recalled_ids: set[str],
) -> list[dict[str, Any]]:
    wanted_req_ids = set()
    for spec in selected_specs:
        supersedes = str(spec.get("supersedes") or "").strip()
        if supersedes:
            wanted_req_ids.add(supersedes.split("#")[-1])
    chosen = []
    for row in expired_rows:
        same_module = row.get("module") in selected_modules
        replaced = row["req_id"] in wanted_req_ids or row["id"] in recalled_ids
        if same_module or replaced:
            chosen.append(row)
    seen: set[str] = set()
    unique = []
    for row in chosen:
        if row["req_id"] in seen:
            continue
        seen.add(row["req_id"])
        unique.append(row)
    return unique


def _public_spec(row: dict[str, Any], *, expired: bool = False) -> dict[str, Any]:
    data = {
        "req_id": row["req_id"],
        "id": row["id"],
        "spec_id": row["spec_id"],
        "version": row["version"],
        "title": row["title"],
        "statement": row["statement"],
        "status": row["status"],
        "module": row.get("module"),
        "tags": [t for t in str(row.get("tags") or "").split(",") if t],
        "supersedes": row.get("supersedes") or "",
        "locator": f"{row['source_path']}:{row['source_line']}",
        "source_ref": f"spec:{row['id']}",
        "db_row_id": row["id"],
        "score": row.get("score", 0.0),
        "score_parts": row.get("score_parts", {}),
    }
    if expired:
        data["superseded_by"] = row.get("superseded_by", "")
        data["mark"] = "已失效：不要据此实现"
    return data


def _public_test(row: dict[str, Any]) -> dict[str, Any]:
    return {
        "nodeid": row["nodeid"],
        "file": row["file"],
        "name": row["name"],
        "kind": row["kind"],
        "lineno": row["lineno"],
        "doc": (row.get("doc") or "").strip(),
        "covers": [c for c in str(row.get("covers") or "").split(",") if c],
        "locator": f"{row['file']}:{row['lineno']}",
        "source_ref": f"test:{row['nodeid']}",
        "db_row_id": row["id"],
        "score": row.get("score", 0.0),
    }


def _collect_sources(context: dict[str, Any]) -> list[dict[str, Any]]:
    sources: list[dict[str, Any]] = []
    for group in ("active", "expired"):
        for spec in context["specs"][group]:
            sources.append(
                {
                    "type": "spec",
                    "group": group,
                    "ref": spec["source_ref"],
                    "locator": spec["locator"],
                    "db_row_id": spec["db_row_id"],
                    "status": spec["status"],
                }
            )
    primary = context["code"].get("primary_file")
    if primary:
        sources.append(
            {
                "type": "code",
                "group": "primary",
                "ref": primary["source_ref"],
                "locator": primary["path"],
                "db_row_id": "",
            }
        )
    for entry in context["code"]["files"]:
        for symbol in entry["symbols"]:
            sources.append(
                {
                    "type": "code",
                    "group": "symbol",
                    "ref": symbol["source_ref"],
                    "locator": f"{entry['path']}:{symbol['lineno']}",
                    "db_row_id": symbol["db_row_id"],
                }
            )
    for group in ("target", "regression"):
        for test in context["tests"][group]:
            sources.append(
                {
                    "type": "test",
                    "group": group,
                    "ref": test["source_ref"],
                    "nodeid": test["nodeid"],
                    "locator": test["locator"],
                    "db_row_id": test["db_row_id"],
                }
            )
    if context.get("progress"):
        sources.append(
            {
                "type": "powercontext",
                "group": "progress",
                "ref": str(context["progress"]["resumed_from"].get("source_ref")),
                "locator": "powercontext",
                "db_row_id": "",
            }
        )
    sources.append(
        {
            "type": "db",
            "group": "query_log",
            "ref": f"db:{context['index']['db']['backend']}",
            "locator": context["index"]["db"]["query_log"],
            "db_row_id": "",
        }
    )
    return sources


def _next_actions(specs: list[dict[str, Any]], target_tests: list[dict[str, Any]], progress: dict[str, Any] | None) -> list[str]:
    actions: list[str] = []
    if target_tests:
        nodeids = " ".join(t["nodeid"] for t in target_tests)
        actions.append(f"在修改前运行目标测试确认失败：`python -m pytest {nodeids} -q`（预期退出码 1）")
    actions.append("用上下文调用 MiniMax 生成补丁：`python scripts/minimax_apply.py --llm minimax --apply`")
    actions.append("应用补丁后复跑目标测试与回归测试，并记录命令/退出码/代码版本")
    if progress:
        todo = progress.get("record", {}).get("todo") or []
        for item in todo:
            actions.append(f"（上次遗留）{item}")
    else:
        actions.append("保存本次任务进展：`python -m sddctx state-save --file samples/task_state.json`")
    return actions


def _squash(text: str) -> str:
    return " ".join(str(text).split())


def _first_line(text: str) -> str:
    for line in (text or "").splitlines():
        if line.strip():
            return line.strip()[:120]
    return ""


def render_markdown(context: dict[str, Any]) -> str:
    task = context["task"]
    lines: list[str] = []
    lines.append(f"# 开发上下文 · {task['title']}")
    lines.append("")
    lines.append(f"- 生成时间：{context['generated_at']} ｜ 进程：pid={context['process']['pid']}")
    lines.append(f"- 数据库后端：`{context['index']['db']['backend']}` ｜ 行数：{context['index']['db']['stats']}")
    lines.append(f"- 检索模式：{context['retrieval']['mode']}")
    lines.append(f"- 任务 id：`{task['task_id']}`")
    lines.append("")
    lines.append("## 1. 本次任务适用的规格条目")
    lines.append("")
    for spec in context["specs"]["active"]:
        lines.append(
            f"- **[{spec['req_id']}] {spec['title']}** （`{spec['id']}`，score={spec['score']}，"
            f"来源 `{spec['locator']}`）"
        )
        lines.append(f"  - {_squash(spec['statement'])}")
    if not context["specs"]["active"]:
        lines.append("- （无命中）")
    lines.append("")
    lines.append("## 2. 已失效 / 被取代的决策（不要复活）")
    lines.append("")
    for spec in context["specs"]["expired"]:
        replaced = spec.get("superseded_by") or "（未标注替代项）"
        lines.append(
            f"- ~~[{spec['req_id']}] {spec['title']}~~ → status=`{spec['status']}`，由 `{replaced}` 取代"
            f"（来源 `{spec['locator']}`）"
        )
    if not context["specs"]["expired"]:
        lines.append("- （本任务范围内无失效条目）")
    lines.append("")
    lines.append("## 3. 需要修改的代码文件与符号")
    lines.append("")
    primary = context["code"].get("primary_file")
    if primary:
        lines.append(
            f"- 主修改文件：`{primary['path']}`（{primary['selected_because']}，"
            f"sha256=`{primary['sha256'][:12]}`，{primary['bytes']} bytes）"
        )
    for entry in context["code"]["files"]:
        symbols = "、".join(f"`{s['symbol']}`@{s['lineno']}" for s in entry["symbols"])
        lines.append(f"- `{entry['path']}`（module={entry['module']}，score={entry['score']}）：{symbols}")
    if not context["code"]["files"]:
        lines.append("- （无命中）")
    lines.append("")
    lines.append("## 4. 用于验证的测试")
    lines.append("")
    lines.append(f"**目标测试（改前应失败、改后必须通过）**：{len(context['tests']['target'])} 条")
    for test in context["tests"]["target"]:
        lines.append(f"- `{test['nodeid']}` — {_squash(test['doc'])[:120]}")
    lines.append("")
    lines.append(f"**回归测试（改前改后都必须通过）**：{len(context['tests']['regression'])} 条")
    for test in context["tests"]["regression"]:
        lines.append(f"- `{test['nodeid']}` — {_squash(test['doc'])[:120]}")
    lines.append("")
    lines.append("## 5. 已完成 / 待办 / 已有验证结果")
    lines.append("")
    progress = context.get("progress")
    if progress:
        record = progress["record"]
        lines.append(f"- 读取自 PowerContext：`{progress['resumed_from'].get('source_ref')}`")
        for key, label in (("done", "已完成"), ("todo", "待办")):
            values = record.get(key) or []
            lines.append(f"- **{label}**：{'；'.join(str(v) for v in values) if values else '（空）'}")
        verifications = record.get("verifications") or []
        if verifications:
            lines.append("- **已有验证结果**：")
            for item in verifications:
                lines.append(
                    f"  - `{item.get('cmd', '')}` → exit_code={item.get('exit_code')} "
                    f"（{item.get('status', '')}，{item.get('log', '')}）"
                )
        else:
            lines.append("- **已有验证结果**：（空）")
    else:
        lines.append("- （本次运行没有读回任务进展：空状态或 PowerContext 未命中）")
    lines.append("")
    lines.append("## 6. 建议的下一步")
    lines.append("")
    for action in context["next_actions"]:
        lines.append(f"- {action}")
    lines.append("")
    lines.append("## 7. 来源清单（可逐条核对）")
    lines.append("")
    lines.append("| 类型 | 分组 | ref | 定位 | db_row_id |")
    lines.append("| --- | --- | --- | --- | --- |")
    for source in context["sources"]:
        lines.append(
            f"| {source['type']} | {source['group']} | `{source['ref']}` | `{source['locator']}` | "
            f"`{source['db_row_id']}` |"
        )
    lines.append("")
    return "\n".join(lines)


def resolve_task_id(task_text: str, explicit: str | None = None) -> str:
    if explicit:
        return explicit
    return "TASK-" + sha256_text(task_text.strip())[:8].upper()


def _unused(*_: Any) -> None:  # 保留 relpath 导入的显式使用，避免 linter 误报
    return None
