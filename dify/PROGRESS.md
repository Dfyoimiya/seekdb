# PROGRESS — 600076 Dify 智能应用交付进度

> 交付目录：`eco-work/dify/powercontext/dify/`
> 分支：`2026-competition-ecosystem`（在已 clone 的仓库内操作，**未 push**）
> 最后更新：2026-10-26 23:50
> 状态：**可提交**

---

## 0. 环境事实（已核实，非推测）

| 项 | 值 | 核实方式 |
|---|---|---|
| powercontext 仓库 | `eco-work/dify/powercontext`，分支 `2026-competition-ecosystem` | `git branch --show-current` |
| `dify/` 初始状态 | 仅 `.gitkeep` | `Get-ChildItem` |
| Dify 源码参考副本 | `eco-work/dify/dify-on-mysql`，版本 **1.18.0**（`dify-api:1.18.0`、`dify-web:1.18.0`、`plugin-daemon:0.6.11-local`、`sandbox:0.2.15`） | 读 `docker/docker-compose.yaml` |
| Dify DSL 版本常量 | `CURRENT_APP_DSL_VERSION = "0.7.0"` | `api/constants/dsl_version.py` |
| seekdb 镜像 | `oceanbase/seekdb:latest`，端口 `2881`，卷 `/var/lib/oceanbase`，env `ROOT_PASSWORD`/`MEMORY_LIMIT`/`REPORTER` | 同上 compose 的 `seekdb` 服务块 |
| 知识库 API | `POST /v1/datasets`、`/document/create-by-text`、`/retrieve` 均存在 | `api/controllers/service_api/dataset/*.py` |
| Python | 3.11.9 + PyYAML 6.0.1 | `python -c "import yaml"` |
| Docker | **本机不可用** → 不启动 Dify，只交付可复现配置 | `docker --version` 失败 |
| bash | **沙箱内不可用**（`couldn't create signal pipe`）→ 未能 `bash -n` | 实跑 `bash --version` |

---

## 1. 计划 + 进度

| # | 步骤 | 产出 | 状态 |
|---|---|---|---|
| 1 | 读三份必读资料 + 摸清环境事实 | — | ✅ |
| 2 | 写 PROGRESS.md 并持续更新 | `PROGRESS.md` | ✅ |
| 3 | 定创意 + 技术结合点 | 见 §2 | ✅ |
| 4 | DSL 应用定义 | `app.dsl.yml` | ✅ PyYAML 解析 + 图结构自检通过 |
| 5 | 数据集与初始化 | `data/示例数据.csv`（30 条）、`data/笔记库.txt`、`data/README.md`、`scripts/build_dataset.py`、`scripts/import.sh` | ✅ |
| 6 | 部署编排 | `docker-compose.yml`（9 服务）、`.env.example` | ✅ seekdb 挂 `--profile seekdb` |
| 7 | 复现说明 | `README.md` | ✅ |
| 8 | 验收材料 | `验证样例.md`、`评审体验指南.md` | ✅ |
| 9 | 自查 | `自查.md` + `scripts/selfcheck.py` | ✅ 55 项全 PASS |
| 10 | 仓库卫生 | `.gitignore` | ✅ 排除 `.env` / `volumes/` / 中间态 |

### 交付清单（15 个文件，约 130 KB）

```
dify/
├── app.dsl.yml             14123B     Dify Chatflow DSL（唯一需导入的文件）
├── docker-compose.yml       9491B     Dify 1.18.0 + seekdb 编排
├── .env.example             5453B     环境变量模板
├── .gitignore                302B
├── README.md               16634B     完整复现步骤
├── 验证样例.md              9408B     3 组「初始条件/输入/操作/预期表现」
├── 评审体验指南.md          6970B     评审 5 分钟速览
├── 自查.md                 10353B     真实自检结果 + 未验证项
├── PROGRESS.md              4617B     本文件
├── data/
│   ├── README.md            2687B
│   ├── 示例数据.csv        10015B     30 条笔记（数据源）
│   └── 笔记库.txt          10819B     导入用（一条笔记一个分段）
└── scripts/
    ├── build_dataset.py     3877B     CSV → 导入文本，带校验
    ├── import.sh           10049B     导入 + 混合检索冒烟测试
    └── selfcheck.py        17571B     55 项自动化自检
```

---

## 2. 创意与技术结合点

### 创意：记忆侦探事务所（Memo Detective Agency）

