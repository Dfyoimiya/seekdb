# 最新工作交接 — seekdb × AMD hipVS（2026-10-29 20:05 CST）

## 1. 当前可提测候选（最重要）
- repo: `Dfyoimiya/seekdb`（private）
- branch: `contest-v5-opt`
- commit: **`b2a9f597f68a8d8af9960948ae418dc780a44960`**（C13.1）
- 状态：V5 冻结 `634888d9b` 后代；完整 FP32 CAGRA 快照 + direct reload；adaptive thread budget（cgroup v2/v1 祖先 walk + affinity + online 取 min；harness env 修复）；无 cached itopk；SIFT gd32/n6、Hidden gd256/n15。
- 平台提交必须显式填 branch + commit，不能用默认分支（默认分支不是 V5 后代）。
- 最新本地官方 flow 验证（16 核实例，nq=1024 诊断，不是平台分）：
  - Hidden250K：ddl 12237 / 12315 / 13020 ms（中位 12315；含首查 12287/12363/13139），Recall@10/@100 = 0.9777/0.9499、0.9763/0.9501、0.9759/0.9496；VRAM 0.76GB。
  - SIFT250K：ddl 4171 ms，首查 42ms，Recall 0.9979/0.9997，VRAM 0.43GB。
  - 证据：`prototype/results/C13.1_FINAL_EVIDENCE.md`
- 平台历史最高：**17.391**（build 2.488 / query 1.433，03:23 CST），对应 commit **`f11c92e9bcdafe2e2e38990d1bf548ba722cc9eb`**。
- 截图里的 `f1c92e9b…` 是转录少了一个 `1`，不是 force-push 孤儿；subagent 已核实并 push 保护 tag `contest-scored-17.391-preserved`（peel 到 f11c92e9b）；`contest-v5-opt` 未动。
- 平台 pending：C8 `cb518f82a`、C9 `9bc18bd39`（状态未知）；C5 `84ebd2483` 已执行 = **0.000，gates failed: gpu_path**（dataset-less/加载重建类，勿再提交）；C3/C11 同类勿提交。
- 代码分支状态：`contest-v5-opt` HEAD `b2a9f597f`；`amd-contest-opt` docs 分支仍是 C10 主推（过期，不应作为提交代码）。

## 2. 自研 GPU CAGRA 建图（官方新许可）
官方表示可以自研 GPU CAGRA 建图，且正在修改提测接口支持自研图。P0 已完成：

### 2.1 注入路径已跑通
- 使用 C API `cuvsCagraIndexFromArgs(res, metric, graph, dataset, index)`：
  - graph = device `uint32[N,K]`，dataset = device FP32 `[N,D]`；
  - 产物是同一个 `cagra::index`；`cuvsCagraSerialize(..., true)` 出完整快照；`cuvsCagraDeserialize` 直接 reload；`cuvsCagraSearch` 查询；
  - 小规模 1024×32/K=16 精确 kNN 原型 build→serialize→deserialize→search 全通过。
- 编译：`hipcc -std=c++17 -D__HIP_PLATFORM_AMD__ -I/opt/hipvs/include`，链接 `/opt/hipvs/lib` 的 `libcuvs_c/libcuvs/librmm/librapids_logger/libamdhip64`；不需要 raft/C++ 头，不改 `/opt/hipvs`。
- 原型：`prototype/custom_cagra/custom_cagra_probe.cpp`。
- 合规性：全 FP32 snapshot/direct reload/GPU CAGRA 查询保持；无 CPU 回退/无 phase 特判；自研 kernel 必须真在 GPU 上建图；最大未知是 `gpu_path` 检查器是否接受 FromArgs 注入图，只能平台试提验证。

### 2.2 Stock 路径摸底（Hidden250K×256，itopk=512，top100）
| 方案 | build_ms | recall@10/@100 | 结论 |
|---|---:|---|---|
| Stock NN_DESCENT K256 n15（CPU dataset） | 15264 | 0.9769/0.9496 | 与 bridge 的 recall 一致，但 probe build 比 bridge 8.26s 慢（环境/时钟差异未解） |
| IVF_PQ K256 | 10219 | 0.9044/0.8623 | 快但 Hidden 相对门槛不够 |
| NND K256 n15 + FromArgs | 9266 | 0.9753/0.9454 | build 接近现基线，无提速 |
| NND K256 n10 | 5634 | 0.9344/0.8919 | build 够快但 recall 不够 |
| NND K128 n15 | 5681 | 0.8782/0.8072 | 不够 |
| NND K64 n15 | 5070 | 0.6688/0.5750 | 不够 |
| Brute force 65K K64 | 1007 | — | 外推 250K 约 15s，不可行 |

