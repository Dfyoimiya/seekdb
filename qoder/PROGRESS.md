# 600078 · Qoder 提效项目 —— 计划与进度

> 交付目录：`eco-work/qoder/powercontext/qoder/`（团队仓库 `2026-competition-ecosystem` 分支的 `qoder/` 目录）
> 本文件持续更新；每一步产物落盘后立即更新状态。
> 时间基线：2026-10-26 22:37 开工 → 2026-10-27 00:40 完成可提交包。

## 0. 一句话结论

做 **RelayNote（接力笔记）**：把「读过的文献结论、踩过的坑、没做完的实验」变成可被下一个人（或下一个 Agent）直接接手的上下文。
核心技术用 **PowerContext**（Scope + Memory + PreparedContext），因为它的官方定位就是"为人和 Agent 交接工作而生"，本项目是它的原生用例，技术结合不是硬凑。

## 1. 环境事实（已核实，不是推测）

| 项 | 状态 |
| --- | --- |
| 工作副本 | `eco-work/qoder/powercontext/`，分支 `2026-competition-ecosystem`，HEAD `d647275` |
| 交付目录 | `eco-work/qoder/powercontext/qoder/`（原仅 `.gitkeep`） |
| Python | 3.11.9（满足 PowerContext 要求 >=3.11） |
| venv | `eco-work/qoder/.venv-pc/`（复用，`uv pip install` 写入） |
| uv | 0.11.32；`UV_INDEX_URL` 已指向清华镜像（直连 PyPI SSL 失败） |
| uv 缓存 | 默认 `D:\Scoop\persist\uv\cache` 不可写 → 用 `UV_CACHE_DIR` 指到工作区内 |
| Docker | **无**（`docker` 命令不存在） |
| WSL | **不可用**（`wsl --status` → `Wsl/E_ACCESSDENIED`） |
| seekdb | 仓库在 `OceanBase/seekdb`（`2026-competition` 分支），**无预编译产物**；嵌入式 `pylibseekdb` 仅 linux/darwin；无 Docker/WSL 则本机起不了 seekdb server |
| PowerContext | `powercontext[cli,server]==1.2.0` **已装成功并跑通**（默认 SQLite 存储，无需模型 API） |
| 浏览器自动化 | Playwright 在沙箱内无法启动（子进程管道被禁）→ 截图留给 Qoder 机器补 |

**结论（重要，写进选题依据）**：本机（Windows + 无 Docker + 无 WSL）**跑不了 seekdb**，但**能真跑 PowerContext**。
题面要求 "seekdb、PowerContext 至少一种"，因此本项目选用 PowerContext 作为指定技术，并把 seekdb 作为"可选增强/未来工作"写清楚，不假装用过。

## 2. 选题

**痛点**：科研/竞赛小组里，同一件事总被不同人（或同一个人的不同会话）从零重做一遍——
上周读过的论文结论、试过并失败的技术路线、还没做完的实验，散落在聊天记录、README、脑子里；接手的人要重读 20 KB 文档才能判断"这条路线还要不要试"。

**做法**：每个课题一个 Scope，记录四类可复用的上下文：结论 `decision`、死路 `deadend`、证据 `evidence`、待办 `todo`。
新人（或新 Agent 会话）说一句"开工"，系统从 PowerContext 召回并生成一张 **开工卡片**：已确认结论 + 别再试的路线 + 离你最近的待办 + 来源。
写入时先做相似检索，命中则提示"该结论可能已存在"，直接拦掉重复劳动。

## 3. 任务清单与进度

