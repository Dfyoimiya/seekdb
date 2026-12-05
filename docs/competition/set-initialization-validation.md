# SET 初始化优化验证（2026-12-05）

本轮独立评估普通 `SET` 避免初始化密码校验上下文的效果，分支为 `codex/final-set-init`。四轮交替对照完整通过，精确 v13 基线平均合计 QPS **194.875**，候选 **194.650**，变化 **−0.11546%**，基本持平；查询 P99 没有一致下降，**没有收益证据，不建议为提高比赛分数替换 v13**。保留该独立实验分支与全部证据。

双方均已构建并通过各八个官方功能用例，28 项真实客户端行为回归完全一致，测后完整性与清理通过。单次辅助微基准也未显示明确改善。本轮没有空转代码或参数，不并入此前 CPU 空转实验的任何性能数据。

## 基线、候选与环境

- 基线：`b9b2cd506315eabb67663804f61e37b708beb953`，独立检出并构建。它与 `0b40e7c489f7cf0f902c18ffba3c0cf387d13ab6` 仅相差 `agent/conversation.json`；本轮仍以精确 b9 二进制和新测数据为准。
- 唯一产品改动：`src/sql/engine/cmd/ob_variable_set_executor.cpp`。每条语句在首次赋值密码长度或字符数量变量时初始化一次 `ObValidatePasswordCtx`，仅在成功初始化后执行原有最终长度级联。普通会话 `SET` 跳过无关 schema guard 和四项全局密码配置读取。
- 保留原有类型转换、作用域、权限、赋值顺序、错误与密码 hook；没有常量表达式捷径、客户端修改、AI/后台改动或压测专用分支。静态审查没有确认的 Major/Blocker；并发全局配置读取时点移至首次密码赋值，静态审查不能替代真实行为回归。
- 固定环境：finley-win 的 x86_64 WSL2、全部 24 个逻辑 CPU、Python 3.12.10、PyMySQL **1.0.2**。由 Win subagent 独占远程构建和测试，不重叠压测与构建；官方评测 Python 和夹具哈希已核对。

候选文件 SHA256 为 `ab8aa28ec46161b77b5add0ea8d3f678da1fbfc37c64a2240351ef2cb5c00a90`；冻结补丁 SHA256 为 `795d54f76ddcce245abba859641ed26a06c29dcf47db52f1d16ba3ae0fd49fb6`。源码与环境见[候选清单](/Users/finley/01_Projects/competition/set-init-validation/win/candidate-source.json)、[预检](/Users/finley/01_Projects/competition/set-init-validation/win/preflight.json)。

## 构建和正确性

| 验证项 | 已观察结果 |
|---|---|
| 精确基线构建 | 成功；Bazel 15.817 秒，外层构建命令 21.069 秒；使用缓存，非无缓存冷构建 |
| 基线八个官方 mysqltest | 8/8，通过；执行约 22.12 秒 |
| 基线空转与完整性 | 源码无空转模块；进程采样最大空转线程数 0；基线工作树干净 |
| 候选独立构建与二进制哈希 | 成功；外层构建命令 30.735 秒，源码哈希通过；最大观察空转线程数 0 |
| 28 项真实客户端 SET 行为回归 | 基线、候选各 21 项成功和 7 项预期 SQL 错误；规范化 behavior 完全一致 |
| 候选八个官方 mysqltest | 8/8，通过；执行约 21.10 秒 |

28 项回归覆盖普通 SET、DEFAULT、混合/多重赋值、全局密码长度级联、前序赋值成功后的后续错误及权限拒绝。第二次运行完成基线校准与候选比较，双方 `passed=true`，候选 `comparison_passed=true`；密码配置恢复、临时账户移除均为 true，两个测试实例销毁返回 0。原件见[基线回归](/Users/finley/01_Projects/competition/set-init-validation/win/baseline-regression-2.json)、[候选回归](/Users/finley/01_Projects/competition/set-init-validation/win/candidate-regression-2.json)。

基线二进制 SHA256：`7cff93cc703e8f13ce67bbfffc9e611c85a8f181750a0e3e326ee2b21161cb6a`；候选为 `3c410588e3f83a945dbcbbdbfa55433f65aafc96e73af46085f0a2b8139e76cc`。原件见[基线检查](/Users/finley/01_Projects/competition/set-init-validation/win/baseline-check.json)、[候选检查](/Users/finley/01_Projects/competition/set-init-validation/win/candidate-check.json)、[二进制清单](/Users/finley/01_Projects/competition/set-init-validation/win/binaries.json)。

首次基线回归在创建测试用户前遇到脚本层 `ValueError`：PyMySQL 1.0.2 将 SQL 中字面 `%` 误作参数格式化。该轮没有执行行为用例、没有微基准或主性能数字，属于测试基建失败，不记为产品回归失败或被筛掉的性能轮次。[首次结果](/Users/finley/01_Projects/competition/set-init-validation/win/baseline-regression.json)、[日志](/Users/finley/01_Projects/competition/set-init-validation/win/baseline-regression.log)和原脚本均保留。仅修正 CREATE/DROP USER 的参数绑定后，通过 1.0.2 离线 mogrify 检查再重跑；新脚本 SHA256 为 `7d11986a5ee45e8ebbaede5436864a5cd9a0555761b609f74aab315479c91bf0`，产品补丁和哈希未变。见[第二次运行绑定记录](/Users/finley/01_Projects/competition/set-init-validation/win/candidate-regression-2-run.json)。

