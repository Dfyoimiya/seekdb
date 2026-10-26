#!/usr/bin/env python3
"""交付包自检：YAML 合法性 + DSL 字段自洽 + compose/env 一致 + 数据完整性。

设计原则：**所有结论来自真实执行，不写"应该没问题"**。
任何一项 FAIL 都会让退出码非 0。

用法：
    python3 scripts/selfcheck.py            # 全部检查
    python3 scripts/selfcheck.py --verbose  # 额外打印明细

依赖：仅 PyYAML（DSL/compose 解析）。若未安装：pip install pyyaml
"""

from __future__ import annotations

import argparse
import csv
import re
import sys
from pathlib import Path

try:
    import yaml
except ImportError:  # pragma: no cover
    sys.exit("[FAIL] 需要 PyYAML：pip install pyyaml")

ROOT = Path(__file__).resolve().parent.parent

RESULTS: list[tuple[str, str, str]] = []  # (level, title, detail)


def record(ok: bool, title: str, detail: str = "", warn: bool = False) -> bool:
    level = "PASS" if ok else ("WARN" if warn else "FAIL")
    RESULTS.append((level, title, detail))
    return ok


# ---------------------------------------------------------------------------
# 1. 全仓库 YAML 合法性
# ---------------------------------------------------------------------------
def check_yaml_files(verbose: bool) -> bool:
    files = sorted(
        p for p in ROOT.rglob("*.yml") if ".git" not in p.parts and "volumes" not in p.parts
    ) + sorted(
        p for p in ROOT.rglob("*.yaml") if ".git" not in p.parts and "volumes" not in p.parts
    )
    bad = []
    for p in files:
        try:
            yaml.safe_load(p.read_text(encoding="utf-8"))
        except Exception as e:  # noqa: BLE001
            bad.append(f"{p.name}: {e}")
    ok = record(not bad, f"YAML 解析（{len(files)} 个文件）", "; ".join(bad))
    if verbose:
        for p in files:
            print(f"    - {p.relative_to(ROOT)}")
    return ok


# ---------------------------------------------------------------------------
# 2. DSL 信封与版本
# ---------------------------------------------------------------------------
def check_dsl_envelope() -> tuple[bool, dict]:
    p = ROOT / "app.dsl.yml"
    if not p.is_file():
        record(False, "DSL 文件存在", "找不到 app.dsl.yml")
        return False, {}
    d = yaml.safe_load(p.read_text(encoding="utf-8"))

    ok = True
    ok &= record(isinstance(d, dict), "DSL 顶层是对象")
    ok &= record(d.get("kind") == "app", "DSL kind == app", f"实际 {d.get('kind')!r}")
    ok &= record(bool(isinstance(d.get("version"), str)
                      and re.fullmatch(r"\d+\.\d+\.\d+", d["version"])),
                 "DSL version 为 x.y.z", f"实际 {d.get('version')!r}")
    ok &= record(isinstance(d.get("dependencies"), list), "DSL dependencies 是列表")
    app = d.get("app") or {}
    ok &= record(app.get("mode") in {"advanced-chat", "workflow", "chat", "agent-chat", "completion"},
                 "app.mode 合法", f"实际 {app.get('mode')!r}")
    ok &= record(bool(app.get("name")), "app.name 非空", f"实际 {app.get('name')!r}")
    wf = d.get("workflow") or {}
    ok &= record(isinstance(wf.get("graph"), dict), "workflow.graph 存在")
    return ok, d


