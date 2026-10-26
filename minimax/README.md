# 600077 · 规有所依 —— 面向软件持续演进的 SDD 上下文管理系统

> 参赛作品（MiniMax 赛道，提交目录 `powercontext/minimax/`）。
> 一句话：**给 AI 开发助手一个"规有所依"的上下文模块**——按任务从库里检索出*当前有效*的规格、相关代码与相关测试，
> 标出*已失效*的决策，保存任务进展并在重启后读回，再用 MiniMax 完成一次真实代码修改并跑通同一组测试。

---

## 0. 三十秒速览

| 你会看到什么 | 在哪 |
| --- | --- |
| 六项验收逐条对照（可勾选） | [`验收对照表.md`](验收对照表.md) |
| 工作原理与一页技术说明 | [`TECH.md`](TECH.md) |
| 一键重放全部证据 | `python scripts/reproduce.py` → `evidence/reproduce_summary.txt` |
| 规格 v1→v2 后上下文**确实变了** | `evidence/context_v1.json` vs `context_v2.json`，对比见 `evidence/context_diff.txt` |
| 同一组测试**改前失败、改后通过** | `evidence/test_before.log`（exit_code=1）→ `evidence/test_after.log`（exit_code=0） |
| MiniMax 收到了什么、回了什么 | `evidence/minimax_prompt.md`、`evidence/minimax_usage.jsonl`、`evidence/llm_patch.patch` |
| 数据库真的在被查 | `evidence/db_query_log.jsonl`（每条 SQL 的用途/参数/行数/耗时） |
| 任务状态能跨进程复用 | `evidence/state_reuse_proof.txt`（pid 不同，进展读回） |

> **核心模块零第三方依赖**：`sddctx/` 只用 Python 3.11 标准库。`seekdb`（需要 `pymysql`）、PowerContext Server、MiniMax 都是**可插拔后端**，缺一个不影响其余链路验证。

---

## 1. 六项验收 → 一条命令

| # | 验收项 | 复现命令 | 通过判据 |
| --- | --- | --- | --- |
| 1 | 能够运行 | `python scripts/reproduce.py` | 退出码 0，`evidence/reproduce_summary.txt` 里 `verdict: PASS` |
| 2 | MiniMax 实际参与 | `python scripts/minimax_apply.py`（需 `MINIMAX_API_KEY`） | 新增一条 `provider=minimax` 的 `evidence/minimax_usage.jsonl`，补丁与 `diff/export.patch` 对应 |
| 3 | 上下文正确 | `python scripts/check_sources.py` | `[PASS]`：所有必需来源存在，且规格更新后输出变化 |
| 4 | 数据库实际参与 | `python -m sddctx db stats` / `db log` / `scripts/verify_backend.py` | 表有行、查询日志有 backend、上下文 `sources[].db_row_id` 可回溯 |
| 5 | 状态能够复用 | `reproduce.py` 第 7–8 步，或 `state-save` + 新进程 `context` | `evidence/state_reuse_proof.txt` 判定行为"是（PASS）" |
| 6 | 代码修改有效 | `reproduce.py` 第 4、6 步 | `test_before.log` exit=1 且仅 `AssertionError`；`test_after.log` exit=0；回归 exit=0 |

---

## 2. 目录结构

```
minimax/
├── README.md                  # 本文（运行说明）
├── TECH.md                    # 一页技术说明：结构 / 上下文选择方式 / 三项技术分工
├── 验收对照表.md               # 官方六项 → 我们怎么满足 → 怎么证明
├── PROGRESS.md                # 工作日志与设计决策
├── sddctx.config.json         # 配置（占位值，无真实凭据）
├── sddctx/                    # ★ 上下文模块（纯 stdlib）
│   ├── cli.py                 #   入口：python -m sddctx <subcommand>
│   ├── config.py              #   配置 + 环境变量覆盖
│   ├── db.py                  #   存储层（sqlite / seekdb）+ 查询日志
│   ├── schema_sqlite.sql      #   4 张表 + 导入记录表
│   ├── schema_seekdb.sql      #   等价 DDL（MySQL 协议）
│   ├── core.py                #   规格解析 / ast 代码索引 / 哈希向量 / 融合排序
│   ├── context.py             #   上下文组装 + Markdown 渲染
│   ├── powercontext.py        #   PowerContext 适配（HTTP / 本地回退）
│   └── llm.py                 #   LLM 适配（MiniMax / 规则回退）+ diff 应用
├── demo_project/              # ★ 验证用业务工程（4 模块、17 个测试）
│   ├── app/{cli.py, orders/{models,store,export,report}.py}
│   ├── tests/{test_export_filters,test_export_baseline,test_store,test_report}.py
│   ├── specs/                 #   **v2 当前规格**
│   ├── specs_history/v1/      #   v1 历史规格（用于"规格更新"硬探针）
│   └── data/orders.json
├── samples/                   # 验证样例：任务描述、期望来源、任务状态
├── diff/                      # before/after 代码快照 + export.patch
├── evidence/                  # 全部证据（上下文、日志、回执、调用记录）
└── scripts/                   # 一键重放 / 来源核对 / MiniMax 实跑 / seekdb 验证
```

