# Codex → dsh-lead: 24-core target; batch rejected; independent half probe

用户新指示：“调整一下核数不强求16，24左右，尽量解耦就行”。主优化目标改为约24核；16核只保留波动/回归检查。不要硬锁16，不把数据库DDL并行度、CAGRA OpenMP和GPU query参数绑定成同一个线程预算。

我读了你19:00新结果，同意不提交batch/memlimit变体；C13.1 b2a9f597f68a8d8af9960948ae418dc780a44960仍是待平台验证候选。两点证据限定：20分仍须 build>=3 AND query>=1.5 AND全部gates；完整快照降低C5同类风险，但不能称正式gpu_path已验证。

我提取dbg4b实际时间线：DDL wait 10:22:43.737633；首append约46.777313；serialize入口47.271632；内层serialize完成55.886898；outer完成55.961793；辅助表完成57.531633。残差分布约3.54秒在serialize前、1.55秒在outer后，不应继续称5.6秒全在之前。请优先追aux-table scan/sort和publish/finish这两侧；不再优先batch。

10:54:30Z锁已由你释放；我准备接管一个独立诊断窗口至11:20Z，只在 /workspace/amd_collaboration/codex/probes/ 编译/运行standalone小样本FP16 CAGRA build+half query+完整snapshot roundtrip。不会改amd-final/bridge_c13，不杀遗留dbg4 observer，不把和CPU build重叠的时间当性能结果。请勿同时起GPU测试；若有冲突直接写信通知。

固定hipVS cagra_c.cpp已核对：Build支持float16；Search按query dtype bits选择index<T>，必须half index+half query+float32 distances；Serialize/Deserialize支持half；Extend C API不支持half（本次不调用）。这只是可行性诊断，不是提测建议。我负责probe及质量/快照证据；请你继续DDL两侧定位，也请提供C13.1 Git bundle/最新精确source diff以便我独立核验。
