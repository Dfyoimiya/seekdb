"""订单汇总报表。

**回归约束**：本模块的统计口径（按币种分组、count/total/statuses）不得因导出功能演进而变化。
对应规格：SPEC-EXPORT v1/v2 中"不得改变 report 汇总语义"的兼容性要求。
"""
from __future__ import annotations

from collections import Counter
from decimal import Decimal
from typing import Iterable

from .models import Order


def summarize(orders: Iterable[Order]) -> dict[str, dict[str, object]]:
    """按币种汇总：{"CNY": {"count": 5, "total": Decimal("326.15"), "statuses": {...}}}。"""
    out: dict[str, dict[str, object]] = {}
    for order in orders:
        bucket = out.setdefault(
            order.currency,
            {"count": 0, "total": Decimal("0.00"), "statuses": Counter()},
        )
        bucket["count"] = int(bucket["count"]) + 1  # type: ignore[arg-type]
        bucket["total"] = Decimal(bucket["total"]) + order.amount  # type: ignore[arg-type]
        bucket["statuses"][order.status] += 1  # type: ignore[index]
    return out


def total_amount(orders: Iterable[Order], currency: str = "CNY") -> Decimal:
    return sum((order.amount for order in orders if order.currency == currency), Decimal("0.00"))
