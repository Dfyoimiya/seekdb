# TECH.md · 一页技术说明

> 600077「规有所依」SDD 上下文管理系统 ｜ 参赛作品技术摘要
> 详细运行步骤见 [`README.md`](README.md)，六项验收对照见 [`验收对照表.md`](验收对照表.md)。

## 1. 模块结构（一张图）

```
                    ┌───────────────────────────── python -m sddctx（CLI 唯一入口）─────────────────────────────┐
                    │  init                    context                      state-save / state-show      patch   │
                    └────┬─────────────────────────┬───────────────────────────────┬───────────────────────┬────────┘
                         │                         │                               │                       │
                 ┌───────▼────────┐        ┌───────▼────────┐              ┌───────▼────────┐      ┌───────▼───────┐
                 │ core.py        │        │ context.py     │              │ progress 状态   │      │ llm.py        │
                 │ 规格解析        │        │ 上下文组装      │              │ (db + PowerCtx)│      │ MiniMax / mock│
                 │ ast 代码索引    │        │ 排序融合 + 来源  │              └───────┬────────┘      │ unified diff  │
                 │ 哈希向量        │        └───────┬────────┘                      │               └───────┬───────┘
                 └───────┬────────┘                │                               │                       │
                         │                 ┌───────▼────────┐              ┌───────▼────────┐              │
                         └────────────────►│ db.py          │◄─────────────│ powercontext.py│              │
                                           │ sqlite / seekdb│              │ http / local   │              │
                                           │ + 查询日志      │              └───────┬────────┘              │
                                           └────────────────┘                      │                       │
                                                                          PowerContext Server        MiniMax 开放平台
```

**数据模型（4 张主表，两张 DDL 等价）**

| 表 | 关键列 | 作用 |
| --- | --- | --- |
| `spec_item` | `id`(=`SPEC-EXPORT@2#REQ-EXP-012`)、`status`、`module`、`supersedes`、`source_path`+`source_line` | 规格/决策条目，**版本与状态一等公民** |
| `code_symbol` | `id`(=`file:line:symbol`)、`file`、`symbol`、`kind`、`module` | 代码符号索引（`ast` 解析） |
| `test_case` | `id`(=`file::test_name`)、`kind`(target/baseline)、`covers`、`module` | 测试用例，nodeid 可直接复跑 |
| `task_state` | `task_id`、`revision`、`record`(JSON) | 任务进展，写入即带 revision |
| `import_run` | `run_id`、`spec_dir`、计数 | 每次导入留痕（上下文里记录"本次用的是哪次导入"） |

## 2. 上下文选择方式（题面的核心）

**输入**：任务描述（自然语言）。
**输出**：有效规格 + 相关代码（文件:行/符号）+ 目标/回归测试 + 已失效决策 + 任务进展 + 可核对来源。

四步流水线，**全程无写死答案、无跨进程缓存**：

1. **SQL 取候选**（数据库在这里真正参与）
   `WHERE status='active'` 标量过滤 + 标题/正文/标签的 `LIKE` 词法召回；代码符号与测试用例全量取行。
2. **融合排序**（`core.rank_rows`）
   `score = 0.55 · 词法(TF-IDF) + 0.45 · 向量(256 维哈希嵌入余弦)`，再乘**模块加成**
   `1 + 0.2·(模块命中)`——规格命中的模块会给同模块的代码/测试加权，这就是"规格→代码→测试"的传导。
3. **硬约束优先**：规格条目的 `covers` 字段直接点名要改的文件，优先于相似度选出的主文件；
   目标测试 = `kind=target` 且 `covers` 与本次命中规格的 `req_id` 有交集；其余 `kind=baseline` 进回归组。
4. **失效标记**：`status ∈ {superseded, deprecated}` 的条目单列 `specs.expired`，
   并用 `supersedes` 链反查出取代它的条目（`superseded_by`），提示"不要复活"。

**为什么这构成"持续演进"能力**：规格是**带版本与状态的条目**，不是整篇文档。
重新导入 v2 时同一 `spec_id` 的旧版本被统一置为 `superseded`（SQL `UPDATE`，可查），
新版本条目带新 `req_id` 进入检索——因此**同一任务、同一条命令，上下文必然变化**（`evidence/context_diff.txt`）。

## 3. 三项技术的分工（题面 2.2 要求逐项可举证）

| 技术 | 在流程里承担什么 | 证据 |
| --- | --- | --- |
| **MiniMax** | 第 3 步"把上下文交给开发助手完成代码修改"：`llm.py` 把上下文压成 prompt → 调 `POST /text/chatcompletion_v2` → 取回 unified diff → 语法校验后落盘 | `evidence/minimax_prompt.md`、`minimax_usage.jsonl`、`llm_patch.patch` |
| **seekdb / OceanBase** | 第 1 步"导入"和第 2 步"检索"都在库里：规格/代码/测试先入库，再 SQL 召回，结果行直接进上下文 | `schema_*.sql`、`evidence/db_query_log.jsonl`、`db_verify.txt` |
| **PowerContext** | 第 5 步"保存任务状态并复用"：写 Source + Memory，重启后用 `context/prepare` 召回，注入下一轮上下文的 `progress` 段 | `evidence/powercontext_calls.jsonl`、`state_save.json`、`state_reuse_proof.txt` |

三者**互不替代**：没有 MiniMax，第 3 步不成立；没有库里那三张表，上下文退化为目录遍历；
没有 PowerContext，第二轮就不知道上一轮做到哪。缺任何一项，题面的五步流程都断。

## 4. 关键设计取舍

| 取舍 | 选择 | 原因 |
| --- | --- | --- |
| 依赖 | 核心零第三方依赖（纯 stdlib） | 评审从干净环境验证，安装失败 = 6 项全挂 |
| 存储 | `sqlite` 与 `seekdb` 同 SQL、同表结构，可一键切换 | 本机无 seekdb 时仍能全链路自证；有实例时一条命令补齐 |
| 向量 | 确定性哈希嵌入（无模型） | 无网络/无 GPU 也能演示"向量列 + 余弦"，且结果可复现 |
| 规格格式 | Markdown + front-matter + `## REQ-*` 条目 | 人可读、git diff 友好、状态可逐条表达 |
| 补丁应用 | 自实现 unified diff applier + `ast.parse` 校验 | Windows 上不保证有 `patch`；语法错误不落盘 |
| 失效判定 | `status` 字段 + `supersedes` 链 + 版本升级时批量置 `superseded` | 题面只要求"能标出失效"，这是最可核对的表达 |

## 5. 与题面五步流程的对应

| 题面步骤 | 本仓库落点 |
| --- | --- |
| 1. 导入规格/代码/测试 | `python -m sddctx init` → 4 张表 + `import_run` |
| 2. 按任务选资料形成上下文 | `python -m sddctx context` → `specs/code/tests/sources` |
| 3. 交给 MiniMax 完成修改 | `python -m sddctx patch --llm minimax --apply` |
| 4. 跑功能与回归测试 | `scripts/reproduce.py` 第 4/6 步（命令 + 退出码 + 代码版本入日志） |
| 5. 保存状态、重启后读取使用 | `state-save` → 新进程 `context` 的 `progress` 段 |
