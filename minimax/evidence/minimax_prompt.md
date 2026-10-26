# sddctx → MiniMax 实际发送的 prompt（评审可核对：上下文是否进入模型）

- 生成时间：2026-10-26T23:58:40+08:00
- 任务 id：`TASK-EXPORT-V2`
- 规格来源：SPEC-EXPORT@2#REQ-EXP-013, SPEC-EXPORT@2#REQ-EXP-010, SPEC-EXPORT@2#REQ-EXP-012, SPEC-EXPORT@2#REQ-EXP-011, DECISIONS@2#DEC-002
- 代码来源：app/orders/export.py
- 目标测试：tests/test_export_filters.py::test_note_is_rfc4180_quoted, tests/test_export_filters.py::test_empty_result_still_has_header, tests/test_export_filters.py::test_amount_min_is_inclusive, tests/test_export_filters.py::test_status_multi_value_or

## system

```
你是资深 Python 工程师，在一个受规格约束的仓库里做**最小必要修改**。只依据提供的有效规格与目标测试改代码，不得复活已失效决策。输出必须是一个 ```diff 代码块（unified diff，a/ b/ 前缀），不要解释、不要改测试。
```

## user

```
# 任务
# 验证样例任务（对应 SPEC-EXPORT v2）
# 验证样例任务（对应 SPEC-EXPORT v2）

## 要改什么

`demo_project/app/orders/export.py` 的 `export_orders` 需要按 SPEC-EXPORT v2 收紧行为：

1. **REQ-EXP-011** `status` 参数同时接受单值与多值，多值按 OR 语义筛选；
2. **REQ-EXP-012** 新增 `amount_min` 金额下限筛选，含等于，用 `Decimal` 比较；
3. **REQ-EXP-010** 筛选结果为空时也要输出表头行；
4. **REQ-EXP-013** `note` 等字段含逗号 / 双引号 / 换行时按 RFC4180 转义（内部引号翻倍）。

## 哪些原有行为必须保持

- **列顺序**固定为 `id,created_at,status,amount,currency,note`，不得因加筛选而改变；
- **单值** `status` 筛选语义与 v1 一致；TSV 输出仍用制表符分隔；
- 金额输出保留两位小数；
- 未知 `fmt` 仍显式抛 `ValueError`；
- `app/orders/report.py` 的按币种汇总口径完全不变（CNY 5 单合计 326.15，USD 1 单合计 300.00）。

## 验收命令

```bash
# 目标测试：修改前应失败（退出码 1），修改后必须全绿（退出码 0）
python -m pytest tests/test_export_filters.py -q

# 回归测试：修改前后都必须全绿
python -m pytest tests/test_export_baseline.py tests/test_store.py tests/test_report.py -q
```

## 任务 id

`TASK-EXPORT-V2`（脚本里显式传入，保证"保存进展 → 重启读取"用的是同一条记录）

# 必须遵守的有效规格（来自规格库）
- [REQ-EXP-013]（SPEC-EXPORT@2#REQ-EXP-013，active）CSV 字段按 RFC4180 转义：字段值包含逗号、双引号或换行符时，必须用双引号包裹整个字段，字段内部的双引号必须翻倍（`"` → `""`）。
TSV 输出使用制表符分隔，不做引号包裹。v1 的"原样输出"行为（REQ-EXP-003）自 v2 起作废。
- [REQ-EXP-010]（SPEC-EXPORT@2#REQ-EXP-010，active）CSV 列顺序与表头：导出的 CSV 必须固定列顺序 `id,created_at,status,amount,currency,note`；**无论筛选结果是否为空，都必须输出表头行**。
v1 曾允许"空结果不输出表头"，v2 收紧为始终输出，以便下游管道稳定解析表结构。
- [REQ-EXP-012]（SPEC-EXPORT@2#REQ-EXP-012，active）金额下限筛选：导出接口必须支持 `amount_min` 参数表示金额下限：金额**大于或等于**下限的订单予以保留（含等于）。
比较必须使用 `Decimal`（或等价的精确十进制比较），不得用二进制浮点数比较，以避免 `0.1 + 0.2` 类误差。
- [REQ-EXP-011]（SPEC-EXPORT@2#REQ-EXP-011，active）状态筛选支持多值：导出接口的 `status` 参数必须同时接受单个字符串与字符串序列；传序列时按 **OR** 语义筛选（命中任一状态即保留），
传 `None` 或空值表示不按状态筛选。单值调用必须保持 v1 语义不变。
- [DEC-002]（DECISIONS@2#DEC-002，active）导出只用标准库实现：部署环境只保证 Python 3.11 标准库，不额外安装 pandas。因此导出的 CSV 转义必须自己按 RFC4180 实现
（见 REQ-EXP-013），并保持 `export.py` 无第三方依赖。取代 DEC-001。

