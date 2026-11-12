# 三道赛题的测试规则与验证判据

依据：本次用户提供的题面、当前仓库公开测试及实现。以下“隐式”指从合同推导的必要测试，不能据此宣称已获知官方隐藏测试。执行结果另见本轮验证报告；列出测试入口不等于测试已经通过。

## 共同规则

- 验证数据库内核实现，不能用应用层拼接结果或外部查询引擎替代。
- 改模型名、输入、主键、文件名和数据分布后仍应成立；不允许生产代码识别测试数据。
- Mock 可以配置协议、维度、延迟和故障；不能通过削弱断言或伪造响应来宣布产品通过。
- 正常返回、错误码、结果类型、顺序、映射、资源释放分别验证。请求失败后还能执行 SQL 只能证明恢复能力，不能单独证明没有资源泄漏。
- 公共测试、专项自建测试、源码审查、未验证项分开记录。首次失败、根因、最终命令和退出码应保留。
- 修改共享代码须覆盖普通 SQL 与既有功能。测试先跑最相关范围，再依据实际影响扩大。

## 赛题一：AI 函数增强（60 分）

| ID | 显式要求 | 必要边界 / 隐式测试 | 判据 |
|---|---|---|---|
| AI-01 | AI_PROMPT 支持 TEXT/LONGTEXT、JSON Array/Object | 长度不以 VARCHAR 上限截断；JSON 节点与 JSON 字符串分开；LOB 生命周期 | 类型、字节内容、Unicode/转义和渲染结果正确 |
| AI-02 | 嵌套、重复与非法占位符 | 同一下标重复出现的长度预算；负数、越界、溢出下标；替换文本不被再次解释；嵌套深度/循环资源边界 | 正确替换或按合同报错，不越界、不二次展开 |
| AI-03 | 单行/多行 EMBED，正整数 dimension | 0、负数、NULL、分数、字符串、溢出；省略 dimension 时改变 Mock 默认维度 | 显式维度完整传递；默认维度来自服务响应，不能固定为测试中的 3 或 768 |
| AI-04 | Embedding 返回 JSON、维度及元素校验 | 空向量、布尔/字符串/NULL/嵌套元素、非有限数、数量错误；缺失/重复/负/越界 index | 拒绝非法响应；合法乱序响应按 index 恢复 |
| AI-05 | COMPLETE 普通 Prompt/AI_PROMPT/JSON config/长文本 | NULL config、temperature/max_tokens 类型；缺字段/空 content/错误 shape/截断 JSON | 请求配置正确，响应按既有输出契约返回，失败不伪造结果 |
| AI-06 | Ollama Endpoint CRUD、大小写、空 Key、原生协议 | Provider 修改后路由刷新；空 Key 不外溢到其他 Provider；原生 `/api/generate`、`/api/embed` | 非流式请求；请求体、响应体与认证头符合 Provider 协议 |
| AI-07 | RERANK 字符串/对象数组、分批和全局映射 | 批边界、重复分数、原 ID、对象额外字段、非法文本字段；局部 index 不能当全局 index | 全局排序正确；同分稳定；原对象/ID 保留且无错位 |
| AI-08 | 跨行 EMBED 一个请求多输入 | 过滤、LIMIT、NULL、空批次、CASE 跳过、重复值、多批次、混合模型/维度、后续批失败 | 同时检查结果与 Mock 请求数/每次 inputs；不能逐行 HTTP 冒充批处理 |
| AI-09 | 网络/异常输入稳定性 | 超时、429、5xx、断连、响应丢失、错误后同会话重试 | 不崩溃、不错误覆盖、不继续使用已失败批次的结果 |
| AI-10 | 仓库官方 Endpoint DDL 附加契约：max_concurrency | CREATE/ALTER、1/1024 边界、0/1025/字符串/NULL 等非法值、无关 ALTER 保留配置、DBA 视图/DESC | 官方用例要求值 3→7、非法值报 11116 且不改旧值；元数据通过不能证明真实请求限流 |

公开入口：`unittest/sql/engine/expr/ob_expr_ai_prompt_test.cpp`、`test_ob_openai_utils.cpp`、`run_ai_function_enhancement.py`、`ai_function` mysqltest 套件（包含官方 `ai_model_endpoint_ddl.test`，不能仅因题面未单列字段而排除）。官方增强用例需要端口 8000 的 Mock；本轮自建 Mock 将默认维度设为显式配置，协议路径不决定维度。

