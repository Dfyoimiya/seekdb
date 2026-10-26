"""RelayNote 业务层：把 PowerContext 的 Scope / Memory / PreparedContext 用成"课题接力"。

分工（对应题面「同时使用两者应说明各自分工」的要求，本项目只用 PowerContext）：
  Scope            = 一个课题（论文 / 竞赛题 / 课程），天然隔离，互不串味
  Memory           = 课题里的四类可复用上下文：结论 decision / 死路 deadend / 证据 evidence / 待办 todo
  memory/search    = 写前查重（拦住"这条结论好像已经有人写过"）+ 卡片相关度排序
  memory/entries   = 台账（按 kind 分组）
  context/prepare  = 官方 PreparedContext 召回（开工卡片顶部的"有界历史上下文"）
  sources/content  = 原始材料留痕（证据出处）
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field
from datetime import datetime, timezone
from typing import Any, Iterable

from .pc import PowerContextClient, PowerContextError

# 四类记录：键 -> (中文名, 图标, 排序权重, 一句话说明)
KINDS: dict[str, tuple[str, str, int, str]] = {
    "deadend": ("死路", "⛔", 0, "试过并失败的做法，别再撞一次"),
    "decision": ("结论", "✅", 1, "已确认的判断，附来源"),
    "evidence": ("证据", "📎", 2, "支撑结论的材料出处"),
    "todo": ("待办", "➡️", 3, "下一步动作，接手的人从这里开始"),
}

KEY_PREFIX = "key="
KEY_SEPARATOR = " · "
DEFAULT_MAX_BYTES = 4000
DUPLICATE_THRESHOLD = 0.62
MAX_MEMORY_BYTES = 8192

AMBIGUOUS_SCOPE = "relaynote:untitled"


# ---------- 基础工具 ----------


def _now_iso() -> str:
    return datetime.now(timezone.utc).astimezone().isoformat(timespec="seconds")


def _text_bytes(text: str) -> int:
    return len(text.encode("utf-8"))


def bigrams(text: str) -> set[str]:
    """中文没有空格，用字符二元组做近似相似度，无需分词器。"""
    cleaned = "".join(ch for ch in text.lower() if ch.isalnum())
    if len(cleaned) < 2:
        return {cleaned} if cleaned else set()
    return {cleaned[i : i + 2] for i in range(len(cleaned) - 1)}


def similarity(left: str, right: str) -> float:
    """相似度 0~1，用于写前查重。

    用「包含度」而不是 Jaccard：新记录常常是已有记录的子集（标题本身就曾是某条完整记录的第一行），
    Jaccard 会把这种最该被拦下的情况算成低分。包含度 = 交集 / 较短一侧，并对过短文本回退到 Jaccard。
    """
    a, b = bigrams(left), bigrams(right)
    if not a or not b:
        return 0.0
    overlap = len(a & b)
    shorter = min(len(a), len(b))
    jaccard = overlap / len(a | b)
    if shorter < 4 or overlap < 6:
        return jaccard
    containment = overlap / shorter
    return max(jaccard, containment)


def split_record(text: str) -> tuple[str, str]:
    """Memory 文本的第一行是标题，其余是正文。"""
    title, _, body = text.partition("\n")
    return title.strip(), body.strip()


@dataclass
class Topic:
    key: str
    title: str
    summary: str
    scope_id: str

    def as_dict(self) -> dict[str, Any]:
        return {
            "key": self.key,
            "title": self.title,
            "summary": self.summary,
            "scope_id": self.scope_id,
        }


def parse_scope(scope: dict[str, Any]) -> Topic | None:
    """把 PowerContext Scope 还原成 RelayNote 课题；非 RelayNote 建的 Scope 返回 None。"""
    summary = str(scope.get("summary") or "")
    if not summary.startswith(KEY_PREFIX):
        return None
    remainder = summary[len(KEY_PREFIX) :]
    key, _, description = remainder.partition(KEY_SEPARATOR)
    key = key.strip()
    scope_id = str(scope.get("scope_id") or "")
    if not key or not scope_id:
        return None
    return Topic(
        key=key,
        title=str(scope.get("title") or key),
        summary=description.strip(),
        scope_id=scope_id,
    )


# ---------- 课题 ----------


class RelayNote:
    def __init__(self, client: PowerContextClient) -> None:
        self.client = client

    # ---- Scope 管理 ----

    def list_topics(self) -> list[Topic]:
        topics: list[Topic] = []
        for scope in self.client.list_scopes():
            topic = parse_scope(scope)
            if topic is not None:
                topics.append(topic)
        return sorted(topics, key=lambda topic: topic.key)

    def resolve_topic(self, key: str) -> Topic:
        for topic in self.list_topics():
            if topic.key == key:
                return topic
        raise PowerContextError(
            f"没有课题 {key!r}，先运行 `python app/cli.py init` 或 `add-topic`。"
        )

    def create_topic(self, key: str, title: str, summary: str) -> Topic:
        """幂等：同一个 key 永远落在同一个 Scope 上。"""
        existing = {topic.key: topic for topic in self.list_topics()}
        if key in existing:
            topic = existing[key]
            # 允许更新标题/说明（Scope 侧不重写，只回显最新意图）
            if topic.title != title or topic.summary != summary:
                return Topic(key=key, title=title, summary=summary, scope_id=topic.scope_id)
            return topic
        scope_id = self.client.create_scope(
            title=title,
            summary=f"{KEY_PREFIX}{key}{KEY_SEPARATOR}{summary}"[:2000],
            idempotency_key=key,
        )
        return Topic(key=key, title=title, summary=summary, scope_id=scope_id)

    # ---- 记录写入（带查重） ----

    def add_record(
        self,
        topic: Topic,
        kind: str,
        title: str,
        body: str = "",
        source: str = "",
        allow_duplicate: bool = False,
    ) -> dict[str, Any]:
        kind = kind.strip().lower()
        if kind not in KINDS:
            raise PowerContextError(f"kind 必须是 {sorted(KINDS)} 之一，收到 {kind!r}")
        title = title.strip()
        if not title:
            raise PowerContextError("标题不能为空")
        text = f"{title}\n{body.strip()}" if body.strip() else title
        if _text_bytes(text) > MAX_MEMORY_BYTES:
            raise PowerContextError(f"记录超过 {MAX_MEMORY_BYTES} 字节上限，请拆小")

        started = time.perf_counter()
        hits = self.client.search(topic.scope_id, title, limit=5)
        candidates: list[dict[str, Any]] = list(hits)
        # 全文检索对长自然语言 query 可能一条都不命中（FTS 不是语义检索）。
        # 课题内条目数很小，命中不足时回退到台账逐条比对，保证查重不因检索漏召而失效。
        if len(hits) < 5:
            seen = {str(hit.get("text") or "") for hit in hits}
            for entry in self.client.list_entries(topic.scope_id):
                text_of_entry = str(entry.get("text") or "")
                if text_of_entry and text_of_entry not in seen:
                    candidates.append({"text": text_of_entry, "citation": entry.get("citation") or {}})
        elapsed_ms = int((time.perf_counter() - started) * 1000)

        best: dict[str, Any] | None = None
        best_score = 0.0
        for hit in candidates:
            score = similarity(text, str(hit.get("text") or ""))
            if score > best_score:
                best, best_score = hit, score

        if best is not None and best_score >= DUPLICATE_THRESHOLD and not allow_duplicate:
            return {
                "status": "duplicate_suspected",
                "saved": False,
                "similarity": round(best_score, 3),
                "elapsed_ms": elapsed_ms,
                "checked_against": len(candidates),
                "existing": {
                    "entry_id": (best.get("citation") or {}).get("entry_id"),
                    "text": best.get("text"),
                    "powercontext_score": best.get("score"),
                    "matched_by": best.get("matched_by") or ["inventory"],
                },
                "advice": "这条看起来已经有人记过。换成补充差异，或加 --allow-duplicate 强制写入。",
            }

        response = self.client.remember(topic.scope_id, kind, text, reason=source or None)
        return {
            "status": "saved",
            "saved": True,
            "kind": kind,
            "kind_label": KINDS[kind][0],
            "entry_id": ((response.get("entry") or {}).get("citation") or {}).get("entry_id"),
            "memory_revision": (response.get("memory") or {}).get("revision"),
            "elapsed_ms": elapsed_ms,
            "checked_against": len(candidates),
            "nearest_similarity": round(best_score, 3),
        }

    # ---- 开工卡片 ----

    def build_card(
        self,
        topic: Topic,
        query: str = "",
        max_bytes: int = DEFAULT_MAX_BYTES,
        top_k: int = 10,
    ) -> dict[str, Any]:
        started = time.perf_counter()
        effective_query = (query or f"{topic.title} {topic.summary}").strip()

        prepare_error: str | None = None
        prepared: dict[str, Any] = {}
        prepared_ms = 0
        t0 = time.perf_counter()
        try:
            prepared = self.client.prepare_context(
                topic.scope_id, effective_query, max_bytes=max_bytes
            )
        except PowerContextError as error:  # 召回失败不阻断卡片，降级到纯检索
            prepare_error = str(error)
        prepared_ms = int((time.perf_counter() - t0) * 1000)

        search_ms = 0
        hits: list[dict[str, Any]] = []
        t1 = time.perf_counter()
        try:
            hits = self.client.search(topic.scope_id, effective_query, limit=top_k)
        except PowerContextError as error:
            prepare_error = prepare_error or str(error)
        search_ms = int((time.perf_counter() - t1) * 1000)

        scores = {
            str(((hit.get("citation") or {}).get("entry_id")) or ""): hit
            for hit in hits
        }
        entries = self.client.list_entries(topic.scope_id)

        buckets: dict[str, list[dict[str, Any]]] = {kind: [] for kind in KINDS}
        unknown: list[dict[str, Any]] = []
        for entry in entries:
            kind = str(entry.get("kind") or "unknown")
            item = self._card_item(entry, scores)
            if kind in buckets:
                buckets[kind].append(item)
            else:
                unknown.append(item)
        for kind, items in buckets.items():
            items.sort(key=lambda item: (-item["relevance"], item["title"]))

        by_kind = {
            kind: {
                "label": KINDS[kind][0],
                "icon": KINDS[kind][1],
                "hint": KINDS[kind][3],
                "count": len(items),
                "items": items,
            }
            for kind, items in buckets.items()
        }

        next_actions = [dict(item, kind="todo") for item in buckets["todo"][:3]]
        if len(next_actions) < 3:
            next_actions += [dict(item, kind="decision") for item in buckets["decision"][: 3 - len(next_actions)]]

        return {
            "topic": topic.as_dict(),
            "query": effective_query,
            "generated_at": _now_iso(),
            "next_actions": next_actions,
            "prepared_context": {
                "status": prepared.get("status") or ("error" if prepare_error else "unknown"),
                "content": prepared.get("content") or "",
                "content_bytes": prepared.get("content_bytes") or 0,
                "error": prepare_error,
                "elapsed_ms": prepared_ms,
            },
            "kinds": by_kind,
            "unknown_kinds": unknown,
            "stats": {
                "total_entries": len(entries),
                "matched_entries": len(hits),
                "by_kind": {kind: len(items) for kind, items in buckets.items()},
                "recall_ms": prepared_ms,
                "search_ms": search_ms,
                "total_ms": int((time.perf_counter() - started) * 1000),
            },
        }

    @staticmethod
    def _card_item(entry: dict[str, Any], scores: dict[str, dict[str, Any]]) -> dict[str, Any]:
        citation = entry.get("citation") or {}
        entry_id = str(citation.get("entry_id") or "")
        hit = scores.get(entry_id) or {}
        text = str(entry.get("text") or "")
        title, body = split_record(text)
        return {
            "entry_id": entry_id,
            "title": title,
            "body": body,
            "text": text,
            "relevance": round(float(hit.get("score") or 0.0), 4),
            "matched": bool(hit),
            "matched_by": hit.get("matched_by") or [],
            "version": entry.get("version"),
            "state": entry.get("state"),
        }

    # ---- 导出 ----

    def export_markdown(self, card: dict[str, Any]) -> str:
        topic = card["topic"]
        lines = [
            f"# 开工卡片 · {topic['title']}",
            "",
            f"- 课题键：`{topic['key']}`",
            f"- PowerContext Scope：`{topic['scope_id']}`",
            f"- 生成时间：{card['generated_at']}",
            f"- 召回问题：{card['query']}",
            f"- PreparedContext：status=`{card['prepared_context']['status']}`，"
            f"{card['prepared_context']['content_bytes']} 字节，"
            f"召回耗时 {card['prepared_context']['elapsed_ms']} ms",
            "",
        ]
        if card.get("next_actions"):
            lines.append("## 从这里开始")
            lines.append("")
            for index, item in enumerate(card["next_actions"], start=1):
                lines.append(f"{index}. **{item['title']}**")
                if item.get("body"):
                    lines.append(f"   {item['body']}")
            lines.append("")
        for kind, group in card["kinds"].items():
            if not group["count"]:
                continue
            lines.append(f"## {group['icon']} {group['label']}（{group['count']} 条）")
            lines.append("")
            lines.append(f"> {group['hint']}")
            lines.append("")
            for item in group["items"]:
                marker = "★" if item["matched"] else "·"
                lines.append(f"- {marker} **{item['title']}**")
                if item["body"]:
                    lines.append(f"  - {item['body']}")
                if item["matched"]:
                    lines.append(f"  - 相关度 {item['relevance']}（{', '.join(item['matched_by'])}）")
            lines.append("")
        stats = card["stats"]
        lines.append("## 运行数据")
        lines.append("")
        lines.append(
            f"- 条目总数 {stats['total_entries']}，本次相关命中 {stats['matched_entries']}，"
            f"卡片生成 {stats['total_ms']} ms（召回 {stats['recall_ms']} ms + 检索 {stats['search_ms']} ms）"
        )
        return "\n".join(lines) + "\n"


def import_records(
    app: RelayNote,
    seeds: Iterable[dict[str, Any]],
    allow_duplicate: bool = False,
) -> list[dict[str, Any]]:
    """按 seed 数据逐条写入；返回每条的结果，便于打印导入报告。"""
    topics = {topic.key: topic for topic in app.list_topics()}
    results: list[dict[str, Any]] = []
    for seed in seeds:
        key = str(seed["topic"])
        topic = topics.get(key)
        if topic is None:
            topic = app.create_topic(key, str(seed.get("topic_title") or key), str(seed.get("topic_summary") or ""))
            topics[key] = topic
        result = app.add_record(
            topic,
            str(seed["kind"]),
            str(seed["title"]),
            str(seed.get("body") or ""),
            str(seed.get("source") or ""),
            allow_duplicate=allow_duplicate,
        )
        result["seed_title"] = seed["title"]
        result["topic"] = key
        results.append(result)
    return results


def field(value: Any) -> Any:  # pragma: no cover - 兼容旧调用
    return value