# 已失效/被取代的决策（不要复活）
- [DEC-001]（superseded）用 pandas 实现导出：DECISIONS@2#DEC-002
- [REQ-EXP-001]（superseded）CSV 列顺序与表头：SPEC-EXPORT@2#REQ-EXP-010
- [REQ-EXP-002]（superseded）状态筛选：SPEC-EXPORT@2#REQ-EXP-011
- [REQ-EXP-003]（superseded）备注字段原样输出：SPEC-EXPORT@2#REQ-EXP-013

# 需要修改的文件
路径：app/orders/export.py

```python
"""订单导出：把订单列表写成 CSV / TSV 文本。

规格依据：SPEC-EXPORT **v1**（REQ-EXP-001 / 002 / 003）。
v2 规格新增的四条约束（REQ-EXP-010/011/012/013）尚未实现，见文件末尾 TODO。
"""
from __future__ import annotations

from typing import Iterable

from .models import Order

COLUMNS: tuple[str, ...] = ("id", "created_at", "status", "amount", "currency", "note")


def export_orders(
    orders: Iterable[Order],
    fmt: str = "csv",
    status: str | None = None,
    amount_min: object | None = None,
) -> str:
    """导出订单。

    status: 单值筛选（REQ-EXP-002）。传列表时按"不等于任何值"处理——v2 才要求多值 OR。
    amount_min: 预留参数。v2 规格 REQ-EXP-012 要求"金额下限、含等于"，当前版本忽略。
    """
    if fmt not in {"csv", "tsv"}:
        raise ValueError(f"unsupported fmt: {fmt}")

    selected = [order for order in orders if status is None or order.status == status]
    if not selected:
        # v1 行为：空结果不输出任何内容（表头也不输出）。
        return ""

    if fmt == "tsv":
        lines = ["\t".join(COLUMNS)]
        lines.extend("\t".join(_values(order)) for order in selected)
        return "\n".join(lines) + "\n"

    lines = [",".join(COLUMNS)]
    lines.extend(",".join(_values(order)) for order in selected)
    return "\n".join(lines) + "\n"


def _values(order: Order) -> list[str]:
    return [
        order.id,
        order.created_at,
        order.status,
        f"{order.amount:.2f}",
        order.currency,
        order.note,
    ]


# TODO(v2): 待实现 REQ-EXP-010（表头始终输出）、REQ-EXP-011（status 多值 OR）、
#           REQ-EXP-012（amount_min 含等于）、REQ-EXP-013（RFC4180 转义）。

```

# 目标测试与回归测试
- (target) tests/test_export_filters.py::test_note_is_rfc4180_quoted
- (target) tests/test_export_filters.py::test_empty_result_still_has_header
- (target) tests/test_export_filters.py::test_amount_min_is_inclusive
- (target) tests/test_export_filters.py::test_status_multi_value_or
- (regression) tests/test_export_baseline.py::test_amount_keeps_two_decimals
- (regression) tests/test_export_baseline.py::test_tsv_format_uses_tabs
- (regression) tests/test_export_baseline.py::test_header_column_order
- (regression) tests/test_export_baseline.py::test_single_status_filter
- (regression) tests/test_report.py::test_status_breakdown_unchanged
- (regression) tests/test_report.py::test_usd_bucket_unchanged
- (regression) tests/test_report.py::test_cny_bucket_unchanged
- (regression) tests/test_report.py::test_total_amount_helper

# 上次运行的任务进展（可能为空）
（无）

# 输出要求
只输出一个 ```diff 代码块，修改 `app/orders/export.py`，不要动测试文件。
```
