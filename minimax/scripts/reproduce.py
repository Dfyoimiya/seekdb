#!/usr/bin/env python
"""一键重放六项验收的证据链（评审入口）。

    python scripts/reproduce.py                # 全流程，LLM 用规则回退（无需 Key）
    python scripts/reproduce.py --llm minimax  # 用 MiniMax 真实生成补丁（需 MINIMAX_API_KEY）
    python scripts/reproduce.py --skip-tests   # 只重跑上下文/DB/状态，不跑 pytest

它做的事（顺序即证据顺序）：
  1. 恢复"修改前"代码快照 → 记录代码版本
  2. 导入 v1 规格 → 生成上下文 A
  3. 重新导入 v2 规格（不重置库）→ 生成上下文 B（硬探针：B 必须与 A 不同）
  4. 修改前运行目标测试（预期退出码 1）+ 回归测试（预期退出码 0）
  5. 用上下文调用 LLM 生成补丁并应用（mock 或 minimax）
  6. 修改后运行同一组目标测试（预期 0）+ 回归测试（预期 0）
  7. 重新索引 → 保存任务进展（DB + PowerContext）
  8. **新进程**读回任务进展，证明状态复用
  9. 汇总 DB 查询 / 来源核对 / 结论到 evidence/

每一步的产物都落到 evidence/ 或 diff/，命令、退出码、代码版本一并记录。
"""
from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import os
import shutil
import subprocess
import sys
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEMO = ROOT / "demo_project"
EVID = ROOT / "evidence"
DIFF = ROOT / "diff"
TARGET_TEST = "tests/test_export_filters.py"
REGRESSION_FILES = ["tests/test_export_baseline.py", "tests/test_store.py", "tests/test_report.py"]
TASK_ID = "TASK-EXPORT-V2"
TASK_FILE = "samples/task.md"
BEFORE = DIFF / "before" / "export.py"
AFTER = DIFF / "after" / "export.py"

REPORT: list[str] = []


# --------------------------------------------------------------- 基础设施

def sha256(path: Path) -> str:
    data = path.read_bytes()
    return hashlib.sha256(data).hexdigest()


def file_patch(before: Path, after: Path, path: str = "app/orders/export.py") -> str:
    diff = difflib.unified_diff(
        before.read_text(encoding="utf-8").splitlines(),
        after.read_text(encoding="utf-8").splitlines(),
        fromfile=f"a/{path}",
        tofile=f"b/{path}",
        lineterm="",
        n=3,
    )
    return "\n".join(diff) + "\n"


def run(cmd: list[str], cwd: Path) -> tuple[int, str]:
    env = dict(os.environ)
    env["PYTHONIOENCODING"] = "utf-8"
    env["PYTHONUTF8"] = "1"
    proc = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def sddctx(*args: str) -> tuple[int, str]:
    return run([sys.executable, "-m", "sddctx", *args], cwd=ROOT)


def repo_head() -> str:
    code, out = run(["git", "rev-parse", "HEAD"], cwd=ROOT)
    return out.strip() if code == 0 else "unknown(no-git)"


def step(title: str) -> None:
    line = f"\n=== {title} ==="
    print(line, flush=True)
    REPORT.append(line)


def note(text: str) -> None:
    print(text, flush=True)
    REPORT.append(text)


