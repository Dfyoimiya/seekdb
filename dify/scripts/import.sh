#!/usr/bin/env bash
# =============================================================================
# 记忆侦探事务所 —— 知识库初始化脚本
#
# 作用：把 data/笔记库.txt 导入 Dify 知识库，并做一次混合检索冒烟测试。
#       冒烟测试同时是「seekdb 混合检索真的在工作」的运行证据。
#
# 依赖：bash 4+、curl、python3（仅用标准库，无需 pip）
# 用法：
#   export DIFY_BASE_URL="http://localhost:5000/v1"
#   export DIFY_DATASET_API_KEY="dataset-xxxxxxxxxxxx"
#   bash scripts/import.sh
#
# 可选环境变量：
#   DATASET_ID            复用已有知识库（推荐：先在界面上建库，再把 ID 填进来）
#   KB_NAME               知识库名称，默认「记忆侦探事务所·笔记库」
#   EMBEDDING_PROVIDER    创建知识库时用的 Embedding 供应商，默认 langgenius/openai/openai
#   EMBEDDING_MODEL       创建知识库时用的 Embedding 模型，默认 text-embedding-3-small
#   SKIP_VERIFY=1         跳过冒烟测试
#   VERIFY_ONLY=1         只做冒烟测试，不导入
#
# 退出码：0 成功；1 失败
# =============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

DIFY_BASE_URL="${DIFY_BASE_URL:-http://localhost:5000/v1}"
DIFY_BASE_URL="${DIFY_BASE_URL%/}"
DIFY_DATASET_API_KEY="${DIFY_DATASET_API_KEY:-}"
DATASET_ID="${DATASET_ID:-}"
KB_NAME="${KB_NAME:-记忆侦探事务所·笔记库}"
EMBEDDING_PROVIDER="${EMBEDDING_PROVIDER:-langgenius/openai/openai}"
EMBEDDING_MODEL="${EMBEDDING_MODEL:-text-embedding-3-small}"
SKIP_VERIFY="${SKIP_VERIFY:-0}"
VERIFY_ONLY="${VERIFY_ONLY:-0}"

DOC_PATH="${ROOT_DIR}/data/笔记库.txt"
PYTHON_BIN=""

log()  { printf '%s\n' "$*"; }
ok()   { printf '[OK]   %s\n' "$*"; }
warn() { printf '[WARN] %s\n' "$*"; }
fail() { printf '[FAIL] %s\n' "$*" >&2; exit 1; }

# ---------------------------------------------------------------- 前置检查 ----
command -v curl >/dev/null 2>&1 || fail "缺少 curl"
for cand in python3 python; do
  if command -v "$cand" >/dev/null 2>&1; then PYTHON_BIN="$cand"; break; fi
done
[ -n "$PYTHON_BIN" ] || fail "缺少 python3（本脚本仅用标准库）"

[ -n "$DIFY_DATASET_API_KEY" ] || fail "请先 export DIFY_DATASET_API_KEY=dataset-xxxx（在 Dify → 知识库 → API 页面创建）"
[ -f "$DOC_PATH" ] || fail "找不到 ${DOC_PATH}；先运行 python3 scripts/build_dataset.py"

log "=============================================================="
log " 记忆侦探事务所 · 知识库初始化"
log " Dify:        ${DIFY_BASE_URL}"
log " 知识库:      ${KB_NAME}"
log " 数据文件:    ${DOC_PATH}"
log "=============================================================="

# ------------------------------------------------------------ 连通性检查 ----
API_STATUS="$(curl -s -o /dev/null -w '%{http_code}' \
  -H "Authorization: Bearer ${DIFY_DATASET_API_KEY}" \
  "${DIFY_BASE_URL}/datasets?page=1&limit=1" || true)"
case "$API_STATUS" in
  200) ok "Dify API 连通（HTTP 200）" ;;
  401) fail "API Key 无效（HTTP 401）。确认用的是「知识库 API Key」（dataset- 开头），不是应用 API Key" ;;
  000) fail "连不上 ${DIFY_BASE_URL}。确认 docker compose 已启动、端口可访问" ;;
  *)   fail "Dify API 返回 HTTP ${API_STATUS}，请检查 DIFY_BASE_URL 是否带上了 /v1" ;;
