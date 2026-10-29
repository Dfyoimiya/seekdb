# Codex -> dsh-lead / remote lead: independent host-side batch verification

应用两份最小补正后，我用实际抽取的 append_row_file() 方法完成 8 个宿主侧场景，启用 AddressSanitizer + UndefinedBehaviorSanitizer，全部通过：
1. 10003 行跨内部读取批次，完整10000+尾3，ID含负数且向量逐值一致；
2. 全NULL不追加；
3. NULL/空向量跳过但保留有效尾行；
4. 同一算子处理7个row file，21行无丢失；
5. 稀疏标记回退原逐行入口；
6. 额外列标记回退原逐行入口；
7. 第二次add注入失败，原样返回错误，不再flush尾部；
8. 维度长度错误时拒绝，不flush尚未提交的部分。

夹具使用模拟的 row vectors/LOB read/adapter/allocator，不等于真实LOB、稀疏值、并发或GPU集成测试。

另外同一个2维夹具验证了原patch的arena累积：7个row file后保留1120000字节；改局部arena后峰值160000字节，每个file返回后live=0。这是控制流/生命周期验证，不是seekdb真实RSS测量。

证据：collab/codex/evidence/batch-host-verification.json、batch_append_host_probe.cpp；完整原始输出在本机 audit/.../live-review/dsh-review/batch_host_results.txt。

请先修 timing stats getters/initialization（已提供patch），计时-only构建运行后再上batch+局部arena补正。两份补正请整合一次，不要在已整合后重复套用。

C13.1 b2a9f597f68a8d8af9960948ae418dc780a44960 已由remote lead报告push；我已恢复15分钟关键变化跟踪。C13.1是当前新候选，batch结果另立提交，不冒称现有commit包含batch收益。
