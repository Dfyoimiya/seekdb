"""规格解析 + 代码/测试索引 + 向量化 + 检索打分。纯标准库。

规格文件格式（Markdown + front-matter + 条目块）：

    ---
    spec: SPEC-EXPORT
    version: 2
    status: active
    module: orders
    updated: 2026-10-25
    ---
    # SPEC-EXPORT · 订单导出规格 v2

    ## REQ-EXPORT-001 CSV 列顺序与表头
    - status: active
    - module: orders
    - tags: csv, header, 表头, 列顺序
    - covers: app/orders/export.py

    导出的 CSV 必须固定列顺序……（正文可以多段）

条目 id 形如 `REQ-EXPORT-002` / `DEC-001`，`##` 一行即一条；条目内 `- key: value` 为元数据，
其余非空行为正文。**条目自身的 status 优先于文档级 status**，因此可以一条废弃、其余有效。
"""
from __future__ import annotations

import ast
import hashlib
import json
import math
import re
from dataclasses import dataclass, field, asdict
from pathlib import Path
from typing import Any, Iterable

from .util import relpath

ITEM_RE = re.compile(r"^##\s+([A-Z][A-Z0-9]*(?:-[A-Z0-9]+)+)\s*(.*)$")
META_RE = re.compile(r"^[-*]\s+([a-zA-Z_]+)\s*:\s*(.*)$")
CJK_RE = re.compile(r"[\u4e00-\u9fff]+")
LATIN_RE = re.compile(r"[a-z0-9_]+")
STOPWORDS = {
    "the", "a", "an", "of", "to", "and", "or", "is", "are", "be", "in", "on", "for",
    "with", "as", "by", "it", "this", "that", "we", "must", "should", "can", "not",
    "的", "了", "和", "或", "是", "在", "与", "及", "必须", "需要", "进行", "一个",
}


# --------------------------------------------------------------------- 规格

@dataclass
class SpecItem:
    id: str                 # 全局行 id：SPEC-EXPORT@2#REQ-EXPORT-002
    req_id: str             # 条目 id：REQ-EXPORT-002
    spec_id: str            # 所属规格：SPEC-EXPORT
    version: int
    title: str
    statement: str
    status: str
    module: str
    tags: list[str] = field(default_factory=list)
    covers: list[str] = field(default_factory=list)
    supersedes: str = ""
    source_path: str = ""
    source_line: int = 0
    updated: str = ""
    kind: str = "requirement"

    def to_row(self, embedding: list[float]) -> dict[str, Any]:
        return {
            "id": self.id,
            "spec_id": self.spec_id,
            "version": self.version,
            "title": self.title,
            "statement": self.statement,
            "status": self.status,
            "module": self.module,
            "tags": ",".join(self.tags),
            "supersedes": self.supersedes,
            "source_path": self.source_path,
            "source_line": self.source_line,
            "updated": self.updated,
            "embedding": json.dumps([round(x, 6) for x in embedding]),
        }

    def locator(self) -> str:
        return f"{self.source_path}:{self.source_line}"

    def to_public(self) -> dict[str, Any]:
        data = asdict(self)
        data.pop("kind", None)
        data["locator"] = self.locator()
        data["db_row_id"] = self.id
        data["source_ref"] = f"spec:{self.id}"
        return data


def parse_front_matter(text: str) -> tuple[dict[str, str], str, int]:
    """返回 (front-matter 字典, 去掉 front-matter 的正文, 正文起始行号)。"""
    lines = text.splitlines()
    if not lines or lines[0].strip() != "---":
        return {}, text, 1
    meta: dict[str, str] = {}
    end = None
    for idx in range(1, len(lines)):
        line = lines[idx]
        if line.strip() == "---":
            end = idx
            break
        if ":" in line:
            key, value = line.split(":", 1)
            meta[key.strip()] = value.strip()
    if end is None:
        return {}, text, 1
    body = "\n".join(lines[end + 1 :])
    return meta, body, end + 2


def parse_spec_file(path: Path, root: Path) -> list[SpecItem]:
    raw = path.read_text(encoding="utf-8")
    meta, body, body_start = parse_front_matter(raw)
    spec_id = meta.get("spec") or path.stem.upper()
    version = int(meta.get("version", "1") or 1)
    doc_status = meta.get("status", "active")
    doc_module = meta.get("module", "")
    doc_updated = meta.get("updated", "")
    rel = relpath(path, root)

    items: list[SpecItem] = []
    current: dict[str, Any] | None = None
    for offset, line in enumerate(body.splitlines()):
        lineno = body_start + offset
        match = ITEM_RE.match(line.strip())
        if match:
            if current:
                items.append(_finish_item(current, spec_id, version, doc_status, doc_module, rel, doc_updated))
            current = {
                "req_id": match.group(1),
                "title": match.group(2).strip(" ·-—"),
                "meta": {},
                "lines": [],
                "lineno": lineno,
            }
            continue
        if current is None:
            continue
        meta_match = META_RE.match(line.strip())
        if meta_match and not current["lines"]:
            current["meta"][meta_match.group(1).lower()] = meta_match.group(2).strip()
            continue
        if line.strip():
            current["lines"].append(line.strip())
    if current:
        items.append(_finish_item(current, spec_id, version, doc_status, doc_module, rel, doc_updated))
    return items


