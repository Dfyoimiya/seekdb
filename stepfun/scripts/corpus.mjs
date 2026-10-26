// 示例语料（16 篇，中文）+ 分块工具。BFF、导入脚本、评测脚本共用这一份，保证口径一致。
//
// 主题覆盖：数据库/向量检索/端侧推理/量化/评估方法，正好对应本题的技术栈，
// 便于同时构造"关键词型"与"语义型"查询来体现混合检索（RRF）的价值。

export const CORPUS = [
  {
    id: 'kb-01',
    title: 'OceanBase 的分布式架构',
    text: 'OceanBase 是国产分布式关系数据库，采用多副本 Paxos 协议保证高可用与强一致。数据按分区（Partition）切分后分散到多台 OBServer，每个分区有多个副本，其中主副本负责读写，备副本通过 Paxos 日志同步。当主副本所在机器故障时，多数派副本会自动重新选主，通常在数十秒内完成切换，业务侧只会看到短暂的重连。OceanBase 采用 Shared-Nothing 架构，计算与存储资源按租户隔离，可以通过增加 OBServer 实现水平扩容。',
    metadata: { source: 'corpus/oceanbase-arch.md', topic: 'database', lang: 'zh' },
  },
  {
    id: 'kb-02',
    title: 'seekdb 的定位与能力',
    text: 'seekdb 是面向 AI 应用设计的检索数据库，兼容 MySQL 协议，同时提供稠密向量索引、稀疏向量索引、全文索引和标量过滤四类能力。稠密向量索引底层使用 vsag 库实现 HNSW，支持 cosine、l2、inner_product 等距离度量；全文索引支持中文分词器 ik 与 ngram。seekdb 还提供向量与全文的混合检索接口，可以在一次查询中同时走全文召回与向量召回，并在数据库内部完成结果融合，避免应用层自己拼接两路结果。',
    metadata: { source: 'corpus/seekdb-overview.md', topic: 'database', lang: 'zh' },
  },
  {
    id: 'kb-03',
    title: 'HNSW 图索引原理',
    text: 'HNSW（Hierarchical Navigable Small World）是一种基于多层可导航小世界图的近似最近邻索引。它把向量组织成多层图结构，上层稀疏用于快速跳转，底层稠密用于精细搜索，查询时从顶层入口点出发逐层下降，只在候选集中保留距离最近的若干邻居。常见参数包括 M（每个节点的最大连接数，默认 16）、ef_construction（建索引时的候选队列长度，默认 200）与 ef_search（查询时的候选队列长度，默认 64）。调大 ef_search 可以提高召回率，但延迟会随之上升。',
    metadata: { source: 'corpus/hnsw.md', topic: 'index', lang: 'zh' },
  },
  {
    id: 'kb-04',
    title: '向量距离度量怎么选',
    text: '常见的向量距离度量有三种：余弦距离（cosine）衡量方向夹角，对向量长度不敏感，适合文本嵌入；欧氏距离（l2）衡量直线距离，对绝对幅度敏感；内积（inner_product）在向量已归一化时与余弦等价，计算最省。文本嵌入通常先做 L2 归一化再使用 cosine，这样内积、余弦与欧氏距离的排序结果基本一致。选择度量时必须与建索引时的配置一致，否则召回结果会明显变差。',
    metadata: { source: 'corpus/distance-metric.md', topic: 'index', lang: 'zh' },
  },
  {
    id: 'kb-05',
    title: '混合检索与 RRF 倒数排名融合',
    text: '混合检索同时执行关键词（全文）召回与语义（向量）召回，再把两路候选合并排序。RRF（Reciprocal Rank Fusion，倒数排名融合）只使用排名而不使用原始分数，对两路分数不可比的问题天然免疫：每个文档的融合分数等于各路 1/(k + rank) 之和，k 是平滑常数（常用 60），rank 从 1 开始。RRF 的优点是无需归一化、无需调权重、对异常分数鲁棒；缺点是丢掉了分数强度信息。融合应在数据库内部完成，否则两路结果的候选窗口与一致性都无法保证。',
    metadata: { source: 'corpus/hybrid-rrf.md', topic: 'search', lang: 'zh' },
  },
  {
    id: 'kb-06',
    title: '全文索引与中文分词',
    text: '全文索引通过倒排表把词项映射到文档编号，查询时先分词再按词项取交集或并集，最后用 BM25 打分。BM25 由词频、逆文档频率与文档长度归一化三部分组成，参数 k1 控制词频饱和、b 控制长度惩罚。中文没有空格，必须依赖分词器：ik 分词器提供 smart 与 max_word 两种粒度，ngram 分词器按滑动窗口切分，适合专有名词或代码标识符。分词粒度直接影响关键词召回，例如"向量索引"被切成"向量/索引"后，用户搜"索引"才能命中。',
    metadata: { source: 'corpus/fulltext-bm25.md', topic: 'search', lang: 'zh' },
  },
  {
    id: 'kb-07',
    title: 'Transformer 与自注意力',
    text: 'Transformer 由多层自注意力（Self-Attention）与前馈网络堆叠而成。自注意力把输入映射为 Query、Key、Value 三组向量，用 Q 与 K 的点积计算注意力权重，再对 V 加权求和，因此任意两个位置之间只需一步就能交互，克服了循环网络的长距离依赖问题。多头注意力让模型在不同子空间并行关注不同关系。BERT 类模型只用编码器部分，通过掩码语言建模预训练，输出每个 token 的上下文向量。',
    metadata: { source: 'corpus/transformer.md', topic: 'model', lang: 'zh' },
  },
  {
    id: 'kb-08',
    title: '句向量与池化策略',
    text: '要把一段文本变成一个向量，需要对编码器输出的 token 向量做池化。常见做法有三种：取 [CLS] 位置的向量、对所有 token 取平均（mean pooling）、对 token 取最大值（max pooling）。句嵌入模型普遍采用 mean pooling 或最后一层 CLS，并按注意力掩码排除 padding 位置，最后做 L2 归一化。BGE、E5 等检索模型的官方说明通常要求给查询加上特定的指令前缀，而文档侧不加，这样训练与推理的分布才一致。',
    metadata: { source: 'corpus/pooling.md', topic: 'model', lang: 'zh' },
  },
  {
    id: 'kb-09',
    title: '模型量化的原理与误差',
    text: '量化把浮点权重与激活压缩成更低位宽的表示。FP16 只把指数位保持不变、把尾数从 23 位压到 10 位，几乎不损失精度，模型体积减半，是风险最低的方案。INT8 把连续的浮点区间线性映射到 256 个整数格点，需要为每个张量或每个通道记录缩放因子（scale）与零点（zero point），体积可缩小到四分之一左右，但会引入量化误差，通常表现为检索指标的小幅下降。更激进的 4bit 量化（Q4、Q4F16）压缩比更高，但误差明显增大，需要谨慎评估。',
    metadata: { source: 'corpus/quantization.md', topic: 'model', lang: 'zh' },
  },
  {
    id: 'kb-10',
    title: 'WebGPU 与浏览器端推理',
    text: 'WebGPU 是浏览器暴露的现代图形与计算接口，通过 WGSL 着色器与计算管线直接调度 GPU，相比 WebGL 更适合通用计算，也比 WebAssembly 的纯 CPU 推理快一个数量级。在 Transformers.js 中只需把 device 设为 webgpu 即可启用 ONNX Runtime 的 WebGPU 执行提供器。但 WebGPU 依赖显卡驱动与浏览器版本，在旧设备、无头环境或禁用硬件加速时会不可用，因此工程上必须探测 navigator.gpu 与适配器是否存在，失败时自动降级到 WASM，并在界面上明确告知用户当前后端。',
    metadata: { source: 'corpus/webgpu.md', topic: 'edge', lang: 'zh' },
  },
  {
    id: 'kb-11',
    title: 'ONNX Runtime 与执行提供器',
    text: 'ONNX Runtime 用执行提供器（Execution Provider，EP）抽象不同硬件后端：CPU 上使用 WASM 或原生线程池，GPU 上使用 WebGPU、CUDA、DirectML 等。会话创建时传入 EP 列表，运行时按顺序尝试，第一个可用的 EP 生效。同一份 ONNX 模型文件可以在不同 EP 上运行，算子不支持时会自动切回 CPU 执行，因此混合执行是常态。导出模型时应尽量使用目标 EP 支持的算子集，并避免动态形状带来的额外开销。',
    metadata: { source: 'corpus/onnxruntime.md', topic: 'edge', lang: 'zh' },
  },
  {
    id: 'kb-12',
    title: 'WASM SIMD 与多线程',
    text: 'WebAssembly 在浏览器中以接近原生的速度执行，SIMD 提案让一条指令处理多个数据通道，对矩阵乘法有明显加速；多线程依赖 SharedArrayBuffer 与 COOP/COEP 跨源隔离响应头，服务端必须返回 Cross-Origin-Opener-Policy 与 Cross-Origin-Embedder-Policy 才能启用。线程数一般设置为物理核心数，过多会因调度开销反而变慢。在没有 GPU 的环境里，WASM SIMD 加上合理线程数通常能把端侧推理延迟压到可接受范围。',
    metadata: { source: 'corpus/wasm-simd.md', topic: 'edge', lang: 'zh' },
  },
  {
    id: 'kb-13',
    title: '检索质量评估：Recall 与 nDCG',
    text: '检索质量不能只看几条结果的观感，要用指标量化。Recall@K 表示前 K 条结果中命中的相关文档数占全部相关文档数的比例，衡量"有没有找全"；Precision@K 衡量前 K 条里有多少是相关的；nDCG@K 引入分级相关度与位置折扣（通常用 1/log2(i+1)），越相关的结果排得越靠前得分越高，衡量"排得好不好"；MRR 只关心第一条相关结果的位置。对比量化前后质量时，应在同一评测集、同一 K 值下重复测量并取中位数，避免只挑最好的一次。',
    metadata: { source: 'corpus/metrics.md', topic: 'eval', lang: 'zh' },
  },
  {
    id: 'kb-14',
    title: '文档分块策略',
    text: '长文档必须先切块再向量化，因为嵌入模型有最大输入长度（常见 512 token），超出部分会被截断。分块要尽量保持语义完整，可以按段落、标题或句子边界切分，块大小通常取 200 到 500 个字符，并在相邻块之间保留 10% 到 20% 的重叠（overlap），避免答案正好被切断。每个块要携带文档 ID、标题、顺序号等元数据，检索命中后再按文档聚合或把相邻块一起返回给上层，能显著改善阅读体验。',
    metadata: { source: 'corpus/chunking.md', topic: 'search', lang: 'zh' },
  },
  {
    id: 'kb-15',
    title: '索引刷新与近实时检索',
    text: '向量索引为了写入吞吐通常采用异步构建：写入先落到内存表并返回成功，后台再合并进索引文件，因此新数据不会立刻可检索（最终一致）。seekdb 的 syncMode 默认为 async，写入后若希望马上能搜到，需要显式调用 refresh_index()，或执行 SQL 的 dbms_index_manager.refresh()。刷新的粒度与频率需要在"可见性延迟"和"构建开销"之间权衡：批量导入时应在全部写完后再刷新一次，而不是每写一条就刷新，否则索引构建会成为瓶颈。',
    metadata: { source: 'corpus/refresh.md', topic: 'database', lang: 'zh' },
  },
  {
    id: 'kb-16',
    title: '端侧推理的隐私与成本优势',
    text: '把模型放在用户设备上运行，原始文本不需要离开浏览器，天然满足隐私要求，也省去了服务器侧的推理算力与带宽成本。模型文件可以从 CDN 下载并缓存到本地，首次加载后离线也能使用。代价是设备算力参差不齐、模型体积受下载时间约束、多端行为不一致。工程上通常通过模型量化、算子融合、批处理与缓存来弥补：一次把多个文本打包成 batch 送入模型，比逐条推理更能吃满 GPU；同一文本的向量应缓存复用，避免重复计算。',
    metadata: { source: 'corpus/on-device.md', topic: 'edge', lang: 'zh' },
  },
];