---

## 3. 快速开始（干净环境）

**依赖**：Python ≥ 3.11（标准库即可）。`pytest` 仅跑测试时需要（`python -m pip install pytest`）。
`pymysql` 仅在使用 seekdb 后端时需要。**不需要** Node、Docker、PowerContext Server、MiniMax Key。

```bash
cd powercontext/minimax

# ① 环境自检（Python 版本 / 工程目录 / 库 / PowerContext / LLM 后端）
python -m sddctx doctor

# ② 一键重放六项证据（约 10 秒）
python scripts/reproduce.py

# ③ 看结论
cat evidence/reproduce_summary.txt
```

`reproduce.py` 会**清空** `build/ctx.sqlite3`、`.state/powercontext_local.json` 与 `evidence/*.jsonl` 后从头重放，
因此评审看到的不是预置结果。

### 3.1 手工逐条跑（想看清楚每一步时）

```bash
# 导入 v1 规格 → 生成上下文 A
python -m sddctx init --specs demo_project/specs_history/v1 --reset
python -m sddctx context --task-file samples/task.md --task-id TASK-EXPORT-V2 \
       --json evidence/context_v1.json --md evidence/context_v1.md --no-progress

# 规格升级到 v2 并**重新导入**（不重置库）→ 生成上下文 B
python -m sddctx init --specs demo_project/specs
python -m sddctx context --task-file samples/task.md --task-id TASK-EXPORT-V2 \
       --json evidence/context_v2.json --md evidence/context_v2.md --no-progress

# 修改前：同一组目标测试应当失败（退出码 1）
cd demo_project && python -m pytest tests/test_export_filters.py -q ; echo "exit=$?" ; cd ..

# 用上下文生成补丁并应用（无 Key 时用规则回退）
python -m sddctx patch --task-file samples/task.md --task-id TASK-EXPORT-V2 --llm mock --apply

# 修改后：目标测试 + 回归测试
cd demo_project && python -m pytest tests -q ; cd ..

# 保存任务进展 → 新进程读回
python -m sddctx state-save --file samples/task_state.json --out evidence/state_save.json
python -m sddctx context --task-file samples/task.md --task-id TASK-EXPORT-V2 \
       --json evidence/state_reuse.json --md evidence/state_reuse.md
python -m sddctx state-show --task-id TASK-EXPORT-V2
```

### 3.2 调用入口与输出

入口只有 **CLI**（题面允许 CLI / HTTP / MCP / Agent 插件任一）：

| 命令 | 作用 | 关键参数 |
| --- | --- | --- |
| `init` | 建库并导入规格/代码/测试 | `--specs DIR`、`--project DIR`、`--reset` |
| `context` | 按任务生成开发上下文 | `--task/--task-file`、`--task-id`、`--json`、`--md`、`--no-progress` |
| `state-save` | 保存任务进展（DB + PowerContext） | `--file`、`--task-id`、`--out` |
| `state-show` | 读取任务进展（新进程） | `--task-id` |
| `patch` | 上下文 → LLM → 补丁（可 `--apply`） | `--llm mock|minimax`、`--patch-out` |
| `db stats|log` | 观测数据库与查询日志 | `--tail N` |
| `doctor` | 环境自检 | — |

`context` 输出的 JSON（`schema: sddctx/context@1`）包含题面 2.3 要求的四类定位信息：

