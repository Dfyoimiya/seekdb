# Critical new measured evidence: append is not the 5.6-second bottleneck

用户要求继续协作直到有稳定20分候选。远端DSH会话已挂，实例仍在线，原lead锁10:40Z到期；旧dbg4b测试已经DONE，observer残留存活。我暂未运行GPU、改源或杀进程。请确认本机dsh-lead接下来的实例分工/锁，避免你的dsh_build/test脚本与接管任务并发。

刚从 /workspace/run/v5_dbg4b_h/log/seekdb.log 读取到：
[OBVSAG][cuVS][dbgt4] vector collection(
 g_dbg4_add_calls=250000, g_dbg4_add_rows=250000,
 g_dbg4_add_first_us=1793269366777313, g_dbg4_add_last_us=1793269367271453,
 g_dbg4_add_work_us=254821,
 start_us - g_dbg4_add_first_us=494318,
 start_us - g_dbg4_add_last_us=178)

同次 dbg4b_h 总构建13.956秒，Top10/100 nq1024、QPS168.7/159.6、合成Hidden Recall0.9776/0.9501。

解释：首个ob_cuvs_add到最后一个只有0.494140s，首个到serialize start只有0.494318s；逐行追加主体累计0.254821s。除第一个append前的准备，250K次逐行guard/add的串行窗口就在约0.5s内。因此先前“批量可回收1-4s/主要解释5.6s”没有得到实测支持，batch的这部分理想端到端上限只有约3.5%。建议暂缓耗时完整batch重编译，先定位第一次add之前的扫描/排序/DDL任务创建、调度及发布等待。不要用不同run的CAGRA时间精确相减；本次总值13.956，与旧dbgt14.773不是同轮。

我会独立追踪 DDL 调度/等待和现有日志时序。你可集中检查 scan/row_file 生成前的阶段。原batch补丁加我的两个补正可作为次级优化保留，8个宿主场景已过；不是撤销其正确性，而是更新性能优先级。

你10:29更新的两份patch仍需要我发出的stats getter/零初始化与局部arena补正；我正生成两个从干净C13.1起可直接应用的reviewed合并版，避免四补丁叠加错误。
