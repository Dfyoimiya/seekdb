"""订单导出：把订单列表写成 CSV / TSV 文本。

规格依据：SPEC-EXPORT **v1**（REQ-EXP-001 / 002 / 003）。
v2 规格新增的四条约束（REQ-EXP-010/011/012/013）尚未实现，见文件末尾 TODO。
"""
from __future__ import annotations

from typing import Iterable

from .models import Order

COLUMNS: tuple[str, ...] = ("id", "created_at", "status", "amount", "currency", "note")


def export_orders(
    orders: Iterable[Order],
    fmt: str = "csv",
    status: str | None = None,
    amount_min: object | None = None,
) -> str:
    """导出订单。

    status: 单值筛选（REQ-EXP-002）。传列表时按"不等于任何值"处理——v2 才要求多值 OR。
    amount_min: 预留参数。v2 规格 REQ-EXP-012 要求"金额下限、含等于"，当前版本忽略。
    """
    if fmt not in {"csv", "tsv"}:
        raise ValueError(f"unsupported fmt: {fmt}")

    selected = [order for order in orders if status is None or order.status == status]
    if not selected:
        # v1 行为：空结果不输出任何内容（表头也不输出）。
        return ""

    if fmt == "tsv":
        lines = ["\t".join(COLUMNS)]
        lines.extend("\t".join(_values(order)) for order in selected)
        return "\n".join(lines) + "\n"

    lines = [",".join(COLUMNS)]
    lines.extend(",".join(_values(order)) for order in selected)
    return "\n".join(lines) + "\n"


def _values(order: Order) -> list[str]:
    return [
        order.id,
        order.created_at,
        order.status,
        f"{order.amount:.2f}",
        order.currency,
        order.note,
    ]


# TODO(v2): 待实现 REQ-EXP-010（表头始终输出）、REQ-EXP-011（status 多值 OR）、
#           REQ-EXP-012（amount_min 含等于）、REQ-EXP-013（RFC4180 转义）。
