"""回归测试（导出兼容性）：这些行为在规格演进前后都**必须保持不变**。

修改前必须通过，修改后仍必须通过。用于证明"改对了目标，也没改坏原有行为"。
"""
from __future__ import annotations

import pytest

from app.orders.export import export_orders

CONTEXT = {
    "kind": "baseline",
    "module": "orders",
    "covers": ["REQ-EXP-001", "REQ-EXP-002"],
}


def test_header_column_order(orders):
    """REQ-EXP-001：列顺序固定，不得因为加筛选而改变。"""
    lines = export_orders(orders).splitlines()
    assert lines[0] == "id,created_at,status,amount,currency,note"


def test_single_status_filter(orders):
    """REQ-EXP-002：单值 status 筛选语义不变。"""
    lines = export_orders(orders, status="PAID").splitlines()
    ids = [line.split(",")[0] for line in lines[1:]]
    assert ids == ["SO-1001", "SO-1004", "SO-1006"]


def test_tsv_format_uses_tabs(orders):
    """兼容性：TSV 输出仍用制表符分隔，且表头存在。"""
    lines = export_orders(orders, fmt="tsv").splitlines()
    assert lines[0] == "id\tcreated_at\tstatus\tamount\tcurrency\tnote"
    assert lines[1].startswith("SO-1001\t")


def test_amount_keeps_two_decimals(orders):
    """REQ-EXP-003：金额输出保留两位小数。"""
    line = next(line for line in export_orders(orders).splitlines() if line.startswith("SO-1001,"))
    assert ",120.00," in line


def test_unknown_fmt_raises(orders):
    """兼容性：未知格式必须显式报错，不得静默输出。"""
    with pytest.raises(ValueError):
        export_orders(orders, fmt="xml")
