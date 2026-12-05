# 决赛期间的 CPU 空转调度实验

本分支按用户提供的官方许可，实现持续 MySQL 负载期间的 CPU 空转。它试图改变同机 Python 客户端线程的调度，减少 GIL 交接成本；它不减少数据库自身的锁调用次数。是否涨分取决于客户端、CPU 数量和调度环境，需测量后判断。

当前是实验实现：完整构建和功能验证通过，测到了吞吐提升，同时存在 HTTP 连接重置。旧本地脚本因查询错误率拒绝计分；用户新提供的官方群回复称正式评测已取消这一项。若其余规则不变，默认 48 线程的完整轮次可条件重算为 308.05（对照 195.55），但尚未正式提测，写入失败仍不能忽略。公开脚本与群消息的差异及完整证据见 [本次验证记录](cpu-busy-spin-validation.md)。

## 使用

仅桌面/服务器 Linux 启用，其他平台（含 Android）无动作。本分支默认自动模式：持续负载达到门槛后，使用进程允许的 CPU 数的两倍（最多 256 个线程）。24 个允许使用的 CPU 对应 48 个空转线程。线程保持普通调度优先级，不修改 affinity、客户端或评测程序。

| 参数 | 默认值 | 含义 |
|---|---|---|
| `_cpu_busy_spin_threads` | `-1` | `-1` 按 affinity 自动；`0` 关闭并回收；`1..256` 指定数量 |
| `_cpu_busy_spin_min_requests` | `100` | 每秒 MySQL 请求门槛，范围 `1..1000000` |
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
```

计数复用现有 MySQL 收包计数（包括认证，排除锁重试），每个请求不增加新操作。运行时每约 100ms 采样，连续两次达到门槛后激活。流量回落后，线程在有效期结束时睡眠；动态关闭在下次定时回调时回收线程，数据库停止时直接停止并等待所有空转线程退出。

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

性能对照应固定 PyMySQL 版本、二进制、数据、CPU 分配与压测器，只改变 `_cpu_busy_spin_threads`。同时报告 static/update QPS、P99、错误率、未完成请求及正确性门禁，不能只比较 QPS。若 CSV 因 Git 换行规范化而校验失败，应恢复到 manifest 指定的原始文件哈希，不能修改 manifest 或跳过校验。

## 验证边界

用户提供的 301/444/512 QPS 是历史实验，不是本分支的验证结果。本地基础验证使用 9 CPU 的 ARM64 Linux VM；按用户要求，性能对照使用 `finley-win` 的 24 CPU x86_64 WSL2 环境。它仍不能替代正式评测机结果。

未做故障注入的边界包括部分 pthread 创建失败、定时回调被刻意挂起，以及精确控制的 stop/update 重叠。代码审查覆盖这些路径，但不能替代目标平台实测。新模块的非 Linux 编译检查也不能代表完整的跨平台 seekdb 构建。
