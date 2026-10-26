# PROGRESS · 600077 MiniMax「规有所依」SDD 上下文管理系统

> 本文件是**工作日志与进度**，随开发更新。交付物清单与复现步骤见 `README.md`，六项验收对齐见 `验收对照表.md`。
>
> 状态标记：`[x]` 完成并已留证据 ｜ `[~]` 已完成但证据待补/需外部条件 ｜ `[ ]` 未开始 ｜ `[!]` 风险

## 0. 环境事实（本机，非交付依赖）

| 项 | 值 |
| --- | --- |
| 开发机 | Windows，**无 Docker、无 WSL** |
| Python | 3.11.9；`pytest 8.3.4`、`pymysql` 可用 |
| 仓库 | `powercontext` 已 clone，分支 `2026-competition-ecosystem`，**sparse checkout**（只有 `minimax/ dify/ gaode/ qoder/ stepfun/`，无 PowerContext 源码） |
| seekdb | 本机**没有**可运行的 seekdb/OceanBase 实例（无 Docker）→ 见 R1 |
| MiniMax Key | 本机**没有** API Key → 见 R2 |
| PowerContext Server | 本机**未运行**（无源码、无 `uv` 安装）→ 见 R3 |

> 由此确定两条设计红线：
> 1. **上下文模块零第三方依赖（纯 stdlib）**，评审干净环境下 `python -m sddctx` 直接能跑；seekdb / PowerContext / MiniMax 都是**可插拔后端**，缺一个不炸主链。
> 2. **每条外部依赖都留"真实模式 + 本机可复现的降级模式 + 一键切换"**，并在 `验收对照表.md` 里标明哪一项是 ⚠️ 待人工补跑。

## 1. 里程碑（全部完成）

| # | 里程碑 | 产出 | 状态 |
| --- | --- | --- | --- |
| M0 | 读题 + 环境盘点 | 本文件 §0 | [x] |
| M1 | 六项验收→证据映射 | `验收对照表.md` | [x] |
| M2 | 最小可运行模块：规格解析 / 代码索引 / 检索 / 上下文组装 / CLI | `sddctx/`（9 个文件） | [x] |
| M3 | 存储层：spec / code_symbol / test_case / task_state / import_run + 查询日志 | `sddctx/db.py` + `schema_{sqlite,seekdb}.sql` | [x] |
| M4 | 示例工程（4 模块 + 17 测试 + 规格 v1/v2） | `demo_project/` | [x] |
| M5 | 规格 v1→v2 变更后输出变化（硬探针） | `evidence/context_v1.json` / `context_v2.json` / `context_diff.txt` | [x] |
| M6 | 同一组测试：改前失败（exit=1）→ 改后通过（exit=0） | `evidence/test_*.log` + `diff/` | [x] |
| M7 | LLM 适配层（mock 规则回退 + MiniMax 一行配置） | `sddctx/llm.py` + `evidence/minimax_*` | [x]（真实调用待补，见 R2） |
| M8 | 任务状态保存 → 重启读取 → 影响下一次上下文 | `sddctx/powercontext.py` + `evidence/state_*` | [x]（local 后端，见 R3） |
| M9 | README / TECH / 验收对照表 / 一键重放 | `README.md` `TECH.md` `scripts/reproduce.py` | [x] |

## 2. 时间线（2026-10-26）

| 时间 | 事件 |
| --- | --- |
| 22:40 | 读完三份必读材料。确认：**六项全过才 20 分，任一不过 0 分**；评审从干净环境按提交说明逐步验证 |
| 22:50 | 环境盘点（§0）：无 Docker / WSL / seekdb / MiniMax Key。决定"零依赖核心 + 可插拔后端" |
| 23:00 | 写 `PROGRESS.md`、`验收对照表.md`（先写表，边做边勾） |
| 23:10–23:25 | 写 `sddctx/`：config / util / db / schema×2 / core / context / powercontext / llm / cli |
| 23:30 | `demo_project/` 就位：4 模块 + 4 个测试文件 + 规格 v1/v2 + 种子数据 |
| 23:35 | 首次 `init`（v1）→ `context` A；修复 `query_specs` 未回填 `req_id` 的 KeyError |
| 23:36 | 重导入 v2 → `context` B：**有效/失效/目标测试三处全变**（硬探针过） |
| 23:38 | mock 补丁应用失败：`apply_unified_diff` 在 hunk 头处错误地 append 了文件尾部 → 修正为"按 hunk 起点切片 + 最后补尾" |
| 23:40 | 补丁应用成功 → **17 个测试全绿**（4 目标由红转绿） |
| 23:45 | 写 `scripts/reproduce.py`（一键重放）与 `scripts/check_sources.py`（来源核对） |
| 23:47 | reproduce 首跑：前 8 步通过，`check_sources` 失败在"主文件 locator 无行号 / 测试 locator 用 file:line" → 修正核对器 |
| 23:50 | **reproduce 判定 PASS**：exit_code 1→0、状态复用 progress_hit=true、来源核对 PASS |
| 23:55 | 补齐 README / TECH / samples / demo README / .gitignore / minimax_apply.py / verify_backend.py |

## 3. 关键设计决策

