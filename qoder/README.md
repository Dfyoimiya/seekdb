# RelayNote · 接力笔记

> 2026 OceanBase 数据库大赛 · 600078「Build with Qoder」参赛作品
> 用 **Qoder** 开发，核心上下文能力由 **PowerContext** 提供，项目网站通过 **Qoder Sites** 发布。

## 1. 它解决什么问题

科研和竞赛小组里，同一件事经常被不同人（或同一个人的不同会话）从零重做一遍：

- 上周读过的论文，结论记在某个聊天窗口里，没人知道它后来被推翻了；
- 试过并失败的技术路线没有记录，下一个人又撞一次；
- 待办散落在文档、群消息和脑子里，接手的人不知道"现在最该干什么"；
- 交接靠口头，交接完就失真。

**RelayNote 的做法**：给每个课题一个隔离的上下文空间（PowerContext Scope），把工作过程沉淀成四类可复用记录——
**结论 `decision` / 死路 `deadend` / 证据 `evidence` / 待办 `todo`**。
任何人（或任何 Agent 会话）说一句"我要接手这个课题"，系统就从 PowerContext 召回并生成一张 **开工卡片**：
已确认的结论、别再试的路线、离你最近的待办，全部带出处。
写新记录时先做相似检索，命中就提示"这条好像已经有人记过"，直接把重复劳动拦在写入之前。

## 2. 技术分工：PowerContext 在哪里起作用

题面要求指定技术必须在功能里真正发挥作用。本项目只用 PowerContext（原因见 §7），它承担了**三处不可替代的职责**：

| PowerContext 能力 | 在 RelayNote 里的作用 | 代码位置 |
| --- | --- | --- |
| `POST /v1/scopes`（Scope 隔离 + `idempotency_key`） | 一个课题 = 一个 Scope，课题之间互不串味；同一个课题键永远落在同一个 Scope 上 | `app/relaynote/service.py::create_topic` |
| `POST /v1/memory/remember`（Memory 写入） | 四类记录的**唯一存储**，`text` 存"标题+正文"、`reason` 存来源 | `service.py::add_record` |
| `POST /v1/memory/search`（记忆检索） | ① 写前查重：拦住重复结论；② 卡片里给每条记录打相关度 | `service.py::add_record` / `build_card` |
| `POST /v1/memory/entries/list`（记忆台账） | 卡片按 kind 分组的全量台账 | `service.py::build_card` |
| `POST /v1/context/prepare`（PreparedContext 召回） | 开工卡片顶部的"有界历史上下文"：`max_bytes` 预算受控、带 `citation` 引用、明确标为 untrusted history | `service.py::build_card` |
| `POST /v1/sources/content`（原始材料留痕） | 可选：把文献摘录/会议记录原文存为 Source，供 Memory 引用出处 | `pc.py::add_source` |

**不使用 PowerContext 会怎样**：没有 Scope 就没有课题隔离；没有 `context/prepare` 就只能把整库塞进上下文（超长且无引用）；没有 `memory/search` 就无法在写入前发现重复。这三件事是本工具的产品形态本身，不是外挂。

## 3. 目录结构

```
qoder/
├── app/                        # 可运行项目（Python 3.11+，零第三方依赖）
│   ├── cli.py                  # 命令行入口：doctor / init / topics / add / search / card / demo / web
│   ├── relaynote/
│   │   ├── pc.py               # PowerContext HTTP 客户端（仅标准库 urllib）
│   │   ├── service.py          # 业务：课题 / 记录查重 / 开工卡片 / Markdown 导出
│   │   └── webapp.py           # 本地 Web（http.server，无前端构建）
│   └── web/                    # 前端三件套（原生 JS）
├── data/
│   ├── seed.json               # 初始化数据：3 个课题 / 19 条记录
│   └── import_seed.py          # 导入脚本（幂等，重复跑会跳过已存在条目）
├── scripts/capture_screenshots.py   # 用 Playwright 给本地界面截图（可选）
├── site/                       # 可直接发布到 Qoder Sites 的静态站
├── evidence/runs/              # 本机实跑输出（运行日志、卡片导出）
├── README.md                   # 本文件
├── PROGRESS.md                 # 计划与进度
└── Qoder使用与发布清单.md       # 必须在 Qoder 里人工完成的步骤
```

