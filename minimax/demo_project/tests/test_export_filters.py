"""目标测试：覆盖 SPEC-EXPORT v2 收紧的四条约束（REQ-EXP-010/011/012/013）。

修改前这些测试**应当失败**（目标行为未实现），修改后**必须全部通过**。
测试集在修改前后保持一致：不许删断言、不许 skip、不许改预期值。
"""
from __future__ import annotations

from decimal import Decimal

from app.orders.export import COLUMNS, export_orders

CONTEXT = {
    "kind": "target",
    "module": "orders",
    "covers": ["REQ-EXP-010", "REQ-EXP-011", "REQ-EXP-012", "REQ-EXP-013"],
}


def test_status_multi_value_or(orders):
    """REQ-EXP-011：status 传列表时按 OR 语义筛选。"""
    text = export_orders(orders, status=["PAID", "SHIPPED"])
    ids = [line.split(",")[0] for line in text.splitlines()[1:]]
    assert ids == ["SO-1001", "SO-1002", "SO-1004", "SO-1005", "SO-1006"], (
        f"多值 status 应命中 5 条订单，实际 {ids}"
    )


def test_amount_min_is_inclusive(orders):
    """REQ-EXP-012：amount_min 用 Decimal 比较，且包含等于。"""
    text = export_orders(orders, amount_min=Decimal("120.00"))
    ids = [line.split(",")[0] for line in text.splitlines()[1:]]
    assert ids == ["SO-1001", "SO-1004"], f"金额下限 120.00 应命中 SO-1001 与 SO-1004，实际 {ids}"
    assert "SO-1001" in ids, "金额恰好等于下限的订单必须保留（含等于）"


def test_empty_result_still_has_header(orders):
    """REQ-EXP-010：结果为空也必须输出表头行。"""
    text = export_orders(orders, status=["NOT_A_STATUS"])
    lines = text.splitlines()
    assert lines, "空结果也必须输出表头行（REQ-EXP-010），当前输出为空字符串"
    assert lines[0] == ",".join(COLUMNS), f"表头应为 {','.join(COLUMNS)}，实际 {lines[0]!r}"
    assert len(lines) == 1, f"空结果只应有表头一行，实际 {len(lines)} 行"


def test_note_is_rfc4180_quoted(orders):
    """REQ-EXP-013：含逗号/双引号的字段按 RFC4180 加引号并翻倍内部引号。"""
    lines = export_orders(orders).splitlines()
    row_comma = next(line for line in lines if line.startswith("SO-1003,"))
    row_quote = next(line for line in lines if line.startswith("SO-1006,"))
    assert row_comma.endswith('"Room 12, Building 3"'), f"含逗号的字段应加引号：{row_comma!r}"
    assert row_quote.endswith('"客户要求""加急"""'), f"内部双引号应翻倍：{row_quote!r}"