def write_log(path: Path, header: dict[str, str], body: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = ["# " + " | ".join(f"{k}={v}" for k, v in header.items()), "# " + "-" * 78, body]
    path.write_text("\n".join(lines), encoding="utf-8")


def run_tests(files: list[str], log_path: Path, label: str) -> int:
    cmd = [sys.executable, "-m", "pytest", *files, "-q"]
    code, out = run(cmd, cwd=DEMO)
    header = {
        "label": label,
        "command": " ".join(cmd),
        "cwd": str(DEMO),
        "exit_code": str(code),
        "repo_head": repo_head(),
        "export_sha256": sha256(DEMO / "app" / "orders" / "export.py"),
        "test_sha256": sha256(DEMO / TARGET_TEST),
        "time": datetime.now().astimezone().isoformat(timespec="seconds"),
    }
    write_log(log_path, header, out)
    note(f"[{label}] exit_code={code} → {log_path.relative_to(ROOT).as_posix()}")
    return code


# ------------------------------------------------------------------ 各步骤

def restore(kind: str) -> None:
    src = BEFORE if kind == "before" else AFTER
    if not src.exists():
        raise SystemExit(f"缺少快照 {src}，无法重放")
    shutil.copyfile(src, DEMO / "app" / "orders" / "export.py")
    note(f"恢复 {kind} 代码：{src.relative_to(ROOT).as_posix()} → demo_project/app/orders/export.py "
         f"(sha256={sha256(src)[:12]})")


def make_import(spec_dir: str, reset: bool) -> dict:
    args = ["init", "--specs", spec_dir, "--note", f"reproduce: {spec_dir}"]
    if reset:
        args.append("--reset")
    code, out = sddctx(*args)
    note(f"[init {spec_dir}] exit_code={code}")
    if code != 0:
        print(out)
        raise SystemExit("init 失败")
    try:
        return json.loads(out[out.index("{") :])
    except ValueError:
        return {}


def make_context(out_json: str, md: str | None, progress: bool) -> dict:
    args = ["context", "--task-file", TASK_FILE, "--task-id", TASK_ID, "--json", out_json]
    if md:
        args += ["--md", md]
    if not progress:
        args.append("--no-progress")
    code, out = sddctx(*args)
    if code != 0:
        print(out)
        raise SystemExit(f"context 失败：{out_json}")
    return json.loads((ROOT / out_json).read_text(encoding="utf-8"))


def context_diff(a: dict, b: dict) -> str:
    def ids(ctx: dict, group: str) -> list[str]:
        return [item["id"] for item in ctx["specs"][group]]

    def tests(ctx: dict, group: str) -> list[str]:
        return [item["nodeid"] for item in ctx["tests"][group]]

    lines = [
        "上下文输出对比（同一任务、同一命令，仅规格库不同）",
        "=" * 78,
        f"上下文 A：{a['specs'] and 'evidence/context_v1.json'}  生成于 {a['generated_at']}  pid={a['process']['pid']}",
        f"上下文 B：evidence/context_v2.json  生成于 {b['generated_at']}  pid={b['process']['pid']}",
        "",
        "## 1. 有效规格条目（active）",
        f"A（{len(ids(a, 'active'))} 条）：{ids(a, 'active')}",
        f"B（{len(ids(b, 'active'))} 条）：{ids(b, 'active')}",
        f"新增：{sorted(set(ids(b, 'active')) - set(ids(a, 'active')))}",
        f"移除：{sorted(set(ids(a, 'active')) - set(ids(b, 'active')))}",
        "",
        "## 2. 已失效条目（expired，带 superseded 标记）",
        f"A：{ids(a, 'expired') or '（无）'}",
        f"B：{ids(b, 'expired') or '（无）'}",
        "",
        "## 3. 目标测试（改前应失败）",
        f"A：{tests(a, 'target') or '（无——v1 规格没有这些要求）'}",
        f"B（{len(tests(b, 'target'))} 条）：{tests(b, 'target')}",
        "",
        "## 4. 约束清单（喂给 LLM 的原文）",
        "A：",
    ]
    for item in a["constraints"]:
        lines.append(f"  - {item}")
    lines.append("B：")
    for item in b["constraints"]:
        lines.append(f"  - {item}")
    lines.append("")
    lines.append("## 5. 结论")
    changed = (
        ids(a, "active") != ids(b, "active")
        or ids(a, "expired") != ids(b, "expired")
        or tests(a, "target") != tests(b, "target")
    )
    lines.append(f"输出是否变化：{'是（PASS —— 规格更新并重新导入后输出随之变化）' if changed else '否（FAIL —— 疑似写死/缓存）'}")
    lines.append(f"来源条数：A={len(a['sources'])}  B={len(b['sources'])}")
    lines.append(f"代码主文件 sha256：A={a['code']['primary_file']['sha256'][:12]}  B={b['code']['primary_file']['sha256'][:12]}")
    return "\n".join(lines) + "\n"


def state_save() -> dict:
    code, out = sddctx("state-save", "--file", "samples/task_state.json", "--out", "evidence/state_save.json")
    note(f"[state-save] exit_code={code}")
    if code != 0:
        print(out)
        raise SystemExit("state-save 失败")
    return json.loads((ROOT / "evidence" / "state_save.json").read_text(encoding="utf-8"))


def state_reuse_proof(before: dict, after: dict, saved: dict) -> str:
    b_progress = before.get("progress")
    a_progress = after.get("progress") or {}
    record = a_progress.get("record", {})
    lines = [
        "任务状态复用证明（PowerContext）",
        "=" * 78,
        f"保存回执：source_ref={saved['powercontext'].get('source_ref')} "
        f"memory_ref={saved['powercontext'].get('memory_ref')} "
        f"revision={saved['powercontext'].get('revision')} backend={saved['powercontext'].get('backend')}",
        f"本地库回执：task_id={saved['db'].get('task_id')} revision={saved['db'].get('revision')}",
        "",
        "## 保存前（空状态）的上下文",
        f"process.pid = {before['process']['pid']}",
        f"progress = {json.dumps(b_progress, ensure_ascii=False)}",
        "",
        "## 保存后（新进程）的上下文",
        f"process.pid = {after['process']['pid']}",
        f"progress.resumed_from = {json.dumps(a_progress.get('resumed_from', {}), ensure_ascii=False)}",
        f"record.done = {json.dumps(record.get('done', []), ensure_ascii=False)}",
        f"record.todo = {json.dumps(record.get('todo', []), ensure_ascii=False)}",
        f"record.verifications = {json.dumps(record.get('verifications', []), ensure_ascii=False)}",
        "",
        "## 判定",
        f"进程是否为不同进程：{'是' if before['process']['pid'] != after['process']['pid'] else '否（FAIL）'}"
        f"（{before['process']['pid']} → {after['process']['pid']}）",
        f"保存前是否为空：{'是' if not b_progress else '否'}",
        f"新进程是否读回同一记录：{'是（PASS）' if record.get('done') else '否（FAIL）'}",
        f"下一轮待办是否进入上下文：{record.get('todo', [''])[0] if record.get('todo') else '（无）'}",
    ]
    return "\n".join(lines) + "\n"


def db_evidence() -> None:
    code, out = sddctx("db", "stats")
    code2, out2 = sddctx("db", "log", "--tail", "40")
    text = [
        "# 数据库参与证据（后端、表行数、最近查询）",
        f"# command: {sys.executable} -m sddctx db stats  | exit_code={code}",
        out,
        f"# command: {sys.executable} -m sddctx db log --tail 40  | exit_code={code2}",
        out2,
    ]
    (EVID / "db_verify.txt").write_text("\n".join(text), encoding="utf-8")
    note(f"[db] 查询日志已写入 evidence/db_verify.txt（后端与行数见该文件）")


def summary(path: Path, payload: dict) -> None:
    lines = [
        "# reproduce.py 汇总（自动生成，勿手改）",
        f"# 时间：{datetime.now().astimezone().isoformat(timespec='seconds')}",
        f"# 仓库 HEAD：{repo_head()}",
        f"# python：{sys.version.split()[0]}",
        "",
    ]
    for key, value in payload.items():
        lines.append(f"{key}: {json.dumps(value, ensure_ascii=False) if not isinstance(value, str) else value}")
    lines.append("")
    lines.append("## 逐步日志")
    lines.extend(REPORT)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


# --------------------------------------------------------------------- 主流程

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="重放 sddctx 六项验收证据链")
    parser.add_argument("--llm", choices=["mock", "minimax"], default="mock")
    parser.add_argument("--skip-tests", action="store_true", help="不跑 pytest（只重跑上下文/DB/状态）")
    parser.add_argument("--keep-db", action="store_true", help="不删除现有 sqlite 库")
    args = parser.parse_args(argv)

    EVID.mkdir(parents=True, exist_ok=True)
    DIFF.mkdir(parents=True, exist_ok=True)
    result: dict[str, object] = {"llm": args.llm}

    # 0. 干净起点
    step("0. 检查快照与清空构建产物")
    for path in (BEFORE,):
        if not path.exists():
            raise SystemExit(f"缺少代码快照：{path}")
    if not args.keep_db:
        for stale in (ROOT / "build" / "ctx.sqlite3", ROOT / ".state" / "powercontext_local.json"):
            if stale.exists():
                stale.unlink()
        pc_log = EVID / "powercontext_calls.jsonl"
        if pc_log.exists():
            pc_log.unlink()
    for log in ("db_query_log.jsonl", "minimax_usage.jsonl"):
        path = EVID / log
        if path.exists():
            path.unlink()
    note("已清空 build/ctx.sqlite3、.state/powercontext_local.json、evidence/*.jsonl（保证不是预置状态）")

    # 1. 修改前代码
    step("1. 恢复修改前代码快照")
    restore("before")
    result["repo_head"] = repo_head()
    result["export_sha256_before"] = sha256(DEMO / "app" / "orders" / "export.py")

    # 2. v1 规格 → 上下文 A
    step("2. 导入 v1 规格并生成上下文 A（规格更新前）")
    imp_v1 = make_import("demo_project/specs_history/v1", reset=True)
    ctx_a = make_context("evidence/context_v1.json", "evidence/context_v1.md", progress=False)
    note(f"context A：有效规格 {[s['req_id'] for s in ctx_a['specs']['active']]}；"
         f"目标测试 {[t['nodeid'] for t in ctx_a['tests']['target']]}；来源 {len(ctx_a['sources'])} 条")
    result["import_v1"] = imp_v1

    # 3. v2 规格 → 上下文 B（硬探针）
    step("3. 重新导入 v2 规格并生成上下文 B（硬探针：输出必须变化）")
    imp_v2 = make_import("demo_project/specs", reset=False)
    ctx_b = make_context("evidence/context_v2.json", "evidence/context_v2.md", progress=False)
    diff_text = context_diff(ctx_a, ctx_b)
    (EVID / "context_diff.txt").write_text(diff_text, encoding="utf-8")
    note(f"context B：有效规格 {[s['req_id'] for s in ctx_b['specs']['active']]}；"
         f"失效 {[s['req_id'] for s in ctx_b['specs']['expired']]}；"
         f"目标测试 {len(ctx_b['tests']['target'])} 条；来源 {len(ctx_b['sources'])} 条")
    note("上下文 diff 已写入 evidence/context_diff.txt")
    result["import_v2"] = imp_v2

    if not args.skip_tests:
        # 4. 修改前测试
        step("4. 修改前跑同一组测试（目标测试预期失败）")
        code_before = run_tests([TARGET_TEST], EVID / "test_before.log", "before/target")
        code_reg_before = run_tests(REGRESSION_FILES, EVID / "test_regression_before.log", "before/regression")
        result["test_before_exit"] = code_before
        result["test_regression_before_exit"] = code_reg_before
        if code_before == 0:
            raise SystemExit("目标测试在修改前就通过了，无法证明'改前失败'——请检查 diff/before/export.py")
        if code_reg_before != 0:
            raise SystemExit("回归测试在修改前就失败了，说明修改前环境有问题（题面不允许用环境错误充当改前失败）")

        # 5. 生成并应用补丁
        step(f"5. 用上下文调用 LLM（provider={args.llm}）生成补丁并应用")
        code_patch, out_patch = sddctx(
            "patch", "--task-file", TASK_FILE, "--task-id", TASK_ID, "--llm", args.llm, "--apply"
        )
        note(out_patch.strip()[:2000])
        if code_patch != 0:
            raise SystemExit("补丁生成/应用失败（mock 需要 v2 规格已导入；minimax 需要 MINIMAX_API_KEY）")
        result["llm"] = args.llm
        result["export_sha256_after"] = sha256(DEMO / "app" / "orders" / "export.py")
        shutil.copyfile(DEMO / "app" / "orders" / "export.py", AFTER)
        note(f"已更新 diff/after/export.py（sha256={result['export_sha256_after'][:12]}）")
        patch_text = file_patch(BEFORE, AFTER)
        (DIFF / "export.patch").write_text(patch_text, encoding="utf-8", newline="\n")
        note(f"已生成 diff/export.patch（{len(patch_text.splitlines())} 行）")

        # 6. 修改后测试
        step("6. 修改后跑同一组测试（必须全绿）")
        code_after = run_tests([TARGET_TEST], EVID / "test_after.log", "after/target")
        code_reg_after = run_tests(REGRESSION_FILES, EVID / "test_regression.log", "after/regression")
        result["test_after_exit"] = code_after
        result["test_regression_after_exit"] = code_reg_after
        if code_after != 0 or code_reg_after != 0:
            raise SystemExit("修改后仍有测试失败，请查看 evidence/test_after.log")

    # 7. 重新索引 + 保存任务进展
    step("7. 重新索引（代码已修改）并保存任务进展到 DB + PowerContext")
    make_import("demo_project/specs", reset=False)
    ctx_presave = make_context("evidence/context_presave.json", None, progress=True)
    saved = state_save()
    result["state_save"] = {
        "db": saved.get("db"),
        "powercontext": {k: saved["powercontext"].get(k) for k in ("backend", "source_ref", "memory_ref", "revision")},
    }

    # 8. 新进程读回
    step("8. 新进程读回任务进展（状态复用）")
    ctx_reuse = make_context("evidence/state_reuse.json", "evidence/state_reuse.md", progress=True)
    proof = state_reuse_proof(ctx_presave, ctx_reuse, saved)
    (EVID / "state_reuse_proof.txt").write_text(proof, encoding="utf-8")
    note(f"context_presave pid={ctx_presave['process']['pid']} → state_reuse pid={ctx_reuse['process']['pid']}")
    note(f"progress 是否读回：{'是' if ctx_reuse.get('progress') else '否'}")
    result["state_reuse"] = {
        "pid_before": ctx_presave["process"]["pid"],
        "pid_after": ctx_reuse["process"]["pid"],
        "progress_hit": bool(ctx_reuse.get("progress")),
    }

    # 9. DB / 来源核对
    step("9. 数据库与来源核对")
    db_evidence()
    code_chk, out_chk = run([sys.executable, str(ROOT / "scripts" / "check_sources.py")], cwd=ROOT)
    (EVID / "sources_check.txt").write_text(out_chk, encoding="utf-8")
    note(f"[check_sources] exit_code={code_chk}")
    result["sources_check_exit"] = code_chk
    if code_chk != 0:
        print(out_chk)

    result["verdict"] = "PASS" if _verdict_ok(result) else "FAIL"
    summary(EVID / "reproduce_summary.txt", result)
    step("完成")
    note(f"结论：{result['verdict']}；汇总见 evidence/reproduce_summary.txt")
    print("\n".join(REPORT))
    return 0 if result["verdict"] == "PASS" else 1


def _verdict_ok(result: dict) -> bool:
    if result.get("test_before_exit") != 1:
        return False
    if result.get("test_after_exit") != 0 or result.get("test_regression_after_exit") != 0:
        return False
    if result.get("test_regression_before_exit") != 0:
        return False
    if not result.get("state_reuse", {}).get("progress_hit"):
        return False
    if result.get("sources_check_exit") != 0:
        return False
    return True


if __name__ == "__main__":
    raise SystemExit(main())
