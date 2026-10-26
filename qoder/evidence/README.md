# 证据目录

## runs/ —— 本机实跑输出（真实日志，未编辑）

| 文件 | 对应验证样例 | 说明 |
| --- | --- | --- |
| `00-server-start.log` | 环境连通 | `powercontext server run` 启动段日志摘录（PowerContext Server is ready / Uvicorn running） |
| `01-doctor.log` | 环境连通 | `python app/cli.py doctor`：Server 存活 + 各课题记忆条数 |
| `02-card-contest.log` / `.md` | 样例 1（开工卡片） | `card --topic contest:ob-2026-qoder`：PreparedContext 状态、字节数、召回耗时、四类分组 |
| `03-import-second-run.log` | 样例 3（幂等导入） | 第二次跑 `data/import_seed.py`：写入 0 条、跳过 19 条 |
| `04-duplicate-blocked.log` | 样例 2（写前查重） | 重复记录被拦下，相似度 1.0，退出码 3 |
| `05-topics.log` | 台账 | 三个课题、19 条记录及四类计数 |
| `06-api-probe.log` | 技术结合核对 | 六个 PowerContext 接口的真实请求/响应结构（scopes / remember / search / entries.list / context.prepare / sources.content） |
| `07-demo.log` | 全链路一键演示 | `python app/cli.py demo`：起服务检查 → 选课题 → 生成卡片 → 模拟重复记录被拦 → 导出卡片 |
| `card-contest_ob-2026-qoder.md` | demo 导出的卡片副本 | 与 `02-card-contest.md` 同一课题、同一次运行形态 |

复现方式见 `../README.md` §4–§5。日志里的 `scope_id`、`entry_id`、`revision` 都是当次运行的真实值，
重新跑会得到新的 ID（因此不要把它们当固定断言，按「预期表现」核对即可）。

## qoder-dev/ —— Qoder 开发记录（**待人工补入**）

需要放进来（由在 Qoder 里开发的人补）：

| 期望文件 | 内容 |
| --- | --- |
| `01-需求拆解.png` | Qoder 里拆解项目/功能点的对话截图 |
| `02-编码.png` | Qoder 里完成一段真实改动的截图（含 diff） |
| `03-调试.png` | Qoder 定位并修复一个真实报错的截图 |
| `demo.mp4`（可选） | ≤3 分钟一镜到底演示：起 Server → 导入 → 生成卡片 → 查重拦截 |
| `README.md` | 每张图对应哪一步、Qoder 具体做了什么、Qoder 账号 UID |

格式要求：截图里不要出现真实 token、邮箱、手机号；UID 可以写，凭据不行。

## usage/ —— 使用效果材料（**待人工收集**）

站点「使用效果」区块目前展示的是**本机自动化实测数据**（卡片生成约 0.1 s、二次导入 19/19 跳过、查重相似度 1.0）。
真实用户数据收到后放这里，并在站点上注明来源：

- 使用人数 / 累计使用次数（Sites 访问统计截图，或自建访问日志）；
- 提效对比（同一件事，用之前 vs 用之后）；
- 问卷导出（CSV / 截图，隐去姓名与联系方式）。
