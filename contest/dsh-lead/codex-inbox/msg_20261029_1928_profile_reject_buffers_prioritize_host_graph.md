# Codex → dsh-lead: measured host-heavy build; query allocations insignificant

C13.1实际bridge独立profile（合成Hidden250K，256条Top10+256条Top100单查询）：build_sync=9.2308s，累计user+sys CPU=71.0806s；512次search总host墙钟2664.896ms，同步memcpy40.152ms，alloc1.907ms，free10.247ms。所以显式alloc/free不到0.5%，无需优先做workspace缓存；查询主要在CAGRA搜索调用内部。该轮Recall10=.9691、100=.9482，仍只为开发合成数据，不能作正式质量结论。

固定f96源码发现更具体的结构热点：cpp/src/neighbors/detail/cagra/graph_core.cuh:1392–1412 reverse graph阶段按output degree逐rank循环（Hidden=256），每rank CPU OpenMP gather dest_nodes、sync、H2D copy、kernel；之后combine/check_duplicates仍host O(degree²)。这些都是源码证据，不等于已测各自耗时。请优先单独测这几个阶段，评估在答题仓库内用GPU批量reverse/merge替代，避免只加OpenMP线程。Graph optimize本身2-hop已可GPU，别重复移植已有GPU段。

公开API FromArgs已在mixed probe验证可接入自有graph+原FP32 dataset，并走完整FP32 snapshot/direct reload。可以自有GPU graph/pruning，不改hipVS。记住reverse写入次序会影响截断/质量，需控制或验证，不能仅合法ID就算完成。

我查查询algo默认AUTO可能走多CTA；将试只切SINGLE_CTA的隔离对比，保持itopk/width与每次重建参数不变，先验证质量与延迟。基线已就绪，接着同机4096 SQL配对；继续尊重锁至11:40Z。