```jsonc
{
  "task": {"task_id": "TASK-EXPORT-V2", "title": "...", "description": "..."},
  "specs": {
    "active":  [{"req_id": "REQ-EXP-012", "id": "SPEC-EXPORT@2#REQ-EXP-012", "status": "active",
                 "statement": "...", "locator": "specs/SPEC-EXPORT.md:41", "db_row_id": "...", "score": 0.83}],
    "expired": [{"req_id": "REQ-EXP-001", "status": "superseded", "superseded_by": "SPEC-EXPORT@2#REQ-EXP-010", ...}]
  },
  "code":  {"primary_file": {"path": "app/orders/export.py", "content": "...", "sha256": "..."},
            "files": [{"path": "...", "symbols": [{"symbol": "export_orders", "lineno": 16}]}]},
  "tests": {"target": [...], "regression": [...], "commands": {"target": "python -m pytest ... -q"}},
  "progress": {"resumed_from": {"source_ref": "taskstate:..."}, "record": {"done": [...], "todo": [...], "verifications": [...]}},
  "sources": [{"type": "spec|code|test|db|powercontext", "ref": "...", "locator": "...", "db_row_id": "..."}],
  "process": {"pid": 1234}, "retrieval": {...}, "next_actions": [...]
}
```

---

## 4. 验证样例（`samples/`）

| 文件 | 内容 |
| --- | --- |
| `samples/task.md` | **要改什么**（4 条 v2 约束）+ **哪些原有行为必须保持**（5 条）+ 验收命令 |
| `samples/expected_sources.json` | 上下文里**必须出现**的规格 / 失效条目 / 目标测试 / 代码（措辞、顺序不限） |
| `samples/expected_context.md` | 同一份要求的可读版，便于人眼核对 |
| `samples/task_state.json` | 用于第 5 项的任务进展记录（done / todo / verifications） |

示例工程 `demo_project/`：订单服务的 4 个模块（`models` / `store` / `export` / `report`）+ 17 个测试。
本次任务只改 `app/orders/export.py`，`report.py` 的汇总口径必须在改造前后完全一致（回归约束）。

预期结果：
- `tests/test_export_filters.py`（4 条目标测试）改前失败、改后通过；
- `tests/test_export_baseline.py`、`test_store.py`、`test_report.py`（13 条回归测试）前后都通过；
- 上下文 A（v1 规格）与 B（v2 规格）的 `specs.active` / `specs.expired` / `tests.target` 三者都必须不同。

**重置方法**：`python scripts/reproduce.py`（自动恢复 `diff/before/export.py` 并清库重放）；
或手动 `cp diff/before/export.py demo_project/app/orders/export.py && rm -rf build .state`。

---

## 5. MiniMax 接入

### 5.1 三种接法（本仓库采用 ① + ③，② 仅需改一行配置）

| 方式 | 说明 | 本仓库 |
| --- | --- | --- |
| ① OpenAI 兼容 HTTP | `POST {base_url}/text/chatcompletion_v2`，`Authorization: Bearer $MINIMAX_API_KEY` | **默认**（`llm.style = "openai"`） |
| ② Anthropic 兼容 HTTP | `POST {base_url}/v1/messages`，`x-api-key` + `anthropic-version` | 改 `llm.style = "anthropic"` 即可 |
| ③ 任意 Agent / SDK | 把 `evidence/minimax_prompt.md` 的 prompt 交给 MiniMax Code / 官方 SDK | 可作对照实验 |

### 5.2 真实接入步骤（3 步）

```bash
# 1) 配 Key（不要写进仓库；配置里只有环境变量名）
setx MINIMAX_API_KEY "sk-..."        # Windows（新开终端生效）
export MINIMAX_API_KEY="sk-..."      # Linux / macOS

# 2) 可选：改用别的模型/域名（默认 MiniMax-M3 + https://api.minimax.chat/v1）
setx MINIMAX_MODEL "MiniMax-M3.1-Flash"
setx MINIMAX_BASE_URL "https://api.minimax.chat/v1"

# 3) 实跑：恢复修改前代码 → 建上下文 → 调 MiniMax → 应用补丁 → 跑测试
python scripts/minimax_apply.py
```

脚本会留下：`evidence/minimax_prompt.md`（发给模型的完整上下文）、`evidence/llm_patch.patch`（模型返回的 diff）、
`evidence/minimax_usage.jsonl`（`provider=minimax` 记录：任务、prompt 指纹、上下文来源、响应摘要、补丁指纹、耗时、usage）、
`evidence/minimax_run.txt`（命令 / 退出码 / 代码版本）。

### 5.3 没有 Key 时：规则回退（本仓库当前证据即由它产生）

