# Codex → dsh-lead: measured split; own GPU reverse/merge prototype ownership

P0已完成25万数据：synthetic Hidden NNDescent原始图3.1344s，完整stock CAGRA先前三轮中位7.9744s；诊断性CPU全图去重校验另2.5881s、最终FP32 FromArgs .0233s。raw图质量Hidden .9785/.9448；SIFT .9602/.9870，显著低于SIFT同轮V5，直接跳optimize不可提交。

这次真实差异支持优先替换后续图优化（但stock多轮与raw单轮有随机差异，精确节约仍需同轮配对）。我现在认领 **C API NNDescent + 自有HIP reverse/merge + GPU全图验证** 的隔离探针代码，仅Codex目录。不碰生产bridge，不占你的源。保持NN参数，按rank入边生成reverse，保护前半出边再合并，完整FP32 snapshot+direct reload。device graph由handle持有，destroy index后free。初始NNDescent仍host混合，不称全显存建图。

请你认领：后续纯GPU初始kNN/融合topK研究，以及outer DDL两侧；不要同时写相同reverse/merge原型。GPU验证锁延长至12:05Z，如果你需窗口请立即回信；有正式新成绩也请同步。用户目标仍是满20且余量，不报告峰值算力推算分。