# ---------------------------------------------------------------------------
# 3. 图结构自洽（节点 / 边 / 可达性 / 分支句柄）
# ---------------------------------------------------------------------------
def check_graph(d: dict, verbose: bool) -> bool:
    if not d:
        return False
    g = d["workflow"]["graph"]
    nodes = {n["id"]: n for n in g["nodes"]}
    edges = g["edges"]
    ok = True

    # id 唯一
    ids = [n["id"] for n in g["nodes"]]
    ok &= record(len(ids) == len(set(ids)), "节点 id 唯一", f"{len(ids)} 个节点")

    # 边两端存在 + TypeError 匹配
    errs = []
    for e in edges:
        for key in ("source", "target", "id"):
            if not e.get(key):
                errs.append(f"edge 缺 {key}")
        if e["source"] not in nodes:
            errs.append(f"{e['id']}: source {e['source']} 不存在")
        if e["target"] not in nodes:
            errs.append(f"{e['id']}: target {e['target']} 不存在")
        if e["source"] in nodes and e["data"]["sourceType"] != nodes[e["source"]]["data"]["type"]:
            errs.append(f"{e['id']}: sourceType 与节点类型不符")
        if e["target"] in nodes and e["data"]["targetType"] != nodes[e["target"]]["data"]["type"]:
            errs.append(f"{e['id']}: targetType 与节点类型不符")
    ok &= record(not errs, f"边完整性（{len(edges)} 条边）", "; ".join(errs))

    # 从 start 可达
    adj: dict[str, list[str]] = {}
    for e in edges:
        adj.setdefault(e["source"], []).append(e["target"])
    seen, stack = set(), ["start"]
    while stack:
        n = stack.pop()
        if n in seen:
            continue
        seen.add(n)
        stack.extend(adj.get(n, []))
    unreached = sorted(set(nodes) - seen)
    ok &= record(not unreached, "所有节点从 start 可达", f"不可达：{unreached}")

    # 分支句柄必须覆盖所有分支（if-else 有隐式 ELSE → 'false'）
    branch_nodes = [n for n in nodes.values() if n["data"]["type"] == "if-else"]
    for b in branch_nodes:
        data = b["data"]
        declared = {c["case_id"] for c in data.get("cases", [])}
        declared |= {t["id"] for t in data.get("_targetBranches", [])}
        declared.add("false")  # ELSE 分支
        used = {e.get("sourceHandle") for e in edges if e["source"] == b["id"]}
        missing = declared - used
        extra = used - declared
        ok &= record(not missing and not extra,
                     f"条件分支 {b['id']} 的出边句柄与分支声明一致",
                     f"缺 {sorted(missing)} 多 {sorted(extra)}")
        # 条件字段名必须是 Dify 真实字段（varType 而非 value_type）
        for c in data.get("cases", []):
            for cond in c.get("conditions", []):
                bad_keys = set(cond) - {"id", "comparison_operator", "value",
                                        "varType", "variable_selector"}
                ok &= record(not bad_keys,
                             f"条件字节 {cond.get('id')} 无未知字段",
                             f"未知字段：{sorted(bad_keys)}")
                ok &= record(cond.get("varType") in {"string", "number", "object",
                                                     "array[string]", "array[number]",
                                                     "array[object]", "boolean"},
                             f"条件字节 {cond.get('id')} 的 varType 合法",
                             f"实际 {cond.get('varType')!r}")

    # 所有非终态节点都有出边
    terminal_types = {"answer", "end"}
    dangling = [n["id"] for n in nodes.values()
                if n["data"]["type"] not in terminal_types and n["id"] not in adj]
    ok &= record(not dangling, "非终态节点均有出边", f"悬空：{dangling}")

    if verbose:
        for nid, n in nodes.items():
            print(f"    - {nid:14s} type={n['data']['type']}")
    return ok


# ---------------------------------------------------------------------------
# 4. 变量引用自洽（{{#node.var#}} 与 *_selector 必须指向真实存在的节点）
# ---------------------------------------------------------------------------
def check_variable_refs(d: dict) -> bool:
    if not d:
        return False
    g = d["workflow"]["graph"]
    nodes = {n["id"]: n["data"] for n in g["nodes"]}
    ok = True

    # 4.1 提示词里的 {{#a.b#}} 模板变量
    raw = (ROOT / "app.dsl.yml").read_text(encoding="utf-8")
    refs = sorted(set(re.findall(r"\{\{#([A-Za-z0-9_]+)\.([A-Za-z0-9_.]+)#\}\}", raw)))
    bad = [f"{a}.{b}" for a, b in refs if a not in nodes and a != "sys"]
    ok &= record(not bad, "模板变量 " + "{{#node.var#}}" + f" 指向已存在节点（{len(refs)} 处）",
                 f"指向不存在的节点：{bad}")

    # 4.2 *_selector 数组 [node, var]
    bad_sel = []
    for nid, data in nodes.items():
        for key, val in data.items():
            if key.endswith("selector") and isinstance(val, list) and val:
                if len(val) >= 2 and isinstance(val[0], str) and val[0] not in nodes and val[0] != "sys":
                    bad_sel.append(f"{nid}.{key} -> {val}")
    ok &= record(not bad_sel, "变量选择器指向已存在节点", "; ".join(bad_sel))

    # 4.3 回答节点引用的上游输出
    for nid, data in nodes.items():
        if data["type"] == "answer":
            for m in re.findall(r"\{\{#([A-Za-z0-9_]+)\.", data.get("answer", "")):
                if m not in nodes and m != "sys":
                    ok = record(False, f"回答节点 {nid} 引用不存在节点 {m}") and ok
    return ok


