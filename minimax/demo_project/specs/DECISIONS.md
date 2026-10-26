---
spec: DECISIONS
version: 2
status: active
module: orders
updated: 2026-10-25
---

# DECISIONS · 订单导出实现决策

决策条目记录"当时为什么这么做"。**被取代的决策仍然保留**，但状态标为 `superseded`，
上下文模块必须把它标成"已失效"，不得据其指导新代码。

## DEC-001 用 pandas 实现导出
- status: superseded
- module: orders
- tags: pandas, csv, 实现, 依赖, 导出
- updated: 2026-09-10

最初计划用 `pandas.DataFrame.to_csv` 实现导出：列顺序与引号转义由 pandas 处理，开发成本最低。
（2026-10-25 被 DEC-002 取代）

## DEC-002 导出只用标准库实现
- status: active
- module: orders
- tags: stdlib, 标准库, csv, rfc4180, 实现, 依赖, 导出
- supersedes: DEC-001
- updated: 2026-10-25

部署环境只保证 Python 3.11 标准库，不额外安装 pandas。因此导出的 CSV 转义必须自己按 RFC4180 实现
（见 REQ-EXP-013），并保持 `export.py` 无第三方依赖。取代 DEC-001。
