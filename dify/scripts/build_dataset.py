#!/usr/bin/env python3
"""把 data/示例数据.csv 打包成可导入 Dify 知识库的整块文本 data/笔记库.txt。

设计要点
--------
Dify 的「自定义分段」会把文本按分隔符切开，每段成为一个 chunk。
这里用 `===`（独立一行）作为分隔符，保证 **一条笔记 = 一个 chunk**，
因此标题 / 日期 / 标签 / 正文 始终留在同一个 chunk 里 ——
这是「证据卡」能显示标题与日期的前提。

用法
----
    python3 scripts/build_dataset.py                 # 读 data/示例数据.csv → data/笔记库.txt
    python3 scripts/build_dataset.py --check         # 只校验，不写文件

退出码：0 正常；1 校验失败。
"""

from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path

SEPARATOR = "==="
REQUIRED_COLUMNS = ("id", "title", "date", "tags", "content")

ROOT = Path(__file__).resolve().parent.parent
CSV_PATH = ROOT / "data" / "示例数据.csv"
OUT_PATH = ROOT / "data" / "笔记库.txt"


def load_rows(csv_path: Path) -> list[dict[str, str]]:
    if not csv_path.is_file():
        raise SystemExit(f"[FAIL] 找不到数据文件：{csv_path}")
    with csv_path.open(encoding="utf-8-sig", newline="") as fh:
        reader = csv.DictReader(fh)
        missing = [c for c in REQUIRED_COLUMNS if c not in (reader.fieldnames or [])]
        if missing:
            raise SystemExit(f"[FAIL] CSV 缺少列：{missing}；实际列：{reader.fieldnames}")
        rows = [dict(r) for r in reader]
    if not rows:
        raise SystemExit("[FAIL] CSV 没有任何数据行")
    return rows


def validate(rows: list[dict[str, str]]) -> list[str]:
    problems: list[str] = []
    seen: set[str] = set()
    for i, r in enumerate(rows, start=2):  # 2 = 首行数据（含表头偏移）
        rid = (r.get("id") or "").strip()
        if not rid:
            problems.append(f"第 {i} 行：id 为空")
        elif rid in seen:
            problems.append(f"第 {i} 行：id 重复（{rid}）")
        seen.add(rid)
        for col in REQUIRED_COLUMNS:
            if not (r.get(col) or "").strip():
                problems.append(f"第 {i} 行（{rid or '?'}）：列 {col} 为空")
        body = r.get("content") or ""
        if SEPARATOR in body:
            problems.append(f"第 {i} 行（{rid}）：正文里出现了分段符 {SEPARATOR!r}，会破坏分段")
    return problems


def render(rows: list[dict[str, str]]) -> str:
    blocks: list[str] = []
    for r in rows:
        tags = " / ".join(t.strip() for t in (r["tags"] or "").split(";") if t.strip())
        blocks.append(
            "\n".join(
                [
                    f"### [{r['id'].strip()}] {r['title'].strip()}",
                    f"日期：{r['date'].strip()}",
                    f"标签：{tags}",
                    "",
                    r["content"].strip(),
                ]
            )
        )
    return f"\n{SEPARATOR}\n".join(blocks) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser(description="生成 Dify 知识库导入文本")
    ap.add_argument("--check", action="store_true", help="只校验，不写文件")
    args = ap.parse_args()

    rows = load_rows(CSV_PATH)
    problems = validate(rows)
    if problems:
        print("[FAIL] 数据校验未通过：")
        for p in problems:
            print("  -", p)
        return 1

    text = render(rows)
    if args.check:
        print(f"[OK] {len(rows)} 条笔记，校验通过（未写文件）")
        return 0

    OUT_PATH.write_text(text, encoding="utf-8")
    print(f"[OK] 已生成 {OUT_PATH}（{len(rows)} 条笔记，{len(text)} 字符）")
    print(f"[OK] 分段符：独立的 {SEPARATOR!r} 行 —— 导入 Dify 时请选「自定义分段」并填 {SEPARATOR}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