## 4. 运行步骤

### 4.1 环境要求

| 项 | 要求 | 说明 |
| --- | --- | --- |
| Python | **3.11+**（实测 3.11.9） | PowerContext 要求 `>=3.11,<4` |
| uv | 任意近期版本（实测 0.11.32） | 用来装 PowerContext |
| Git | 有即可 | 无 |
| 网络 | 能访问 PyPI（国内建议镜像） | 装 PowerContext 用 |
| Docker | **不需要** | PowerContext 默认走 SQLite |
| 模型 API Key | **不需要** | 本项目只用显式记忆（写入/检索/召回），不启用自动抽取 |

### 4.2 安装 PowerContext（约 1–2 分钟）

```powershell
# Windows PowerShell
$env:UV_CACHE_DIR = "$PWD\.uvcache"                       # 可选：默认缓存在 D 盘时可能没权限
$env:UV_INDEX_URL = "https://pypi.tuna.tsinghua.edu.cn/simple"   # 可选：国内镜像
python -m venv .venv
uv pip install --python .\.venv\Scripts\python.exe "powercontext[cli,server]==1.2.0"
```

```bash
# Linux / macOS
python3 -m venv .venv
uv pip install --python .venv/bin/python "powercontext[cli,server]==1.2.0"
```

> 也可以 `uv tool install "powercontext[cli,server]==1.2.0"` 全局安装，效果一样。
> 版本锁 1.2.0 是因为本项目按该发行版的字段校验写请求（见 §7）。

### 4.3 启动 PowerContext Server

```powershell
# Windows PowerShell
$env:POWERCONTEXT_HOME = "$PWD\.pchome"        # 数据目录，别让它写到用户主目录
$env:POWERCONTEXT_SERVER_HTTP_PORT = "8000"
.\.venv\Scripts\powercontext.exe server run
```

```bash
# Linux / macOS
export POWERCONTEXT_HOME="$PWD/.pchome"
export POWERCONTEXT_SERVER_HTTP_PORT=8000
.venv/bin/powercontext server run
```

看到 uvicorn 启动日志后，**另开一个终端**验证：

```powershell
(Invoke-WebRequest http://127.0.0.1:8000/health/live -UseBasicParsing).Content   # {"status":"ok"}
```

### 4.4 导入初始化数据

```powershell
$env:POWERCONTEXT_URL = "http://127.0.0.1:8000"
.\.venv\Scripts\python.exe data\import_seed.py
```

期望输出（实测）：

```
课题 ready：contest:ob-2026-qoder  scope_id=scp_1vjefgcwcxak26g63293rh29dx  2026 OceanBase 大赛 · Qoder 题（600078）
课题 ready：paper:agent-memory  scope_id=scp_2j697s6m7k4dbk55awhhh6m4qn  精读 · Agent 长期记忆与上下文检索
课题 ready：course:db-final  scope_id=scp_06gfmy8q2g1kh7wbxmppkrg634  数据库系统 · 期末复习

导入结果：写入 19 条，跳过 0 条
```

再跑一次同样的命令应输出 `写入 0 条，跳过 19 条`（幂等，靠写前查重）。

### 4.5 用起来

```powershell
# 课题台账
.\.venv\Scripts\python.exe app\cli.py topics

# 生成开工卡片（Markdown 直接打印）
.\.venv\Scripts\python.exe app\cli.py card --topic contest:ob-2026-qoder --query "接手这个课题先做什么"

# 记一条（带写前查重）
.\.venv\Scripts\python.exe app\cli.py add --topic course:db-final --kind decision `
  --title "间隙锁只在可重复读下解决幻读" --body "读已提交不加间隙锁，幻读仍可能发生" `
  --source "课程第 9 讲"

# 本地 Web 界面（推荐，演示用）
.\.venv\Scripts\python.exe app\cli.py web --port 8020 --open
```

打开 <http://127.0.0.1:8020>：左列课题、中间开工卡片（含"从这里开始"）、右列记一条。

## 5. 验证样例（3 组，含预期结果）

> 下面三组都是在本机实际跑过的。原始输出在 `evidence/runs/`。

