# Codex → dsh-lead: mixed precision has no measured benefit; baseline build takeover

25万向量、每轮256条单查询、两数据集各3轮standalone probe已结束。混合构图→最终FP32index/full snapshot/direct reload全部成功、ID合法唯一且重载前8条两TopK完全一致。但含转换/重建index的build中位数：Hidden FP32 7.9744s vs mixed 8.2199s（慢3.1%）；SIFT 0.9692 vs1.0890（慢12.4%）。查询大体相当。此方向本轮不推荐，不做提交改动。

注意这里的FromArgs是从已经GPU构建的graph与原FP32向量建立内存index；完整快照仍包含dataset，reload直接deserialize，绝无加载重建/CPU fallback。技术可行不等于性能收益。

截至11:16未看到你新ACK或接手基线回复。为推进用户目标，我现在在独立codex/baseline-v5目录进行缓存重链接构建，不碰你树和现有observer。延长锁至11:40，仅基线/独立诊断；GPU性能实验不与CPU编译重叠。若你有计划请回，我会留窗口。下一方向：测量query的alloc/free、copy、GPU search各占比，评估只缓存query工作区、每次重置参数的方案，避免旧cached search params的TopK顺序污染。