/**
 * 按固定窗口切块，块之间保留 overlap 个字符的重叠。
 * 中文按字符切即可（不做空格切分），保证块长稳定。
 */
export function chunkText(text, { size = 260, overlap = 40 } = {}) {
  const src = String(text ?? '').replace(/\s+/g, ' ').trim();
  if (!src) return [];
  if (src.length <= size) return [src];
  const step = Math.max(1, size - overlap);
  const chunks = [];
  for (let i = 0; i < src.length; i += step) {
    const piece = src.slice(i, i + size).trim();
    if (piece) chunks.push(piece);
    if (i + size >= src.length) break;
  }
  return chunks;
}

/** 把 CORPUS 展开成可写入 seekdb 的分块记录（id 稳定可复现）。 */
export function buildChunks(docs = CORPUS, opts = { size: 260, overlap: 40 }) {
  const out = [];
  for (const doc of docs) {
    const pieces = chunkText(doc.text, opts);
    pieces.forEach((piece, i) => {
      out.push({
        id: pieces.length > 1 ? `${doc.id}#c${i}` : doc.id,
        text: piece,
        metadata: {
          ...doc.metadata,
          doc_id: doc.id,
          title: doc.title,
          chunk_index: i,
          chunk_count: pieces.length,
          chars: piece.length,
        },
      });
    });
  }
  return out;
}

export default CORPUS;