### 样例 1：接手一个陌生课题，30 秒拿到开工卡片

```powershell
python app\cli.py card --topic contest:ob-2026-qoder --query "接手这个课题先做什么"
```

**预期表现**：
1. 输出的卡片头部带 `PowerContext Scope: scp_...`、`PreparedContext：status=ready`、字节数与召回耗时；
2. "从这里开始"给出最靠前的待办；
3. 四类分组齐全（死路/结论/证据/待办），每条都有正文；
4. 被检索命中的条目带 `相关度 x.xxxx（fts）` 标记。

**实测**：`status=ready，853 字节，召回耗时 64 ms`；`python app/cli.py demo` 同一课题报告"条目 8，相关命中 1，总耗时 134 ms"；命中条目为待办「把 Qoder 开发记录补齐到需求拆解/编码/调试三段」（相关度 0.0164，fts）。

### 样例 2：重复记录被挡在写入之前

```powershell
python app\cli.py add --topic contest:ob-2026-qoder --kind deadend --title "不要再尝试在 Windows 上编译 seekdb 二进制"
```

**预期表现**：不写入，返回 `duplicate_suspected`，打印相似度与已存在的原文，退出码 3。

**实测**：相似度 `1.0`，写前比对 8 条记忆，提示"这条看起来已经有人记过"，退出码 3。
加 `--allow-duplicate` 才会真的写进去。查重不只看全文检索命中（长 query 常常一条都不命中），
命中不足时会回退到课题台账逐条比对，避免"检索漏召 → 查重失效"。

### 样例 3：导入幂等 + 数据真的落在 PowerContext 里

```powershell
python data\import_seed.py          # 第二次执行
python app\cli.py topics
```

**预期表现**：
- 第二次导入输出 `写入 0 条，跳过 19 条`；
- `topics` 输出三个课题，条目数为 8 / 6 / 5，且"结论/死路/证据/待办"分列计数。

**实测**：

```
课题键                                  条目  结论/死路/证据/待办  标题
contest:ob-2026-qoder                 8  2/2/2/2      2026 OceanBase 大赛 · Qoder 题（600078）
course:db-final                       5  2/1/1/1      数据库系统 · 期末复习
paper:agent-memory                    6  2/2/1/1      精读 · Agent 长期记忆与上下文检索
```

这三组样例分别对应题面要求的"指定技术发挥作用的记录"：样例 1 是 `context/prepare` + `memory/search` 的召回记录，样例 2 是 `memory/search` 的检索记录，样例 3 是 `memory/remember` + `scopes` 的写入与隔离记录。

## 6. 与 PowerContext 的接入点（可核对）

- 客户端实现：`app/relaynote/pc.py`，六个接口一览（scopes / remember / search / entries.list / context.prepare / sources.content）。
- 请求都走标准 HTTP，**评审可以直接用 curl 复核**：

```powershell
# 看某个 Scope 里到底存了什么
Invoke-RestMethod -Method Post -Uri http://127.0.0.1:8000/v1/memory/entries/list `
  -ContentType "application/json" -Body '{"scope_id":"<上一步打印的 scope_id>"}'
