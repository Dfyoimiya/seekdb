"""示例工程 CLI：`python -m app.cli export --status PAID --amount-min 100`。

存在的意义：证明这是"能够运行、具有测试的业务工程"，而不只是一个测试夹具。
"""
from __future__ import annotations

import argparse
import sys

from .orders.export import export_orders
from .orders.report import summarize
from .orders.store import InMemoryOrderStore


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="orders", description="订单服务示例 CLI")
    sub = parser.add_subparsers(dest="command", required=True)

    p_export = sub.add_parser("export", help="导出订单 CSV/TSV")
    p_export.add_argument("--status", action="append", help="可重复，多值为 OR")
    p_export.add_argument("--amount-min", dest="amount_min", help="金额下限（含等于）")
    p_export.add_argument("--fmt", default="csv", choices=["csv", "tsv"])

    sub.add_parser("report", help="按币种汇总")

    args = parser.parse_args(argv)
    store = InMemoryOrderStore()

    if args.command == "export":
        sys.stdout.write(
            export_orders(store.all(), fmt=args.fmt, status=args.status, amount_min=args.amount_min)
        )
        return 0

    for currency, bucket in sorted(summarize(store.all()).items()):
        print(f"{currency}\tcount={bucket['count']}\ttotal={bucket['total']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
