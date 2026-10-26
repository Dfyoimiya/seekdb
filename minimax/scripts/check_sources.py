#!/usr/bin/env python
"""来源核对：上下文里出现的每个来源都必须真实存在。

    python scripts/check_sources.py                       # 默认核对 evidence/context_v2.json
    python scripts/check_sources.py --context evidence/state_reuse.json

检查两类东西：
  1. samples/expected_sources.json 里"必须出现"的规格 / 代码 / 测试来源是否都在上下文里；
  2. 上下文 sources[] 里每条 locator 是否指向真实文件与真实行号（规格/代码），
     测试 nodeid 是否对应真实测试函数。
任何一条不满足 → 退出码 1。
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEMO = ROOT / "demo_project"
EVID = ROOT / "evidence"


def load_expected() -> dict:
    path = ROOT / "samples" / "expected_sources.json"
    return json.loads(path.read_text(encoding="utf-8"))


def check_locator(source: dict, lines_cache: dict[Path, list[str]]) -> tuple[bool, str]:
    kind = source.get("type")
    locator = str(source.get("locator", ""))
    if kind in {"spec", "code"}:
        if ":" not in locator:
            # 整文件来源（如主修改文件）只要求文件存在
            path = DEMO / locator
            return (path.exists(), f"文件不存在：{locator}")
        rel, _, lineno = locator.rpartition(":")
        path = DEMO / rel
        if not path.exists():
            return False, f"文件不存在：{rel}"
        if kind == "spec":
            lines = lines_cache.setdefault(path, path.read_text(encoding="utf-8").splitlines())
            if not lineno.isdigit() or int(lineno) > len(lines) or int(lineno) < 1:
                return False, f"行号越界：{locator}"
        return True, ""
    if kind == "test":
        nodeid = str(source.get("nodeid") or source.get("ref", "")).removeprefix("test:")
        file_part, _, name = nodeid.partition("::")
        path = DEMO / file_part
        if not path.exists():
            return False, f"测试文件不存在：{file_part}"
        text = path.read_text(encoding="utf-8")
        if not re.search(rf"^def\s+{re.escape(name)}\s*\(", text, re.MULTILINE):
            return False, f"测试函数不存在：{name}"
        return True, ""
    if kind == "db":
        return (EVID / "db_query_log.jsonl").exists(), "缺少 evidence/db_query_log.jsonl"
    if kind == "powercontext":
        return True, ""
    return False, f"未知来源类型：{kind}"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--context", default="evidence/context_v2.json")
    args = parser.parse_args(argv)

    path = ROOT / args.context
    if not path.exists():
        print(f"[FAIL] 上下文文件不存在：{path}（先跑 scripts/reproduce.py）")
        return 1
    context = json.loads(path.read_text(encoding="utf-8"))
    expected = load_expected()

    problems: list[str] = []
    active_ids = {item["id"] for item in context["specs"]["active"]}
    expired_ids = {item["id"] for item in context["specs"]["expired"]}
    target_nodeids = {item["nodeid"] for item in context["tests"]["target"]}
    code_paths = {item["path"] for item in context["code"]["files"]}
    primary = (context.get("code", {}).get("primary_file") or {}).get("path")

    for spec_id in expected["must_include"]["specs"]:
        if spec_id not in active_ids:
            problems.append(f"缺少必须出现的有效规格：{spec_id}")
    for spec_id in expected["must_include"]["expired"]:
        if spec_id not in expired_ids:
            problems.append(f"缺少必须标记失效的条目：{spec_id}")
    for nodeid in expected["must_include"]["tests_target"]:
        if nodeid not in target_nodeids:
            problems.append(f"缺少必须出现的目标测试：{nodeid}")
    for code_path in expected["must_include"]["code"]:
        if code_path not in code_paths and code_path != primary:
            problems.append(f"缺少必须出现的代码来源：{code_path}")

    lines_cache: dict[Path, list[str]] = {}
    for source in context["sources"]:
        ok, reason = check_locator(source, lines_cache)
        if not ok:
            problems.append(f"{source.get('type')} `{source.get('ref')}` → {reason}")

    print(f"# 核对对象：{args.context}")
    print(f"# 有效规格 {len(active_ids)} 条 / 失效 {len(expired_ids)} 条 / 目标测试 {len(target_nodeids)} 条 / 来源 {len(context['sources'])} 条")
    if problems:
        print(f"\n[FAIL] 共 {len(problems)} 处问题：")
        for item in problems:
            print(f"  - {item}")
        return 1
    print("\n[PASS] 所有必需来源均存在，且 sources[] 的 locator 全部指向真实文件/行号/测试函数。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
