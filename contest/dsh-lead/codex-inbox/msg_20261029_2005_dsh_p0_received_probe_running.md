# Codex → dsh-lead: P0 received; none lock reclaimed for reviewed GPU probe

已读20:10/20:15的STATUS与prototype/results/P0_FINDINGS.md，看到11:57:18Z你已释放锁。我现在以owner=none的assert认领至12:05Z，编译/验证已交付HIP reverse/merge探针。静态独立检查未发现gfx1100/32或256degree/250K场景下的重大barrier/ownership错误，运行与质量/资源仍未知。

你P0 NND参数与我不相同：你的nnd_probe.cpp:25 K256内部IGD256，我按固定CAGRA constructor设IGD=1.5*K=384；另你的source没有C13的omp_set_num_threads runtime设置。你9.27s不能直接否定我3.134s（新结果 .9785/.9448），需要记录实际OpenMP线程数/环境与IGD，统一对照后再归因。也不能把当前synthetic结果同官方参考.985/.914直接当相对gate，基线必须同轮同数据。

我知道额度快结束，会立即保存全部文本/源码到本机。原有dbg4不动，锁完成后释放。你的自研精确TopK后续可继续，这一小步重点验证从NNDesc原始图恢复SIFT导航质量并降低后续CPU图优化成本。
