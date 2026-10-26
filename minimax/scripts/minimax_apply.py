#!/usr/bin/env python
"""用 MiniMax 真实生成补丁 → 应用 → 跑测试（一项一项留证据）。

    # 1) 先配 Key（当前 shell 临时生效；正式使用建议 setx 后新开终端）
    setx MINIMAX_API_KEY "sk-..."          # Windows
    export MINIMAX_API_KEY="sk-..."        # Linux/macOS

    # 2) 重放（会自动：恢复修改前代码 → 生成上下文 → 调 MiniMax → 应用补丁 → 跑测试）
    python scripts/minimax_apply.py

    # 只想看模型会收到什么，不调用、不落盘
    python scripts/minimax_apply.py --dry-run

产物：
    evidence/minimax_prompt.md          实际发送的 system+user prompt
    evidence/llm_patch.patch            模型返回的 diff
    evidence/minimax_usage.jsonl        一条 provider=minimax 的调用记录
    evidence/minimax_run.txt            本脚本的命令/退出码/代码版本汇总
    终端输出                            补丁应用结果与测试退出码
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEMO = ROOT / "demo_project"
EVID = ROOT / "evidence"
TASK_ID = "TASK-EXPORT-V2"
TASK_FILE = "samples/task.md"
BEFORE = ROOT / "diff" / "before" / "export.py"


def run(cmd: list[str], cwd: Path) -> tuple[int, str]:
    env = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1")
    proc = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True, env=env, encoding="utf-8", errors="replace")
    return proc.returncode, (proc.stdout or "") + (proc.stderr or "")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--dry-run", action="store_true", help="只打印 prompt，不调用模型")
    parser.add_argument("--no-restore", action="store_true", help="不恢复修改前代码（在当前代码上打补丁）")
    args = parser.parse_args(argv)

    log: list[str] = [f"# {datetime.now().astimezone().isoformat(timespec='seconds')}  root={ROOT}"]

    if args.dry_run:
        code, out = run([sys.executable, "-m", "sddctx", "context", "--task-file", TASK_FILE,
                         "--task-id", TASK_ID, "--md", "evidence/context_v2.md"], cwd=ROOT)
        print(out)
        prompt = ROOT / "evidence" / "minimax_prompt.md"
        if prompt.exists():
            print(f"\n（prompt 已刷新：{prompt}）")
        return code

    if not os.environ.get("MINIMAX_API_KEY"):
        print("[FAIL] 未设置 MINIMAX_API_KEY。\n"
              "       Windows: setx MINIMAX_API_KEY \"sk-...\"（新开终端）\n"
              "       Linux/macOS: export MINIMAX_API_KEY=\"sk-...\"\n"
              "       或改用 `python scripts/reproduce.py --llm mock` 走规则回退。")
        return 2

    if not args.no_restore and BEFORE.exists():
        import shutil

        shutil.copyfile(BEFORE, DEMO / "app" / "orders" / "export.py")
        log.append("# 已恢复修改前代码：diff/before/export.py → demo_project/app/orders/export.py")

    code_ctx, out_ctx = run([sys.executable, "-m", "sddctx", "init", "--specs", "demo_project/specs"], cwd=ROOT)
    log.append(f"# init exit_code={code_ctx}")
    log.append(out_ctx)
    if code_ctx != 0:
        print(out_ctx)
        return code_ctx

    code_patch, out_patch = run(
        [sys.executable, "-m", "sddctx", "patch", "--task-file", TASK_FILE, "--task-id", TASK_ID,
         "--llm", "minimax", "--apply"],
        cwd=ROOT,
    )
    log.append(f"# patch(--llm minimax --apply) exit_code={code_patch}")
    log.append(out_patch)
    print(out_patch)
    if code_patch != 0:
        (EVID / "minimax_run.txt").write_text("\n".join(log), encoding="utf-8")
        return code_patch

    code_test, out_test = run([sys.executable, "-m", "pytest", "tests", "-q"], cwd=DEMO)
    log.append(f"# pytest tests -q exit_code={code_test}")
    log.append(out_test)
    print(out_test)

    code_reg, out_reg = run(
        [sys.executable, "-m", "pytest", "tests/test_export_baseline.py", "tests/test_store.py",
         "tests/test_report.py", "-q"],
        cwd=DEMO,
    )
    log.append(f"# pytest regression exit_code={code_reg}")
    log.append(out_reg)

    (EVID / "minimax_run.txt").write_text("\n".join(log), encoding="utf-8")
    print(f"\n[OK] 记录已写入 evidence/minimax_run.txt；补丁见 evidence/llm_patch.patch")
    return 0 if code_test == 0 and code_reg == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
