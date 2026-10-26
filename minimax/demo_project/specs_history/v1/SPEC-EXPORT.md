---
spec: SPEC-EXPORT
version: 1
status: active
module: orders
updated: 2026-09-10
owner: orders-team
---

# SPEC-EXP · 订单导出规格 v1

> 历史版本快照（2026-09-10）。用于演示"规格更新并重新导入后，上下文输出必须变化"。
> 当前有效版本是 `demo_project/specs/SPEC-EXPORT.md`（v2）。

## REQ-EXP-001 CSV 列顺序与表头
- status: active
- module: orders
- tags: csv, header, columns, 表头, 列顺序, 导出, 订单
- covers: app/orders/export.py
- updated: 2026-09-10

导出的 CSV 固定列顺序 `id,created_at,status,amount,currency,note`；有结果时输出表头行，
**结果为空时不输出任何内容（含表头）**——v2 将收紧该行为。

## REQ-EXP-002 状态筛选
- status: active
- module: orders
- tags: status, 状态, 筛选, 导出
- covers: app/orders/export.py
- updated: 2026-09-10

导出接口的 `status` 参数接受**单个**状态字符串，按其精确匹配筛选；不传表示不筛选。

## REQ-EXP-003 备注字段原样输出
- status: active
- module: orders
- tags: note, 备注, 输出, csv, 导出
- covers: app/orders/export.py
- updated: 2026-09-10

`note` 字段按原值直接写入输出，不做额外转义（已知问题：含逗号或引号时会破坏 CSV 结构，v2 修正）。