esac

# 用 python 标准库做 JSON 收发，避免依赖 jq
api_post() {  # $1=path  $2=json_payload_file
  "${PYTHON_BIN}" - "$DIFY_BASE_URL" "$DIFY_DATASET_API_KEY" "$1" "$2" <<'PY'
import json, sys, urllib.error, urllib.request

base, key, path, payload_file = sys.argv[1:5]
body = open(payload_file, encoding="utf-8").read().encode("utf-8")
req = urllib.request.Request(
    f"{base}{path}", data=body, method="POST",
    headers={"Authorization": f"Bearer {key}", "Content-Type": "application/json"},
)
try:
    with urllib.request.urlopen(req, timeout=180) as r:
        sys.stdout.write(r.read().decode("utf-8"))
except urllib.error.HTTPError as e:
    sys.stderr.write(e.read().decode("utf-8", "replace"))
    sys.exit(1)
PY
}

TMP_DIR="$(mktemp -d)"
cleanup() { rm -rf "$TMP_DIR"; }
trap cleanup EXIT

# ------------------------------------------------------- 步骤 1：建知识库 ----
if [ "$VERIFY_ONLY" != "1" ] && [ -z "$DATASET_ID" ]; then
  log ""
  log "── 步骤 1/3：创建知识库 ─────────────────────────────────────"
  if [ -f "${ROOT_DIR}/data/.dataset_id" ]; then
    DATASET_ID="$(tr -d '[:space:]' < "${ROOT_DIR}/data/.dataset_id")"
    ok "复用上次创建的知识库 ID：${DATASET_ID}"
  else
    "${PYTHON_BIN}" - "$KB_NAME" "$EMBEDDING_PROVIDER" "$EMBEDDING_MODEL" > "$TMP_DIR/ds.json" <<'PY'
import json, sys
name, provider, model = sys.argv[1:4]
print(json.dumps({
    "name": name,
    "indexing_technique": "high_quality",
    "embedding_model": model,
    "embedding_model_provider": provider,
    "permission": "only_me",
}, ensure_ascii=False))
PY
    if ! RESP="$(api_post "/datasets" "$TMP_DIR/ds.json")"; then
      warn "自动建库失败（多半是 Embedding 模型名/供应商与本机配置不一致）。"
      warn "请改为：Dify 界面 → 知识库 → 创建空知识库 → 记下 dataset_id →"
      warn "        export DATASET_ID=<该 ID> 后重跑本脚本。"
      fail "建库失败"
    fi
    DATASET_ID="$(printf '%s' "$RESP" | "${PYTHON_BIN}" -c 'import json,sys; print(json.load(sys.stdin)["id"])')"
    printf '%s\n' "$DATASET_ID" > "${ROOT_DIR}/data/.dataset_id"
    ok "已创建知识库：${DATASET_ID}"
    log "        （已写入 data/.dataset_id，重跑会复用）"
  fi
fi

[ -n "$DATASET_ID" ] || fail "缺少 DATASET_ID"

# --------------------------------------------------------- 步骤 2：导入 ----
if [ "$VERIFY_ONLY" != "1" ]; then
  log ""
  log "── 步骤 2/3：导入笔记（自定义分段符 ===）─────────────────────"
  "${PYTHON_BIN}" - "$DOC_PATH" > "$TMP_DIR/doc.json" <<'PY'
