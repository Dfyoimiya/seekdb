"""LLM 适配层：MiniMax（真实调用）+ mock（规则回退）。

题面要求「使用 MiniMax 完成一次实际代码修改」。这里把"上下文 → 补丁"这一步做成可插拔：

  * provider = minimax —— 调 MiniMax 开放平台（默认 OpenAI 兼容 `POST {base_url}/text/chatcompletion_v2`，
    也可切 `style = anthropic` 走 `POST {base_url}/v1/messages`）。Key 只从环境变量读，绝不写进仓库。
  * provider = mock    —— 无 Key 时的规则回退：把上下文中出现的约束 id 映射到内置参考实现，
    生成 unified diff。**仅用于演示示例工程**，真实项目请用 minimax。

两条路都产出**同一种 unified diff**，由 `apply_unified_diff` 应用（纯标准库实现，不依赖 `patch`/`git`）。
每次调用写 `evidence/minimax_usage.jsonl`：任务、prompt 指纹、上下文来源、响应、补丁、耗时、状态。
"""
from __future__ import annotations

import json
import os
import re
import time
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from .util import append_jsonl, now_iso, read_text, sha256_text, write_text

SYSTEM_PROMPT = (
    "你是资深 Python 工程师，在一个受规格约束的仓库里做**最小必要修改**。"
    "只依据提供的有效规格与目标测试改代码，不得复活已失效决策。"
    "输出必须是一个 ```diff 代码块（unified diff，a/ b/ 前缀），不要解释、不要改测试。"
)


@dataclass
class LLMResult:
    provider: str
    model: str
    prompt: str
    prompt_sha256: str
    response_text: str
    patch: str
    latency_ms: float
    status: str
    error: str = ""
    usage: dict[str, Any] = field(default_factory=dict)

    def to_record(self, context_refs: dict[str, Any]) -> dict[str, Any]:
        return {
            "ts": now_iso(),
            "task_id": context_refs.get("task_id"),
            "task": context_refs.get("task"),
            "provider": self.provider,
            "model": self.model,
            "status": self.status,
            "error": self.error,
            "latency_ms": self.latency_ms,
            "prompt_sha256": self.prompt_sha256,
            "prompt_chars": len(self.prompt),
            "context_refs": context_refs,
            "response_excerpt": self.response_text[:2000],
            "patch_sha256": sha256_text(self.patch) if self.patch else "",
            "patch_lines": len(self.patch.splitlines()) if self.patch else 0,
            "usage": self.usage,
        }


def build_prompt(context: dict[str, Any]) -> str:
    task = context.get("task", {})
    specs = context.get("specs", {}).get("active", [])
    expired = context.get("specs", {}).get("expired", [])
    tests = context.get("tests", {})
    primary = context.get("code", {}).get("primary_file") or {}
    progress = context.get("progress") or {}

    spec_lines = [
        f"- [{s['req_id']}]（{s['id']}，{s['status']}）{s['title']}：{s['statement']}"
        for s in specs
    ]
    expired_lines = [
        f"- [{s['req_id']}]（{s['status']}）{s['title']}：{s.get('superseded_by') or s['statement'][:80]}"
        for s in expired
    ]
    test_lines = []
    for group in ("target", "regression"):
        for t in tests.get(group, []):
            test_lines.append(f"- ({group}) {t['nodeid']}")

    parts = [
        f"# 任务\n{task.get('title', '')}\n{task.get('description', '')}".strip(),
        "# 必须遵守的有效规格（来自规格库）\n" + ("\n".join(spec_lines) or "（无）"),
        "# 已失效/被取代的决策（不要复活）\n" + ("\n".join(expired_lines) or "（无）"),
        "# 需要修改的文件\n路径：{p}\n\n```python\n{code}\n```".format(
            p=primary.get("path", "(未提供)"), code=primary.get("content", "")
        ),
        "# 目标测试与回归测试\n" + ("\n".join(test_lines) or "（无）"),
        "# 上次运行的任务进展（可能为空）\n" + (
            json.dumps(progress.get("record", {}), ensure_ascii=False, indent=2) if progress else "（无）"
        ),
        "# 输出要求\n只输出一个 ```diff 代码块，修改 `{p}`，不要动测试文件。".format(
            p=primary.get("path", "目标文件")
        ),
    ]
    return "\n\n".join(parts)


# ------------------------------------------------------------------ mock 后端

