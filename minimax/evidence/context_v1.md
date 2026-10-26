# 开发上下文 · # 验证样例任务（对应 SPEC-EXPORT v2）

- 生成时间：2026-10-26T23:58:37+08:00 ｜ 进程：pid=24564
- 数据库后端：`sqlite` ｜ 行数：{'spec_item': 4, 'code_symbol': 15, 'test_case': 17, 'task_state': 0, 'import_run': 1}
- 检索模式：sql_scalar + sql_like + lexical_tfidf + hashed_vector + module_boost
- 任务 id：`TASK-EXPORT-V2`

## 1. 本次任务适用的规格条目

- **[REQ-EXP-001] CSV 列顺序与表头** （`SPEC-EXPORT@1#REQ-EXP-001`，score=2.166855，来源 `specs_history/v1/SPEC-EXPORT.md:15`）
  - 导出的 CSV 固定列顺序 `id,created_at,status,amount,currency,note`；有结果时输出表头行， **结果为空时不输出任何内容（含表头）**——v2 将收紧该行为。
- **[REQ-EXP-003] 备注字段原样输出** （`SPEC-EXPORT@1#REQ-EXP-003`，score=0.892755，来源 `specs_history/v1/SPEC-EXPORT.md:34`）
  - `note` 字段按原值直接写入输出，不做额外转义（已知问题：含逗号或引号时会破坏 CSV 结构，v2 修正）。
- **[REQ-EXP-002] 状态筛选** （`SPEC-EXPORT@1#REQ-EXP-002`，score=0.733366，来源 `specs_history/v1/SPEC-EXPORT.md:25`）
  - 导出接口的 `status` 参数接受**单个**状态字符串，按其精确匹配筛选；不传表示不筛选。
- **[DEC-001] 用 pandas 实现导出** （`DECISIONS@1#DEC-001`，score=0.452818，来源 `specs_history/v1/DECISIONS.md:11`）
  - 计划用 `pandas.DataFrame.to_csv` 实现导出：列顺序与引号转义由 pandas 处理，开发成本最低。

## 2. 已失效 / 被取代的决策（不要复活）

- （本任务范围内无失效条目）

## 3. 需要修改的代码文件与符号

- 主修改文件：`app/orders/export.py`（符号检索得分最高，sha256=`e2f70490046f`，1800 bytes）
- `app/orders/export.py`（module=orders，score=5.16603）：`export_orders`@15、`_values`@44
- `app/orders/report.py`（module=orders，score=3.402129）：`summarize`@15、`total_amount`@29
- `app/orders/store.py`（module=orders，score=0.619345）：`by_status`@30、`InMemoryOrderStore`@18、`__init__`@21
- `app/orders/models.py`（module=orders，score=0.202438）：`Order`@10

## 4. 用于验证的测试

**目标测试（改前应失败、改后必须通过）**：0 条

**回归测试（改前改后都必须通过）**：8 条
- `tests/test_export_baseline.py::test_amount_keeps_two_decimals` — REQ-EXP-003：金额输出保留两位小数。
- `tests/test_export_baseline.py::test_tsv_format_uses_tabs` — 兼容性：TSV 输出仍用制表符分隔，且表头存在。
- `tests/test_export_baseline.py::test_header_column_order` — REQ-EXP-001：列顺序固定，不得因为加筛选而改变。
- `tests/test_export_baseline.py::test_single_status_filter` — REQ-EXP-002：单值 status 筛选语义不变。
- `tests/test_report.py::test_status_breakdown_unchanged` — 回归测试（汇总报表）：导出功能演进**不得**改变汇总口径。
- `tests/test_report.py::test_usd_bucket_unchanged` — 回归测试（汇总报表）：导出功能演进**不得**改变汇总口径。
- `tests/test_report.py::test_cny_bucket_unchanged` — 回归测试（汇总报表）：导出功能演进**不得**改变汇总口径。
- `tests/test_report.py::test_total_amount_helper` — 回归测试（汇总报表）：导出功能演进**不得**改变汇总口径。

## 5. 已完成 / 待办 / 已有验证结果

- （本次运行没有读回任务进展：空状态或 PowerContext 未命中）

