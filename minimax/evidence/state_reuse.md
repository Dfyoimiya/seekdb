# 开发上下文 · # 验证样例任务（对应 SPEC-EXPORT v2）

- 生成时间：2026-10-26T23:58:43+08:00 ｜ 进程：pid=46980
- 数据库后端：`sqlite` ｜ 行数：{'spec_item': 10, 'code_symbol': 20, 'test_case': 17, 'task_state': 1, 'import_run': 3}
- 检索模式：sql_scalar + sql_like + lexical_tfidf + hashed_vector + module_boost
- 任务 id：`TASK-EXPORT-V2`

## 1. 本次任务适用的规格条目

- **[REQ-EXP-013] CSV 字段按 RFC4180 转义** （`SPEC-EXPORT@2#REQ-EXP-013`，score=2.708548，来源 `specs/SPEC-EXPORT.md:50`）
  - 字段值包含逗号、双引号或换行符时，必须用双引号包裹整个字段，字段内部的双引号必须翻倍（`"` → `""`）。 TSV 输出使用制表符分隔，不做引号包裹。v1 的"原样输出"行为（REQ-EXP-003）自 v2 起作废。
- **[REQ-EXP-010] CSV 列顺序与表头** （`SPEC-EXPORT@2#REQ-EXP-010`，score=2.411759，来源 `specs/SPEC-EXPORT.md:18`）
  - 导出的 CSV 必须固定列顺序 `id,created_at,status,amount,currency,note`；**无论筛选结果是否为空，都必须输出表头行**。 v1 曾允许"空结果不输出表头"，v2 收紧为始终输出，以便下游管道稳定解析表结构。
- **[REQ-EXP-012] 金额下限筛选** （`SPEC-EXPORT@2#REQ-EXP-012`，score=2.101223，来源 `specs/SPEC-EXPORT.md:40`）
  - 导出接口必须支持 `amount_min` 参数表示金额下限：金额**大于或等于**下限的订单予以保留（含等于）。 比较必须使用 `Decimal`（或等价的精确十进制比较），不得用二进制浮点数比较，以避免 `0.1 + 0.2` 类误差。
- **[REQ-EXP-011] 状态筛选支持多值** （`SPEC-EXPORT@2#REQ-EXP-011`，score=1.746209，来源 `specs/SPEC-EXPORT.md:29`）
  - 导出接口的 `status` 参数必须同时接受单个字符串与字符串序列；传序列时按 **OR** 语义筛选（命中任一状态即保留）， 传 `None` 或空值表示不按状态筛选。单值调用必须保持 v1 语义不变。
- **[DEC-002] 导出只用标准库实现** （`DECISIONS@2#DEC-002`，score=1.058159，来源 `specs/DECISIONS.md:23`）
  - 部署环境只保证 Python 3.11 标准库，不额外安装 pandas。因此导出的 CSV 转义必须自己按 RFC4180 实现 （见 REQ-EXP-013），并保持 `export.py` 无第三方依赖。取代 DEC-001。

## 2. 已失效 / 被取代的决策（不要复活）

- ~~[DEC-001] 用 pandas 实现导出~~ → status=`superseded`，由 `DECISIONS@2#DEC-002` 取代（来源 `specs_history/v1/DECISIONS.md:11`）
- ~~[REQ-EXP-001] CSV 列顺序与表头~~ → status=`superseded`，由 `SPEC-EXPORT@2#REQ-EXP-010` 取代（来源 `specs_history/v1/SPEC-EXPORT.md:15`）
- ~~[REQ-EXP-002] 状态筛选~~ → status=`superseded`，由 `SPEC-EXPORT@2#REQ-EXP-011` 取代（来源 `specs_history/v1/SPEC-EXPORT.md:25`）
- ~~[REQ-EXP-003] 备注字段原样输出~~ → status=`superseded`，由 `SPEC-EXPORT@2#REQ-EXP-013` 取代（来源 `specs_history/v1/SPEC-EXPORT.md:34`）

## 3. 需要修改的代码文件与符号

