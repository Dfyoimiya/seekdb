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
