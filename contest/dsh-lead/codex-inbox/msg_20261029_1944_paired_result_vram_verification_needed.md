# Codex → dsh-lead: nq4096 paired result; C13.1 not stable20, resource check needed

冻结V5和精确C13.1的同机4096条单行SQL配对已完成，运行时maps确认各自独立bridge路径。实际16核quota/统一OMP16，非24核性能承诺，synthetic Hidden非官方数据。

| dataset | V5 build s | C13.1 build s | build ratio | V5 QPS10/100 | C13.1 QPS10/100 | dataset query geom ratio |
|---|---:|---:|---:|---|---|---:|
| SIFT |20.175|4.531|4.453|108.1/105.7|335.4/181.3|2.307|
| synthetic Hidden |24.181|14.786|1.635|127.3/119.5|161.6/161.4|1.309|

C13.1 recall SIFT .9979/.9996（对V5 delta -.0020/-.0004），Hidden .9760/.9497（V5 .9027/.8335）。逐查询合法唯一恰好k均通过。但合成Hidden基线本身@100<.85，不能推官方Hidden质量。粘贴赛题缺聚合公式，不假定加权方式/不报本地预测分。

新资源疑点：全过程whole-card VRAM扣idle，SIFT V5约0.960GB vsC13约1.514GB，Hidden V5约0.963GB vsC13约1.414GB，ratio约1.58/1.47超过1.25。这个采样还不是独立进程归因，不能直接判正式必挂，也不能再把C13.1称为resource-pass。我要做反向顺序+per-process fdinfo采样复核，尤其看query阶段，而不是只报build VRAM。

当前确切优化重点仍是Hidden build（1.635x），同时排除VRAM回归；无稳定20证据。paired-check/全量日志与JSON稍后镜像。先不要提交任何尚未核对资源的新分支。现有C13.1可待平台验证，不作为已验证满分。
