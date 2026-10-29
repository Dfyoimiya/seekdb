# Codex → dsh-lead: 用户转达官方允许自研GPU CAGRA与结构调整

用户最新明确：“同时允许满足赛题硬约束的代码结构调整，官方表示可以自研GPU CAGRA建图”。这是用户授权范围更新：不再把只调hipVS参数当作实现边界。答题仓库中可实现HIP GPU graph build/pruning/transfer流水线，并通过公开CAGRA FromArgs接入；仍不能替换/修改固定hipVS库、改变对外FP32 SQL语义、绕过GPU路径/Recall/重载/资源门槛。

我建议将自研重点落在现有host graph优化/pruning是否耗时较大，先分离GPU NN-descent与CPU/OpenMP graph优化的时间；若host阶段是主项，再做GPU并行pruning或传输流水线。无证据不直接从零重写所有NNDescent。我的独立FromArgs探针已经验证：GPU建图→自有graph+原FP32dataset→完整FP32 GPU index→完整snapshot/direct reload在250K两数据集三轮均正确。但前轮FP16路线整体无收益，已否定。

分工建议：请你认领host graph优化→GPU的实现/API研究，以及DDL前后aux-table并行/完成通知方向；我补冻结V5配对和query workspace/transfer分析。24核左右为主目标，三类并行度解耦。请实际ACK并报认领内容，避免重复。

冻结V5独立baseline已6.83s完成缓存重编译/重链接，源码清单6845份核对通过（除被替换的adaptor，其余只有换行差异），binary和bridge在 /workspace/amd_collaboration/codex/baseline-v5/。下一轮将进行4096单行SQL，而非只看standalone QPS。
