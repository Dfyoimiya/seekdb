"""回归测试（汇总报表）：导出功能演进**不得**改变汇总口径。"""
from __future__ import annotations

from decimal import Decimal

from app.orders.report import summarize, total_amount
from app.orders.store import load_orders

CONTEXT = {
    "kind": "baseline",
    "module": "orders",
    "covers": ["REQ-EXP-001"],
}


def test_cny_bucket_unchanged():
    result = summarize(load_orders())
    assert result["CNY"]["count"] == 5
    assert result["CNY"]["total"] == Decimal("326.15")


def test_usd_bucket_unchanged():
    result = summarize(load_orders())
    assert result["USD"]["count"] == 1
    assert result["USD"]["total"] == Decimal("300.00")


def test_status_breakdown_unchanged():
    statuses = summarize(load_orders())["CNY"]["statuses"]
    assert statuses["PAID"] == 2
    assert statuses["SHIPPED"] == 2
    assert statuses["CANCELLED"] == 1


def test_total_amount_helper():
    assert total_amount(load_orders(), "CNY") == Decimal("326.15")