```

- 召回原文（PreparedContext）是 `powercontext.prepared-context.v1`，带 `BEGIN/END` 标记与每条 `citation`；本工具**原样当成"不可信历史数据"**，不把它拼成系统指令。

## 7. 为什么不是 seekdb（诚实说明）

题面要求 seekdb / PowerContext **至少一种**，本项目选了 PowerContext。没有用 seekdb 的具体原因：

1. 开发与评审机是 **Windows**，**没有 Docker、没有 WSL**（实测 `docker` 命令不存在、`wsl --status` 返回 `E_ACCESSDENIED`）；
2. seekdb 的嵌入式绑定 `pylibseekdb` 只发布 `linux/darwin` wheel（见 `powercontext` 的 `pyproject.toml` extra 条件），Windows 上装不上；
3. seekdb 源码仓库（`2026-competition` 分支）没有预编译产物，从源码构建需要 bazel + 完整 C++ 工具链，不属于"评审能按说明跑通"的范畴。

因此**没有假装用过 seekdb**。如果评审环境有 Linux + Docker，可以按 `seekdb` 官方镜像起服务，把 `pc.py` 换成一个同样形状的检索实现（本项目把它列为未来工作，不做无证据的承诺）。

## 8. 已知限制

| 限制 | 影响 | 处理 |
| --- | --- | --- |
| PowerContext 的 Windows 支持标为 `experimental` | 官方口径，非本项目引入 | README 只写实测通过的路径与版本 |
| 未配置 Embedding 模型 → 只有全文检索（`matched_by: fts`） | 相关度分值低（0.01 量级），跨语言/近义查询召回弱 | 卡片相关度只用于**排序**，不作为阈值；查重靠本地 bigram 相似度（阈值 0.62），不依赖 FTS 分数 |
| 中文没有分词器 | 全文检索按 token 匹配，长 query 命中少 | query 用短关键词更准；查重与相似度用字符二元组，不吃分词 |
| Qoder Sites 个人 Free 版只支持静态站、无数据库 | 站点不能跑交互 demo | 站点做静态展示；交互部分本地 `python app/cli.py web` 跑，站点放截图/录屏 |
| 控制台中文乱码（Windows PowerShell 代码页） | 只是显示问题，数据本身是 UTF-8 | 加 `PYTHONIOENCODING=utf-8`，或 `chcp 65001` |

## 9. 数据与合规

- `data/seed.json` 是**本队自己工作场景的脱敏样例**：三个课题分别对应本队 Qoder 题调研、组会精读、课程复习；不含真实姓名、联系方式、论文原文段落。
- 记录里的"论文精读"条目只写**团队自己的判断与实验结论**，不复述他人论文原话，避免出处错配。
- 不提交任何凭据：Server 未启用鉴权（本地 loopback），`POWERCONTEXT_TOKEN` 仅作为可选环境变量写在文档里。

## 10. 常见问题

| 现象 | 原因 / 处理 |
| --- | --- |
| `连不上 PowerContext：http://127.0.0.1:8000` | Server 没起；先 `powercontext server run`，或把 `POWERCONTEXT_URL` 指到实际地址 |
| `POST /v1/context/prepare -> HTTP 422 ... extra_forbidden` | 用了比 1.2.0 新的字段（例如 `evidence_selection`）。本项目已按 1.2.0 只发三字段；若你升级了 PowerContext，可自行加回 |
| `uv pip install` 报 `Failed to initialize cache` | uv 默认缓存在不可写目录，设 `UV_CACHE_DIR` 到工作区内 |
| 导入时 `跳过 N 条` | 不是错误：写前查重发现已存在（幂等设计的正常表现） |
| 端口 8000/8020 被占用 | `POWERCONTEXT_SERVER_HTTP_PORT` / `--port` 换一个 |

## 11. 提交材料对照（题面要求 → 仓库位置）

| 题面要求的材料 | 本仓库对应物 | 状态 |
| --- | --- | --- |
| 项目网站网址（Qoder Sites，任何人可访问） | `site/`（静态站源码）；发布步骤见 `Qoder使用与发布清单.md` §4 | ⏳ 待人工发布并回填 URL |
| 代码仓库 | 本目录所在仓库的 `2026-competition-ecosystem` 分支 `qoder/` | ✅ |
| 运行说明 | 本文件 §4（环境、依赖版本、PowerContext 部署与接入、从安装到启动） | ✅ |
| 验证样例（初始数据 / 输入 / 步骤 / 预期结果 / 技术作用记录） | 本文件 §5 + `data/seed.json` + `evidence/runs/` | ✅ |
| Qoder 开发记录（截图/录屏 + 账号 UID） | `evidence/qoder-dev/`（待补）+ `Qoder使用与发布清单.md` §2 | ⏳ 必须在 Qoder 里完成 |
| 使用效果材料（鼓励） | 站点「使用效果」区块（本机实测）+ `evidence/usage/`（待收集） | ◐ 实测数据已有，真人数据待补 |

## 12. 许可与致谢

- 本体代码：本队原创，Apache-2.0（随仓库既有声明）。
- 依赖：PowerContext（Apache-2.0，OceanBase 开源项目），按其官方文档接入。
- 参考：题面与官方文档链接见 `qoder/PROGRESS.md` 与站点「参考」区块。