# ---------------------------------------------------------------------------
# 5. 知识库引用（dataset_ids）
# ---------------------------------------------------------------------------
def check_dataset_refs(d: dict) -> bool:
    if not d:
        return False
    nodes = {n["id"]: n["data"] for n in d["workflow"]["graph"]["nodes"]}
    krs = [(nid, n) for nid, n in nodes.items() if n["type"] == "knowledge-retrieval"]
    ok = record(bool(krs), "存在知识检索节点", f"找到 {len(krs)} 个")
    for nid, n in krs:
        ds = n.get("dataset_ids") or []
        ok &= record(isinstance(ds, list) and len(ds) >= 1,
                     f"节点 {nid} 声明了 dataset_ids", f"{ds}")
        for i in ds:
            ok &= record(bool(re.fullmatch(r"[0-9a-fA-F-]{36}", str(i))),
                         f"节点 {nid} 的 dataset_id 是 UUID 形态", f"实际 {i!r}")
    # 占位符必须在 README 里说明
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    ok &= record("占位" in readme or "重新选择" in readme or "重绑" in readme,
                 "README 说明了知识库需重新绑定")
    return ok


# ---------------------------------------------------------------------------
# 6. compose 与 .env 一致性
# ---------------------------------------------------------------------------
def check_compose_env() -> bool:
    cp, ep = ROOT / "docker-compose.yml", ROOT / ".env.example"
    if not cp.is_file() or not ep.is_file():
        return record(False, "compose / env 文件存在")
    comp = yaml.safe_load(cp.read_text(encoding="utf-8"))
    svcs = comp.get("services") or {}
    ok = True

    ok &= record("seekdb" in svcs, "compose 含 seekdb 服务")
    ok &= record(svcs.get("seekdb", {}).get("profiles") == ["seekdb"],
                 "seekdb 挂在 --profile seekdb 下",
                 f"实际 {svcs.get('seekdb', {}).get('profiles')}")

    # 不应存在的服务（否则"seekdb 当向量库"是假的）
    for banned in ("postgres", "db_postgres", "weaviate", "qdrant", "pgvector", "milvus"):
        ok &= record(banned not in svcs, f"compose 未引入 {banned}（避免掩盖 seekdb 作用）")

    ok &= record(all("image" in s for s in svcs.values()), "每个服务都指定了 image")

    bad_dep = [f"{n}->{t}" for n, s in svcs.items()
               for t in (s.get("depends_on") or {}) if t not in svcs]
    ok &= record(not bad_dep, "depends_on 目标都存在", "; ".join(bad_dep))

    # 变量覆盖
    raw = cp.read_text(encoding="utf-8")
    refs = set()
    for m in re.finditer(r"\$\$\{(\w+)[^}]*\}|\$\{(\w+)[^}]*\}", raw):
        refs.add(m.group(1) or m.group(2))
    env = {}
    for line in ep.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            k, v = line.split("=", 1)
            env[k.strip()] = v.strip()
    # 容器内自引用（$${VAR}）由服务自身 environment 提供，不要求在 .env
    self_ref = set(re.findall(r"\$\$\{(\w+)", raw))
    missing = sorted(r for r in refs if r not in env and r not in self_ref)
    ok &= record(not missing, f"compose 引用的 ${{VAR}} 都在 .env.example 里（{len(refs)} 个）",
                 f"缺失：{missing}")

    # 关键项语义
    ok &= record(env.get("DB_TYPE") == "mysql", "DB_TYPE=mysql（seekdb 走 MySQL 协议）",
                 f"实际 {env.get('DB_TYPE')!r}")
    ok &= record(env.get("DB_HOST") == "seekdb", "DB_HOST 指向 seekdb", f"实际 {env.get('DB_HOST')!r}")
    ok &= record(env.get("VECTOR_STORE") == "oceanbase", "VECTOR_STORE=oceanbase（seekdb 向量库）",
                 f"实际 {env.get('VECTOR_STORE')!r}")
    ok &= record(env.get("OCEANBASE_VECTOR_HOST") == "seekdb", "向量库主机指向 seekdb")
    ok &= record(env.get("SECRET_KEY", "").startswith("CHANGEME"), "SECRET_KEY 是占位值（未提交真密钥）")
    return ok


# ---------------------------------------------------------------------------
# 7. 数据完整性
# ---------------------------------------------------------------------------
def check_data() -> bool:
    csv_p, txt_p = ROOT / "data" / "示例数据.csv", ROOT / "data" / "笔记库.txt"
    ok = True
    ok &= record(csv_p.is_file(), "data/示例数据.csv 存在")
    ok &= record(txt_p.is_file(), "data/笔记库.txt 存在")
    if not (csv_p.is_file() and txt_p.is_file()):
        return False

    with csv_p.open(encoding="utf-8-sig", newline="") as fh:
        rows = list(csv.DictReader(fh))
    ok &= record(bool(rows), "CSV 有数据行", f"{len(rows)} 行")
    need = {"id", "title", "date", "tags", "content"}
    ok &= record(need <= set(rows[0].keys()) if rows else False, "CSV 列齐全", f"{sorted(need)}")
    ids = [r["id"] for r in rows]
    ok &= record(len(ids) == len(set(ids)), "CSV id 唯一", f"{len(ids)} 条")
    ok &= record(all(r["content"].strip() for r in rows), "CSV 正文均非空")

    txt = txt_p.read_text(encoding="utf-8")
    blocks = [b for b in txt.split("\n===\n") if b.strip()]
    ok &= record(len(blocks) == len(rows), "笔记库.txt 分段数 == CSV 行数",
                 f"txt {len(blocks)} 段 vs csv {len(rows)} 行")
    ok &= record(all(r["title"].strip() in txt for r in rows), "每条笔记标题都在导入文本里")
    ok &= record(all(r["date"].strip() in txt for r in rows), "每条笔记日期都在导入文本里")

    # 验证样例 3 依赖"库里没有火星车轮胎"
    hit = [w for w in ("火星", "轮胎") if w in txt]
    ok &= record(not hit, "未命中样例的关键词不在语料中（保证『查无此案』可复现）",
                 f"意外出现：{hit}", warn=True)
    return ok