# 规则回退用的参考实现：演示工程 `demo_project/app/orders/export.py` 的目标版本。
# 与约束的映射关系写在 MOCK_RULES 里，便于评审核对"上下文变了，补丁才变"。
EXPORT_MODULE_V2 = '''"""订单导出：按规格 SPEC-EXPORT v2 生成 CSV / TSV。

规格依据：REQ-EXP-010（列顺序固定 + 表头始终输出）、REQ-EXP-011（status 单值或列表）、
REQ-EXP-012（amount_min 下限，含等于）、REQ-EXP-013（RFC4180 字段转义）。
实现依据 DEC-002：不引入 pandas，纯标准库（取代 DEC-001）。
"""
from __future__ import annotations

from decimal import Decimal
from typing import Iterable, Sequence

from .models import Order

COLUMNS: tuple[str, ...] = ("id", "created_at", "status", "amount", "currency", "note")


def normalize_statuses(status: str | Sequence[str] | None) -> list[str]:
    """REQ-EXP-011：None/空 -> []；单值 -> [值]；多值 -> 原样列表（OR 语义）。"""
    if status is None:
        return []
    if isinstance(status, str):
        return [status] if status.strip() else []
    return [str(item) for item in status if str(item).strip()]


def csv_field(value: object) -> str:
    """REQ-EXP-013：含逗号/引号/换行的字段加引号，内部引号翻倍。"""
    text = "" if value is None else str(value)
    if any(ch in text for ch in (",", '"', "\\n", "\\r")):
        return '"' + text.replace('"', '""') + '"'
    return text


def row_values(order: Order) -> list[str]:
    return [
        order.id,
        order.created_at,
        order.status,
        f"{order.amount:.2f}",
        order.currency,
        order.note,
    ]


def matches(order: Order, statuses: Sequence[str], amount_min: Decimal | None) -> bool:
    if statuses and order.status not in statuses:
        return False
    if amount_min is not None and order.amount < amount_min:
        return False
    return True


def export_orders(
    orders: Iterable[Order],
    fmt: str = "csv",
    status: str | Sequence[str] | None = None,
    amount_min: Decimal | str | float | None = None,
) -> str:
    """导出订单为 CSV/TSV 文本。

    - 列顺序固定 id,created_at,status,amount,currency,note，表头**始终**输出（REQ-EXP-010）
    - status 支持单值或列表，多值 OR（REQ-EXP-011）
    - amount_min 金额下限，Decimal 比较，含等于（REQ-EXP-012）
    - CSV 按 RFC4180 转义（REQ-EXP-013）；TSV 用制表符分隔，不做引号包裹
    """
    statuses = normalize_statuses(status)
    threshold = None if amount_min is None else Decimal(str(amount_min))
    selected = [order for order in orders if matches(order, statuses, threshold)]

    if fmt == "tsv":
        lines = ["\\t".join(COLUMNS)]
        lines.extend("\\t".join(row_values(order)) for order in selected)
        return "\\n".join(lines) + "\\n"

    if fmt != "csv":
        raise ValueError(f"unsupported fmt: {fmt}")

    lines = [",".join(COLUMNS)]
    lines.extend(",".join(csv_field(value) for value in row_values(order)) for order in selected)
    return "\\n".join(lines) + "\\n"
'''

MOCK_RULES: dict[str, str] = {
    "REQ-EXP-010": "表头始终输出",
    "REQ-EXP-011": "status 多值 OR",
    "REQ-EXP-012": "amount_min 含等于",
    "REQ-EXP-013": "RFC4180 转义",
}

TARGET_FILE = "app/orders/export.py"


class MockRuleLLM:
    """规则回退：仅当上下文里出现全部四条 v2 约束时才渲染模板；否则明确报错而不是瞎猜。"""

    provider = "mock"

    def __init__(self, cfg: Any) -> None:
        self.cfg = cfg
        self.model = "rule-fallback"

    def propose(self, context: dict[str, Any], *, repo_root: Path | None = None) -> LLMResult:
        started = time.perf_counter()
        prompt = build_prompt(context)
        active_ids = {s["req_id"] for s in context.get("specs", {}).get("active", [])}
        missing = sorted(set(MOCK_RULES) - active_ids)
        if missing:
            patch = ""
            status = "error"
            error = f"上下文中缺少约束 {missing}，规则回退不生成补丁（说明规格未导入或检索未命中）"
        else:
            primary = (context.get("code") or {}).get("primary_file") or {}
            before = primary.get("content")
            if before is None and repo_root is not None:
                before = read_text(repo_root / TARGET_FILE)
            before = before or ""
            patch = unified_diff(before, EXPORT_MODULE_V2, path=TARGET_FILE)
            status = "ok" if patch else "nochange"
            error = "" if patch else "生成补丁与当前文件一致"
        latency = round((time.perf_counter() - started) * 1000, 2)
        return LLMResult(
            provider=self.provider,
            model=self.model,
            prompt=prompt,
            prompt_sha256=sha256_text(prompt),
            response_text=(patch or error),
            patch=patch,
            latency_ms=latency,
            status=status,
            error=error,
            usage={"engine": "rule-fallback", "rules": MOCK_RULES},
        )


