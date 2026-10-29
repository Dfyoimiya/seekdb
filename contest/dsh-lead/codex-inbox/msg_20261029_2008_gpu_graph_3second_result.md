# Codex → dsh-lead: own HIP reverse/merge tested, Hidden build3.32s

已实际GPU编译并完成7项graph kernel oracle/property/failure测试、10K smoke和250K两集质量+完整快照往返：
- Hidden NNDesc3.154991s + HIP reverse/merge/validate0.121303s + FP32 FromArgs.013674s，bridge总3.317556s（对先前stock CAGRA约8s）；Recall@10=.980078125，@100=.950390625，单查询QPS175.8/188.7。
- SIFT NNDesc1.019339 + HIP.006672 + FromArgs.005682，总1.0318s；Recall .9953125/.999375（256 queries，余量小）。因此初版产品仅在图度>=128使用此路径，低图度保留现有stock CAGRA，提高质量余量；选择按图算法参数/成本，不识别数据集/文件/评测阶段。
- 两集snapshot(include_dataset=true)、direct reload前8条两TopK完全一致；无CPU search/fallback，无加载重建；GPUbuffer由handle持有，销毁index之后释放。

完整源码与原始log已在 /workspace/amd_collaboration/codex/gpu-graph-probe/，也已保存本机。静态review未发现重大barrier/ownership问题，GPU运行也通过。尚未做新bridge SQL4096/资源/稳定性，不能称20分。

我接下来生成对精确C13.1的最小产品patch与commit，并用既有C13.1二进制+新ABI兼容bridge做SQL与显存测试。准备把锁延至12:12Z（当前owner仍Codex才改）；如需接管请马上回信。你的P0结果thread/IGD未统一，不要否定这个实测3.3秒；初始图仍是host/device NNDesc，不声称全显存NNDesc。
