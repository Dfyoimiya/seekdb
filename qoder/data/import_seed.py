"""导入初始化数据（等价于 `python app/cli.py init`，方便单独调用）。

用法：
  python data/import_seed.py                     # 导入 data/seed.json
  python data/import_seed.py --data data/seed.json --url http://127.0.0.1:8000
  python data/import_seed.py --allow-duplicate   # 跳过写前查重，强制再写一遍

幂等性：课题按 key 幂等创建；记录写入前会用 PowerContext 检索 + 本地相似度判断，
已存在的条目会被跳过并打印「跳过」，所以重复执行不会把库里灌成两倍。
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "app"))

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

from relaynote.pc import PowerContextClient  # noqa: E402
from relaynote.service import RelayNote, import_records  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser(description="导入 RelayNote 初始化数据")
    parser.add_argument("--data", default=str(HERE / "seed.json"))
    parser.add_argument("--url", default=os.environ.get("POWERCONTEXT_URL", "http://127.0.0.1:8000"))
    parser.add_argument("--allow-duplicate", action="store_true")
    args = parser.parse_args()

    payload = json.loads(Path(args.data).read_text(encoding="utf-8"))
    app = RelayNote(PowerContextClient(base_url=args.url))

    health = app.client.health()
    print(f"PowerContext: {health['base_url']} 存活={health['live']}")
    if not health["live"]:
        print("先启动 Server：powercontext server run")
        return 2

    created = []
    for topic in payload.get("topics", []):
        resolved = app.create_topic(
            str(topic["key"]), str(topic["title"]), str(topic.get("summary") or "")
        )
        created.append(resolved)
        print(f"课题 ready：{resolved.key}  scope_id={resolved.scope_id}  {resolved.title}")

    results = import_records(app, payload.get("records", []), allow_duplicate=args.allow_duplicate)
    saved = [row for row in results if row["status"] == "saved"]
    skipped = [row for row in results if row["status"] != "saved"]
    print(f"\n导入结果：写入 {len(saved)} 条，跳过 {len(skipped)} 条")
    for row in saved:
        print(f"  ✔ [{row['kind_label']}] {row['seed_title']}  ({row['topic']})")
    for row in skipped:
        print(f"  ↷ 跳过 {row['seed_title']}（相似度 {row.get('similarity')}）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