| # | 任务 | 产物 | 状态 |
| --- | --- | --- | --- |
| 1 | 计划与进度 | `PROGRESS.md` | ✅ |
| 2 | 起 PowerContext Server（SQLite，无模型）并验证 `/health/live` | `evidence/runs/01-doctor.log` | ✅ `{"status":"ok"}` |
| 3 | 打通 API：建 Scope → remember → context/prepare 召回 | `app/relaynote/pc.py`、`scripts/probe_api.py`、`evidence/runs/06-api-probe.log` | ✅ 六接口全通 |
| 4 | 应用主体（CLI + 组合逻辑 + 查重） | `app/cli.py`、`app/relaynote/service.py` | ✅ |
| 5 | 本地 Web UI（零依赖 `http.server`） | `app/relaynote/webapp.py`、`app/web/*` | ✅ 三个 API + 三张静态资源均 200 |
| 6 | 初始化数据 + 导入脚本 | `data/seed.json`（3 课题 / 19 条）、`data/import_seed.py` | ✅ 二次导入 19/19 跳过 |
| 7 | 运行说明 + 验证样例 | `README.md`（3 组样例含实测数字） | ✅ |
| 8 | Qoder Sites 静态站 | `site/index.html`、`site/style.css` | ✅ 待发布 |
| 9 | Qoder 使用与发布清单（人工步骤） | `Qoder使用与发布清单.md` | ✅ |
| 10 | 本机实跑输出与证据 | `evidence/runs/01..07` + `evidence/README.md` | ✅ |
| 11 | Qoder 开发记录截图（需求拆解/编码/调试） | `evidence/qoder-dev/` | ⏳ **必须在 Qoder 里人工完成** |
| 12 | 站点发布 + 回填 URL | 提测表单 | ⏳ **人工** |

## 4. 踩坑与决策记录（对评审有用）

1. **PowerContext 1.2.0 拒绝 `evidence_selection`**：仓库 `2026-competition` 分支的 openapi 比发行版新，
   `/v1/context/prepare` 带该字段直接 422 `extra_forbidden`。→ 只发 1.2.0 文档明确的三字段
   （`scope_id` / `query` / `max_bytes`，见 `pc.py::prepare_context`）。
2. **查重一开始漏判**：先用的 Jaccard 相似度，遇到"新记录的标题正好是某条完整记录的第一行"时得分只有 0.25（子集被惩罚），
   重复条目被放进去。→ 改成**包含度**（交集 / 较短一侧），并对过短文本回退 Jaccard，阈值 0.62。实测同类重复得 1.0。
3. **全文检索会一条都不命中**：FTS 不是语义检索，长自然语言 query 命中数为 0 → 查重会失效。
   → 命中不足 5 条时回退到台账逐条比对（课题内条目数很小，成本可接受）。
4. **PowerShell 控制台中文乱码**：只是显示问题（数据在库里是正确的 UTF-8），加 `PYTHONIOENCODING=utf-8` 即可。
5. **Playwright 在沙箱内起不来**：`PermissionError: [WinError 5]` 出现在 chromium 子进程 pipe 创建处，
   属于沙箱边界，不绕过；截图脚本留在 `scripts/capture_screenshots.py`，交给 Qoder 机器跑。

## 5. 硬约束（自检）

- [x] 只写 `qoder/` 目录 + 运行时目录 `.venv-pc/`、`.pchome/`（均在 `eco-work/qoder/` 下，非 git 仓库内容）
- [x] 未改 `seekdb/`、根 `powercontext/`、`资料库/`、其它 `eco-work/*`
- [x] 不 git push、不注册/登录、不发布站点
- [x] 不跑长时间构建（PowerContext 用预编译 wheel，约 2 分钟）
- [ ] 站点 URL 由 Lead 在 Qoder 里发布后回填

## 6. 更新日志

- 2026-10-26 22:37 开工；读完三份必读文档；核实环境（无 Docker/WSL，seekdb 不可跑）。
- 2026-10-26 23:20 `powercontext[cli,server]==1.2.0` 安装成功；选定 PowerContext 路线。
- 2026-10-26 23:32 探针跑通 create_scope / remember / search / entries.list / context.prepare / sources.content。
- 2026-10-26 23:49 导入 19 条初始化数据；卡片生成成功（PreparedContext ready，853 字节）。
- 2026-10-27 00:00 本地 Web UI 上线（8020）；三个 API 与静态资源均 200。
- 2026-10-27 00:20 修复查重（Jaccard→包含度 + 台账兜底）；撤销 2 条误写条目（retire 而非物理删除）。
- 2026-10-27 00:40 交付包完成：README / site / Qoder 清单 / evidence 齐备；`compileall` 通过、`demo` 全链路通过。