def _finish_item(
    current: dict[str, Any],
    spec_id: str,
    version: int,
    doc_status: str,
    doc_module: str,
    rel: str,
    doc_updated: str,
) -> SpecItem:
    meta = current["meta"]
    req_id = current["req_id"]
    status = meta.get("status", doc_status)
    statement = "\n".join(current["lines"]).strip()
    tags = [t.strip() for t in re.split(r"[,，]", meta.get("tags", "")) if t.strip()]
    covers = [c.strip() for c in re.split(r"[,，]", meta.get("covers", "")) if c.strip()]
    return SpecItem(
        id=f"{spec_id}@{version}#{req_id}",
        req_id=req_id,
        spec_id=spec_id,
        version=version,
        title=current["title"] or req_id,
        statement=statement,
        status=status,
        module=meta.get("module", doc_module),
        tags=tags,
        covers=covers,
        supersedes=meta.get("supersedes", ""),
        source_path=rel,
        source_line=current["lineno"],
        updated=meta.get("updated", doc_updated),
        kind="decision" if req_id.startswith("DEC") else "requirement",
    )


def parse_specs_dir(spec_dir: Path, root: Path) -> list[SpecItem]:
    items: list[SpecItem] = []
    for path in sorted(spec_dir.rglob("*.md")):
        items.extend(parse_spec_file(path, root))
    return items


# ----------------------------------------------------------------- 代码索引

def index_code(code_root: Path, root: Path, *, skip_dirs: Iterable[str] = ("__pycache__",)) -> list[dict[str, Any]]:
    skip = set(skip_dirs)
    rows: list[dict[str, Any]] = []
    for path in sorted(code_root.rglob("*.py")):
        if any(part in skip for part in path.parts):
            continue
        try:
            tree = ast.parse(path.read_text(encoding="utf-8"))
        except SyntaxError:
            continue
        rel = relpath(path, root)
        module = _module_of(rel, root)
        for node in ast.walk(tree):
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
                rows.append(_symbol_row(rel, module, node.name, "function", node))
            elif isinstance(node, ast.ClassDef):
                rows.append(_symbol_row(rel, module, node.name, "class", node))
    return rows


def _symbol_row(rel: str, module: str, name: str, kind: str, node: ast.AST) -> dict[str, Any]:
    doc = ast.get_docstring(node) or ""  # type: ignore[arg-type]
    lineno = getattr(node, "lineno", 0)
    end = getattr(node, "end_lineno", lineno) or lineno
    signature = ""
    if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
        args = [a.arg for a in node.args.args]
        signature = f"{name}({', '.join(args)})"
    return {
        "id": f"{rel}:{lineno}:{name}",
        "file": rel,
        "symbol": name,
        "kind": kind,
        "lineno": lineno,
        "end_lineno": end,
        "doc": (signature + " " + doc).strip(),
        "module": module,
    }


def _module_of(rel: str, root: Path) -> str:
    parts = Path(rel).parts
    if parts and parts[0] == "app" and len(parts) > 1:
        return parts[1]
    if parts and parts[0] == "tests":
        return parts[1].replace("test_", "").replace(".py", "") if len(parts) > 1 else "tests"
    return parts[0].replace(".py", "") if parts else "root"


# ----------------------------------------------------------------- 测试索引

CONTEXT_CONST_RE = re.compile(r"^CONTEXT\s*=\s*(\{.*?\})\s*$", re.MULTILINE | re.DOTALL)
REQ_IN_TEXT = re.compile(r"\b(REQ-[A-Z0-9]+(?:-[A-Z0-9]+)*)\b")


