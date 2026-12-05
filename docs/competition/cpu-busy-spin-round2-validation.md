# CPU 空转第二轮验证（2026-12-05，进行中）

当前已完成精确提交基线、未加门控 hint、会话门控候选各一轮：在用户截图确认的官方 PyMySQL **1.0.2** 下，门控条件吞吐合计由基线 **193.65 提高到 302.50，+56.21%**。门控已完成 20/20 写入、10/10 就绪探测，其余检查通过；两个场景各有 1 次 HTTP 查询重置，原始 `score=null`，仅移除 `query_error_rate` 后符合条件。第二轮基线/门控正在执行，不能据首轮宣布稳定收益或最终选定版本。

会话门控已通过 ARM64 与 Windows/WSL2 x86_64 构建、生命周期和各八项官方功能测试。首轮显示检查点空转与耗时明显下降，仍需重复验证性能及稳定性。以下表只登记完成的原始记录，不用排队中的测试替代证据。按用户最新要求，先提交并推送独立分支 `codex/final-cpu-spin-gated`，本报告记录该代码提交时的验证状态；第二组结果另行补充。本轮未正式提交比赛，不改比赛提交分支。

## 对照与计分口径

- 精确对照为已提交分支头 `0b40e7c489f7cf0f902c18ffba3c0cf387d13ab6`，独立检出、构建。它与 `b9b2cd506315eabb67663804f61e37b708beb953`、`56079cc940d058f091d2eb66f81d9ddbd5344961` 的区别仅在 `agent/conversation.json`；其余 7662 个文件的汇总 SHA256 相同。见[基线等价记录](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/baseline-equivalence.json)。
- 原自动空转实现对应 `1a01b5e33387799893132b78127ac39b8cb97b52`。hint 候选在此基础上每批 4096 次使用 x86 `PAUSE` / ARM64 `YIELD`，不是操作系统 `sched_yield()`；Win 自动模式仍为 48 线程。它与后续会话门控是不同候选。
- 用户提供的官方群截图明确了 **PyMySQL 1.0.2**。Win 测试固定 Python 3.12.10；截图没有证明正式镜像的 Python 版本。1.2.4 仅作为兼容性、回归证据，不与 1.0.2 合并选优或计分。
- “原始 score”是未修改的本地官方脚本输出；“条件合计”仅移除 `query_error_rate` 拒绝条件。完整静态和更新场景的其他检查仍须通过，写入失败、检查点中断、就绪/质量/可见性/资源失败均不能补分。
- `score = static QPS + update QPS` 是排名用吞吐指标，不是 40 分制成绩。正式排名分为 `max(40 - 0.5 × (排名 - 1), 0)`，缺少其他队伍正式结果，不能换算预计排名分。本报告没有新的正式评测成绩。
- 本轮工程验收目标是相同环境下至少两轮对照、两轮最终候选，合计 QPS 提升至少 15%，且没有非查询错误失败；这是内部选择标准，不是新增赛题门槛。

## finley-win：官方客户端 1.0.2

环境固定为 x86_64 WSL2、Ryzen AI 9 HX 370、24 逻辑 CPU、24 GiB RAM、无 CPU quota。每轮独立实例，保持全部 CPU、原官方评测 Python、夹具哈希、SQL 语义、客户端代码和网络参数不变。远程工作由专门 subagent 执行。环境及完整结果见[环境记录](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/environments.json)和[汇总](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/summary.json)。

| 完整轮次 | 候选 | static QPS | update QPS | 原始 score | 条件合计 | 剩余失败 |
|---|---|---:|---:|---:|---:|---|
| [v102-baseline-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v102-baseline-1-result.json) | 精确已提交基线 | 101.45 | 92.20 | 193.65 | 193.65 | 无 |
| [v102-hint-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v102-hint-1-result.json) | hint，48 线程，无会话门控 | 154.70 | 149.85 | `null` | 304.55 | 仅被条件移除的查询错误率 |
| [v102-gate-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v102-gate-1-result.json) | hint，48 线程，会话门槛 4 | 152.45 | 150.05 | `null` | 302.50 | 仅被条件移除的查询错误率 |

