"""一次性的接口探针：验证 PowerContext 1.2.0 的真实响应结构。

开发期用来核对字段（例如 /v1/context/prepare 在 1.2.0 上会拒绝额外字段），
评审也可以跑一遍，确认 Server 的六个接口都通。

用法：
  python scripts/probe_api.py
  POWERCONTEXT_URL=http://127.0.0.1:8000 python scripts/probe_api.py
"""

from __future__ import annotations

import json
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "app"))

from relaynote.pc import PowerContextClient  # noqa: E402


def dump(label: str, value: object) -> None:
    print(f"----- {label} -----")
    print(json.dumps(value, ensure_ascii=False, indent=2)[:2500])


def main() -> None:
    client = PowerContextClient(os.environ.get("POWERCONTEXT_URL", "http://127.0.0.1:8010"))
    dump("health", client.health())

    scope_id = client.create_scope(
        "探针课题",
        "开发期验证 PowerContext 接口结构",
        "probe-scope-2026-10-26",
    )
    dump("create_scope", {"scope_id": scope_id})

    dump("list_scopes", client.list_scopes()[:2])
    dump("get_scope", client.get_scope(scope_id))

    dump(
        "remember",
        client.remember(
            scope_id,
            "decision",
            "混合检索必须同时保留向量分数与全文分数，否则跨语言查询会漏召回。",
            "来源：2026-10-26 内部实验记录 §3",
        ),
    )
    dump(
        "remember2",
        client.remember(
            scope_id,
            "deadend",
            "不要用纯向量检索做中文术语对齐，实测专有名词召回率下降明显。",
            "来源：内部实验 2026-10-25",
        ),
    )

    dump("search", client.search(scope_id, "中文 专有名词 检索", limit=5))
    dump("list_entries", client.list_entries(scope_id))
    dump("prepare_context", client.prepare_context(scope_id, "混合检索 打分", max_bytes=2000))
    dump(
        "add_source",
        client.add_source(
            scope_id,
            "probe-note-001",
            "原始材料：2026-10-26 的实验记录，记录了向量与全文分数融合的三次对比。",
            {"origin": "probe"},
        ),
    )


if __name__ == "__main__":
    main()
