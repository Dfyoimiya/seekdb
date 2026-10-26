# demo_project · 订单服务（验证用业务工程）

> 这不是为了比赛临时造的壳子：它有 4 个模块、17 个测试、可运行的 CLI，并且**规格有 v1/v2 两代**，
> 用来演示"规格持续演进时，上下文模块能否给出当前有效的要求"。

## 能跑

```bash
cd demo_project
python -m app.cli export --status PAID --amount-min 100     # 导出 CSV
python -m app.cli report                                     # 按币种汇总
python -m pytest tests -q                                    # 17 个测试
```

> 修改前 `--amount-min` 与多值 `--status` 尚未实现（v1 代码），跑完 `scripts/reproduce.py` 后即可用。

## 模块

| 文件 | 职责 | 与本次任务的关系 |
| --- | --- | --- |
| `app/orders/models.py` | `Order` 数据类，金额用 `Decimal` | 被导出模块使用 |
| `app/orders/store.py` | JSON 种子加载 + 内存仓储 | 回归测试覆盖 |
| `app/orders/export.py` | **本次要改的文件**：导出 CSV/TSV | 目标测试覆盖 |
| `app/orders/report.py` | 按币种汇总 | **回归约束**：口径不得变化 |
| `app/cli.py` | 命令行 | 证明工程可运行 |

## 测试分层

| 文件 | 类型 | 期望 |
| --- | --- | --- |
| `tests/test_export_filters.py` | **目标测试**（`CONTEXT.kind = "target"`） | v2 规格新增行为：改前失败、改后通过 |
| `tests/test_export_baseline.py` | 回归（`baseline`） | 改前改后都通过 |
| `tests/test_report.py` | 回归（`baseline`） | 改前改后都通过 |
| `tests/test_store.py` | 回归 | 改前改后都通过 |

测试文件顶部的 `CONTEXT = {"kind": ..., "covers": [...]}` 是给上下文模块读的元数据：
它让"哪些测试验证哪条规格"成为**显式声明**，而不是靠文件名猜。

## 规格两代

| 目录 | 版本 | 关键差异 |
| --- | --- | --- |
| `specs_history/v1/` | v1（2026-09-10） | 单值 status；空结果不输出表头；note 原样输出；DEC-001 用 pandas |
| `specs/` | v2（2026-10-25） | 多值 status（REQ-EXP-011）；amount_min 含等于（012）；表头始终输出（010）；RFC4180（013）；DEC-002 纯标准库 |

`specs/` 是**当前有效版本**，`specs_history/` 只用于演示"规格更新并重新导入后输出变化"。