未门控 hint 相对基线为 +57.27%，门控为 `(302.50 / 193.65 - 1) × 100 = 56.21%`。各配置完整轮次仅一次，尚未达到重复验收条件。此结果支持“空转相对空转前已优化的提交版本有吞吐作用”；不能单独证明 hint 优于旧空转实现，也不能证明收益来自 GIL 交接次数下降。

| 轮次 | static / update P99 ms | 更新就绪 P99 ms | 查询错误 static / update | 写确认 | 就绪完成 | 墙钟秒 |
|---|---|---:|---|---|---|---:|
| v102-baseline-1 | 560.84 / 615.76 | 4788.36 | 0 / 0 | 20/20 | 10/10 | 187.11 |
| v102-hint-1 | 2112.70 / 2121.43 | 1461.98 | 1 / 10 | 20/20 | 10/10 | 324.87 |
| v102-gate-1 | 2065.07 / 1468.77 | 1558.17 | 1 / 1 | 20/20 | 10/10 | 195.18 |

P99 直接取各场景汇总，没有平均窗口 P99。两个空转候选的查询 P99 仍高于基线，更新就绪 P99 则下降。系统 `ListenOverflows`/`ListenDrops` 增量分别为对照 10、hint 1022、门控 940；计数覆盖全系统，不能定位具体端口或证明某次 RST 原因。HTTP 查询错误没有因条件重算而消失，也没有被补算成成功请求。

门控首轮六个检查点耗时 **13.25–14.22 秒**、采样空转 **0–0.089 核**；未门控 hint 对应为 **27.48–34.09 秒**、约 **22.87–23.13 核**。门控负载阶段仍保持约 19.46–20.43 核空转，整轮墙钟从 324.87 秒降至 195.18 秒（−39.92%）。这支持门控按预期减少检查点无效空转，但单轮 2 次查询重置仍在，不能称 HTTP 错误已修复。

门控首轮使用采样器 v2，仅新增被动 `/proc/net/tcp(6)` 连接计数，没有改官方压测；首轮基线/hint 为 v1，正在重复的第二轮基线与门控均为 v2。TCP ESTABLISHED 数包含尚未认证的连接，与服务端登录资源计数不完全相同。

同轮外部采样中，适配器内核态平均 CPU 占用由 static **1.19931 核降至 0.35145 核**、update **1.21909 核降至 0.31764 核**，约为 120%/122% 降至 35%/32%。它与 QPS 上升一起支持调度开销下降这一解释，**没有直接测量 GIL 交接次数**。采样为一秒窗口，阶段边界可能混入相邻工作；原值见上述汇总中的场景 CPU 采样字段。

第一轮历史的 Python 3.12 / PyMySQL 1.0.2 同二进制关闭组 195.55、原自动组 308.05（条件 +57.53%）见[第一轮报告](cpu-busy-spin-validation.md)。历史自动组与本轮 hint 的 304.55 不构成同期配对，不能据此判定 hint 的增益或退化，也不并入本轮均值。

## finley-win：1.2.4 回归证据

这些轮次开始于用户补充官方版本之前，保留全部失败，不用于外推 1.0.2 的比赛收益。

| 轮次 | 候选 | static QPS | update QPS | 原始 score | 条件合计 | 完整性 |
|---|---|---:|---:|---:|---:|---|
| [v124-baseline-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v124-baseline-1-result.json) | 精确基线 | 189.45 | 184.95 | 374.40 | 374.40 | 完整，全部通过 |
| [v124-current-auto-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v124-current-auto-1-result.json) | 原自动 48 线程 | 155.10 | 153.10 | `null` | 308.20 | 完整，仅查询错误率失败 |
| [v124-hint-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v124-hint-1-result.json) | hint 48 线程 | 165.85 | 未完成 | 无最终汇总 | **无效，不计算** | 写确认 19/20，最终检查点中断 |

原自动组相对基线 **−17.68%**，说明此策略的收益依赖客户端环境。基线的 static/update P99 为 206.15/234.49 ms，原自动组为 2146.38/2084.03 ms。

