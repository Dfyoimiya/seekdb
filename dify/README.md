# 记忆侦探事务所 · Memo Detective Agency

> 600076 · Just for Fun —— 用 Dify 做一个好玩的智能应用
> Dify **1.18.0** + **seekdb**（元数据库 + 向量库）

---

## 1. 一句话

**把个人笔记变成档案库：你报一个"我明明记得记过"的模糊案情，它用混合检索在你的笔记里找线索，出具「结案报告 + 证据卡」；如果确实没有，它直接告诉你「查无此案」——绝不编造。**

---

## 2. 玩法：为什么它好玩

### 2.1 你在扮演谁

你是委托人。你走进「记忆侦探事务所」，手里只有一个模糊的记忆：

> 「我好像在哪记过一个关于 Docker 网络的知识点？」
> 「上次那个端口映射不生效，我是怎么查出来的？」

### 2.2 事务所怎么接案

| 环节 | 发生什么 | 你看到什么 |
|---|---|---|
| **报案** | 你输入模糊问题 | — |
| **检索** | Dify 用混合检索（向量语义 + 全文关键词）在你的笔记库（seekdb）里找线索 | — |
| **判定** | 有线索 → 走推理；无线索 → 走拒答 | — |
| **结案** | 侦探只依据检索到的档案作答，每条结论标注 `[档案N]` | 「结案报告」 |
| **取证** | 给出每份用到的档案 | 「证据卡」：标题 / 日期 / 逐字原文 / 匹配理由 |

### 2.3 三个让人想试的点

1. **「证据卡」让检索看得见。** 每条结论都带 `[档案1]` 这样的角标，下面附逐字原文。
   你一眼就能核对：AI 是**真的翻了你的笔记**，还是在自己编。
2. **「查无此案」是反直觉的设计。** 问一个库里绝对没有的东西（比如"火星车怎么换轮胎"），
   它会明确拒答，并给你改写建议。**主流 RAG 会硬凑答案，这里不会。**
   这也是评审最省力的验证方式：30 秒就能确认"检索是真的在起作用"。
3. **模糊提问越模糊越有戏。** 说"我好像记过一个关于网络的"，比说"Docker 端口映射"
   更能体现向量检索的价值——字面上一个词都不重合，语义上却找得到。

### 2.4 为什么它也不只是玩具

它就是一个**第二大脑检索器**：笔记越乱、越久、越记不清，它越有用。
提示词里写死了「只能使用档案摘录作答，摘录没写的就写"档案未记载"」，
所以它不会给你一份看起来很专业、实际是编的排错步骤——而这在排查线上故障时是要命的。

---

## 3. 技术分工：Dify 和 seekdb 各自干了什么

题面要求指定技术**必须实际发挥作用**，不能只是装上、测个连接。本作品的分工如下。

### 3.1 Dify（必选）—— 承担全部流程编排

工作流 6 个节点、5 条边，一次对话完整跑完：

```
开始(报案)
   │
   ▼
知识检索(检索笔记档案)        ← 调用 seekdb 向量库
   │
   ▼
条件分支(是否找到线索)
   ├── true  ──► LLM(侦探推理) ──► 回答(出具结案报告)
   └── false ──► 回答(查无此案)   ← 固定文案，不过模型，所以永远不会编
```

Dify 承担了：输入处理、检索调用、条件判断、模型调用、结果输出——题面 2.2 列的每一项。
DSL 见 [`app.dsl.yml`](app.dsl.yml)。

### 3.2 seekdb —— 同时承担两个角色（这是本方案的关键）

| 角色 | 怎么配置 | 为什么这么选 |
|---|---|---|
| **① Dify 元数据库** | `DB_TYPE=mysql`<br>`DB_HOST=seekdb` `DB_PORT=2881`<br>`DB_DATABASE=dify` | 题面明文："**支持使用 seekdb 作为自行部署 Dify 时使用的数据库**……只要 seekdb 实际承担所声明的数据存储职责……**无需在工作流中额外增加直接调用 seekdb 的节点**" |
| **② Dify 向量库** | `VECTOR_STORE=oceanbase`<br>`OCEANBASE_VECTOR_HOST=seekdb`<br>`OCEANBASE_ENABLE_HYBRID_SEARCH=true` | 笔记向量化、混合检索全部落在 seekdb；本作品"模糊提问也能找到"就靠它的向量+全文融合检索 |

一个 seekdb 实例同时当"数据库"和"向量库"，**没有引入任何额外存储服务**，
`docker-compose.yml` 里也没有 PostgreSQL / Weaviate。

### 3.3 为什么不用 PowerContext

题面是「seekdb、PowerContext **至少选一种**」。本作品选了 seekdb，原因：

