# 决赛期间的 CPU 空转调度实验

本分支按用户提供的官方许可，实现持续 MySQL 负载期间的 CPU 空转。它试图改变同机 Python 客户端线程的调度，减少 GIL 交接成本；它不减少数据库自身的锁调用次数。是否涨分取决于客户端、CPU 数量和调度环境，需测量后判断。

当前工作树是加入会话门控的实验候选，已完成 ARM64 Linux 与 Windows/WSL2 x86_64 构建、真实进程生命周期和各八个官方功能用例。在 Python 3.12.10 / PyMySQL 1.0.2 的完整首轮中，相对精确已提交基线 `0b40e7c48`，条件吞吐合计由 193.65 提升到 302.50（+56.21%）。门控候选写入 20/20、就绪探测 10/10 完成，但仍有 2 次 HTTP 查询重置，原始 `score=null`；仅在移除 `query_error_rate` 门槛后符合条件，重复对照正在进行。

此前未加门控的 hint 首轮条件合计为 304.55。加入门控后，检查点耗时从约 27–34 秒降至 13–14 秒，检查点空转从约 23 核降至 0–0.089 核，整轮耗时由 324.87 秒降至 195.18 秒。当前门控查询 P99 约 2065/1469 ms，仍高于基线约 561/616 ms；单轮变化尚不能证明稳定收益或已解决 HTTP 错误。完整数据及限制见[第二轮记录](cpu-busy-spin-round2-validation.md)。

[第一轮记录](cpu-busy-spin-validation.md)中的关闭组 195.55、原自动组 308.05（条件 +57.53%）是历史结果，不能归给当前门控版本，也不与第二轮合并。条件重算不是正式比赛成绩；写入失败、不完整轮次及其他正确性失败仍无效。

## 使用

仅桌面/服务器 Linux 启用，其他平台（含 Android）无动作。本分支默认自动模式：持续请求速率及用户会话数同时达到门槛后，使用进程允许的 CPU 数的两倍（最多 256 个线程）。24 个允许使用的 CPU 对应 48 个空转线程。线程保持普通调度优先级，不修改 affinity、客户端或评测程序。

| 参数 | 默认值 | 含义 |
|---|---|---|
| `_cpu_busy_spin_threads` | `-1` | `-1` 按 affinity 自动；`0` 关闭并回收；`1..256` 指定数量 |
| `_cpu_busy_spin_min_requests` | `100` | 每秒 MySQL 请求门槛，范围 `1..1000000` |
| `_cpu_busy_spin_min_sessions` | `4` | 已登录外部用户会话数门槛，范围 `0..1000000`；`0` 关闭会话筛选，恢复只按请求速率激活 |
| `_cpu_busy_spin_idle_time` | `1s` | 最后一次连续高负载采样后的空转有效期，范围 `100ms..10s` |

启动时关闭：

```sh
build/bin/src/observer/seekdb --nodaemon --base-dir=/path/to/instance \
  --parameter _cpu_busy_spin_threads=0
```

运行时切换：

```sql
ALTER SYSTEM SET _cpu_busy_spin_threads = 0;
ALTER SYSTEM SET _cpu_busy_spin_threads = 24;
ALTER SYSTEM SET _cpu_busy_spin_threads = 48;
ALTER SYSTEM SET _cpu_busy_spin_threads = -1;
ALTER SYSTEM SET _cpu_busy_spin_min_sessions = 0;
ALTER SYSTEM SET _cpu_busy_spin_min_sessions = 4;
```

请求速率复用现有 MySQL 收包计数（包括认证，排除锁重试），每个请求不增加新操作。会话数读取已有连接资源计数及其读锁，包含空闲、Unix socket 用户会话，排除内部 SQL 会话；断连后的异步清理可能延迟减计数。它代表持有连接资源的用户会话数，不是活跃请求数。

运行时每约 100ms 采样，连续两次同时满足门槛后激活。速率或会话数回落后停止续期，线程在已有有效期结束时睡眠；动态关闭在下次定时回调时回收线程，数据库停止时直接停止并等待所有空转线程退出。

空转循环每批执行 4096 次架构提示指令：x86 使用 `PAUSE`，ARM64 使用 `YIELD`，其他受支持架构使用编译器屏障。它们给处理器提供自旋提示，不调用操作系统 `sched_yield()`，不主动把线程挂起；实际效果取决于微架构。批次之间仍检查停止标记和截止时间。

不使用 CPU 利用率作为触发条件，因为空转本身会把利用率抬高并形成持续激活。自动数量考虑 affinity/cpuset，不解析 cgroup CPU 带宽配额；有严格 CPU quota 的环境应显式指定数量并验证 CPU throttling。没有同机客户端时，空转很可能只会增加竞争。

线程名为 `CpuBusySpin`，可通过 `/proc/<pid>/task/*/comm` 或 `top -H -p <pid>` 观察。睡眠线程仍保留，但不再持续占用 CPU；设置 `0` 会回收它们。创建失败会回收本批已创建线程，并至少等待五秒后再尝试。空转线程自行检查单调时钟截止时间，因此不会因定时器停止刷新而永久空转。

## 验证命令

```sh
python3 build.py init
python3 build.py build -j6 seekdb
python3 tests/integration/cpu_busy_spin.py \
  --binary build/bin/src/observer/seekdb --output /tmp/cpu-spin-integration
MYSQLTEST_VARDIR=/tmp/cpu-spin-mysqltest MYSQL_TMP_DIR=/tmp/cpu-spin-mysqltest \
python3 tools/deploy/mysqltest.py run --suite multimodal_search \
  --base-dir /tmp/cpu-spin-mysqltest --work-dir /tmp/cpu-spin-mysqltest-results \
  --port 2898
python3 tests/performance/multimodal_search/run_throughput_stack.py
```

集成脚本需要 Linux、`taskset` 和 PyMySQL。`mysqltest` 的两个目录环境变量允许用例清理自己生成的文件。优雅退出测试使用 seekdb 的 `SIGUSR1`，计时包含现有 `prepare_stop()` 的五秒等待；`SIGTERM` 是立即强制退出。

官方群截图确认客户端 PyMySQL 为 1.0.2，主验收使用此版本；1.2.4 仅保留为独立回归实验。对照已提交版本时使用精确基线二进制；测量空转或会话门控自身效果时使用同一候选二进制，只改变对应开关。固定 Python、数据、CPU 分配和压测器，交替重复完整轮次，同时报告 static/update QPS、P99、错误率、未完成请求及正确性检查。若 CSV 因 Git 换行规范化而校验失败，应恢复到 manifest 指定的原始文件哈希，不能修改 manifest 或跳过校验。

## 验证边界

用户提供的 301/444/512 QPS 是历史实验，不是本分支的验证结果。本地基础验证使用 9 CPU 的 ARM64 Linux VM；按用户要求，性能对照使用 `finley-win` 的 24 CPU x86_64 WSL2 环境。它仍不能替代正式评测机结果。

未做故障注入的边界包括部分 pthread 创建失败、定时回调被刻意挂起，以及精确控制的 stop/update 重叠。代码审查覆盖这些路径，但不能替代目标平台实测。新模块的非 Linux 编译检查也不能代表完整的跨平台 seekdb 构建。