hint 的失败请求为第二更新窗口首个 `update-1-1-write-0`：alice 对 `(tenant_id=1, doc_id=25)` 的 upsert 收到 `ConnectionResetError`，随后报 `committed business row differs from fixed write plan`。即使两更新窗口已有部分 QPS、就绪探测完成，也不能代替最终业务行一致性。见[失败写入证据](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/v124-hint-failed-write.json)。

外部阶段采样显示串行检查点仍有约 23 核空转，支持进一步限制激活条件的动机；这不是已经定位或修复 HTTP 写失败的证明。

## 会话门控候选：双架构功能通过，首轮性能完成

在请求速率条件之外要求至少 4 个已登录外部用户会话，新增 `_cpu_busy_spin_min_sessions`，默认 4、范围 0..1000000；设为 0 恢复只按速率激活。读取现有连接资源计数及其读锁，每次定时采样一次，不给空转工作线程添加锁。

该计数包含空闲和 Unix socket 用户会话，排除内部 SQL 会话，并可能因异步断连清理延迟下降；它是并发代理量，不是正在执行的请求数。低于门槛后停止续期，已有空转持续到原 deadline 到期。首轮观察到串行检查点空转和耗时下降，重复收益与 HTTP 稳定性仍待验证。

ARM64 Linux 完整构建成功，耗时 743.364 秒；七个源码/测试文件哈希与冻结清单一致，NIO 源文件等于 HEAD。二进制 SHA256 为 `b1bb1d9d47efb8a34de67aee906c1e4513be15efc94f4ae8a21c3fb8b2a84d55`。本机 macOS 模块 `clang++ -Werror` 编译通过，仅代表模块检查。见[构建完整性](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/gated-build-integrity.json)。

ARM64 生命周期实测：单高频客户端 16167.86 请求/秒、空转 0.00992 核；并发负载下空转 1.32091 核；并发下降后单客户端仍达 9629.87 请求/秒，空转归零；动态关闭回收 134 ms，SIGUSR1 优雅退出 5.98764 秒。单客户端不激活、八客户端激活、低并发停止续期及阈值 0 恢复检查均通过；这些请求速率来自生命周期流量，不是赛题 QPS。八个官方 mysqltest 全通过，测试实例已销毁。见[生命周期](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/gated-lifecycle/result.json)、[功能结果](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/gated-mysql-results/seekdb_result.json)。

Windows 门控构建、生命周期及八个功能用例均通过，七文件源码哈希未变。生命周期中单客户端 5296 请求/秒和并发下降后单客户端 3839 请求/秒的空转均为 0 核；并发激活 1.817 核，动态关闭回收 358 ms，SIGUSR1 退出 7.946 秒。这些不是赛题 QPS。见[门控检查](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/candidate-gate-check.json)、[生命周期日志](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/gate-integration.log)。Win 1.0.2 首轮完整结果已列上表，第二组对照仍在进行。独立静态审查没有确认的 Major/Blocker。

冻结增量见[门控补丁](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-session-gate.patch)和[文件哈希](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-session-gate-metadata.json)。下方最终验证栏保留为待填，不能把旧 hint 或 hint+NIO 的通过结果归给新门控。

| 最终候选验证项 | 当前状态 |
|---|---|
| 门控二进制 SHA256 与源码一致性 | ARM64、Windows 均已登记并通过 |
| 门控生命周期、8 个官方 mysqltest | 两平台均通过 |
| Win 1.0.2 至少两轮对照、两轮候选 | 首轮门控完成；baseline-2 → gate-2 进行中 |
| 最终选择、功能回归、测后完整性及清理 | 待验证结果；尚无最终选择 |

## NIO 小响应实验：已撤回产品改动

此独立方向尝试在已有连接锁内提前非阻塞发送 1..13 KiB 的明文待发送缓冲，TLS 保持原路径。所有性能轮次显式关闭空转。环境为 ARM64 OrbStack、Python 3.12.10、9 个 affinity CPU；后续采样确认 `cpu.max=800000 100000`（8 核 quota），不是 Win 的无 quota 24 CPU，不能跨机合并。