- seekdb 的举证是**部署层可见**的（`docker ps`、`SHOW DATABASES`、迁移日志），
  评审不需要额外信任一段"记忆写入/召回"的叙事；
- PowerContext 的官方 Dify 插件目前是**实验性源码、未上架 Marketplace**，
  评审环境装不上就会直接卡在基础验收——复现风险太高。

这是主动的取舍，不是遗漏。

---

## 4. 版本清单

| 组件 | 版本 | 备注 |
|---|---|---|
| Dify | **1.18.0** | `langgenius/dify-api:1.18.0` / `dify-web:1.18.0` |
| Dify Plugin Daemon | **0.6.11-local** | Dify 1.x 的模型供应商是插件，必须有 |
| Dify Sandbox | **0.2.15** | 本应用未用 Code 节点，可选 |
| DSL 版本 | **0.7.0** | 与 Dify 1.18.0 对应 |
| seekdb | `oceanbase/seekdb:latest` | 官方尚未发布稳定语义化 tag；拉取后建议按 digest 锁定 |
| Redis | `redis:6-alpine` | Celery broker |
| MySQL 客户端镜像 | `mysql:8.0` | 仅用于一次性建库（`seekdb-init`） |
| Python（跑脚本） | 3.9+ | 仅标准库，无需 pip 安装 |
| 模型服务 | Chat：任意 OpenAI 兼容<br>Embedding：任意可用 | 见 §5.3 |

**资源建议**：≥ 4 核 8 GB 内存，磁盘 ≥ 20 GB。seekdb 默认给 4 GB。

---

## 5. 从零到体验：完整命令

> 下面的命令假定你在本目录（`dify/`）下执行。
> 全程只需要改 `.env`，不需要改任何代码。

### 5.1 前置条件

- Docker 20.10+ 与 Docker Compose v2（`docker compose version` 能输出即可）
- 一个可用的 Chat 模型 API Key（DeepSeek / OpenAI / 通义 / 智谱 任选）
- 一个可用的 **Embedding** 模型（**必须**，否则知识库无法建索引）
  - 注意：Chat 和 Embedding 可以来自**不同**供应商，Dify 里分别装插件即可
- 能访问 Docker Hub、Dify Marketplace（或提前配好镜像加速）

### 5.2 启动 Dify + seekdb

```bash
cd dify/                                  # 本目录
cp .env.example .env

# 生成一个随机 SECRET_KEY，替换 .env 里的 CHANGEME 占位
python3 -c "import secrets,base64;print(base64.b64encode(secrets.token_bytes(42)).decode())"
# 把输出填进 .env 的 SECRET_KEY=，同时改掉 INIT_PASSWORD

# 启动（--profile seekdb 是启动 seekdb 的开关，必须带）
docker compose --profile seekdb up -d
```

首次启动要拉镜像 + 建库 + 跑数据库迁移，**大约 3–8 分钟**，属正常。

确认 seekdb 真的建好库了（这一步同时是 seekdb 的读写证据）：

```bash
docker exec seekdb mysql -h127.0.0.1 -P2881 -uroot -pdifyai123456 -e "SHOW DATABASES;"
```

应当看到 `dify` 和 `dify_plugin` 两个库。

确认 Dify 迁移完成：

```bash
docker compose logs api | grep -i "migration"
# 期望看到迁移成功的日志；若还停在等待数据库，再等 1–2 分钟
```

健康检查：

```bash
curl -s http://localhost:5001/health          # 期望 ok
docker compose ps                              # 各服务应为 running/healthy
```

### 5.3 配置模型

打开 **http://localhost:3000**，用 `INIT_PASSWORD` 设置管理员账号。

然后 **设置 → 模型供应商**：

1. 安装 **Chat 模型**插件（如 DeepSeek / OpenAI / 通义千问），填 API Key；
2. 安装 **Embedding 模型**插件并填 Key（可以和 Chat 同一家，也可以不同）。

> 两个都要配。只配 Chat 不配 Embedding，知识库会建不了索引。

### 5.4 初始化知识库（数据 → seekdb）

#### 方式 A（推荐）：脚本一键导入

1. 在 Dify 界面 **知识库 → 创建知识库**，名字填 `记忆侦探事务所·笔记库`，
   索引方式选 **高质量（High Quality）**，Embedding 模型选你刚配好的那个。
2. 创建后进入知识库 → **API** 页面，创建一个**知识库 API Key**（`dataset-` 开头）。
3. 记下知识库 ID（浏览器地址栏 `/datasets/<这段就是 ID>`）。

