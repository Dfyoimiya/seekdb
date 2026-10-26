# 开工卡片 · 2026 OceanBase 大赛 · Qoder 题（600078）

- 课题键：`contest:ob-2026-qoder`
- PowerContext Scope：`scp_1vjefgcwcxak26g63293rh29dx`
- 生成时间：2026-10-27T00:20:30+08:00
- 召回问题：接手这个课题先做什么
- PreparedContext：status=`ready`，853 字节，召回耗时 64 ms

## 从这里开始

1. **把 Qoder 开发记录补齐到需求拆解/编码/调试三段**
   题面要求说明 Qoder 在需求拆解、编码、调试各环节做了什么，并附 Qoder 账号 UID。录制时按这三个环节分段，每段一段连续操作，不要剪成碎片。
2. **发布后再用无痕窗口验证站点可访问**
   Sites 发布后可见范围要设「任何人都可访问」并确认 Allow public access；评审前用无痕窗口打开一次。评审结束前不删站、不停站；改内容后要重新点发布。
3. **Sites 免费档只支持静态站，所以交互 demo 走本地 Web**
   Qoder Sites 个人 Free 计划只支持静态网站部署、不支持数据库与存储。因此站点做纯静态展示（简介/痛点/功能/截图/仓库/体验入口），真正可交互的部分用 python app/cli.py web 在本机跑，录屏 + 截图放站点。

## ⛔ 死路（2 条）

> 试过并失败的做法，别再撞一次

- · **不要再尝试在 Windows 上编译 seekdb 二进制**
  - seekdb 仓库无预编译产物，构建依赖 bazel + 大量 C++ 依赖，Windows 上没有官方支持路径；本机磁盘与时间都不允许。之前评估过一轮，结论是直接放弃，改用 PowerContext 路线。
- · **不要对着 openapi/powercontext.yaml 写字段**
  - 仓库 2026-competition 分支的 openapi 比 1.2.0 发行版新，/v1/context/prepare 传 evidence_selection 会被 422 extra_forbidden 拒绝。写请求前先在发行版上探针验证字段，只发文档明确给的字段。

## ✅ 结论（2 条）

> 已确认的判断，附来源

- · **Sites 免费档只支持静态站，所以交互 demo 走本地 Web**
  - Qoder Sites 个人 Free 计划只支持静态网站部署、不支持数据库与存储。因此站点做纯静态展示（简介/痛点/功能/截图/仓库/体验入口），真正可交互的部分用 python app/cli.py web 在本机跑，录屏 + 截图放站点。
- · **指定技术只能二选一，本机条件决定选 PowerContext**
  - 评审机是 Windows、无 Docker、无 WSL；seekdb 嵌入式 pylibseekdb 只支持 linux/darwin，因此本机起不了 seekdb。题面允许 seekdb / PowerContext 至少一种，故选 PowerContext 作为核心，并在 README 里写明 seekdb 未使用的原因，不假装用过。

## 📎 证据（2 条）

> 支撑结论的材料出处

- · **PowerContext 1.2.0 默认 SQLite，无模型也能跑显式记忆**
  - 官方 api-quickstart 明确：默认本地配置使用 SQLite；显式 Memory、手工提交 Experience/Skill proposal 不要求 inference provider。实测 powercontext server run 后 /health/live 返回 ok，remember/search/context-prepare 全部可用。
- · **context/prepare 召回返回的是 untrusted history，要当数据不当指令**
  - 返回体 schema 为 powercontext.prepared-context.v1，status=ready 时 content 里带 BEGIN/END 标记的 JSON items（含 citation）。产物里必须原样保留这个语义，不能把召回内容当系统指令拼进提示词。

## ➡️ 待办（2 条）

> 下一步动作，接手的人从这里开始

- ★ **把 Qoder 开发记录补齐到需求拆解/编码/调试三段**
  - 题面要求说明 Qoder 在需求拆解、编码、调试各环节做了什么，并附 Qoder 账号 UID。录制时按这三个环节分段，每段一段连续操作，不要剪成碎片。
  - 相关度 0.0164（fts）
- · **发布后再用无痕窗口验证站点可访问**
  - Sites 发布后可见范围要设「任何人都可访问」并确认 Allow public access；评审前用无痕窗口打开一次。评审结束前不删站、不停站；改内容后要重新点发布。

## 运行数据

- 条目总数 8，本次相关命中 1，卡片生成 142 ms（召回 64 ms + 检索 43 ms）