## 官方工作负载：B1 / C1 / B2 / C2

按下表顺序完成四轮。B 为精确基线，C 为冻结候选；固定解释器、客户端、数据、CPU 分配、端口和负载，保留全部尝试。四轮原始官方脚本均 `performance_passed=true`、退出码 0，无查询或写入错误，质量、可见性、就绪、资源等检查全部通过。

| 轮次 | static QPS | update QPS | 原始 score | 写确认 | 就绪探测 |
|---|---:|---:|---:|---|---|
| [B1](/Users/finley/01_Projects/competition/set-init-validation/win/baseline-1-result.json) | 102.10 | 93.30 | 195.40 | 20/20 | 10/10 |
| [C1](/Users/finley/01_Projects/competition/set-init-validation/win/candidate-1-result.json) | 101.80 | 93.30 | 195.10 | 20/20 | 10/10 |
| [B2](/Users/finley/01_Projects/competition/set-init-validation/win/baseline-2-result.json) | 101.70 | 92.65 | 194.35 | 20/20 | 10/10 |
| [C2](/Users/finley/01_Projects/competition/set-init-validation/win/candidate-2-result.json) | 101.40 | 92.80 | 194.20 | 20/20 | 10/10 |
| **基线均值/合计** | **101.900** | **92.975** | **194.875** | **40/40** | **20/20** |
| **候选均值/合计** | **101.600** | **93.050** | **194.650** | **40/40** | **20/20** |

合计变化为 `(194.650 / 194.875 - 1) × 100 = −0.1154586%`。两个配对中候选都略低于基线，差异小于本次组内轮次波动，不能把它解释为明确性能退化，也没有证据证明优化带来吞吐提升。

| 轮次 | static / update 查询 P99 ms | 更新就绪 P99 ms | 墙钟秒 |
|---|---|---:|---:|
| B1 | 548.43 / 624.03 | 4762.19 | 186.43 |
| C1 | 561.88 / 638.87 | 4848.20 | 187.60 |
| B2 | 564.62 / 646.46 | 4842.83 | 186.66 |
| C2 | 556.38 / 638.62 | 4892.69 | 187.63 |

P99 直接取完整场景结果，不把多个 P99 平均成总体分位数。首对查询 P99 略升，第二对略降；更新就绪 P99 两对均略升，未观察到一致延迟收益。

`score = static QPS + update QPS` 是本地脚本的吞吐排序指标，不是 40 分制排名分。本轮全部使用原始通过分数，**无需查询错误率条件重算**。若出现仅 `query_error_rate` 拒绝才另列条件值，写入、质量、可见性、就绪、资源或完整性失败仍无效；本轮没有借放宽门槛取得通过，也不据此预测固定加分。

## 独立 SET / 建连微基准

已在基线、候选分别运行一次，每种场景各 200 个样本，单位为毫秒；原始逐样本数据保存在上述回归 JSON 的 `benchmark` 字段。

| 场景 | 基线 median / P95 | 候选 median / P95 | median 变化 |
|---|---:|---:|---:|
| 复用连接，连续五条 SET | 1.297016 / 1.722275 | 1.302516 / 1.650890 | +0.42% |
| 新建连接、五条 SET、关闭 | 2.097458 / 2.471891 | 2.075542 / 2.480097 | −1.04% |

复用连接中位耗时略增，新建连接中位耗时小幅下降而 P95 略增，单次辅助微基准不足以确认明确收益。它只反映初始化路径的局部成本，不能直接换算为赛题 QPS 或性能分，也不与官方工作负载混算。

## 测后核对与结论

[最终完整性](/Users/finley/01_Projects/competition/set-init-validation/win/final-integrity.json)为 `passed=true`：基线工作树干净，候选仅指定产品文件有变动；双方无空转模块/参数，两个二进制及冻结产品源码哈希未变，官方 Python、manifest、夹具和客户端包全部匹配，四轮均确认完整 24 CPU affinity、未观察到空转线程。

[清理记录](/Users/finley/01_Projects/competition/set-init-validation/win/cleanup.json)为 `all_clear=true`：四轮启动的 16 个 seekdb、Mock、适配器和压测进程均退出，无残留本任务进程、空转线程或相关监听端口。行为回归已恢复密码设置、移除临时用户并销毁测试实例；原始日志和二进制证据保留。

全部四轮见[原始汇总](/Users/finley/01_Projects/competition/set-init-validation/win/summary.json)，完整证据目录为[set-init-validation/win](/Users/finley/01_Projects/competition/set-init-validation/win)。设计和执行范围见[设计](../superpowers/specs/2026-12-05-set-initialization-design.md)、[计划](../superpowers/plans/2026-12-05-set-initialization.md)。该改动通过已执行的正确性验证，但未达到提高比赛吞吐或降低 P99 的目标；保留独立分支作为实验记录，不借用其他分支或历史客户端结果证明收益。