## 6. 建议的下一步

- 用上下文调用 MiniMax 生成补丁：`python scripts/minimax_apply.py --llm minimax --apply`
- 应用补丁后复跑目标测试与回归测试，并记录命令/退出码/代码版本
- 保存本次任务进展：`python -m sddctx state-save --file samples/task_state.json`

## 7. 来源清单（可逐条核对）

| 类型 | 分组 | ref | 定位 | db_row_id |
| --- | --- | --- | --- | --- |
| spec | active | `spec:SPEC-EXPORT@1#REQ-EXP-001` | `specs_history/v1/SPEC-EXPORT.md:15` | `SPEC-EXPORT@1#REQ-EXP-001` |
| spec | active | `spec:SPEC-EXPORT@1#REQ-EXP-003` | `specs_history/v1/SPEC-EXPORT.md:34` | `SPEC-EXPORT@1#REQ-EXP-003` |
| spec | active | `spec:SPEC-EXPORT@1#REQ-EXP-002` | `specs_history/v1/SPEC-EXPORT.md:25` | `SPEC-EXPORT@1#REQ-EXP-002` |
| spec | active | `spec:DECISIONS@1#DEC-001` | `specs_history/v1/DECISIONS.md:11` | `DECISIONS@1#DEC-001` |
| code | primary | `code:app/orders/export.py` | `app/orders/export.py` | `` |
| code | symbol | `code:app/orders/export.py:15:export_orders` | `app/orders/export.py:15` | `app/orders/export.py:15:export_orders` |
| code | symbol | `code:app/orders/export.py:44:_values` | `app/orders/export.py:44` | `app/orders/export.py:44:_values` |
| code | symbol | `code:app/orders/report.py:15:summarize` | `app/orders/report.py:15` | `app/orders/report.py:15:summarize` |
| code | symbol | `code:app/orders/report.py:29:total_amount` | `app/orders/report.py:29` | `app/orders/report.py:29:total_amount` |
| code | symbol | `code:app/orders/store.py:30:by_status` | `app/orders/store.py:30` | `app/orders/store.py:30:by_status` |
| code | symbol | `code:app/orders/store.py:18:InMemoryOrderStore` | `app/orders/store.py:18` | `app/orders/store.py:18:InMemoryOrderStore` |
| code | symbol | `code:app/orders/store.py:21:__init__` | `app/orders/store.py:21` | `app/orders/store.py:21:__init__` |
| code | symbol | `code:app/orders/models.py:10:Order` | `app/orders/models.py:10` | `app/orders/models.py:10:Order` |
| test | regression | `test:tests/test_export_baseline.py::test_amount_keeps_two_decimals` | `tests/test_export_baseline.py:38` | `tests/test_export_baseline.py::test_amount_keeps_two_decimals` |
| test | regression | `test:tests/test_export_baseline.py::test_tsv_format_uses_tabs` | `tests/test_export_baseline.py:31` | `tests/test_export_baseline.py::test_tsv_format_uses_tabs` |
| test | regression | `test:tests/test_export_baseline.py::test_header_column_order` | `tests/test_export_baseline.py:18` | `tests/test_export_baseline.py::test_header_column_order` |
| test | regression | `test:tests/test_export_baseline.py::test_single_status_filter` | `tests/test_export_baseline.py:24` | `tests/test_export_baseline.py::test_single_status_filter` |
| test | regression | `test:tests/test_report.py::test_status_breakdown_unchanged` | `tests/test_report.py:28` | `tests/test_report.py::test_status_breakdown_unchanged` |
| test | regression | `test:tests/test_report.py::test_usd_bucket_unchanged` | `tests/test_report.py:22` | `tests/test_report.py::test_usd_bucket_unchanged` |
| test | regression | `test:tests/test_report.py::test_cny_bucket_unchanged` | `tests/test_report.py:16` | `tests/test_report.py::test_cny_bucket_unchanged` |
| test | regression | `test:tests/test_report.py::test_total_amount_helper` | `tests/test_report.py:35` | `tests/test_report.py::test_total_amount_helper` |
| db | query_log | `db:sqlite` | `evidence/db_query_log.jsonl` | `` |