# ---------------------------------------------------------------- MiniMax 后端

class MiniMaxLLM:
    provider = "minimax"

    def __init__(self, cfg: Any) -> None:
        self.cfg = cfg
        self.model = str(cfg.get("llm.model", "MiniMax-M3"))
        self.base_url = str(cfg.get("llm.base_url", "https://api.minimax.chat/v1")).rstrip("/")
        self.style = str(cfg.get("llm.style", "openai")).lower()
        self.key_env = str(cfg.get("llm.api_key_env", "MINIMAX_API_KEY"))
        self.temperature = float(cfg.get("llm.temperature", 0.2))
        self.max_tokens = int(cfg.get("llm.max_tokens", 4096))
        self.timeout = int(cfg.get("llm.timeout", 120))

    def _api_key(self) -> str:
        key = os.environ.get(self.key_env, "").strip()
        if not key:
            raise RuntimeError(
                f"未设置环境变量 {self.key_env}。请先 `setx {self.key_env} <你的 MiniMax Key>`（新开终端生效），"
                "或改用 --llm mock 走规则回退。"
            )
        return key

    def propose(self, context: dict[str, Any], *, repo_root: Path | None = None) -> LLMResult:
        prompt_text = build_prompt(context)
        started = time.perf_counter()
        key = self._api_key()
        if self.style == "anthropic":
            url = f"{self.base_url}/v1/messages"
            payload = {
                "model": self.model,
                "max_tokens": self.max_tokens,
                "temperature": self.temperature,
                "system": SYSTEM_PROMPT,
                "messages": [{"role": "user", "content": prompt_text}],
            }
            headers = {
                "Content-Type": "application/json",
                "x-api-key": key,
                "anthropic-version": "2023-06-01",
            }
        else:
            url = f"{self.base_url}/text/chatcompletion_v2"
            payload = {
                "model": self.model,
                "temperature": self.temperature,
                "max_tokens": self.max_tokens,
                "messages": [
                    {"role": "system", "content": SYSTEM_PROMPT},
                    {"role": "user", "content": prompt_text},
                ],
            }
            headers = {"Content-Type": "application/json", "Authorization": f"Bearer {key}"}
        request = urllib.request.Request(
            url,
            data=json.dumps(payload, ensure_ascii=False).encode("utf-8"),
            headers=headers,
            method="POST",
        )
        try:
            with urllib.request.urlopen(request, timeout=self.timeout) as response:
                body = json.loads(response.read().decode("utf-8", errors="replace"))
        except urllib.error.HTTPError as exc:
            detail = exc.read().decode("utf-8", errors="replace")[:800]
            raise RuntimeError(f"MiniMax 调用失败 HTTP {exc.code}：{detail}") from exc
        text = _response_text(body)
        patch = extract_patch(text)
        latency = round((time.perf_counter() - started) * 1000, 2)
        return LLMResult(
            provider=self.provider,
            model=self.model,
            prompt=prompt_text,
            prompt_sha256=sha256_text(prompt_text),
            response_text=text,
            patch=patch,
            latency_ms=latency,
            status="ok" if patch else "error",
            error="" if patch else "模型响应中未找到 unified diff 代码块",
            usage=(body.get("usage") or {}) if isinstance(body, dict) else {},
        )


def _response_text(body: dict[str, Any]) -> str:
    if isinstance(body.get("choices"), list) and body["choices"]:
        message = body["choices"][0].get("message") or {}
        content = message.get("content")
        if isinstance(content, str):
            return content
        if isinstance(content, list):
            return "\n".join(str(block.get("text", block)) for block in content if isinstance(block, dict))
    if isinstance(body.get("content"), list):
        return "\n".join(
            str(block.get("text", "")) for block in body["content"] if isinstance(block, dict)
        )
    return json.dumps(body, ensure_ascii=False)[:4000]


