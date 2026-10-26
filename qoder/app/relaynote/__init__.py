"""RelayNote：把课题上下文变成可接力的开工卡片。"""

from __future__ import annotations

from .pc import PowerContextClient, PowerContextError
from .service import KINDS, RelayNote, Topic, import_records, similarity

__all__ = [
    "KINDS",
    "PowerContextClient",
    "PowerContextError",
    "RelayNote",
    "Topic",
    "import_records",
    "similarity",
]

__version__ = "0.1.0"