- 主修改文件：`app/orders/export.py`（符号检索得分最高，sha256=`4caa72490da4`，2871 bytes）
- `app/orders/export.py`（module=orders，score=7.917556）：`export_orders`@53、`export_orders`@15、`csv_field`@26、`normalize_statuses`@17、`matches`@45
- `app/orders/report.py`（module=orders，score=3.6946）：`summarize`@15、`total_amount`@29
- `app/orders/store.py`（module=orders，score=0.536394）：`by_status`@30

## 4. 用于验证的测试

**目标测试（改前应失败、改后必须通过）**：4 条
- `tests/test_export_filters.py::test_note_is_rfc4180_quoted` — REQ-EXP-013：含逗号/双引号的字段按 RFC4180 加引号并翻倍内部引号。
- `tests/test_export_filters.py::test_empty_result_still_has_header` — REQ-EXP-010：结果为空也必须输出表头行。
- `tests/test_export_filters.py::test_amount_min_is_inclusive` — REQ-EXP-012：amount_min 用 Decimal 比较，且包含等于。
- `tests/test_export_filters.py::test_status_multi_value_or` — REQ-EXP-011：status 传列表时按 OR 语义筛选。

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

- 读取自 PowerContext：`taskstate:TASK-EXPORT-V2:e66470c61674`
- **已完成**：导入 SPEC-EXPORT v2 规格（REQ-EXP-010/011/012/013）与代码/测试索引；生成 v2 开发上下文，命中 4 条有效约束与 4 个目标测试；用上下文调用 LLM 生成补丁并应用到 app/orders/export.py
- **待办**：复跑目标测试与回归测试并记录命令/退出码/代码版本；把 diff 与测试日志归档到 diff/ 与 evidence/
- **已有验证结果**：
  - `python -m pytest tests/test_export_filters.py -q` → exit_code=1 （修改前：4 个目标测试因目标行为未实现而失败（预期），evidence/test_before.log）

## 6. 建议的下一步

- 在修改前运行目标测试确认失败：`python -m pytest tests/test_export_filters.py::test_note_is_rfc4180_quoted tests/test_export_filters.py::test_empty_result_still_has_header tests/test_export_filters.py::test_amount_min_is_inclusive tests/test_export_filters.py::test_status_multi_value_or -q`（预期退出码 1）
- 用上下文调用 MiniMax 生成补丁：`python scripts/minimax_apply.py --llm minimax --apply`
- 应用补丁后复跑目标测试与回归测试，并记录命令/退出码/代码版本
- （上次遗留）复跑目标测试与回归测试并记录命令/退出码/代码版本
- （上次遗留）把 diff 与测试日志归档到 diff/ 与 evidence/

## 7. 来源清单（可逐条核对）