| ID | 决策 | 理由 |
| --- | --- | --- |
| D1 | 核心模块纯 stdlib（`ast` 做代码索引，`sqlite3` 做降级库，`urllib` 做 HTTP） | 评审干净环境不用装包就能跑通第 1/3/5/6 项 |
| D2 | 规格用 Markdown + front-matter + `## REQ-*` 条目，带 `status` / `supersedes` | 题面要求"哪些决策已失效"，状态字段是最可核对的表达 |
| D3 | 上下文输出 JSON + Markdown 双份，每条来源带 `spec_id` / `file:line` / `test nodeid` + `db_row_id` | 第 3 项要"来源可核对"，第 4 项要"查询结果进上下文"，用同一个 id 打通 |
| D4 | 每次 DB 查询写 `evidence/db_query_log.jsonl` | 第 4 项的唯一硬证据 |
| D5 | 每次上下文构建输出带 `process.pid` + `built_at` | 第 5 项"重启后读取"用不同 pid 证明是新进程，不是同进程缓存 |
| D6 | 自实现 unified diff applier（不依赖 `patch`/`git`），应用前 `ast.parse` 校验 | Windows 不保证有 `patch`；语法错误不落盘 |
| D7 | 测试文件顶部写 `CONTEXT = {"kind": "target|baseline", "covers": [...]}` | 让"哪条测试验证哪条规格"显式可读，避免用文件名猜 |
| D8 | 规格升级时自动把旧版本条目置 `superseded`（SQL UPDATE） | 重新导入 v2 后旧约束**不会**混进 active，这是"输出必须变化"的机制保证 |

## 4. 结果快照（reproduce.py 实测）

| 指标 | 值 |
| --- | --- |
| 规格条目（v2 导入后累计） | 10 行（v2: 6 active；v1: 4 行已 superseded） |
| 代码符号 / 测试用例 | 20 / 17（改后重新索引；改前 15，新增 RFC4180 与筛选相关符号） |
| 上下文 A（v1 规格） | active 4 条（REQ-EXP-001/002/003 + DEC-001）、expired 0、target 0、来源 22 |
| 上下文 B（v2 规格） | active 5 条（REQ-EXP-010~013 + DEC-002）、expired 4、target 4、来源 31 |
| 修改前目标测试 | `exit_code=1`，4 FAILED，全部 `AssertionError`（无 ImportError/环境错误） |
| 修改前回归测试 | `exit_code=0`（13 passed） |
| 修改后目标/回归 | `exit_code=0` / `exit_code=0`（17 passed） |
| 状态复用 | presave pid 39828 → reuse pid 45168，`progress_hit=true`，done/todo/verifications 全部读回 |
| 来源核对 | 31 条来源 locator 全部真实，`check_sources` PASS |

## 5. 风险登记（交付时点状态）

| ID | 风险 | 现状 | 应对 |
| --- | --- | --- | --- |
| R1 | 本机无 seekdb，无法现场跑"seekdb 实际参与" | **仍存在** | SQL 与查询链路真实、结果入上下文；`schema_seekdb.sql` + `scripts/verify_backend.py` 已交付，起库后一条命令补证据 |
| R2 | 本机无 MiniMax Key | **仍存在** | LLM 可插拔；mock 已跑通端到端；`scripts/minimax_apply.py` 填 Key 后一条命令重放，记录写 `evidence/minimax_usage.jsonl` |
| R3 | 本机未运行 PowerContext Server | **仍存在** | `local` 同签名后端自证"保存→重启→读回"；HTTP 端点按官方文档实现，配 `SDDCTX_POWERCONTEXT_BACKEND=http` 切换 |
| R4 | 六项全有或全无，证据整理容易被当成收尾 | 已缓解 | `验收对照表.md` 先写、每完成一项立刻勾选并指向证据文件 |
| R5 | 评审环境 Windows 控制台编码 | 已缓解 | 所有日志文件按 utf-8 写入，脚本强制 `PYTHONIOENCODING=utf-8` |

## 6. 已知限制（与 README §8 一致）

L1 无 seekdb 实例 ｜ L2 PowerContext 走 local ｜ L3 无 Key → mock 补丁 ｜ L4 哈希嵌入而非语义 embedding
｜ L5 embedding 存 JSON 文本、未用原生 `VECTOR` 列 ｜ L6 只有 CLI 入口 ｜ L7 提交由 Lead 统一完成，`repo_head` 为本地 HEAD

## 7. 下一步（交给 Lead / 有环境的同学）

- [ ] 起 seekdb → `python scripts/verify_backend.py --backend seekdb` → 覆盖 `evidence/verify_backend.txt`
- [ ] 配 `MINIMAX_API_KEY` → `python scripts/minimax_apply.py` → 新增 `provider=minimax` 记录
- [ ] 起 PowerContext Server → `SDDCTX_POWERCONTEXT_BACKEND=http python scripts/reproduce.py` → 第 5 项走真实 HTTP
- [ ] 提交后重跑 `reproduce.py`，让 `test_*.log` 里的 `repo_head` 指向平台记录的 commit
- [ ] 若时间允许：把 `context` / `state-save` 包一层 MCP 工具（题面允许，不加分）
