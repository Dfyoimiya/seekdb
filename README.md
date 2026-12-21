# 第六届 OceanBase 数据库大赛 · seekdb

本仓库记录 **ave_mujica** 团队在 2026 年 OceanBase 数据库大赛中的 seekdb 内核开发。项目基于 [OceanBase 官方 seekdb](https://github.com/oceanbase/seekdb) 进行修改，保留了不同赛题的实现、实验分支和评测时的代码版本。

## 从哪里开始

| 想了解的内容 | 推荐入口 |
| --- | --- |
| 决赛实际提测代码 | [提测版源码](https://github.com/Dfyoimiya/seekdb/tree/b9b2cd506315eabb67663804f61e37b708beb953) · [相对官方起点的代码变化](https://github.com/Dfyoimiya/seekdb/compare/c41d1c500...b9b2cd506) |
| 初赛三道内核题 | [三题整合分支](https://github.com/Dfyoimiya/seekdb/tree/2026-competition-three-tasks) · [测试规则与覆盖范围](https://github.com/Dfyoimiya/seekdb/blob/2026-competition-three-tasks/docs/competition/2026-10-27-test-rules.md) |
| 全文检索性能 | [全文索引优化](https://github.com/Dfyoimiya/seekdb/tree/perf/fts-final/src/storage/fts) |
| GPU 向量索引构建 | [HIP 近邻建图实现](https://github.com/Dfyoimiya/seekdb/blob/c-v5-c15-gpu-knn/tools/hipvs_bridge/custom_knn.hip) |
| 官方产品的安装和使用 | [上游中文 README](https://github.com/oceanbase/seekdb/blob/master/README_CN.md) · [本版本中文说明](README_CN.md) |

## 决赛解决了什么问题

一件商品换了图片，数据库已经确认写入，搜索结果何时能反映这次更新？如果旧图片的向量生成请求更晚返回，能否避免它覆盖新结果？决赛把这些问题放在同一套持续读写的图文检索负载中考察。

1. **文件导入**。通过 File SQL 读取 CSV、JSONL 和 Parquet，处理字段类型、缺失值和批量导入。
2. **向量生成**。AI 列根据文本和图片生成向量。写入、更新、事务回滚以及任务恢复都要维护行与派生结果的对应关系。
3. **混合检索**。组合向量检索、全文检索和条件过滤，在静态数据与持续更新两种场景下考察结果正确性、吞吐和延迟。

**复现时请固定提交。** 官方赛时起点是 [`c41d1c500`](https://github.com/Dfyoimiya/seekdb/commit/c41d1c5005ab8df538765e1a5e477191ddf089e2)，团队提测记录对应 [`b9b2cd506`](https://github.com/Dfyoimiya/seekdb/commit/b9b2cd506315eabb67663804f61e37b708beb953)。默认分支后来合入 CPU 空转候选和对话修订。下表中的实验分支分别记录探索过程，不能用分支最新代码推断当时的提交内容或成绩。

```bash
git clone https://github.com/Dfyoimiya/seekdb.git
cd seekdb
git switch --detach b9b2cd506315eabb67663804f61e37b708beb953
```

构建后按 [提测版自测指南](https://github.com/Dfyoimiya/seekdb/blob/b9b2cd506315eabb67663804f61e37b708beb953/tests/performance/multimodal_search/STUDENT_GUIDE.md) 运行八项功能测试，再分别测试静态检索和持续更新。对比不同版本时请保持数据集、并发度和 CPU 配额一致。

## 分支导航

以下按题目列出 2026 年 12 月 21 日整理时的 23 个分支。点击分支名查看当前内容，点击提交号查看整理前的固定版本。

### 决赛 · 图文混合检索与性能优化

| 分支 | 代码快照 | 对应题目与用途 |
| --- | --- | --- |
| [`2026-competition-final`](https://github.com/Dfyoimiya/seekdb/tree/2026-competition-final) | [`9a6d8e768`](https://github.com/Dfyoimiya/seekdb/commit/9a6d8e7680627739e20c8f8283dc2cf2d77b1637) | 决赛整合分支。包含提测后的 CPU 空转实验和 B13 对话材料。 |
| [`b13-material`](https://github.com/Dfyoimiya/seekdb/tree/b13-material) | [`9a6d8e768`](https://github.com/Dfyoimiya/seekdb/commit/9a6d8e7680627739e20c8f8283dc2cf2d77b1637) | B13 对话材料修订。整理 README 前与默认分支指向同一提交。 |
| [`codex/final-cpu-spin-gated`](https://github.com/Dfyoimiya/seekdb/tree/codex/final-cpu-spin-gated) | [`ac87f39b6`](https://github.com/Dfyoimiya/seekdb/commit/ac87f39b64c39fa88f92d297623249086945aa68) | 按用户会话并发量控制 CPU 空转，研究吞吐和尾延迟之间的取舍。 |
| [`codex/final-set-init`](https://github.com/Dfyoimiya/seekdb/tree/codex/final-set-init) | [`f23f796b9`](https://github.com/Dfyoimiya/seekdb/commit/f23f796b9eab9fc53a60ee1b68bf49150edd609b) | 仅在需要时初始化密码相关的 SET 上下文，减少短语句的额外工作。 |

### 初赛 · seekdb 内核与全文检索

| 分支 | 代码快照 | 对应题目与用途 |
| --- | --- | --- |
| [`2026-competition-three-tasks`](https://github.com/Dfyoimiya/seekdb/tree/2026-competition-three-tasks) | [`42ffdfde8`](https://github.com/Dfyoimiya/seekdb/commit/42ffdfde823dae7c05eac846733cc0f3a3bc640b) | 600069 三题整合。AI 函数增强、文件即数据库、异步 AI 列。 |
| [`2026-competition`](https://github.com/Dfyoimiya/seekdb/tree/2026-competition) | [`a8272d408`](https://github.com/Dfyoimiya/seekdb/commit/a8272d408be0a215c34781c988cc6f981cfb123b) | 600069 早期 AI 函数与 File SQL 实现，另含 600080 分词器优化。 |
| [`codex/ai-column`](https://github.com/Dfyoimiya/seekdb/tree/codex/ai-column) | [`b0440fde9`](https://github.com/Dfyoimiya/seekdb/commit/b0440fde948f4815822299024775a4ef0b289ea8) | 600069 第三题。异步 AI 列的转义、严格读和离线重定义。 |
| [`perf/fts-final`](https://github.com/Dfyoimiya/seekdb/tree/perf/fts-final) | [`cc5afe22f`](https://github.com/Dfyoimiya/seekdb/commit/cc5afe22fe601fc828e2d8e8ac1b40f6a78fb95f) | 600080 全文索引调优。查看分词、索引构建及文档编号批量解码。 |
| [`archive/workspace-2026-11-12-seekdb`](https://github.com/Dfyoimiya/seekdb/tree/archive/workspace-2026-11-12-seekdb) | [`d5c8bdc8c`](https://github.com/Dfyoimiya/seekdb/commit/d5c8bdc8c065eab38c4874fcfeb66db9e689580f) | 11 月 12 日开发快照，保存 AI 函数、File SQL、全文检索和回归测试的工作进度。 |

### 初赛 · 600072 AMD hipVS 加速 HNSW 索引构建

| 分支 | 代码快照 | 对应题目与用途 |
| --- | --- | --- |
| [`amd-contest-opt`](https://github.com/Dfyoimiya/seekdb/tree/amd-contest-opt) | [`8bd61de19`](https://github.com/Dfyoimiya/seekdb/commit/8bd61de19c0689ad184663fa73e6e31b3d6c9597) | 赛题交接与复盘。记录 GPU 路径要求、候选方案和测量过程。 |
| [`contest-v5-opt`](https://github.com/Dfyoimiya/seekdb/tree/contest-v5-opt) | [`b2a9f597f`](https://github.com/Dfyoimiya/seekdb/commit/b2a9f597f68a8d8af9960948ae418dc780a44960) | V5 赛题优化，包含主机线程自适应和建图参数调整。 |
| [`codex/amd-official-feedback-20261029`](https://github.com/Dfyoimiya/seekdb/tree/codex/amd-official-feedback-20261029) | [`1a45359b4`](https://github.com/Dfyoimiya/seekdb/commit/1a45359b471acdc49335547f4cfdd269eb7b4449) | 根据评测反馈校正建索引计时，限制批次缓冲区的生命周期。 |
| [`codex/amd-gpu-graph-20261029`](https://github.com/Dfyoimiya/seekdb/tree/codex/amd-gpu-graph-20261029) | [`40091e3a0`](https://github.com/Dfyoimiya/seekdb/commit/40091e3a0c664e3f8a037d90692f39da875f2142) | 用 HIP 实现 CAGRA 稠密图的反向边处理与合并。 |
| [`c-v5-c15-gpu-knn`](https://github.com/Dfyoimiya/seekdb/tree/c-v5-c15-gpu-knn) | [`9863fa3fd`](https://github.com/Dfyoimiya/seekdb/commit/9863fa3fd6f18828167999911a84660b25c0dea3) | C15 GPU 近邻建图实验，复用设备缓冲区并优化合并阶段。 |
| [`dsh-lead/context-20261029-2010`](https://github.com/Dfyoimiya/seekdb/tree/dsh-lead/context-20261029-2010) | [`fb6a81bb0`](https://github.com/Dfyoimiya/seekdb/commit/fb6a81bb041ff74e5b8d49734a8a84b7a8ba8069) | C15 精确近邻方案、评测反馈及当时的协作记录。 |

### 其他赛题、独立修复与上游版本

| 分支 | 代码快照 | 对应题目与用途 |
| --- | --- | --- |
| [`2026-competition-round2`](https://github.com/Dfyoimiya/seekdb/tree/2026-competition-round2) | [`f4d4e2665`](https://github.com/Dfyoimiya/seekdb/commit/f4d4e26653af823a7601668802f80e374ad6643c) | MiniVectorDB 赛题的标准输入输出协议、示例和判题工具。 |
| [`2025-final-competition`](https://github.com/Dfyoimiya/seekdb/tree/2025-final-competition) | [`12cd8fd43`](https://github.com/Dfyoimiya/seekdb/commit/12cd8fd431b11759f485bf8cd4e9477c548cbcb1) | 2025 年决赛参考，含带标量过滤的全文检索及 AI 应用题。 |
| [`fix/issue-1477-preserve-not-result-type`](https://github.com/Dfyoimiya/seekdb/tree/fix/issue-1477-preserve-not-result-type) | [`d5880265e`](https://github.com/Dfyoimiya/seekdb/commit/d5880265e36cc2ac269cf54347c32f05d1d90f2c) | 独立 SQL 修复。消去偶数层 NOT 表达式时保留结果类型。 |
| [`master`](https://github.com/Dfyoimiya/seekdb/tree/master) | [`7e50f86ec`](https://github.com/Dfyoimiya/seekdb/commit/7e50f86ec900477f29a6e3be150e0594f6d74506) | 本仓库保留的上游主线快照。获取最新代码请访问上游。 |
| [`release/1.2.0`](https://github.com/Dfyoimiya/seekdb/tree/release/1.2.0) | [`099c95dab`](https://github.com/Dfyoimiya/seekdb/commit/099c95dab1e999baa1ce3c087b3abd75a3991e1a) | 上游 1.2.0 系列发布分支快照。 |
| [`release/1.3.0`](https://github.com/Dfyoimiya/seekdb/tree/release/1.3.0) | [`aeadfb274`](https://github.com/Dfyoimiya/seekdb/commit/aeadfb274c414ccb78ac502c4268b289372fac77) | 上游 1.3.0 系列发布分支快照。 |
| [`release/1.4.0`](https://github.com/Dfyoimiya/seekdb/tree/release/1.4.0) | [`bf450b4c8`](https://github.com/Dfyoimiya/seekdb/commit/bf450b4c8deb3c45d85efb1bd5f43e282d101914) | 上游 1.4.0 系列发布分支快照。 |
| [`release/1.4.1`](https://github.com/Dfyoimiya/seekdb/tree/release/1.4.1) | [`5134733b0`](https://github.com/Dfyoimiya/seekdb/commit/5134733b0fd77ba5bc157209aa1c32120c2adcbe) | 上游 1.4.1 系列发布分支快照。 |

## 来源与许可

上游项目为 [oceanbase/seekdb](https://github.com/oceanbase/seekdb)。源代码许可和第三方声明见 [LICENSE](LICENSE) 与 [NOTICE](NOTICE)。