## 赛题二：文件即数据库（按评分表 50 分）

题面 COPY 段仍写“原设计 30 分”，与评分表总计 50 分矛盾。本轮按全部功能条目验证，不自行推断平台如何折分。COPY 不另加分也不能忽略其正确性。

| ID | 显式要求 | 必要边界 / 隐式测试 | 判据 |
|---|---|---|---|
| FILE-01 | 原生 read_csv/read_json/read_ndjson/read_parquet | 命名参数、别名、无效参数、动态列元数据、DESCRIBE SELECT | 解析/解析后元数据一致，EXPLAIN 走 seekdb 原生算子 |
| FILE-02 | glob 仅发现文件，返回一列 file | 空匹配、目录、路径规范化、越界匹配 | 不暗中读取/合并内容，不泄露安全目录外路径 |
| FILE-03 | CSV 表头、UTF-8、LF/CRLF、引号/转义/字段内换行 | 空文件、空字段、末行无换行、quoted 与 unquoted NULL、坏行列数/引号 | 值与 NULL 语义正确；错误包含可定位文件/行信息 |
| FILE-04 | JSONL 扁平对象、全字段并集、缺字段 NULL、冲突处理 | 后段才出现字段、字段次序变化、全 NULL、混合类型；嵌套对象/数组 | 全量 schema 与数据一致；拒绝不支持结构，不能只读首段 |
| FILE-05 | Parquet footer、多 row group、nullable 基础类型、列裁剪 | PLAIN/字典等已支持编码、Snappy、空值、页边界、损坏长度/资源声明 | 正确还原值和 NULL，拒绝坏元数据，不超范围分配 |
| FILE-06 | 七类确定性推断与宽化，sample_size 仅 -1 | BIGINT 边界/溢出、DOUBLE、BOOLEAN、日期合法性、全 NULL；输入行次序变化 | 类型稳定，不发生静默整数回绕/截断；非法 sample_size 拒绝 |
| FILE-07 | 单文件表达式、WHERE/ORDER/LIMIT/GROUP/HAVING/聚合 | NULL 聚合、空结果、别名、类型转换、LIMIT 边界 | 与原生 SQL 语义一致，不能在 reader 内硬编码查询 |
| FILE-08 | INNER/LEFT/跨格式 JOIN | 重复键、未匹配 NULL 扩展、两侧过滤、nested-loop rescan | 行数、值、顺序合同正确，重扫不遗留游标或表头状态 |
| FILE-09 | 默认 OFF，开启仍校验 secure_file_priv | 绝对/相对路径、`..`、symlink、检查与 open 间替换、glob/COPY 同边界 | 不绕过目录授权，输入 reader 保持只读 |
| FILE-10 | 流式 batch/rescan、文件变化检测、资源上限 | 大文件内存增长、FD 释放、推断后替换/追加/修改、重扫前变更 | 数据不全量物化；变化按合同拒绝而不是返回混合版本 |
| FILE-11 | COPY table/query 输出 CSV，可读回 | header/delimiter/quote/escape/null 文本、Unicode、NULL、字段内换行 | 导出后 read_csv 保持字段内容和 NULL 语义 |
| FILE-12 | COPY 已有目标失败，查询失败清临时文件 | 普通已有文件、目录、悬空 symlink、并发创建目标；中途执行错误 | 发布必须 no-replace，旧目标不被覆盖，失败不留下可见半文件 |

公开入口：`unittest/sql/parser/test_file_sql_parser.cpp`、`unittest/sql/engine/basic/test_file_scan_utils.cpp`、`test_file_scan_options.cpp`、`test_file_parquet_hardening.cpp`，以及 `file_sql_basic.test` 与相邻 data/include。

官方文件部署使用 SSH/SCP 时，本地部署适配必须保持 SQL 与断言不变，并进行 golden 比较。`mysqltest --record` 成功只说明生成了实际输出，不代表与预期一致。

## 赛题三：异步 AI 列（按五项评分内容合计 50 分）

题面称“6 个”，实际评分表是五项（8+10+12+10+10）；末项标题重复写成条件重试，但内容是向量与索引。本轮按实际内容覆盖，不发明第六个模块。

