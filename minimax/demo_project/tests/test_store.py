"""回归测试（仓储）：与导出改造无关，但必须在改造前后都通过。"""
from __future__ import annotations

from decimal import Decimal

from app.orders.store import InMemoryOrderStore, load_orders


def test_seed_has_six_orders():
    assert len(load_orders()) == 6


def test_get_by_id_returns_decimal_amount():
    store = InMemoryOrderStore()
    order = store.get("SO-1003")
    assert order is not None
    assert order.amount == Decimal("42.00")
    assert order.currency == "CNY"


def test_missing_id_returns_none():
    assert InMemoryOrderStore().get("SO-9999") is None


def test_by_status_filters():
    assert [order.id for order in InMemoryOrderStore().by_status("PAID")] == ["SO-1001", "SO-1004", "SO-1006"]