```bash
export DIFY_BASE_URL="http://localhost:5001/v1"
export DIFY_DATASET_API_KEY="dataset-你刚才的key"
export DATASET_ID="你的知识库ID"

# 先确认数据文件是最新的（可选，仓库里已带生成好的 笔记库.txt）
python3 scripts/build_dataset.py

# 导入 + 自动做一次混合检索冒烟测试
bash scripts/import.sh
```

脚本会自动：

- 用**自定义分段符 `===`** 导入 30 条笔记（一条笔记 = 一个分段，保证标题和正文不被切开）；
- 等索引完成；
- 跑一次 `hybrid_search` 冒烟测试，期望 Top-1 命中 `N-02《Docker 端口映射不生效的排查顺序》`。

**这一步的输出就是 seekdb 混合检索在工作的运行证据，建议截图留存。**

#### 方式 B：纯界面操作（不想用 API Key 时）

1. 建知识库时同上，索引方式选高质量；
2. 进入知识库 → **添加文档** → 选 **文本文件** → 上传 `data/笔记库.txt`；
3. 分段设置选 **自定义**，分隔符填 `===`，最大分段长度 `800`，重叠 `0`；
4. 预处理勾选「替换连续空格/换行」，保存并等待索引完成。

### 5.5 导入 DSL 并重新绑定知识库

1. Dify 界面 → **工作室 → 导入 DSL 文件** → 选本目录的 [`app.dsl.yml`](app.dsl.yml)。
2. 导入后打开应用，点进 **「检索笔记档案」** 节点 → **知识库** 处
   **重新选择** `记忆侦探事务所·笔记库`（DSL 里存的是占位 ID，导入后必须重选）。
3. 点进 **「侦探推理」** 节点 → **模型** 处重新选择你的 Chat 模型
   （默认写的是 DeepSeek，你装的是哪家就选哪家）。
4. 右上角 **发布 → 发布更新**。

> DSL 不包含知识库内容，也不包含 API Key，所以第 2、3 步的重绑是**每次导入都必做**的。
> 忘做第 2 步的典型症状：一问就「查无此案」（因为检索节点没有知识库可查）。

### 5.6 开始体验

在工作流应用页面直接对话，试这三句：

| 输入 | 期望 |
|---|---|
| `我好像在哪记过一个关于 Docker 网络的知识点？` | 结案报告 + 证据卡（含 N-01/N-02/N-03） |
| `端口映射不生效怎么查？` | 命中 N-02，给出排查顺序 |
| `怎么给火星车换轮胎？` | **查无此案** + 改写建议 |

完整的三组验证样例（初始条件 / 输入 / 操作 / 预期表现）见 [`验证样例.md`](验证样例.md)。
评审速览见 [`评审体验指南.md`](评审体验指南.md)。

---

## 6. DSL 说明

### 6.1 文件清单与导入顺序

只有一个文件，无依赖顺序问题：

| 文件 | 用途 | 导入顺序 |
|---|---|---|
| `app.dsl.yml` | 完整 Chatflow 应用（6 节点 / 5 边 / 变量 / 知识库引用） | 唯一文件，直接导入 |

`dependencies: []` —— 本应用**不依赖任何自定义插件**，只用 Dify 内置节点。

### 6.2 适用版本

- 目标：**Dify 1.18.0**，DSL `0.7.0`
- 用更低版本导入会提示「DSL 版本较新」，通常仍可导入但需自行核对节点字段
- 用更高版本导入会走迁移流程，建议就近选择 1.18.x

### 6.3 需要重新绑定的东西

| 需要重绑 | 位置 | 原因 |
|---|---|---|
| 知识库 | 「检索笔记档案」节点 | DSL 只存 dataset_id，不含知识库内容；且 ID 因实例而异 |
| Chat 模型 | 「侦探推理」节点 | DSL 存的是模型名，不含 API Key，也不保证你装了同一家 |

工作流里没有 HTTP 节点、没有代码节点，所以**没有服务地址要改、没有代码要改**。

---

## 7. 目录结构

```
dify/
├── app.dsl.yml            # Dify 应用 DSL（唯一需要导入的文件）
├── docker-compose.yml     # Dify 1.18.0 + seekdb 一体化编排
├── .env.example           # 环境变量模板（复制成 .env 后改占位值）
├── README.md              # 本文件：完整复现步骤
├── 验证样例.md            # 3 组「初始条件/输入/操作/预期表现」
├── 评审体验指南.md        # 评审 5 分钟速览
├── 自查.md                # YAML 合法性 / 字段自洽性检查结果
├── PROGRESS.md            # 制作过程记录
├── data/
│   ├── README.md          # 数据说明与替换方法
│   ├── 示例数据.csv       # 30 条笔记（数据源，可直接编辑）
│   └── 笔记库.txt         # 导入用文件（由 CSV 生成，一条笔记一个分段）
└── scripts/
    ├── build_dataset.py   # CSV → 笔记库.txt，带数据校验
    └── import.sh          # 导入知识库 + 混合检索冒烟测试
```