def index_tests(tests_root: Path, root: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    for path in sorted(tests_root.rglob("test_*.py")):
        if "__pycache__" in path.parts:
            continue
        text = path.read_text(encoding="utf-8")
        try:
            tree = ast.parse(text)
        except SyntaxError:
            continue
        rel = relpath(path, root)
        module = _module_of(rel, root)
        meta = _test_context(ast.get_docstring(tree) or "", text)
        kind = str(meta.get("kind", "baseline"))
        if meta.get("module"):
            module = str(meta["module"])
        covers = [str(x) for x in meta.get("covers", [])] or sorted(set(REQ_IN_TEXT.findall(text)))
        file_doc = ast.get_docstring(tree) or ""
        for node in tree.body:
            if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
                continue
            if not node.name.startswith("test_"):
                continue
            nodeid = f"{rel}::{node.name}"
            rows.append(
                {
                    "id": nodeid,
                    "file": rel,
                    "nodeid": nodeid,
                    "name": node.name,
                    "kind": kind,
                    "lineno": node.lineno,
                    "doc": ast.get_docstring(node) or file_doc,
                    "module": module,
                    "covers": ",".join(covers),
                }
            )
    return rows


def _test_context(doc: str, text: str) -> dict[str, Any]:
    """从测试文件读取 `CONTEXT = {"kind": "target", "covers": [...]}` 声明。"""
    match = CONTEXT_CONST_RE.search(text)
    if match:
        try:
            value = ast.literal_eval(match.group(1))
            if isinstance(value, dict):
                return value
        except (ValueError, SyntaxError):
            pass
    return {}


# ------------------------------------------------------------------- 向量化

def tokenize(text: str) -> list[str]:
    text = text.lower()
    tokens = [t for t in LATIN_RE.findall(text) if t not in STOPWORDS and len(t) > 1]
    for run in CJK_RE.findall(text):
        if len(run) == 1:
            tokens.append(run)
            continue
        tokens.extend(run[i : i + 2] for i in range(len(run) - 1))
    return tokens


def embed(text: str, dim: int = 256) -> list[float]:
    """确定性哈希嵌入（无模型、无网络）。同一文本永远同一向量，便于复现。"""
    vec = [0.0] * dim
    for token in tokenize(text):
        digest = hashlib.blake2b(token.encode("utf-8"), digest_size=8).digest()
        value = int.from_bytes(digest, "big")
        idx = value % dim
        sign = 1.0 if (value >> 8) & 1 else -1.0
        vec[idx] += sign
    norm = math.sqrt(sum(v * v for v in vec))
    if norm == 0:
        return vec
    return [v / norm for v in vec]


def cosine(a: list[float], b: list[float]) -> float:
    if not a or not b:
        return 0.0
    return sum(x * y for x, y in zip(a, b))


# --------------------------------------------------------------------- 检索

def doc_text(row: dict[str, Any]) -> str:
    parts = [str(row.get("title", "")), str(row.get("statement", "")), str(row.get("tags", ""))]
    return " ".join(p for p in parts if p)


def lexical_score(task_tokens: set[str], doc_tokens: list[str], idf: dict[str, float], *, boost: dict[str, float] | None = None) -> float:
    if not doc_tokens:
        return 0.0
    tf: dict[str, int] = {}
    for token in doc_tokens:
        tf[token] = tf.get(token, 0) + 1
    score = 0.0
    for token, count in tf.items():
        if token in task_tokens:
            weight = idf.get(token, 1.0)
            score += (1.0 + math.log(count)) * weight
    if boost:
        for token, factor in boost.items():
            if token in task_tokens:
                score *= factor
                break
    length_norm = math.sqrt(max(len(doc_tokens), 1))
    return score / length_norm


def build_idf(docs: list[list[str]]) -> dict[str, float]:
    total = max(len(docs), 1)
    df: dict[str, int] = {}
    for tokens in docs:
        for token in set(tokens):
            df[token] = df.get(token, 0) + 1
    return {token: math.log((total + 1) / (count + 0.5)) for token, count in df.items()}


def rank_rows(
    task: str,
    rows: list[dict[str, Any]],
    *,
    text_fn,
    vector_weight: float = 0.45,
    module_boost: dict[str, float] | None = None,
) -> list[dict[str, Any]]:
    """对任意行集合打分：词法(0.55) + 向量(0.45) + 模块加成，返回带 score 的副本。"""
    task_tokens = set(tokenize(task))
    docs = [tokenize(text_fn(row)) for row in rows]
    idf = build_idf(docs)
    scored: list[dict[str, Any]] = []
    task_vec = embed(task)
    for row, tokens in zip(rows, docs):
        lex = lexical_score(task_tokens, tokens, idf)
        vec = 0.0
        try:
            vec = cosine(task_vec, json.loads(row.get("embedding") or "[]"))
        except (TypeError, ValueError):
            vec = 0.0
        module = str(row.get("module") or "")
        boost = 1.0
        if module_boost:
            boost = 1.0 + module_boost.get(module, 0.0)
        score = (1.0 - vector_weight) * lex + vector_weight * max(vec, 0.0)
        out = dict(row)
        out["score"] = round(score * boost, 6)
        out["score_parts"] = {"lexical": round(lex, 6), "vector": round(vec, 6), "module_boost": round(boost, 3)}
        scored.append(out)
    scored.sort(key=lambda r: (-r["score"], str(r.get("id", ""))))
    return scored


def spec_text(row: dict[str, Any]) -> str:
    return doc_text(row)
