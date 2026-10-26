// RelayNote 前端：全部原生 JS，无构建步骤。
const state = { topics: [], current: null, kinds: [] };

const $ = (id) => document.getElementById(id);

async function api(path, options) {
  const response = await fetch(path, options);
  const payload = await response.json().catch(() => ({}));
  if (!response.ok && !payload.error && !payload.status) {
    throw new Error(`HTTP ${response.status}`);
  }
  return { ok: response.ok, status: response.status, payload };
}

function esc(text) {
  return String(text ?? "").replace(/[&<>"]/g, (ch) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[ch]));
}

async function loadHealth() {
  try {
    const { payload } = await api("/api/health");
    const dot = document.querySelector("#status .dot");
    dot.classList.toggle("live", !!payload.live);
    dot.classList.toggle("dead", !payload.live);
    $("status-text").textContent = payload.live
      ? `PowerContext 在线 · ${payload.base_url}`
      : `PowerContext 未就绪 · ${payload.base_url}`;
  } catch (error) {
    $("status-text").textContent = `无法连接本地服务：${error.message}`;
  }
}

async function loadKinds() {
  const { payload } = await api("/api/kinds");
  state.kinds = payload.kinds || [];
  $("kind").innerHTML = state.kinds
    .map((kind) => `<option value="${esc(kind.key)}">${esc(kind.icon)} ${esc(kind.label)}</option>`)
    .join("");
  $("legend").innerHTML = state.kinds
    .map((kind) => `<div>${esc(kind.icon)} <b>${esc(kind.label)}</b> — ${esc(kind.hint)}</div>`)
    .join("");
}

async function loadTopics() {
  const { payload } = await api("/api/topics");
  state.topics = payload.topics || [];
  $("topic-list").innerHTML = state.topics
    .map(
      (topic) => `
      <li data-key="${esc(topic.key)}" class="${state.current === topic.key ? "active" : ""}">
        <div class="title">${esc(topic.title)}</div>
        <div class="key">${esc(topic.key)}</div>
        <div class="counts">${topic.total} 条 · 结论 ${topic.counts.decision} / 死路 ${topic.counts.deadend} / 证据 ${topic.counts.evidence} / 待办 ${topic.counts.todo}</div>
      </li>`
    )
    .join("");
  $("topic-list").querySelectorAll("li").forEach((node) => {
    node.addEventListener("click", () => {
      state.current = node.dataset.key;
      loadTopics();
      loadCard();
    });
  });
  if (!state.current && state.topics.length) {
    state.current = state.topics[0].key;
    loadTopics();
    loadCard();
  }
}

function renderCard(card) {
  const topic = card.topic;
  const prepared = card.prepared_context;
  const startItems = (card.next_actions || [])
    .map(
      (item) => `<li><b>${esc(item.title)}</b><div class="body">${esc(item.body || "")}</div></li>`
    )
    .join("");

  const groups = Object.entries(card.kinds)
    .filter(([, group]) => group.count > 0)
    .map(([, group]) => {
      const items = group.items
        .map(
          (item) => `
        <div class="item ${item.matched ? "matched" : ""}">
          <div class="t">${esc(item.title)}${item.matched ? `<span class="rel">相关度 ${item.relevance}</span>` : ""}</div>
          <div class="b">${esc(item.body || "")}</div>
        </div>`
        )
        .join("");
      return `<div class="group"><h3>${esc(group.icon)} ${esc(group.label)}（${group.count}）</h3>
        <div class="hint">${esc(group.hint)}</div>${items}</div>`;
    })
    .join("");

  const statusBadge = prepared.status === "ready"
    ? `<span class="badge">PreparedContext ready · ${prepared.content_bytes} 字节</span>`
    : `<span class="badge warn">PreparedContext ${esc(prepared.status)}</span>`;

  $("card").className = "card";
  $("card").innerHTML = `
    <div class="card-head">
      <h2>${esc(topic.title)}</h2>
      <div class="meta">
        <span>scope <code>${esc(topic.scope_id)}</code></span>
        ${statusBadge}
        <span>召回 ${card.stats.recall_ms} ms · 检索 ${card.stats.search_ms} ms · 合计 ${card.stats.total_ms} ms</span>
        <span>${esc(card.generated_at)}</span>
      </div>
    </div>
    <div class="card-body">
      ${startItems ? `<div class="start-list"><h3>从这里开始</h3><ol>${startItems}</ol></div>` : ""}
      ${groups || '<p class="muted">这个课题还没有记录。</p>'}
      <div class="stats">
        <span>条目总数 ${card.stats.total_entries}</span>
        <span>本次相关命中 ${card.stats.matched_entries}</span>
        <span>召回问题：${esc(card.query)}</span>
        ${prepared.error ? `<span>召回错误：${esc(prepared.error)}</span>` : ""}
      </div>
    </div>`;
}

async function loadCard() {
  if (!state.current) return;
  const query = $("query").value.trim();
  $("recall").disabled = true;
  $("recall").textContent = "召回中…";
  try {
    const url = `/api/card?topic=${encodeURIComponent(state.current)}&query=${encodeURIComponent(query)}`;
    const { payload } = await api(url);
    if (payload.error) throw new Error(payload.error);
    renderCard(payload);
  } catch (error) {
    $("card").className = "card-empty";
    $("card").innerHTML = `<p>生成失败：${esc(error.message)}</p>`;
  } finally {
    $("recall").disabled = false;
    $("recall").textContent = "生成开工卡片";
  }
}

$("recall").addEventListener("click", loadCard);
$("query").addEventListener("keydown", (event) => {
  if (event.key === "Enter") loadCard();
});

$("add-form").addEventListener("submit", async (event) => {
  event.preventDefault();
  const result = $("add-result");
  result.className = "add-result muted";
  result.textContent = "写入中…";
  const body = {
    topic: state.current,
    kind: $("kind").value,
    title: $("title").value,
    body: $("body").value,
    source: $("source").value,
  };
  try {
    const response = await fetch("/api/add", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    });
    const payload = await response.json();
    if (payload.status === "saved") {
      result.className = "add-result ok";
      result.textContent =
        `已写入 ${payload.kind_label} · entry ${payload.entry_id}\n` +
        `写前检索 ${payload.checked_against} 条记忆，最高相似度 ${payload.nearest_similarity}，耗时 ${payload.elapsed_ms} ms`;
      $("title").value = "";
      $("body").value = "";
      await loadTopics();
      await loadCard();
    } else if (payload.status === "duplicate_suspected") {
      result.className = "add-result dup";
      result.textContent =
        `⚠ 疑似重复，未写入（相似度 ${payload.similarity}）\n` +
        `已存在：${payload.existing.text}\n${payload.advice}`;
    } else {
      result.className = "add-result err";
      result.textContent = payload.error || JSON.stringify(payload);
    }
  } catch (error) {
    result.className = "add-result err";
    result.textContent = `写入失败：${error.message}`;
  }
});

(async function boot() {
  await loadHealth();
  await loadKinds();
  await loadTopics();
})();