**一句话**：把个人笔记变成档案库，你报一个"我明明记得记过"的模糊案情，
它用混合检索在笔记里找线索、出「结案报告 + 证据卡」；找不到就直接「查无此案」，绝不编造。

**为什么好玩**

- 办案框架把"找笔记"这件琐事变成侦探游戏：报案 → 检索 → 结案报告。
- **证据卡**（标题 / 日期 / 逐字原文 / 匹配理由）让"AI 真的翻了我的笔记"这件事看得见、可 grep 核对。
- **「查无此案」是反直觉的设计**：主流 RAG 会硬凑答案，本应用在检索为空时明确拒答并给改写建议。
  评审输入库里没有的问题（如"火星车轮胎"）会立刻看到这个分支 —— 证明"检索是真的"最有力的 30 秒。

**为什么实用**：这就是第二大脑 / 个人知识库检索，是题面示例"个人资料/笔记的语义检索问答"的玩法化版本。

### 技术分工（严格对应题面 2.2 的三行要求）

| 技术 | 在作品中的实际作用 | 举证材料 |
|---|---|---|
| **Dify（必选）** | 承担全部编排：输入 → 知识检索 → 分支判定 → 模型生成 → 输出。6 节点 5 边 | `app.dsl.yml`；工作流运行日志 / 节点执行记录 |
| **seekdb（选定）** | **两个角色**：① Dify 元数据库（`DB_TYPE=mysql` / `DB_HOST=seekdb` / 2881）；② Dify 向量库（`VECTOR_STORE=oceanbase`）——笔记向量化与检索全部落在 seekdb | `docker-compose.yml` + `.env.example`；`docker exec seekdb mysql ... "SHOW DATABASES"`；`import.sh` 的 `hybrid_search` 冒烟输出 |
| **PowerContext** | 未使用（题面"二选一"，选 seekdb 以降低复现风险） | — |

> 依据题面：「只要 seekdb 实际承担所声明的数据存储职责……**无需在工作流中额外增加直接调用 seekdb 的节点**」。本方案正是这条宽限条款的典型用法。

---

## 3. 关键决策记录

1. **不启动 Dify、不装重型依赖**：本地无 Docker，且任务明确禁止真跑。
   交付物以「配置正确 + 文档完整 + 自动自检通过」为标准，未验证项在 `自查.md` §4 如实列出。
2. **DSL 目标版本定为 Dify 1.18.0 / DSL 0.7.0**：以 `dify-on-mysql` 源码副本的实际版本为准，
   节点字段对照官方测试夹具（`api/tests/fixtures/workflow/*.yml`）核对，不靠记忆。
3. **seekdb 承担两个角色**（都可在部署层举证，无需工作流节点）：元数据库 + 向量库。
4. **不用 PowerContext**：官方 Dify 插件为实验性源码、未上架 Marketplace，评审环境复现风险高。
5. **不引入 postgres / weaviate / qdrant**：否则"seekdb 当向量库"会被 `docker compose ps` 一眼识破。
   这条已写进 `selfcheck.py` 作为硬性检查项。
6. **一条笔记 = 一个分段**（自定义分隔符 `===`）：保证标题/日期与正文同 chunk，证据卡才拿得到标题和日期。
7. **拒答分支不接 LLM**（固定文案 Answer 节点）：让"不编造"成为结构保证，而不是提示词祈愿。
8. **精简掉 nginx / ssrf_proxy**：减少评审踩坑点，直接暴露 5001 / 3000，已在 README §8 列为限制。

---

## 4. 已知风险 / 待人工验证

按风险排序，完整 9 条见 `自查.md` §4。最高三条：

1. **`docker compose --profile seekdb up -d` 实际能否起来**，以及 seekdb 能否跑完 Dify 的**全部 MySQL 迁移**（本机无 Docker，未实测）。
2. **`app.dsl.yml` 能否在 Dify 1.18.0 界面成功导入**（`version: 0.7.0`）。
3. **`scripts/import.sh` 的 bash 语法**（沙箱内 bash 不可用，只校验了 6 段内嵌 Python 可编译）。

---

## 5. 交付结论

- **可提交状态**：DSL 解析通过、图结构自洽、compose 与 `.env.example` 变量 100% 对应、
  数据 30 条与导入文本分段数一致、全仓库未发现疑似真实密钥。
- **未做**：未实际启动 Dify / seekdb；未 git push；未登录任何平台。
- **修改范围**：仅 `eco-work/dify/powercontext/dify/` 目录，未触碰 `资料库/`、`seekdb/`、其他 `eco-work/*`。