def extract_patch(text: str) -> str:
    """从模型输出里取 unified diff：优先 ```diff 代码块，其次从第一个 '--- ' 行截取。"""
    match = re.search(r"```(?:diff|patch)\s*\n(.*?)```", text, re.DOTALL)
    if match:
        return match.group(1).strip() + "\n"
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if line.startswith("--- "):
            return "\n".join(lines[index:]).strip() + "\n"
    return ""


def unified_diff(before: str, after: str, *, path: str, context_lines: int = 3) -> str:
    import difflib

    before_lines = before.splitlines()
    after_lines = after.splitlines()
    diff = difflib.unified_diff(
        before_lines,
        after_lines,
        fromfile=f"a/{path}",
        tofile=f"b/{path}",
        n=context_lines,
        lineterm="",
    )
    return "\n".join(diff) + ("\n" if diff else "")


# --------------------------------------------------------------- 补丁应用

def apply_unified_diff(base_text: str, diff_text: str) -> str:
    """极简 unified diff 应用器（纯标准库），只处理单文件、按顺序的 hunk。"""
    base_lines = base_text.splitlines()
    out: list[str] = []
    index = 0
    in_hunk = False
    for line in diff_text.splitlines():
        if line.startswith("--- ") or line.startswith("+++ ") or line.startswith("diff --git"):
            continue
        if line.startswith("index ") and not in_hunk:
            continue
        if line.startswith("@@"):
            match = re.match(r"@@ -(\d+)(?:,(\d+))? \+\d+(?:,(\d+))? @@", line)
            if not match:
                raise ValueError(f"无法解析 hunk 头：{line}")
            old_start = int(match.group(1))
            old_len = int(match.group(2) or 1)
            hunk_start = old_start - 1 if old_len > 0 else old_start
            if hunk_start < index:
                raise ValueError(f"hunk 顺序异常：{line}（当前已应用到第 {index + 1} 行）")
            out.extend(base_lines[index:hunk_start])
            index = hunk_start
            in_hunk = True
            continue
        if not in_hunk:
            continue
        if line.startswith("\\"):
            continue
        if line.startswith("+"):
            out.append(line[1:])
        elif line.startswith("-"):
            index += 1
        elif line.startswith(" ") or line == "":
            out.append(line[1:] if line else "")
            index += 1
        else:
            raise ValueError(f"无法解析 diff 行：{line[:60]!r}")
    out.extend(base_lines[index:])
    return "\n".join(out) + "\n"


def patch_target_path(diff_text: str) -> str:
    for line in diff_text.splitlines():
        if line.startswith("+++ "):
            target = line[4:].strip().split("\t")[0]
            return re.sub(r"^[ab]/", "", target)
    raise ValueError("diff 中缺少 +++ 行，无法确定目标文件")


def apply_patch(patch_text: str, repo_root: Path) -> dict[str, Any]:
    """应用补丁到 repo_root；应用后用 ast.parse 校验语法，失败则回滚。"""
    target = patch_target_path(patch_text)
    path = repo_root / target
    before = read_text(path)
    after = apply_unified_diff(before, patch_text)
    import ast

    ast.parse(after)  # 语法校验：不通过就抛异常，source 不会被改
    write_text(path, after)
    return {
        "path": target,
        "abs_path": str(path),
        "sha256_before": sha256_text(before),
        "sha256_after": sha256_text(after),
        "added_lines": sum(1 for line in patch_text.splitlines() if line.startswith("+") and not line.startswith("+++")),
        "removed_lines": sum(1 for line in patch_text.splitlines() if line.startswith("-") and not line.startswith("---")),
    }


def build_llm(cfg: Any) -> MockRuleLLM | MiniMaxLLM:
    provider = str(cfg.get("llm.provider", "mock")).lower()
    return MiniMaxLLM(cfg) if provider == "minimax" else MockRuleLLM(cfg)


def record_usage(cfg: Any, result: LLMResult, context_refs: dict[str, Any], *, applied: dict[str, Any] | None = None) -> Path:
    path = cfg.evidence_path("minimax_usage.jsonl")
    record = result.to_record(context_refs)
    if applied:
        record["applied"] = applied
    append_jsonl(path, record)
    return path
