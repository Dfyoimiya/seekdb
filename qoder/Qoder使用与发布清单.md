# Qoder 使用与发布清单（人工步骤）

> 本文件只列**必须在 Qoder 里由人完成**的动作。代码、数据、静态站已经在仓库 `qoder/` 下准备好，
> 但题面有两处硬要求无法由脚本代劳：**主要开发工作要在 Qoder 里完成并留证**、**网站必须用 Qoder Sites 发布**。
> 本文按"从零到能提测"的顺序写，每步都有验收标志。

---

## 0. 开工前确认（5 分钟，别跳过）

| 检查项 | 怎么查 | 不满足的后果 |
| --- | --- | --- |
| 用**个人账号**登录 Qoder CN | 账号菜单看是否有「组织/团队」标记 | **企业版无法设置公开访问**，站点评审打不开，直接卡基础验收第 1 条 |
| 记下 **Qoder 账号 UID** | Settings → Profile → Edit | 提交表要填；站点归属核对要用 |
| 客户端形态 | IDE 桌面端 / JetBrains 插件 / CLI 均可 | 但**证据最好留 IDE 的对话截图**，比 CLI 日志直观 |
| 2000 Credits 到账 | 账号额度页 | 影响能不能跑完整会话 |
| 能装 PowerContext 的机器 | Python 3.11+、uv、能访问 PyPI | 跑不通项目 = 基础验收第 2 条挂 |

> 记录一下：Qoder 版本号 ______ ／ UID ______ ／ 领取 Credits 日期 ______

---

## 1. 在 Qoder 里导入项目（10 分钟）

1. **先在本地准备好工作副本**（不要直接对着 `qoder/` 目录开会话，避免 Qoder 索引到大仓库）：
   ```powershell
   cd eco-work\qoder\powercontext
   git status                 # 确认在 2026-competition-ecosystem 分支、工作区干净
   ```
2. Qoder IDE → **Open Folder** → 选 `eco-work\qoder\powercontext`（整个仓库根，让 Qoder 看到 `qoder/` 目录的上下文），
   或在仓库根 `qoder/` 下单开一个窗口（推荐：会话更聚焦，索引更快）。
3. **关键动作**：在 Qoder 里对 `qoder/PROGRESS.md` 与 `qoder/README.md` 各问一次
   > "读一下 qoder/PROGRESS.md 和 qoder/README.md，说明这个项目现在做到哪一步、还缺什么。"
   这一步会让 Qoder 建立项目认知，**也是「需求拆解」环节的第一段证据**（截图）。

**验收标志**：Qoder 能正确复述项目是做什么的、用了 PowerContext 哪几个接口。

---

## 2. 用 Qoder 完成"真实开发动作"（40–90 分钟，必须留证）

题面明确：**仅用 Qoder 发布网站、项目在别处开发的作品不符合要求**。所以下面这些改动必须**在 Qoder 里发起**，
哪怕你心里已经知道答案——重要的是留下"Qoder 参与完成主要功能"的记录。

按顺序做，每条都截图（建议 IDE 全窗口，包含输入框与产出）：

### 2.1 需求拆解（截图 1–2 张）
在 Qoder 里提：
> 读 `qoder/README.md`，把「RelayNote」拆成 3 个可以独立验收的功能点，并说明每个功能点用到了 PowerContext 的哪个接口。

### 2.2 编码：加一个真正有用的功能（截图 2–3 张）
建议做下面任一条（都是本项目自然的下一步，代码量 30–80 行）：

| 候选题 | 在 Qoder 里怎么说 | 落地位置 |
| --- | --- | --- |
| **A. 卡片按时间倒序** | "`build_card` 里给每条记录带上 PowerContext 的 citation 版本号，并在卡片里按最新版本排在前面" | `app/relaynote/service.py` |
| **B. 记录支持标签** | "给 `add_record` 加 `--tag`，用 PowerContext 的 tag 能力把标签写进记忆，`search` 时按标签过滤" | `app/relaynote/pc.py` + `service.py` |
| **C. 导出周报** | "加 `cli.py export-weekly`：把本周新增的结论/待办导出成一页 Markdown 周报" | `app/cli.py` |
| **D. Web 端搜索框** | "本地 Web 加一个搜索框，调用 `/api/search` 展示命中条目与相关度" | `app/web/*` + `webapp.py` |

> 推荐 **A** 或 **C**：改动小、能立刻验证、和"提效"主题贴得紧。

**验收标志**：改完之后你能在终端里跑出效果（例如卡片顺序变了、周报文件生成了），并有一条 Qoder 的 diff 记录。

### 2.3 调试（截图 2–3 张）
制造一个真实问题再让 Qoder 修，例如：
> 我跑 `python app/cli.py card --topic contest:ob-2026-qoder` 时报错：`PowerContext POST /v1/context/prepare -> HTTP 422 ... extra_forbidden`。帮我定位并修复，要求兼容 1.2.0。

（提示：本项目历史里真踩过这个坑，见 `qoder/evidence/runs/06-api-probe.log` 与 `PROGRESS.md`。
如果你已经修过，可以换一个：把 `DUPLICATE_THRESHOLD` 调成 0.9 后重复记录漏判，让 Qoder 解释为什么会漏。)

