# AI COLUMN 执行链路与独立复核

基线为独立工作树 `ai-column-wt` 的 `codex/ai-column` / `204219743`。原团队的五项官方 mysqltest 通过记录对应二进制 MD5 `91646a188d7e8d7d6c75c905ba3596b4`；本轮新增修复尚未提交。`582c9c3e41a5e597c04fa95babf4dca9` 已独立通过官方五项、IR-01～07、WCS-01/02 和 SQL 转义专项；随后反向 DDL 验证又确认离线重排缺陷，仍在修复。

## 核心代码与执行链路

| 阶段 | 核心文件（相对 AI COLUMN 工作树） | 责任与必须保持的不变量 |
|---|---|---|
| 语法与定义 | `src/sql/parser/sql_parser_mysql_mode.y`、`src/sql/resolver/ddl/ob_ddl_resolver.cpp`、CREATE/ALTER resolver | 识别 AI COLUMN / RETRY / SHOW；校验 async、函数、依赖、维度和返回类型；保留状态伪列与引用业务列的区别 |
| Schema 与目录 | `src/share/schema/ai_column_schema.*`、`ai_column_sql_service.*`、`src/rootserver/ob_ddl_service.cpp` | 保存定义版本、依赖和三个隐藏列；Schema 变更后回填已有行 |
| 业务写入 | `src/sql/engine/dml/ob_table_modify_op.*`、`ob_ai_column_dml_helper.h` | 同一业务事务中把受影响结果置 NULL、状态置 PENDING，并写持久任务；仅提交后对后台可见 |
| 领取 | `src/observer/ai_column/ob_ai_column_task_operator.*`、`ob_ai_column_worker_service.*` | 按行变更领取完整组，限制后台并发；claim token 约束领取、缓存、发布和删除 |
| 模型与发布 | `src/observer/ai_column/ob_ai_column_worker_processor.*` | 检查 request/spec，执行已有 AI 函数协议，持久保存终态；全组终态后一个事务发布成功或最终失败状态并清理任务 |
| 严格读取 | `src/sql/ob_sql.cpp`、`src/sql/engine/ob_physical_plan.*`、`src/sql/ob_result_set.cpp` | 计划保存原语句引用列，每次执行（含缓存命中）检查整列状态；普通列不受影响 |
| 手动重试 | `src/sql/engine/cmd/ob_table_executor.cpp` | 按条件选行，仅重新生成指定 AI 列；内部 UPDATE 仍通过原生事务与 DML 任务链 |
| 向量一致性 | 同一 DML 失效与 worker 发布路径，沿用原生向量索引维护 | 失效时移除旧向量，结果发布时维护新向量，回滚恢复原可见性 |

执行顺序为：SQL 定义 → Schema/目录 → 业务 DML 与任务原子提交 → 后台领取 → 输入/版本核对 → 模型调用与类型校验 → 分组缓存/重试 → 全组终态原子发布。外部模型调用不在业务事务内。

## 本轮已复现的缺陷与修复设计

1. **ALTER 回填请求碰撞。** 旧代码用 `CRC32(主键与版本)` 作为请求编号，而后台按 `(table_id, request_id)` 分组。合法字符串主键 `CyYzE9eYoPXlxeQK` 和 `gZ5UHoGXnXvwiwBB` 的 CRC32 相同。实测只有第一行输入反复抵达 Mock（已观测 74 次），第二行没有得到结果。修复为每行生成独立请求编号，同一 ALTER 影响的兄弟 AI 列复用该行编号。
2. **回填任务与行状态有可见性窗口。** 原来先提交任务、再单独更新 request/spec；worker 在中间读取旧 stamp 可把新任务当作过期任务清除。修复为同一事务内先更新受影响行，再创建任务；失败重试整个事务。新增列保留业务 DML 已创建的合法任务。
3. **严格读取被优化消除绕过。** `SELECT COUNT(*) ... WHERE result IS NULL AND 1=0` 在有未就绪行时返回 0，没有报 11120。原实现到 codegen 时才取引用，谓词已被优化器删除。修复为在优化前保存原语句的引用，执行前仍按整列检查。
4. **动态 SQL 转义错误。** 合法反引号标识符及含反斜杠/单引号的字符串主键导致 INSERT 1064 或后台长期 PENDING。修复统一标识符转义和不依赖 SQL mode 的字符串编码，覆盖 DML、RETRY、worker、严格读取与回填；二进制主键保留二进制值。

5. **分区无符号主键重试错误。** `BIGINT UNSIGNED` 最大值首次回填成功，但 RETRY 报 4001。已将分区行键按无符号类型读取，并统一普通重试的数值分类；最大无符号、TINYINT 最小值和分区 INT 的回归均已通过。
6. **离线重排未更新 AI 定义和列 ID。** `MODIFY AI COLUMN … AFTER id` 触发表重定义后，物理列 ID 已改变，但目录保留旧 ID、旧表达式和版本，导致结果仍为旧值、后续 INSERT 报 1235。此项已复现，修复与回归进行中。

## 验证边界

- 本轮已在旧二进制上独立通过 WCS-01/WCS-02，证明兄弟列重试缓存、NULL 终态及分组发布的既有行为。
- 新增 `unittest/sql/engine/expr/ai_column/independent_regression_tests.py`，覆盖碰撞、常量折叠、MODIFY 重算及多 AI 列 ADD 分组；新增 mysqltest 覆盖 SQL 转义。
- `582c9c3e` 已重新运行官方五项并全部正常 golden 比较通过，实际监听进程镜像指纹已核对。IR-01～07/WCS 两项及转义专项亦通过。
- TRUNCATE 保持 table_id 和定义，后续生成正常；LIKE 复制定义与隐藏列后生成正常；CTAS 产生普通投影列并正常写入。这三项动态通过。离线 MODIFY 为已确认失败，不能把前述通过等同全覆盖。
- 单行在途挂起 Endpoint 场景未复现旧报告的 4001，不代表已排除完全阻塞 worker 池等其他条件。请求生成已加 NO_PARALLEL 约束；本轮验证仍为本地单进程场景。
- 本轮规则矩阵见同目录 `2026-10-27-test-rules.md`。不据本地结果预测官方隐藏用例比例或最终分数。