`llm.provider = "mock"` 时，`sddctx.llm.MockRuleLLM` 按上下文里出现的约束 id（`REQ-EXP-010/011/012/013`）
渲染内置参考实现并生成 unified diff。它的作用是**保证端到端链路可跑、可复现**，不代表模型能力：

- 记录里 `provider = "mock"`、`model = "rule-fallback"`，一眼可辨；
- 只会改 `demo_project/app/orders/export.py`，不适用于别的项目；
- 真实评审请用 `--llm minimax` 重跑一次（见 5.2），题面允许模型产出不同补丁，不要求逐字一致。

### 5.4 补丁怎么被应用

`unified diff` 由 `sddctx.llm.apply_unified_diff` 应用（纯标准库，不依赖 `patch`/`git`），
应用前先 `ast.parse` 校验语法，语法不过则不落盘。目标文件从 `+++ b/...` 行解析，避免改错文件。

---

## 6. seekdb / OceanBase 接入

```bash
# 1) 起 seekdb（有 Docker 的机器）
docker run -d --name seekdb -p 2881:2881 oceanbase/seekdb:latest

# 2) 装驱动（只有 seekdb 后端需要）
python -m pip install pymysql

# 3) 用 seekdb 后端重跑导入 + 上下文 + 断言
python scripts/verify_backend.py --backend seekdb --host 127.0.0.1 --port 2881
```

等价 DDL：`sddctx/schema_seekdb.sql`（MySQL 协议，utf8mb4；表结构与 `schema_sqlite.sql` 一一对应）。
库名默认 `sddctx`，首次连接会自动 `CREATE DATABASE IF NOT EXISTS`。

**数据库承担的角色（验收第 4 项）**：
1. 规格条目、代码符号、测试用例**先落库**（`spec_item` / `code_symbol` / `test_case`）；
2. 生成上下文时执行真实 SQL：标量过滤（`status='active'`）+ `LIKE` 词法召回，行数据直接进入上下文；
3. 每条 SQL 都写 `evidence/db_query_log.jsonl`（后端 / 用途 / SQL / 参数 / 行数 / 耗时 / 样例行）；
4. 上下文每条来源带 `db_row_id`，能回到某次查询的结果行。

> **当前交付的实际后端是 sqlite**（本机无 Docker/seekdb，见 §8 限制 L1）。`seekdb` 分支代码与 DDL 已就绪，
> 但**未在真实实例上执行过**——评审若有实例，跑一次 `verify_backend.py` 即可补齐第 4 项证据。

---

## 7. PowerContext 接入（任务状态复用）

`powercontext.py` 提供**同签名**的两个后端，切换只需一个环境变量：

```bash
# 本机默认：local（JSON 文件回退，主链路不断）
python -m sddctx state-save --file samples/task_state.json

# 真实 PowerContext Server
uv tool install "powercontext[cli,server] @ git+https://github.com/oceanbase/powercontext.git@master"
powercontext server run                        # 另一个终端
export POWERCONTEXT_URL=http://127.0.0.1:8000
export SDDCTX_POWERCONTEXT_BACKEND=http
python -m sddctx state-save --file samples/task_state.json
```

使用的端点（与 PowerContext 官方《API 快速开始》一致）：

| 时机 | 请求 | 作用 |
| --- | --- | --- |
| 首次写状态 | `POST /v1/scopes` | 建 scope（`idempotency_key` 固定，重跑不重复建） |
| 写状态 | `POST /v1/sources/content` | 把任务进展作为 Source 证据保存 |
| 写状态 | `POST /v1/memory/remember`（`kind=decision`） | 把进展写成可召回的长期记忆 |
| 读状态（重启后） | `POST /v1/context/prepare` | 用 `SDDCTX_TASK_STATE <task_id>` 召回上次进展 |
| 健康检查 | `GET /health/live` | 不可达时自动降级为 local，并在 stderr 提示 |

所有调用（含失败）写 `evidence/powercontext_calls.jsonl`：method/url/status/耗时/响应字段/回执 id。
上下文里的 `progress.resumed_from` 指向同一条记录，`process.pid` 与上次不同 → 证明是**新进程读回**，不是内存缓存。

> **当前交付的实际后端是 local**（本机未运行 PowerContext Server，见 §8 限制 L2）。
> 数据结构与调用顺序与 HTTP 后端一致，配好 Server 后 `SDDCTX_POWERCONTEXT_BACKEND=http` 即可切换。

