"""订单存取：示例工程用 JSON 种子文件，保持"能运行、有测试、无外部依赖"。"""
from __future__ import annotations

import json
from pathlib import Path

from .models import Order

DEFAULT_SEED = Path(__file__).resolve().parents[2] / "data" / "orders.json"


def load_orders(path: str | Path | None = None) -> list[Order]:
    seed = Path(path) if path else DEFAULT_SEED
    raw = json.loads(seed.read_text(encoding="utf-8"))
    return [Order.from_dict(item) for item in raw["orders"]]


class InMemoryOrderStore:
    """最小仓储：按 id 取单、按状态过滤。真实项目里换成数据库实现即可。"""

    def __init__(self, orders: list[Order] | None = None) -> None:
        self._orders = list(orders) if orders is not None else load_orders()

    def all(self) -> list[Order]:
        return list(self._orders)

    def get(self, order_id: str) -> Order | None:
        return next((order for order in self._orders if order.id == order_id), None)

    def by_status(self, status: str) -> list[Order]:
        return [order for order in self._orders if order.status == status]

    def __len__(self) -> int:
        return len(self._orders)
