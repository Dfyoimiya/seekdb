---
spec: SPEC-EXPORT
version: 2
status: active
module: orders
updated: 2026-10-25
owner: orders-team
supersedes: SPEC-EXPORT@1
---

# SPEC-EXP · 订单导出规格 v2

本规格约束 `app/orders/export.py` 的对外行为。

v2 在 v1 基础上**收紧**了四条约束：REQ-EXP-010 取代 REQ-EXP-001，REQ-EXP-011 取代 REQ-EXP-002，
REQ-EXP-013 取代 REQ-EXP-003，并新增 REQ-EXP-012。实现方式见 DECISIONS 的 DEC-002（已取代 DEC-001）。

## REQ-EXP-010 CSV 列顺序与表头
- status: active
- module: orders
- tags: csv, header, columns, 表头, 列顺序, 导出, 订单
- covers: app/orders/export.py
- supersedes: REQ-EXP-001
- updated: 2026-10-25

导出的 CSV 必须固定列顺序 `id,created_at,status,amount,currency,note`；**无论筛选结果是否为空，都必须输出表头行**。
v1 曾允许"空结果不输出表头"，v2 收紧为始终输出，以便下游管道稳定解析表结构。

## REQ-EXP-011 状态筛选支持多值
- status: active
- module: orders
- tags: status, 状态, 筛选, 多值, or, 导出
- covers: app/orders/export.py
- supersedes: REQ-EXP-002
- updated: 2026-10-25

导出接口的 `status` 参数必须同时接受单个字符串与字符串序列；传序列时按 **OR** 语义筛选（命中任一状态即保留），
传 `None` 或空值表示不按状态筛选。单值调用必须保持 v1 语义不变。

## REQ-EXP-012 金额下限筛选
- status: active
- module: orders
- tags: amount, amount_min, 金额, 下限, 筛选, decimal, 含等于
- covers: app/orders/export.py
- updated: 2026-10-25

导出接口必须支持 `amount_min` 参数表示金额下限：金额**大于或等于**下限的订单予以保留（含等于）。
比较必须使用 `Decimal`（或等价的精确十进制比较），不得用二进制浮点数比较，以避免 `0.1 + 0.2` 类误差。

## REQ-EXP-013 CSV 字段按 RFC4180 转义
- status: active
- module: orders
- tags: csv, rfc4180, 转义, 引号, 逗号, note, 导出
- covers: app/orders/export.py
- supersedes: REQ-EXP-003
- updated: 2026-10-25

字段值包含逗号、双引号或换行符时，必须用双引号包裹整个字段，字段内部的双引号必须翻倍（`"` → `""`）。
TSV 输出使用制表符分隔，不做引号包裹。v1 的"原样输出"行为（REQ-EXP-003）自 v2 起作废。