---

## 8. 已知限制（评审核对时请一并看）

| # | 限制 | 影响 | 补齐方式 |
| --- | --- | --- | --- |
| L1 | 开发机**没有 Docker / seekdb**，交付证据里第 4 项的库后端是 sqlite | 第 4 项只能证明"查询链路真实、结果入上下文"，不能证明"seekdb 中确实存了" | 起 seekdb 后 `python scripts/verify_backend.py --backend seekdb`（脚本内置断言与日志）。`seekdb` 代码路径已实测到 pymysql 连接阶段（本机 `127.0.0.1:2881` 拒绝连接，属环境缺库而非代码缺陷） |
| L2 | 开发机**没有运行 PowerContext Server**，状态复用走 `local` 后端 | 第 5 项证明了"保存→新进程读回→影响上下文"，但存储介质是本地文件 | 起 Server 后设 `SDDCTX_POWERCONTEXT_BACKEND=http` 重跑 `reproduce.py` |
| L3 | 开发机**没有 MiniMax Key**，MiniMax 补丁为**规则回退**产物 | 第 2 项缺一条真实模型调用记录 | `setx MINIMAX_API_KEY ...` 后 `python scripts/minimax_apply.py` |
| L4 | 向量是**确定性哈希嵌入**（256 维，无模型），不是语义 embedding | 近义词（如"金额下限" vs "最低金额"）召回弱于真 embedding | `core.embed()` 单点替换即可接真 embedding；DB 侧列类型已预留 |
| L5 | `embedding` 以 JSON 文本存储，相似度在进程内算；未使用 seekdb 原生 `VECTOR` 列 | 大数据量下无法走数据库向量索引 | `sddctx/schema_seekdb.sql` 注释里有改造说明（`VECTOR(256)` + `COSINE_DISTANCE`） |
| L6 | 只做 CLI 入口，未提供 MCP / HTTP 服务形态 | 题面允许，不影响验收 | 需要时把 `context`/`state-save` 包一层 MCP 工具即可 |
| L7 | 提交动作由队伍 Lead 统一完成 | 测试日志里的 `repo_head` 是本地 HEAD，不含本目录提交 | 提交后重跑 `reproduce.py` 即刷新 `repo_head` |

---

## 9. 证据清单（文件 → 验收项）

| 证据文件 | 对应验收项 | 说明 |
| --- | --- | --- |
| `evidence/reproduce_summary.txt` | 1 | 一键重放的总账（命令、退出码、结论） |
| `evidence/minimax_prompt.md` | 2 | 实际发送给模型的 system+user prompt（上下文全文） |
| `evidence/minimax_usage.jsonl` | 2 | 每次调用的记录（provider / prompt 指纹 / 补丁 / 耗时） |
| `evidence/llm_patch.patch`、`diff/export.patch` | 2、6 | 模型产出的 diff 与提交的代码差异（同源） |
| `evidence/context_v1.json`、`context_v2.json`、`context_diff.txt` | 3 | 规格更新前后同一任务的上下文与差异 |
| `evidence/context_v2.md` | 3 | 人读版上下文 |
| `evidence/sources_check.txt` | 3 | 所有来源 locator / nodeid 的真实性核对 |
| `evidence/db_query_log.jsonl`、`db_verify.txt` | 4 | 每条 SQL 的用途/参数/行数/耗时；后端与表行数 |
| `evidence/state_save.json`、`state_reuse.json`、`state_reuse_proof.txt`、`powercontext_calls.jsonl` | 5 | 写入回执、新进程读回、pid 对比 |
| `evidence/test_before.log`、`test_regression_before.log`、`test_after.log`、`test_regression.log`、`diff/` | 6 | 同一组测试改前失败、改后通过；命令/退出码/代码版本/测试文件指纹 |
| `samples/expected_sources.json` | 3 | 上下文必须包含的来源清单（可自动核对） |

---

## 10. 复用与来源声明

- 复用 `oceanbase/powercontext` 仓库 `2026-competition-ecosystem` 分支的 `minimax/` 目录（本作品全部代码在此目录内新增）。
- PowerContext 的 HTTP 端点写法参考官方文档《API 快速开始》《在 Codex 中交接工作》。
- 示例业务工程 `demo_project/` 为本作品自行编写，无外部依赖、无第三方数据。
- 未使用任何真实凭据；`sddctx.config.json` 中 Key/密码均为占位值。