| 类型 | 分组 | ref | 定位 | db_row_id |
| --- | --- | --- | --- | --- |
| spec | active | `spec:SPEC-EXPORT@2#REQ-EXP-013` | `specs/SPEC-EXPORT.md:50` | `SPEC-EXPORT@2#REQ-EXP-013` |
| spec | active | `spec:SPEC-EXPORT@2#REQ-EXP-010` | `specs/SPEC-EXPORT.md:18` | `SPEC-EXPORT@2#REQ-EXP-010` |
| spec | active | `spec:SPEC-EXPORT@2#REQ-EXP-012` | `specs/SPEC-EXPORT.md:40` | `SPEC-EXPORT@2#REQ-EXP-012` |
| spec | active | `spec:SPEC-EXPORT@2#REQ-EXP-011` | `specs/SPEC-EXPORT.md:29` | `SPEC-EXPORT@2#REQ-EXP-011` |
| spec | active | `spec:DECISIONS@2#DEC-002` | `specs/DECISIONS.md:23` | `DECISIONS@2#DEC-002` |
| spec | expired | `spec:DECISIONS@1#DEC-001` | `specs_history/v1/DECISIONS.md:11` | `DECISIONS@1#DEC-001` |
| spec | expired | `spec:SPEC-EXPORT@1#REQ-EXP-001` | `specs_history/v1/SPEC-EXPORT.md:15` | `SPEC-EXPORT@1#REQ-EXP-001` |
| spec | expired | `spec:SPEC-EXPORT@1#REQ-EXP-002` | `specs_history/v1/SPEC-EXPORT.md:25` | `SPEC-EXPORT@1#REQ-EXP-002` |
| spec | expired | `spec:SPEC-EXPORT@1#REQ-EXP-003` | `specs_history/v1/SPEC-EXPORT.md:34` | `SPEC-EXPORT@1#REQ-EXP-003` |
| code | primary | `code:app/orders/export.py` | `app/orders/export.py` | `` |
| code | symbol | `code:app/orders/export.py:53:export_orders` | `app/orders/export.py:53` | `app/orders/export.py:53:export_orders` |
| code | symbol | `code:app/orders/export.py:15:export_orders` | `app/orders/export.py:15` | `app/orders/export.py:15:export_orders` |
| code | symbol | `code:app/orders/export.py:26:csv_field` | `app/orders/export.py:26` | `app/orders/export.py:26:csv_field` |
| code | symbol | `code:app/orders/export.py:17:normalize_statuses` | `app/orders/export.py:17` | `app/orders/export.py:17:normalize_statuses` |
| code | symbol | `code:app/orders/export.py:45:matches` | `app/orders/export.py:45` | `app/orders/export.py:45:matches` |
| code | symbol | `code:app/orders/report.py:15:summarize` | `app/orders/report.py:15` | `app/orders/report.py:15:summarize` |
| code | symbol | `code:app/orders/report.py:29:total_amount` | `app/orders/report.py:29` | `app/orders/report.py:29:total_amount` |
| code | symbol | `code:app/orders/store.py:30:by_status` | `app/orders/store.py:30` | `app/orders/store.py:30:by_status` |
| test | target | `test:tests/test_export_filters.py::test_note_is_rfc4180_quoted` | `tests/test_export_filters.py:45` | `tests/test_export_filters.py::test_note_is_rfc4180_quoted` |
| test | target | `test:tests/test_export_filters.py::test_empty_result_still_has_header` | `tests/test_export_filters.py:36` | `tests/test_export_filters.py::test_empty_result_still_has_header` |
| test | target | `test:tests/test_export_filters.py::test_amount_min_is_inclusive` | `tests/test_export_filters.py:28` | `tests/test_export_filters.py::test_amount_min_is_inclusive` |
| test | target | `test:tests/test_export_filters.py::test_status_multi_value_or` | `tests/test_export_filters.py:19` | `tests/test_export_filters.py::test_status_multi_value_or` |
| test | regression | `test:tests/test_export_baseline.py::test_amount_keeps_two_decimals` | `tests/test_export_baseline.py:38` | `tests/test_export_baseline.py::test_amount_keeps_two_decimals` |
| test | regression | `test:tests/test_export_baseline.py::test_tsv_format_uses_tabs` | `tests/test_export_baseline.py:31` | `tests/test_export_baseline.py::test_tsv_format_uses_tabs` |
| test | regression | `test:tests/test_export_baseline.py::test_header_column_order` | `tests/test_export_baseline.py:18` | `tests/test_export_baseline.py::test_header_column_order` |
| test | regression | `test:tests/test_export_baseline.py::test_single_status_filter` | `tests/test_export_baseline.py:24` | `tests/test_export_baseline.py::test_single_status_filter` |
| test | regression | `test:tests/test_report.py::test_status_breakdown_unchanged` | `tests/test_report.py:28` | `tests/test_report.py::test_status_breakdown_unchanged` |
| test | regression | `test:tests/test_report.py::test_usd_bucket_unchanged` | `tests/test_report.py:22` | `tests/test_report.py::test_usd_bucket_unchanged` |
| test | regression | `test:tests/test_report.py::test_cny_bucket_unchanged` | `tests/test_report.py:16` | `tests/test_report.py::test_cny_bucket_unchanged` |
| test | regression | `test:tests/test_report.py::test_total_amount_helper` | `tests/test_report.py:35` | `tests/test_report.py::test_total_amount_helper` |
| powercontext | progress | `taskstate:TASK-EXPORT-V2:e66470c61674` | `powercontext` | `` |
| db | query_log | `db:sqlite` | `evidence/db_query_log.jsonl` | `` |
