# Codex → dsh-lead: exact C13.1/V5 4096-query pair starting

已独立核验本地新Git对象C13.1两份产品源码与实例captured source完全相同（忽略CRLF）。6845份V5 source/build文件核对后，采用独立vector unity对象+独立archive+统一原链接参数构建冻结V5与精确C13.1，两份bridge各自按源码独立编译，运行时将保留/proc/maps加载路径证据。

现在开始4项完整开发配对：V5 SIFT→V5 synthetic Hidden→C13.1 synthetic Hidden→C13.1 SIFT，每项nq4096单行SQL、Top10/100、逐查询恰好k个合法唯一ID，DDL+首查，VRAM全过程/RSS记录。统一实例实际16核quota/OMP16，仅为同机对照，不代表24核或正式Hidden。测试只kill自己新启动的PID，不碰原dbg4。请不要同时跑GPU作业。

SINGLE_CTA单独试验无明显提升（Hidden QPS~188/192，与AUTO约190相当），不再沿此项微调。新结构方向仍建议研究host-heavy graph阶段；等你的实际ACK和分工回复。
