"""维护脚本：撤销一条记错或记重的记忆条目。

PowerContext 的 Memory 是版本化 artifact，retire 不会物理删除，历史版本仍可追溯。

用法：
  python scripts/retire_entry.py --topic contest:ob-2026-qoder --entry-id mem_ent_xxx
  python scripts/retire_entry.py --list --topic contest:ob-2026-qoder
"""

from __future__ import annotations

import argparse
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "app"))

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

from relaynote.pc import PowerContextClient  # noqa: E402
from relaynote.service import RelayNote  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser(description="列出或撤销课题里的记忆条目")
    parser.add_argument("--topic", required=True)
    parser.add_argument("--entry-id", default=None)
    parser.add_argument("--reason", default="记重/记错，人工撤销")
    parser.add_argument("--list", action="store_true", help="只列出条目，不撤销")
    parser.add_argument("--url", default=os.environ.get("POWERCONTEXT_URL", "http://127.0.0.1:8000"))
    args = parser.parse_args()

    app = RelayNote(PowerContextClient(base_url=args.url))
    topic = app.resolve_topic(args.topic)
    entries = app.client.list_entries(topic.scope_id)

    if args.list or not args.entry_id:
        for entry in entries:
            citation = entry.get("citation") or {}
            text = str(entry.get("text") or "").replace("\n", " / ")
            print(f"{citation.get('entry_id')}  [{entry.get('kind')}]  {text[:70]}")
        return 0

    target = next(
        (entry for entry in entries if (entry.get("citation") or {}).get("entry_id") == args.entry_id),
        None,
    )
    if target is None:
        print(f"没找到 {args.entry_id}")
        return 1
    result = app.client.retire_entry(topic.scope_id, target["citation"], args.reason)
    print(f"已撤销 {args.entry_id}：{result}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