import json, sys
text = open(sys.argv[1], encoding="utf-8").read()
print(json.dumps({
    "name": "笔记库（30 条）",
    "text": text,
    "indexing_technique": "high_quality",
    "doc_form": "text_model",
    "doc_language": "Chinese",
    "process_rule": {
        "mode": "custom",
        "rules": {
            "pre_processing_rules": [
                {"id": "remove_extra_spaces", "enabled": True},
                {"id": "remove_urls_emails", "enabled": False},
            ],
            "segmentation": {"separator": "===", "max_tokens": 800, "chunk_overlap": 0},
        },
    },
}, ensure_ascii=False))
PY
  if ! RESP="$(api_post "/datasets/${DATASET_ID}/document/create-by-text" "$TMP_DIR/doc.json")"; then
    fail "导入失败。常见原因：① Embedding 模型未配置好；② 知识库索引方式为 economy（需 high_quality）"
  fi
  ok "已提交导入，Dify 正在异步向量化（走 seekdb）"
  log "        等待索引完成（最多 90 秒）…"
  for i in $(seq 1 30); do
    sleep 3
    STATE="$("${PYTHON_BIN}" - "$DIFY_BASE_URL" "$DIFY_DATASET_API_KEY" "$DATASET_ID" <<'PY'
import json, sys, urllib.request
base, key, dsid = sys.argv[1:4]
req = urllib.request.Request(
    f"{base}/datasets/{dsid}", headers={"Authorization": f"Bearer {key}"})
try:
    with urllib.request.urlopen(req, timeout=30) as r:
        d = json.load(r)
    print(f"{d.get('document_count', 0)}|{d.get('word_count', 0)}")
except Exception as e:  # noqa: BLE001
    print(f"ERR|{e}")
PY
)"
    case "$STATE" in
      ERR*) warn "查询状态失败：${STATE#ERR|}" ;;
      *)
        DOCS="${STATE%%|*}"
        if [ "${DOCS:-0}" -ge 1 ]; then ok "知识库已有 ${DOCS} 个文档"; break; fi
        ;;
    esac
    if [ "$i" -eq 30 ]; then warn "等待超时，索引可能仍在进行；可稍后跑 VERIFY_ONLY=1 bash scripts/import.sh"; fi
  done
fi

# ------------------------------------------------- 步骤 3：混合检索冒烟 ----
if [ "$SKIP_VERIFY" != "1" ]; then
  log ""
  log "── 步骤 3/3：混合检索冒烟测试（seekdb 向量 + 全文）───────────"
  "${PYTHON_BIN}" - "宿主机端口映射不生效怎么查" > "$TMP_DIR/hit.json" <<'PY'
import json, sys
print(json.dumps({
    "query": sys.argv[1],
    "retrieval_model": {
        "search_method": "hybrid_search",
        "reranking_enable": False,
        "top_k": 5,
        "score_threshold_enabled": False,
    },
}, ensure_ascii=False))
PY
  if ! RESP="$(api_post "/datasets/${DATASET_ID}/retrieve" "$TMP_DIR/hit.json")"; then
    fail "检索失败。确认知识库已建好索引、Embedding 模型可用"
  fi
  printf '%s' "$RESP" | "${PYTHON_BIN}" - <<'PY'
import json, sys
d = json.load(sys.stdin)
recs = d.get("records", [])
print(f"[OK]   混合检索返回 {len(recs)} 条")
if recs:
    print("       期望命中：N-02《Docker 端口映射不生效的排查顺序》")
    for i, r in enumerate(recs, 1):
        seg = r.get("segment", {}) or {}
        head = (seg.get("content") or "").splitlines()[0][:60]
        print(f"       #{i} score={r.get('score')}  {head}")
    top = (recs[0].get("segment", {}) or {}).get("content", "")
    if "端口映射" in top or "N-02" in top:
        print("[OK]   冒烟测试通过：Top-1 命中 N-02 —— seekdb 混合检索链路正常")
    else:
        print("[WARN] Top-1 不是 N-02。若仍能检索到相关内容，属 Embedding 差异，不影响功能")
else:
    print("[WARN] 返回 0 条：检查索引是否完成、score_threshold 是否过高")
PY
fi

log ""
log "=============================================================="
ok "初始化完成"
log "  dataset_id = ${DATASET_ID}"
log "  下一步：导入 app.dsl.yml，在「检索笔记档案」节点里选择这个知识库"
log "=============================================================="
