"""RelayNote 命令行入口（零第三方依赖）。

常用：
  python app/cli.py doctor
  python app/cli.py init
  python app/cli.py topics
  python app/cli.py add --topic contest:ob-2026-qoder --kind decision --title "..." --source "..."
  python app/cli.py card  --topic contest:ob-2026-qoder --query "接力卡片怎么做"
  python app/cli.py demo
  python app/cli.py web --port 8020
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

from relaynote.pc import PowerContextClient, PowerContextError  # noqa: E402
from relaynote.service import KINDS, RelayNote, import_records  # noqa: E402

DEFAULT_SEED = ROOT.parent / "data" / "seed.json"


def make_app(args: argparse.Namespace) -> RelayNote:
    client = PowerContextClient(base_url=getattr(args, "url", None))
    return RelayNote(client)


def print_json(value: object) -> None:
    print(json.dumps(value, ensure_ascii=False, indent=2))


# ---------- 子命令 ----------


def cmd_doctor(args: argparse.Namespace) -> int:
    app = make_app(args)
    health = app.client.health()
    print(f"PowerContext: {health['base_url']}  存活={health['live']}")
    if not health["live"]:
        print("先启动 Server：powercontext server run")
        return 2
    topics = app.list_topics()
    print(f"已登记课题：{len(topics)} 个")
    for topic in topics:
        entries = app.client.list_entries(topic.scope_id)
        print(f"  - {topic.key:34s} {topic.title}（{len(entries)} 条记忆）")
    return 0


def cmd_topics(args: argparse.Namespace) -> int:
    app = make_app(args)
    rows = []
    for topic in app.list_topics():
        entries = app.client.list_entries(topic.scope_id)
        counts = {kind: 0 for kind in KINDS}
        for entry in entries:
            kind = str(entry.get("kind"))
            if kind in counts:
                counts[kind] += 1
        rows.append({**topic.as_dict(), "counts": counts, "total": len(entries)})
    if args.json:
        print_json(rows)
        return 0
    print(f"{'课题键':34s} {'条目':>4s}  结论/死路/证据/待办  标题")
    for row in rows:
        counts = row["counts"]
        print(
            f"{row['key']:34s} {row['total']:>4d}  "
            f"{counts['decision']}/{counts['deadend']}/{counts['evidence']}/{counts['todo']}"
            f"{'':>6s}{row['title']}"
        )
    return 0


def cmd_add(args: argparse.Namespace) -> int:
    app = make_app(args)
    topic = app.resolve_topic(args.topic)
    result = app.add_record(
        topic,
        args.kind,
        args.title,
        args.body or "",
        args.source or "",
        allow_duplicate=args.allow_duplicate,
    )
    if args.json:
        print_json(result)
    elif result["status"] == "saved":
        print(
            f"已写入 [{result['kind_label']}] {args.title}"
            f"  entry_id={result['entry_id']}  memory_revision={result['memory_revision']}"
            f"  （写前检索 {result['checked_against']} 条，最高相似度 {result['nearest_similarity']}，"
            f"耗时 {result['elapsed_ms']} ms）"
        )
    else:
        existing = result["existing"]
        print(f"⚠ 疑似重复，未写入（相似度 {result['similarity']}）")
        print(f"  已存在：{existing['text']}")
        print(f"  建议：{result['advice']}")
        return 3
    return 0


def cmd_search(args: argparse.Namespace) -> int:
    app = make_app(args)
    topic = app.resolve_topic(args.topic)
    hits = app.client.search(topic.scope_id, args.query, limit=args.limit)
    if args.json:
        print_json(hits)
        return 0
    if not hits:
        print("没有命中的记忆。")
        return 0
    for index, hit in enumerate(hits, start=1):
        text = str(hit.get("text") or "").replace("\n", " / ")
        print(f"{index:>2d}. [{hit.get('score', 0):.4f}] {text}")
        print(f"    matched_by={','.join(hit.get('matched_by') or [])}  "
              f"entry_id={(hit.get('citation') or {}).get('entry_id')}")
    return 0


def cmd_card(args: argparse.Namespace) -> int:
    app = make_app(args)
    topic = app.resolve_topic(args.topic)
    card = app.build_card(topic, args.query or "", max_bytes=args.max_bytes)
    if args.json:
        print_json(card)
    else:
        from relaynote.service import RelayNote as _RelayNote

        markdown = _RelayNote(app.client).export_markdown(card)
        print(markdown)
    if args.out:
        destination = Path(args.out)
        destination.parent.mkdir(parents=True, exist_ok=True)
        from relaynote.service import RelayNote as _RelayNote2

        destination.write_text(
            _RelayNote2(app.client).export_markdown(card), encoding="utf-8"
        )
        print(f"[已写入 {destination}]", file=sys.stderr)
    return 0


def cmd_init(args: argparse.Namespace) -> int:
    app = make_app(args)
    seed_path = Path(args.data)
    if not seed_path.is_absolute():
        seed_path = ROOT.parent / seed_path
    payload = json.loads(seed_path.read_text(encoding="utf-8"))
    for topic in payload.get("topics", []):
        app.create_topic(str(topic["key"]), str(topic["title"]), str(topic.get("summary") or ""))
    results = import_records(app, payload.get("records", []), allow_duplicate=args.allow_duplicate)
    saved = [row for row in results if row["status"] == "saved"]
    skipped = [row for row in results if row["status"] != "saved"]
    for topic in payload.get("topics", []):
        print(f"课题 ready：{topic['key']}  ——  {topic['title']}")
    print(f"导入记录：写入 {len(saved)} 条，跳过 {len(skipped)} 条（疑似重复）")
    for row in skipped:
        print(f"  跳过 {row['topic']} · {row['seed_title']}（相似度 {row.get('similarity')}）")
    return 0


def cmd_demo(args: argparse.Namespace) -> int:
    """一键演示：真实跑一遍「接手 → 召回 → 生成卡片 → 拦住重复记录」。"""
    app = make_app(args)
    health = app.client.health()
    print(f"[1/5] PowerContext {health['base_url']} 存活={health['live']}")
    if not health["live"]:
        print("      Server 没起来，先执行：powercontext server run")
        return 2

    topics = app.list_topics()
    if not topics:
        print("      还没有课题，先执行：python app/cli.py init")
        return 2
    topic = topics[0]
    print(f"[2/5] 选中课题：{topic.key} —— {topic.title}")

    card = app.build_card(topic, args.query or "接手这个课题先做什么")
    stats = card["stats"]
    print(
        f"[3/5] 开工卡片：条目 {stats['total_entries']}，相关命中 {stats['matched_entries']}，"
        f"PreparedContext={card['prepared_context']['status']} "
        f"({card['prepared_context']['content_bytes']} 字节)，"
        f"总耗时 {stats['total_ms']} ms"
    )
    for kind, group in card["kinds"].items():
        if group["count"]:
            print(f"      {group['icon']} {group['label']}: {group['count']} 条")

    entries = app.client.list_entries(topic.scope_id)
    sample = next((entry for entry in entries if entry.get("text")), None)
    if sample is not None:
        title = str(sample["text"]).split("\n")[0]
        print(f"[4/5] 模拟新人重复记录同一结论：{title}")
        duplicate = app.add_record(topic, str(sample.get("kind") or "decision"), title)
        print(
            f"      → {duplicate['status']}，相似度 {duplicate.get('similarity')}，"
            f"写前检索 {duplicate.get('checked_against', 0)} 条，耗时 {duplicate.get('elapsed_ms')} ms"
        )

    markdown = RelayNote(app.client).export_markdown(card)
    out_dir = Path(args.out) if args.out else ROOT.parent / "evidence" / "runs"
    out_dir.mkdir(parents=True, exist_ok=True)
    out_file = out_dir / f"card-{topic.key.replace(':', '_')}.md"
    out_file.write_text(markdown, encoding="utf-8")
    print(f"[5/5] 卡片已导出：{out_file}")
    return 0


def cmd_web(args: argparse.Namespace) -> int:
    from relaynote.webapp import serve

    return serve(
        base_url=args.url,
        host=args.host,
        port=args.port,
        open_browser=args.open,
    )


# ---------- 参数 ----------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="relaynote",
        description="RelayNote：用 PowerContext 把课题上下文变成可接力的开工卡片",
    )
    parser.add_argument("--url", default=None, help="PowerContext Server 地址，默认取 POWERCONTEXT_URL")
    sub = parser.add_subparsers(dest="command", required=True)

    doctor = sub.add_parser("doctor", help="检查 Server 与课题状态")
    doctor.set_defaults(func=cmd_doctor)

    topics = sub.add_parser("topics", help="列出课题与各类型条目数")
    topics.add_argument("--json", action="store_true")
    topics.set_defaults(func=cmd_topics)

    add = sub.add_parser("add", help="新增一条记录（写前自动查重）")
    add.add_argument("--topic", required=True)
    add.add_argument("--kind", required=True, choices=sorted(KINDS))
    add.add_argument("--title", required=True)
    add.add_argument("--body", default="")
    add.add_argument("--source", default="", help="来源/理由，写进 Memory 的 reason 字段")
    add.add_argument("--allow-duplicate", action="store_true")
    add.add_argument("--json", action="store_true")
    add.set_defaults(func=cmd_add)

    search = sub.add_parser("search", help="在课题内做相似检索")
    search.add_argument("--topic", required=True)
    search.add_argument("query")
    search.add_argument("--limit", type=int, default=8)
    search.add_argument("--json", action="store_true")
    search.set_defaults(func=cmd_search)

    card = sub.add_parser("card", help="生成开工卡片")
    card.add_argument("--topic", required=True)
    card.add_argument("--query", default="")
    card.add_argument("--max-bytes", type=int, default=4000)
    card.add_argument("--json", action="store_true")
    card.add_argument("--out", default=None)
    card.set_defaults(func=cmd_card)

    init = sub.add_parser("init", help="导入初始化数据（幂等，可重复跑）")
    init.add_argument("--data", default=str(DEFAULT_SEED))
    init.add_argument("--allow-duplicate", action="store_true")
    init.set_defaults(func=cmd_init)

    demo = sub.add_parser("demo", help="一键跑通演示链路并落盘卡片")
    demo.add_argument("--query", default="接手这个课题先做什么")
    demo.add_argument("--out", default=None)
    demo.set_defaults(func=cmd_demo)

    web = sub.add_parser("web", help="启动本地 Web 界面（零依赖）")
    web.add_argument("--host", default="127.0.0.1")
    web.add_argument("--port", type=int, default=8020)
    web.add_argument("--open", action="store_true")
    web.set_defaults(func=cmd_web)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args) or 0)
    except PowerContextError as error:
        print(f"错误：{error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