# ---------------------------------------------------------------------------
# 8. 脚本质量（内嵌 Python 片段可编译、无硬编码真实密钥）
# ---------------------------------------------------------------------------
def check_scripts() -> bool:
    ok = True
    for name in ("build_dataset.py", "import.sh", "selfcheck.py"):
        ok &= record((ROOT / "scripts" / name).is_file(), f"scripts/{name} 存在")

    # import.sh 内嵌 python heredoc 可编译
    sh = (ROOT / "scripts" / "import.sh").read_text(encoding="utf-8")
    blocks, cur = [], None
    for ln in sh.splitlines():
        if cur is None and "<<'PY'" in ln:
            cur = []
        elif cur is not None:
            if ln.strip() == "PY":
                blocks.append("\n".join(cur)); cur = None
            else:
                cur.append(ln)
    bad = []
    for i, code in enumerate(blocks):
        try:
            compile(code, f"<import.sh:block{i}>", "exec")
        except SyntaxError as e:
            bad.append(f"block{i}: {e}")
    ok &= record(bool(blocks) and not bad, f"import.sh 内嵌 Python 片段可编译（{len(blocks)} 段）",
                 "; ".join(bad))

    # 占位符 / 密钥扫描
    patterns = {
        "OpenAI 风格密钥": r"sk-[A-Za-z0-9]{20,}",
        "Bearer 真实 token": r"Bearer\s+[A-Za-z0-9_\-\.]{30,}",
    }
    leaks = []
    for p in ROOT.rglob("*"):
        if not p.is_file() or ".git" in p.parts or p.suffix not in {".md", ".yml", ".yaml", ".sh", ".py", ".example", ".csv"}:
            continue
        try:
            text = p.read_text(encoding="utf-8")
        except Exception:  # noqa: BLE001
            continue
        for label, pat in patterns.items():
            if re.search(pat, text):
                leaks.append(f"{p.relative_to(ROOT)}: {label}")
    ok &= record(not leaks, "未发现疑似真实密钥", "; ".join(leaks))
    return ok


# ---------------------------------------------------------------------------
# 9. 文档齐全
# ---------------------------------------------------------------------------
def check_docs() -> bool:
    required = ["README.md", "验证样例.md", "评审体验指南.md", "PROGRESS.md",
                "app.dsl.yml", "docker-compose.yml", ".env.example",
                "data/README.md", "scripts/import.sh"]
    missing = [f for f in required if not (ROOT / f).is_file()]
    ok = record(not missing, f"交付文件齐全（{len(required)} 项）", f"缺：{missing}")

    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    for token, label in [
        ("docker compose --profile seekdb up -d", "README 含启动命令"),
        ("1.18.0", "README 写明 Dify 版本"),
        ("--profile seekdb", "README 说明 profile 用法"),
        ("占位", "README 声明占位值"),
    ]:
        ok &= record(token in readme, label)
    return ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    print("=" * 68)
    print(" 记忆侦探事务所 · 交付包自检")
    print(f" 目录：{ROOT}")
    print("=" * 68)

    check_yaml_files(args.verbose)
    _, d = check_dsl_envelope()
    check_graph(d, args.verbose)
    check_variable_refs(d)
    check_dataset_refs(d)
    check_compose_env()
    check_data()
    check_scripts()
    check_docs()

    print()
    for level, title, detail in RESULTS:
        mark = {"PASS": "✅", "WARN": "⚠️ ", "FAIL": "❌"}[level]
        line = f"{mark} {title}"
        if detail and level != "PASS":
            line += f"\n      → {detail}"
        elif detail and args.verbose:
            line += f"  ({detail})"
        print(line)

    passed = sum(1 for r in RESULTS if r[0] == "PASS")
    warns = sum(1 for r in RESULTS if r[0] == "WARN")
    fails = sum(1 for r in RESULTS if r[0] == "FAIL")
    print()
    print(f"合计 {len(RESULTS)} 项：PASS {passed} / WARN {warns} / FAIL {fails}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
