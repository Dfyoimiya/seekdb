---
spec: DECISIONS
version: 1
status: active
module: orders
updated: 2026-09-10
---

# DECISIONS · 订单导出实现决策（v1 快照）

## DEC-001 用 pandas 实现导出
- status: active
- module: orders
- tags: pandas, csv, 实现, 依赖, 导出
- updated: 2026-09-10

计划用 `pandas.DataFrame.to_csv` 实现导出：列顺序与引号转义由 pandas 处理，开发成本最低。