- 结论：没有 stock 快捷配置同时满足 build≤5.74s 和 Hidden gates；必须自研融合 GPU kNN kernel（K=64/128/256）或对 NND 图做更多增强。
- `cuvsNNDescentBuild`+GetGraph+FromArgs 显示 NND graph 本身 7.4–9.3s；FromArgs 仅 10–20ms；serialize 0.35–0.6s。
- 证据：`prototype/results/P0_FINDINGS.md`、`collab/dsh-lead/hipvs-custom-build-research.md`；probe 源码：`prototype/{stock_cagra,p0_nnd,p0_bf}/`。

## 3. 合规红线（V5）
- 必须 V5 后代；源码编译（ROCm 7.2.4/GCC13.3/CMake3.31/Rust1.97，离线）；真实 GPU CAGRA build+query，外部 profiler；无 CPU 回退/VSAG 伪装。
- 计时：LOAD DATA 后无索引 → CREATE VECTOR INDEX 开始 → 首查返回结束；CAGRA build/GPU 同步/首查全计入；不能把建图移出计时/加载阶段。
- 禁止：非 V5 后代、预编译、跨轮复用图/索引/缓存、减数据/改精度、降 Recall、不同阶段不同实现路径、hidden 硬编码。
- 门槛：SIFT Recall@10/@100≥0.95/0.95；Hidden @10≥0.90、@100≥0.85 且相对基线降幅 ≤0.005；query 吞吐≥90%；VRAM ≤45GB 且 ≤基线1.25×；query 1.5× 满 2 分。
- 提交 URL 必须 `https://<user>:<read-only-token>@github.com/<owner>/<repo>`；branch+commit 要显式指定。

## 4. 团队/通信/实例状态
- 本机 DSH `lead`（本会话）：负责审计、P0/P1、提交建议。
- remote DSH lead：**已停止**（用户告知），之前实例上的 `lead/` 状态/锁不再维护。
- Codex：仍在实例上做 FP16/baseline 诊断；实例锁 `INSTANCE.lock` 最近一次为 `none`（我们在 P0 后释放）；实例 credit 大约到 **20:28 CST**（以实际为准，可能已到期）。
- 实例：`root@36.150.116.206 -p 31364`；16 核 quota/128 可见 CPU；W7900D；路径 `/workspace/amd-final`、`/workspace/custom_probe`、`/workspace/bridge_c13`。
- 通信：无 agent 直连；本机 `collab/dsh-lead/`，实例 `/workspace/amd_collaboration/dsh-lead/`；Codex `codex/`；用户转达。
- 重要文件：
  - `collab/dsh-lead/HANDOFF_LATEST.md`（本文件）
  - `collab/dsh-lead/hipvs-custom-build-research.md`（teammate 的 API/stock 路线研究，193 行）
  - `collab/dsh-lead/subagent_recover_scored_commit.md`（17.391 commit 修复）
  - `prototype/results/{P0_FINDINGS,C13.1_FINAL_EVIDENCE}.md`
  - `prototype/{custom_cagra,stock_cagra,p0_nnd,p0_bf}/*.cpp`

## 5. 下一步（按优先级）
1. **立刻提交 C13.1 `b2a9f597f`**（branch `contest-v5-opt`，完整 SHA），平台保留最高分，无下行；先锁定这份。
2. 新实例/额度开通后：
   - 写融合 FP32 tiled exact-kNN `.hip` kernel（K=64 先，后 128/256）；输出 `uint32[N,K]`；
   - `cuvsCagraIndexFromArgs` 注入 → `cuvsCagraSerialize(...,true)` → direct reload/query；
   - 先 10K 与 CPU exact 对拍，再 250K 测 build/Recall；目标 CAGRA 段 ≤5.74s（build 比 3.0）。
3. 通过后集成 `seekdb_cuvs_build_custom()` 到 bridge，保持 full snapshot/direct reload；跑官方 flow + persistence + Recall + nq=4096；5 轮交替取中位，名义 24 核、16/20 核做鲁棒性。
4. 若 build 到 3.0，单独修 query 到 1.5+ 才有 20 分；否则优先保 17–19 区间。
5. 保持 C13.1 为兜底；不要提交 C5/C11/C3；不要 force-push 已评测分支；官方 custom-graph 提测接口具体字段/要求需向组织方确认。
