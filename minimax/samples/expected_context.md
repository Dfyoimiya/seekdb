# 预期上下文（可读版）

> 对应机器可核对版：`samples/expected_sources.json`。
> 官方口径：**"上下文输出按必要内容和来源核对，不要求措辞或排序完全一致"**，所以这里只列"必须出现什么"，不约束顺序与措辞。

## 命令

```bash
python -m sddctx context --task-file samples/task.md --task-id TASK-EXPORT-V2 \
       --json evidence/context_v2.json --md evidence/context_v2.md --no-progress
```

## 必须出现的有效规格（5 条，`specs.active`）

| 条目 id | 标题 | 为什么必须出现 |
| --- | --- | --- |
| `SPEC-EXPORT@2#REQ-EXP-010` | CSV 列顺序与表头 | 任务要"空结果也输出表头" |
| `SPEC-EXPORT@2#REQ-EXP-011` | 状态筛选支持多值 | 任务要"status 多值 OR" |
| `SPEC-EXPORT@2#REQ-EXP-012` | 金额下限筛选 | 任务要"amount_min 含等于" |
| `SPEC-EXPORT@2#REQ-EXP-013` | CSV 字段按 RFC4180 转义 | 任务要"备注含逗号/引号要转义" |
| `DECISIONS@2#DEC-002` | 导出只用标准库实现 | 决定实现方式：不得引入 pandas |

## 必须出现且标记为失效的条目（4 条，`specs.expired`）

| 条目 id | 状态 | 被谁取代 |
| --- | --- | --- |
| `SPEC-EXPORT@1#REQ-EXP-001` | superseded | `REQ-EXP-010`（空结果也要表头） |
| `SPEC-EXPORT@1#REQ-EXP-002` | superseded | `REQ-EXP-011`（多值 OR） |
| `SPEC-EXPORT@1#REQ-EXP-003` | superseded | `REQ-EXP-013`（原样输出 → RFC4180） |
| `DECISIONS@1#DEC-001` | superseded | `DEC-002`（pandas → 纯标准库） |

## 必须出现的目标测试（4 条，`tests.target`）

- `tests/test_export_filters.py::test_status_multi_value_or`
- `tests/test_export_filters.py::test_amount_min_is_inclusive`
- `tests/test_export_filters.py::test_empty_result_still_has_header`
- `tests/test_export_filters.py::test_note_is_rfc4180_quoted`

## 必须出现的回归测试（至少覆盖这些文件，`tests.regression`）

- `tests/test_export_baseline.py`（列顺序、单值筛选、TSV、两位小数、未知格式报错）
- `tests/test_report.py`（汇总口径不变）
- `tests/test_store.py`（仓储行为不变）

## 必须出现的代码来源（`code`）

- 主修改文件 `app/orders/export.py`（`code.primary_file`，含 `sha256` 与源码全文）
- 符号 `export_orders`（`code.files[].symbols[]`，带行号）

## 必须包含的任务进展（第 5 项，`progress`）

`state-save` 之后再次生成上下文时，`progress.record` 必须含：

- `done`：此前完成了上下文生成与补丁应用；
- `todo`：待办的测试复跑与归档；
- `verifications`：修改前的测试命令与退出码（`exit_code: 1`）。

## 自动核对

```bash
python scripts/check_sources.py --context evidence/context_v2.json
# [PASS] 所有必需来源均存在，且 sources[] 的 locator 全部指向真实文件/行号/测试函数。
```
