"""pytest 根配置：把示例工程根目录放进 sys.path，使 `from app.orders... import` 可用。

评审在 demo_project/ 下执行 `python -m pytest tests -q` 即可，无需安装成包。
"""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from app.orders.store import load_orders  # noqa: E402


@pytest.fixture()
def orders():
    return load_orders()
