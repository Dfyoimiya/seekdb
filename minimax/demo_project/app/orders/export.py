"""订单导出：按规格 SPEC-EXPORT v2 生成 CSV / TSV。

规格依据：REQ-EXP-010（列顺序固定 + 表头始终输出）、REQ-EXP-011（status 单值或列表）、
REQ-EXP-012（amount_min 下限，含等于）、REQ-EXP-013（RFC4180 字段转义）。
实现依据 DEC-002：不引入 pandas，纯标准库（取代 DEC-001）。
"""
from __future__ import annotations

from decimal import Decimal
from typing import Iterable, Sequence

from .models import Order

COLUMNS: tuple[str, ...] = ("id", "created_at", "status", "amount", "currency", "note")


def normalize_statuses(status: str | Sequence[str] | None) -> list[str]:
    """REQ-EXP-011：None/空 -> []；单值 -> [值]；多值 -> 原样列表（OR 语义）。"""
    if status is None:
        return []
    if isinstance(status, str):
        return [status] if status.strip() else []
    return [str(item) for item in status if str(item).strip()]


def csv_field(value: object) -> str:
    """REQ-EXP-013：含逗号/引号/换行的字段加引号，内部引号翻倍。"""
    text = "" if value is None else str(value)
    if any(ch in text for ch in (",", '"', "\n", "\r")):
        return '"' + text.replace('"', '""') + '"'
    return text


def row_values(order: Order) -> list[str]:
    return [
        order.id,
        order.created_at,
        order.status,
        f"{order.amount:.2f}",
        order.currency,
        order.note,
    ]


def matches(order: Order, statuses: Sequence[str], amount_min: Decimal | None) -> bool:
    if statuses and order.status not in statuses:
        return False
    if amount_min is not None and order.amount < amount_min:
        return False
    return True


def export_orders(
    orders: Iterable[Order],
    fmt: str = "csv",
    status: str | Sequence[str] | None = None,
    amount_min: Decimal | str | float | None = None,
) -> str:
    """导出订单为 CSV/TSV 文本。

    - 列顺序固定 id,created_at,status,amount,currency,note，表头**始终**输出（REQ-EXP-010）
    - status 支持单值或列表，多值 OR（REQ-EXP-011）
    - amount_min 金额下限，Decimal 比较，含等于（REQ-EXP-012）
    - CSV 按 RFC4180 转义（REQ-EXP-013）；TSV 用制表符分隔，不做引号包裹
    """
    statuses = normalize_statuses(status)
    threshold = None if amount_min is None else Decimal(str(amount_min))
    selected = [order for order in orders if matches(order, statuses, threshold)]

    if fmt == "tsv":
        lines = ["\t".join(COLUMNS)]
        lines.extend("\t".join(row_values(order)) for order in selected)
        return "\n".join(lines) + "\n"

    if fmt != "csv":
        raise ValueError(f"unsupported fmt: {fmt}")

    lines = [",".join(COLUMNS)]
    lines.extend(",".join(csv_field(value) for value in row_values(order)) for order in selected)
    return "\n".join(lines) + "\n"