### 2.4 把证据落盘
- 截图放 `qoder/evidence/qoder-dev/`，命名 `01-需求拆解.png`、`02-编码.png`、`03-调试.png`；
- 如果录屏，放 `qoder/evidence/qoder-dev/demo.mp4`（≤ 3 分钟，一镜到底更可信）；
- 在 `qoder/evidence/qoder-dev/README.md` 里写清每张图对应哪一步、Qoder 做了什么。

---

## 3. 在本机跑通并抓"运行证据"（20 分钟）

```powershell
cd eco-work\qoder\powercontext\qoder
python -m venv .venv
uv pip install --python .\.venv\Scripts\python.exe "powercontext[cli,server]==1.2.0"

# 终端 1
$env:POWERCONTEXT_HOME="$PWD\.pchome"; $env:POWERCONTEXT_SERVER_HTTP_PORT="8000"
.\.venv\Scripts\powercontext.exe server run

# 终端 2
$env:POWERCONTEXT_URL="http://127.0.0.1:8000"; $env:PYTHONIOENCODING="utf-8"
.\.venv\Scripts\python.exe data\import_seed.py
.\.venv\Scripts\python.exe app\cli.py card --topic contest:ob-2026-qoder --query "接手这个课题先做什么"
.\.venv\Scripts\python.exe app\cli.py web --port 8020 --open
```

要抓的三样东西（都要真跑，别用仓库里现有的截图冒充）：

1. **服务起得来**：`powercontext server run` 的启动日志截图；
2. **卡片出得来**：Web 界面截图 → `site/assets/screenshot-card.png`；
3. **查重拦得住**：右侧表单重复提交一条已有结论，截"疑似重复"提示 → `site/assets/screenshot-duplicate.png`。

> 有 Playwright 的机器可以直接：`python scripts/capture_screenshots.py --url http://127.0.0.1:8020`
> （本机沙箱禁止子进程管道，跑不了，所以这条路留给你的机器）

---

## 4. 用 Qoder Sites 发布项目网站（15 分钟）

1. Qoder 侧边栏 → **Sites** → **Add site**；
2. 两条路，任选：
   - **直接用现成静态站（推荐，最快最稳）**：把 `qoder/site/` 里的 `index.html` + `style.css` + `assets/` 交给站点任务，
     提示词参考：
     > 这是一个静态展示站，源码在 `qoder/site/`（index.html + style.css + assets/）。
     > 请原样发布，不要改内容；图片放在 `site/assets/`，`screenshot-card.png` 与 `screenshot-duplicate.png` 是演示截图。
   - **让 Qoder 生成后我再贴内容**：选 Landing page 模板，然后把 `site/index.html` 的文案贴进去。
3. 右侧 **Sites** 面板预览 → 用 **Annotate** 微调（点元素写批注）；
4. 点 **Publish** → 等状态变 **Published**；
5. **Share → Change access scope → `Anyone can access`**，并确认勾上 **Allow public access**；
6. 点 **Visit** 打开，复制地址；
7. **用无痕窗口再打开一次**（题面要求），确认未登录可见。

**验收标志**：无痕窗口能打开，且地址是 `https://` 公网可访问的站点地址。

> 注意三条官方限制：
> - 个人 **Free 版只支持静态站**，不要试图在站点里调数据库或跑后端；
> - 站点**改完要重新点 Publish** 才更新线上版本；
> - 评审结束前**不要删站、不要停站**。

---

## 5. 回填（10 分钟）

把 URL 填到这些地方，别只填在提交框里：

| 位置 | 填什么 |
| --- | --- |
| 测试平台 600078 提交表单 | 站点 URL（`workUrl`）、仓库地址、**Qoder 账号 UID** |
| 仓库根/`qoder/README.md` 顶部 | 加一行「项目网站：<URL>」 |
| `qoder/PROGRESS.md` 更新日志 | 记录发布时间与 URL |
| `qoder/site/index.html` | 若换过仓库地址，替换页头与页脚里的仓库链接 |

**提交前自检清单**：

- [ ] 无痕窗口能打开站点
- [ ] 站点上有：简介 / 解决的问题 / 核心功能 / 截图或录屏 / 仓库链接 / 体验入口 / 使用效果
- [ ] 站点可见范围 = 任何人都可访问（Allow public access 已勾）
- [ ] 仓库里 `qoder/` 下代码、数据、README、证据齐全，且能按 README 复现
- [ ] `qoder/evidence/qoder-dev/` 有需求拆解 / 编码 / 调试三段截图
- [ ] 提交表已填 Qoder UID
- [ ] 没有提交任何真实凭据（token / 密码 / 私钥）

---

## 6. 常见坑

| 坑 | 说明 |
| --- | --- |
| 用企业版账号发站 | 只能组织内可见，评审打不开 → 必须个人账号 |
| 改完内容没重新 Publish | 线上还是旧版本 |
| 把交互 demo 部署到 Sites | Free 版无数据库与存储，交互只能在本地跑 |
| 只截了 CLI 日志当开发记录 | 评审更认 IDE 对话截图（能看到 Qoder 干了什么） |
| 截图里有真实 token/邮箱 | 打码或重录，别把凭据发上去 |
| 忘记填 UID | 提交材料明确要求，用于核对站点归属 |