| ID | 显式要求 | 必要边界 / 隐式测试 | 判据 |
|---|---|---|---|
| COL-01 | CREATE/ADD/查看定义，持久化表达式/依赖/配置 | MODIFY、已有行回填、同次 ADD 多列、拷贝/序列化/列 ID 重映射、重启、DROP 清理 | 定义与隐藏列一致；版本变化不会保留旧计算资格 |
| COL-02 | 函数/参数/维度/依赖校验及类型提示词 | 非 async、非法重试数、AI→AI 依赖、非法类型、类型转换失败 | 明确拒绝非法定义；合法结果写为目标 SQL 类型 |
| COL-03 | INSERT、依赖/主键 UPDATE 触发，无关 UPDATE 不触发 | 批量、零行、连续更新、同值更新、复合/字符串/二进制主键；标识符含反引号 | request/row 映射正确，无关更新零额外模型请求 |
| COL-04 | 数据、失效、任务同事务；提交后调用 | 事务内看见任务/NULL，但其他连接和 Mock 看不到未提交请求；ROLLBACK/语句失败 | 数据和任务一起回滚，回滚值不抵达上游 |
| COL-05 | DELETE 清任务且迟到结果不复活 | 领取前删、执行中删、删后重插同主键 | 不更新新行，不留下不可回收的旧任务 |
| COL-06 | 持久任务、并发领取、中断恢复、任务归属 | 租约到期重领、旧 owner release/publish、队列失败、组超扫描上限 | 不同主键不能因请求哈希碰撞而合组；领取完整组；过期 owner 不影响新 owner；大组不永久饥饿 |
| COL-07 | 同行同次变更所有 AI 列终态后一个事务发布 | 一列成功另一列重试；一列 READY 另一列最终 FAILED；缓存成功后重启 | 不出现部分发布；重试兄弟列时不无故重复成功推理 |
| COL-08 | 请求标识、定义版本、最新请求胜出 | 旧慢/新快、ALTER/MODIFY 中途、输入读取前已过期、发布时过期 | 调用前核对源资格；写回时同时核对 request/spec/owner，迟到结果不能覆盖 |
| COL-09 | 默认未完成/失败为 NULL，状态区分 PENDING/READY/FAILED | NULL 输入/合法 NULL 结果、最终失败、重试等待 | 不以结果是否 NULL 代替状态判断 |
| COL-10 | SESSION strict read，引用列的整列完整性 | WHERE 只选 READY 仍失败；常量假谓词/折叠仍检查原引用；别名、子查询、视图、计划缓存；SELECT/UPDATE/DELETE | 只检查语句实际引用的 AI 列；普通列/其他全 READY AI 列不受影响 |
| COL-11 | 按指定 AI 列、状态/主键/业务条件 RETRY，可重算 READY | `status` 伪列与反引号业务列区分、零行、非法语法、并发变更、失败回滚 | 仅所选列/行失效和入队，不误动其他结果 |
| COL-12 | 业务 SQL 不得直接赋值 AI 结果列 | INSERT/UPDATE/别名写法；内部发布路径与用户路径隔离 | 用户不能伪造 READY 值，内部写回仍参与原生事务/索引维护 |
| COL-13 | Embedding 与 HNSW/VSAG/ANN、失效和重算 | 提交前/后索引可见性、旧向量移除、新向量加入、回滚、删除、索引创建顺序 | 表值与索引一致，不以“最终有向量”替代中间可见性验证 |
| COL-14 | 故障与完成性能 | timeout/429/5xx/disconnect/响应丢失；同 URL 跨 Endpoint 并发 | 统计实际上游调用、提交到结果可见延迟、完成吞吐；不只统计入队 |

当前仓库五份公开 mysqltest 实际位于 `tools/deploy/mysql_test/test_suite/ai_column/`，不是题面中的 `ai_function/`。Mock 使用 19120～19124；并行自建场景使用不同端口。题面所列 AI-column C++ 单测与 `tools/ai_gateway/` 在当前检出中未找到时，必须标为缺失资产或自建覆盖，不能宣称已运行。

## 当前执行与保全策略

- 赛题一、二在主树 `2026-competition` 验证；AI 列沿用 `ai-column-wt`。初始未提交 patch 与新增文件已备份。
- Linux 容器内使用任务专属目录、数据库端口和 Mock；不终止无法确认归属的旧实例。
- 昂贵编译/链接串行，采用真实 production compile/link flags；不能用依赖 stub 冒充内核集成测试。
- 新增回归优先放既有 unittest/mysqltest 目录；不修改公开评分规则或削弱既有断言。
