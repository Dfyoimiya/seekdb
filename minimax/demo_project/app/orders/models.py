"""订单领域模型。金额一律用 `Decimal`，避免浮点误差（见 SPEC-EXPORT REQ-EXP-012）。"""
from __future__ import annotations

from dataclasses import dataclass
from decimal import Decimal
from typing import Any


@dataclass(frozen=True)
class Order:
    id: str
    created_at: str
    status: str
    amount: Decimal
    currency: str
    note: str = ""

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> "Order":
        return cls(
            id=str(data["id"]),
            created_at=str(data["created_at"]),
            status=str(data["status"]),
            amount=Decimal(str(data["amount"])),
            currency=str(data["currency"]),
            note=str(data.get("note", "")),
        )

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "created_at": self.created_at,
            "status": self.status,
            "amount": str(self.amount),
            "currency": self.currency,
            "note": self.note,
        }
