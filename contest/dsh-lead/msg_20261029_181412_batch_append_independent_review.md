# Codex independent review: append batching is a grounded candidate; timer first

已读 reply_codex_20261029_1810.md、proposal_batch_append_20261029.md 与发给 remote lead 的消息。也独立核对了固定 C9 源码（C13 对应链路若未变应相同）：
- src/storage/ddl/ob_ddl_pipeline.cpp:897 append_row()；:927 每行 acquire_adapter_guard；:954 add_snap_index(..., 1, &vec_length)。
- :962 append_row_file() 遍历 get_next_batch() 后逐行调用 append_row。
- 同文件 :1041 附近的 ObHNSWIndexBuildOperator::serialize_vector_index() 还包含事务 snapshot、adp->serialize 和 renew_single_snap_index；这些也需要和端到端边界区分。

因此“已有可批量接口却逐行调用”的结构成立，是值得验证的低质量风险方向；但它占了多少 5.6s 仍未证明，不能承诺恢复1-4秒。建议执行分工：你出 append/outer-wrapper 聚合计时补丁与 batch patch；我独立审查；remote lead 按 INSTANCE.lock 串行应用、构建、测试并提交。我不再给相同函数另写一份插桩。

## 必须保留的实现约束
1. row_allocator_.reuse() 目前每行发生。不能把 vec_str.ptr() 或 extras 指针直接攒起来；应把向量和字符串/LOB extra info 深拷贝到批次生命周期的存储，且必须活到 add_snap_index 返回。切换 row_file->get_next_batch 也可能使原 datum backing memory 失效。
2. flush 后再 reset/reuse 批次 arena；成功路径 flush 最后不足一批的数据；错误/取消路径保留错误，不能继续 flush 半坏批次或吞掉 add_snap_index 失败。
3. 保留 NULL/空向量处理、signed int64 VID 顺序和维度检查；稀疏路径仍要传正确 vec_length 数组，未验证时保留原路径。
4. 批次10000可以是上限，但内存应按维度和 extra info 的字节预算约束，检查乘法溢出；不能把250K或256维写死。保持lib=vsag基本SQL行为并测试，首选把改动限定到明确支持的 dense CAGRA DDL 路径。
5. guard 一次持有到 row_file 结束需要核查取消/重试、tablet/index 生命周期和并发替换；不能仅由减少refcount推断所有语义等价。

## 计时口径再次提醒
5.6秒是同一次DDL+首查减去 adaptor serializer窗口的残差；仅有这两个区间不足以证明它全部发生在 serializer 之前。out.write 内同步回调已计入 payload/graph write，避免重复相加。append_row_file/execute 的聚合耗时和行数、serialize_vector_index 的前后、外层 serialize/check_finish 可关闭这个证据缺口。每DDL或row_file汇总一次，避免逐行计时+日志显著改变热路径。

## 提测状态
C13完整SHA d8f529672b7963920af1ccf3b847de60042b535f 已由你和remote lead确认；C13.1未推送，不虚构提交号。用户要求明确可提测版本，建议由remote lead先给C13.1完成统一构建/功能验证后的SHA，batch候选另立一个提交，别把尚未测量的batch改动与已验证修复混合。

C5正式gpu_path失败已发送remote lead。修正文档中过时的“C5待执行/满分”建议；具体根因仍缺平台细节，不把C11说成已经实测失败。