---

## 8. 已知限制

| 限制 | 说明 / 影响 | 规避 |
|---|---|---|
| seekdb 镜像没有稳定 tag | 上游只提供 `latest`，不同时间拉到的版本可能不同 | 拉取后记录 digest，写进 `docker-compose.yml` |
| `score_threshold=0.35` 是经验值 | 阈值过高 → 该命中的也「查无此案」；过低 → 该拒答的也硬答 | 在「检索笔记档案」节点调该值；样例 3 最能暴露问题 |
| 单轮检索，无多轮追问 | 追问"那第二条呢"时，检索仍只用当前这句 | 一次问完整一点；或后续加「查询改写」节点 |
| 结构化元数据过滤默认关闭 | 想按年份/标签过滤需手动开 `metadata_filtering_mode: manual` 并配条件 | 属于进阶玩法，不影响基础体验 |
| 中文分词依赖 seekdb 的全文解析器 | 其它语言效果未验证 | 换英文语料时把 `OCEANBASE_FULLTEXT_PARSER` 改掉 |
| 未做鉴权与多租户 | 单人本地体验定位；应用默认「仅自己可见」 | 公网部署前务必改密码、关闭注册 |
| 无 `ssrf_proxy` / `nginx` | 精简掉了，直接用 5001/3000 端口 | 生产部署请补回官方 compose 的这两个服务 |
| 未使用 PowerContext | 题面允许二选一，本作品选 seekdb | 如需记忆能力，可后续叠加 PowerContext HTTP 节点 |

---

## 9. 排错

| 现象 | 原因 | 处理 |
|---|---|---|
| `api` 一直重启，日志报连不上数据库 | seekdb 尚未 healthy，或 `dify` 库没建成 | `docker compose logs seekdb-init`；确认 `docker exec seekdb mysql ... -e "SHOW DATABASES;"` 有 `dify` |
| 日志停在 `Waiting for database` | 首次迁移慢（1–2 分钟） | 再等等；确认 `SEEKDB_MEMORY_LIMIT` ≥ 4G |
| 知识库建不了索引 | 没配 Embedding 模型 | 设置 → 模型供应商，装 Embedding 插件 |
| 导入 DSL 后一问就「查无此案」 | 没重绑知识库（最常见） | 「检索笔记档案」节点重新选知识库 |
| 什么都「查无此案」 | `score_threshold` 太高，或索引没建完 | 调低阈值到 0.2；确认知识库文档数 ≥ 1 |
| 全是「查无此案」但检索节点有结果 | 条件分支运算符写错 | 确认是 `not empty` 作用在 `retrieval.result` 上 |
| `docker compose up` 报 profile 相关错误 | 漏了 `--profile seekdb` | 命令必须带 `--profile seekdb` |
| 插件装不上 | 无法访问 Marketplace | 配 `MARKETPLACE_API_URL` 镜像，或离线导入 `.difypkg` |

---

## 10. 复用与来源声明

- `docker-compose.yml` 的 seekdb 服务定义、镜像版本与关键环境变量
  **参考了 `oceanbase/dify-on-mysql` 仓库中 `docker/docker-compose.yaml` 的 `seekdb` 段**
  （Dify 1.18.0），并按本作品需要精简了服务集合、补上了建库与服务依赖。
- Dify 节点字段结构参照 Dify 1.18.0 源码中的官方测试夹具
  （`api/tests/fixtures/workflow/*.yml`）核对，未直接复制任何工作流。
- 30 条笔记数据为本作品原创编写，无第三方版权素材。
- 本仓库不包含任何真实 API Key、密码或凭据；`.env.example` 全部为占位值。

---

## 11. 交付物对照（题面 4.1–4.4）

| 题面要求 | 本仓库对应 |
|---|---|
| 4.1 Dify DSL（全部文件 + 用途 + 导入顺序 + 适用版本 + 重绑步骤） | `app.dsl.yml`；§6 |
| 4.2 运行说明（创意/玩法/分工/版本/完整步骤/入口/网络/资源/限制） | §2 §3 §4 §5 §8 |
| 4.3 验证样例与运行证据 | `验证样例.md`；`scripts/import.sh` 的冒烟输出；`评审体验指南.md` |
| 4.4 seekdb 部署补充（版本/用途/配置/初始化/读写验证） | §4 §5.2；`docker-compose.yml`；`docker exec seekdb mysql ... "SHOW DATABASES"` |
| 4.4 知识库数据或初始化方式 | `data/`；`scripts/build_dataset.py`；`scripts/import.sh` |