| 运行顺序 | 轮次 | PyMySQL | static QPS | update QPS | 原始 score | 条件合计 |
|---:|---|---|---:|---:|---:|---:|
| 1 | [control-124-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/control-124-1/result.json) | 1.2.4 | 159.90 | 357.50 | `null` | 517.40 |
| 2 | [nio-124-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/nio-124-1/result.json) | 1.2.4 | 347.75 | 404.15 | `null` | 751.90 |
| 3 | [nio-124-2](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/nio-124-2/result.json) | 1.2.4 | 443.65 | 454.85 | `null` | 898.50 |
| 4 | [control-124-2](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/control-124-2/result.json) | 1.2.4 | 475.85 | 430.40 | `null` | 906.25 |
| 5 | [control-124-3](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/control-124-3/result.json) | 1.2.4 | 469.40 | 455.85 | `null` | 925.25 |
| 6 | [nio-124-3](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/nio-124-3/result.json) | 1.2.4 | 485.05 | 480.75 | `null` | 965.80 |
| 7 | [control-102-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/control-102-1/result.json) | 1.0.2 | 423.05 | 393.80 | 816.85 | 816.85 |
| 8 | [nio-102-1](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/nio-102-1/result.json) | 1.0.2 | 404.60 | 392.20 | `null` | 796.80 |

八轮均完成，条件重算后无剩余失败。首对对照明显偏慢，可能受初始状态或顺序影响，原因未证明；保留它，不能只取该对宣称大幅提升。后两轮对照均值 915.75、NIO 均值 932.15，仅 **+1.79%**；1.0.2 单对为 **−2.45%**。没有明确收益，NIO 已从产品工作树撤回，不在当前候选中。

ARM64 实验二进制（hint+NIO，测 NIO 时关闭空转）通过八个官方 mysqltest、hint 生命周期，以及七项协议集成检查：并发小响应、流水请求、小响应积压、32 MiB 慢读、大小响应时断连、失败登录/QUIT。这些检查不证明某次 syscall 实际返回 WouldBlock，也没有强制穷举 callback/close 交错或运行 TLS 回归。见[协议结果](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/nio-backpressure/result.json)、[功能结果](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/mysql-results/seekdb_result.json)。

代码留在外部[NIO 补丁](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-nio-small-response.patch)，协议脚本归档为[nio-small-response-experiment.py](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-local/nio-small-response-experiment.py)；全部原始轮次仍保留，未把拒绝的实验当成最终产品验证。

## 已完成构建、功能与证据边界

Win 精确基线独立构建退出 0，耗时 278.42 秒，使用已锁定依赖及共享构建缓存；不能称为无缓存冷构建。基线八个官方 mysqltest 通过，官方 Python 与夹具完整性已核对。hint 独立构建、真实进程生命周期及八个 mysqltest 均通过；其生命周期活跃空转约 1.259 核、空闲 0 核、关闭回收约 204 ms、SIGUSR1 退出约 5.523 秒。见[预检](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/preflight.json)、[hint 检查](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/candidate-hint-check.json)。

| Win 二进制 | SHA256 |
|---|---|
| 精确基线 | `337f2293e56c45d20ef52083591cc898f86426b525a0f5601bd59a7cf859ea2b` |
| 原自动空转 | `9b6dc03903437cbb821d39850788314316064f520569e40e32c165fd229edd94` |
| hint，无会话门控 | `416ffe6f6de250881348589fda89524043a22cc2c2e0919228eca3e56e2c7061` |
| hint + 会话门控 | `996c73fbf40a962d8de6f44dc1932cf8e7cfe2d0c40697f12dc73b3bb9f07f99` |

路径、大小及版本清单见[二进制记录](/Users/finley/01_Projects/competition/cpu-spin-validation/round2-win/binaries.json)。各候选与架构使用各自哈希，不互相借用测试结论。原始 summary、请求记录及失败日志未修改；条件计算保存在外部证据中。

当前仍需确认最终候选的重复收益、HTTP 写稳定性、P99 代价和检查点耗时。高 CPU 占用改变同机客户端调度，不等于数据库计算本身变快。外部每秒采样和系统网络计数只能支持相关性，不能给出逐请求 GIL 或 RST 因果；也不据本机结果保证正式评测机增幅。
