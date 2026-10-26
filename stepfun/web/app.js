// 前端编排：导入（本地向量化 → BFF 写 seekdb → refresh_index）+ 检索（本地查询向量 → seekdb hybridSearch）。
// 所有推理都发生在当前页面（Transformers.js + ONNX Runtime Web），页面不做任何"两路结果拼接"。
import { Embedder, HashEmbedder, probeDevice } from './embed.js';

const $ = (sel) => document.querySelector(sel);
const state = {
  config: null,
  embedder: null,
  import: null,
  queries: [],
  session: loadSession(),
};

/** 会话状态：刷新页面后仍能显示当前集合/后端/统计（题面 3.1「集合与会话状态」）。 */
function loadSession() {
  try {
    return JSON.parse(localStorage.getItem('stepfun.session') || '{}');
  } catch {
    return {};
  }
}
function saveSession(patch) {
  state.session = { ...state.session, ...patch, updatedAt: new Date().toISOString() };
  localStorage.setItem('stepfun.session', JSON.stringify(state.session));
  renderSession();
}
function renderSession() {
  const s = state.session;
  const el = $('#kb-status');
  if (el && s.collection) {
    el.textContent = [
      `会话集合：${s.collection}`,
      `已导入分块：${s.importedCount ?? '—'}`,
      `推理后端：${s.device ?? '—'} / ${s.dtype ?? '—'}`,
      `最近一次查询：${s.lastQuery ?? '—'}`,
      `更新时间：${s.updatedAt ?? '—'}`,
    ].join('\n');
  }
}

const fmt = (n, d = 1) => (Number.isFinite(n) ? n.toFixed(d) : '—');
const escapeHtml = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));

async function api(path, body) {
  const res = await fetch(path, body === undefined
    ? { method: 'GET' }
    : { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body) });
  const json = await res.json().catch(() => ({ ok: false, error: `响应不是 JSON（HTTP ${res.status}）` }));
  if (!json.ok) throw new Error(json.error || `HTTP ${res.status}`);
  return json.data;
}

// ── 徽标 / 状态 ─────────────────────────────────────────────
function setBadge(id, text, tone = 'pending', title = '') {
  const el = $(id);
  if (!el) return;
  el.textContent = text;
  el.className = `badge badge-${tone}`;
  if (title) el.title = title;
}

function setStatus(sel, text, isError = false) {
  const el = $(sel);
  if (!el) return;
  el.textContent = text;
  el.classList.toggle('error', Boolean(isError));
}

async function refreshHealth() {
  try {
    const h = await api('/api/health');
    if (h.ok) {
      setBadge('#badge-db', `seekdb：${h.seekdb.database} · ${h.collection.count} 条`, 'ok', `${h.seekdb.host}:${h.seekdb.port} / ${h.collection.name} (dim=${h.collection.dimension})`);
      saveSession({ collection: h.collection.name, importedCount: h.collection.count });
    } else {
      setBadge('#badge-db', 'seekdb：未连接', 'bad', h.error || '');
      setStatus('#import-status', `seekdb 未连接：${h.error}\n${h.hint || ''}`, true);
    }
  } catch (err) {
    setBadge('#badge-db', 'BFF 不可用', 'bad', String(err.message || err));
  }
}

function renderBackendBadges(info) {
  if (!info) return;
  const tone = info.device === 'webgpu' ? 'ok' : info.device === 'wasm' ? 'warn' : 'pending';
  const suffix = info.fallbackReason ? '（已降级）' : '';
  setBadge('#badge-device', `后端：${String(info.device).toUpperCase()}${suffix}`, tone, info.fallbackReason || info.probeReason || '');
  setBadge('#badge-dtype', `精度：${info.dtype}`, info.dtype === 'fp32' ? 'pending' : 'ok', '');
  setBadge('#badge-model', `模型：${info.model.split('/').pop()}`, 'pending', `${info.model} · ${info.dimension} 维`);
}

// ── 推理实例 ───────────────────────────────────────────────
async function ensureEmbedder({ force = false } = {}) {
  if (state.embedder && !force) return state.embedder;
  const cfg = state.config;
  const offline = new URLSearchParams(location.search).get('embed') === 'hash';
  if (offline) {
    const e = new HashEmbedder({ dimension: cfg.dimension, queryPrefix: cfg.queryPrefix });
    await e.init();
    state.embedder = e;
    renderBackendBadges({ ...e.info(), probeReason: '离线哈希占位（?embed=hash）：仅用于无外网时验证端到端链路，不产生任何上报指标' });
    setBadge('#badge-device', '后端：HASH（联调占位）', 'bad', '非模型推理，仅联调用');
    return e;
  }
  const device = $('#device-select').value;
  const dtype = $('#dtype-select').value;
  const batchSize = Number($('#batch-select').value) || 8;
  const e = new Embedder({
    model: cfg.model,
    dimension: cfg.dimension,
    dtype,
    device,
    queryPrefix: cfg.queryPrefix,
    batchSize,
  });
  e.addEventListener('log', (ev) => setStatus('#import-status', ev.detail.message, ev.detail.level === 'warn'));
  e.addEventListener('progress', (ev) => {
    const p = ev.detail;
    if (p.status === 'progress' && p.total) {
      const pct = Math.round((p.loaded / p.total) * 100);
      $('#import-bar').style.width = `${pct}%`;
      setStatus('#import-status', `下载模型权重 ${p.file} … ${pct}%（本次推理仍全部在浏览器本地执行）`);
    } else if (p.status === 'ready') {
      setStatus('#import-status', '模型权重就绪，开始本地推理…');
    }
  });
  setStatus('#import-status', '正在加载 transformers.js 与模型（首次需下载权重，之后走浏览器缓存）…');
  const info = await e.init();
  state.embedder = e;
  renderBackendBadges(info);
  saveSession({ device: info.device, dtype: info.dtype });
  return e;
}

// ── 分块（浏览器侧，与 scripts/corpus.mjs 的规则保持一致：260 字符 / 40 重叠）──
function chunkText(text, { size = 260, overlap = 40 } = {}) {
  const src = String(text ?? '').replace(/\s+/g, ' ').trim();
  if (!src) return [];
  if (src.length <= size) return [src];
  const step = Math.max(1, size - overlap);
  const out = [];
  for (let i = 0; i < src.length; i += step) {
    const piece = src.slice(i, i + size).trim();
    if (piece) out.push(piece);
    if (i + size >= src.length) break;
  }
  return out;
}

function buildChunks(docs) {
  const out = [];
  for (const doc of docs) {
    const pieces = chunkText(doc.text);
    pieces.forEach((text, i) => {
      const base = String(doc.id || `doc-${Date.now()}`);
      const meta = doc.metadata || {};
      // 已经带 doc_id / chunk_index 的输入（例如 /api/corpus 返回的分块）要保留原值，
      // 否则分块编号会被二次切分覆盖，导致按文档聚合与评测口径不一致。
      out.push({
        id: pieces.length > 1 ? `${base}#c${i}` : base,
        text,
        metadata: {
          title: base,
          source: 'browser',
          ...meta,
          doc_id: meta.doc_id || base,
          chunk_index: meta.chunk_index ?? i,
          chunk_count: meta.chunk_count ?? pieces.length,
          chars: text.length,
        },
      });
    });
  }
  return out;
}

// ── 导入流程 ───────────────────────────────────────────────
async function importDocs(rawDocs, label = '语料') {
  if (!rawDocs.length) {
    setStatus('#import-status', '没有可导入的内容', true);
    return;
  }
  const chunks = buildChunks(rawDocs);
  const btn = $('#btn-corpus');
  btn.disabled = true;
  setStatus('#import-status', `已切成 ${chunks.length} 个分块，准备本地向量化…`);
  try {
    const emb = await ensureEmbedder();
    const modelLoadMs = emb.loadMs || 0;
    const embedT0 = performance.now();
    let lastPaint = 0;
    const { vectors, timings } = await emb.embed(chunks.map((c) => c.text), {
      batchSize: Number($('#batch-select').value) || 8,
      onProgress: ({ done, total, batch_ms }) => {
        const pct = Math.round((done / total) * 100);
        $('#import-bar').style.width = `${pct}%`;
        const now = performance.now();
        if (now - lastPaint > 120 || done === total) {
          lastPaint = now;
          const avg = (performance.now() - embedT0) / done;
          setStatus('#import-status', `本地向量化 ${done}/${total}（${pct}%，当前批 ${fmt(batch_ms)}ms，均 ${fmt(avg)}ms/块）`);
        }
      },
    });
    const embedMs = performance.now() - embedT0;

    setStatus('#import-status', `向量化完成，写入 seekdb 并刷新索引…`);
    const writeT0 = performance.now();
    const res = await api('/api/import', {
      docs: chunks.map((c) => ({ id: c.id, text: c.text, metadata: c.metadata })),
      embeddings: vectors,
      refresh: true,
    });
    const writeMs = performance.now() - writeT0;
    const e2e = performance.now() - embedT0 + modelLoadMs;

    const report = {
      label,
      chunks: chunks.length,
      docs: rawDocs.length,
      backend: { device: emb.device, dtype: emb.dtype, model: emb.requestedModel || emb.info().model, batchSize: Number($('#batch-select').value) },
      timings: {
        model_load_ms: modelLoadMs,
        embed_ms: embedMs,
        write_ms: res.timings.write_ms,
        refresh_ms: res.timings.refresh_ms,
        write_and_refresh_ms: res.timings.write_and_refresh_ms,
        bff_roundtrip_ms: writeMs,
        e2e_import_ms: e2e,
        embed_texts_per_sec: timings.texts_per_sec,
        per_batch_ms: timings.per_batch_ms,
      },
    };
    state.import = report;
    $('#import-timing').textContent = JSON.stringify(report, null, 2);
    saveSession({
      collection: state.config.collection,
      importedCount: (state.session.importedCount || 0) + chunks.length,
      lastImportAt: new Date().toISOString(),
    });
    setStatus('#import-status', `✅ 已导入 ${rawDocs.length} 篇 / ${chunks.length} 个分块；向量化 ${fmt(embedMs)}ms（${fmt(timings.texts_per_sec)} 块/秒），写入 ${fmt(res.timings.write_ms)}ms，索引刷新 ${fmt(res.timings.refresh_ms)}ms。现在可以检索了。`);
    await refreshHealth();
  } catch (err) {
    setStatus('#import-status', `导入失败：${err?.message || err}`, true);
    console.error(err);
  } finally {
    btn.disabled = false;
  }
}

// ── 检索流程 ───────────────────────────────────────────────
function highlight(text, query) {
  const safe = escapeHtml(text);
  const terms = String(query || '').split(/\s+/).filter(Boolean).slice(0, 6);
  if (!terms.length) return safe;
  let out = safe;
  for (const t of terms) {
    const re = new RegExp(escapeHtml(t).replace(/[.*+?^${}()|[\]\\]/g, '\\$&'), 'g');
    out = out.replace(re, (m) => `<mark>${m}</mark>`);
  }
  return out;
}

function renderHits(data, queryText) {
  const ol = $('#hits');
  ol.innerHTML = '';
  if (!data.hits.length) {
    ol.innerHTML = '<li class="empty">没有命中：确认已导入语料，且索引已刷新。</li>';
    return;
  }
  for (const hit of data.hits) {
    const li = document.createElement('li');
    li.className = 'hit';
    const meta = hit.metadata || {};
    const score = hit.score === null ? '—' : Number(hit.score).toFixed(6);
    li.innerHTML = `
      <div class="hit-head">
        <span class="rank">#${hit.rank}</span>
        <span class="title">${escapeHtml(meta.title || meta.doc_id || hit.id)}</span>
        <span class="score" title="seekdb 内 RRF 融合后的分数">RRF ${score}</span>
      </div>
      <div class="hit-meta">
        <span>来源：${escapeHtml(meta.source || '—')}</span>
        <span>doc_id：${escapeHtml(meta.doc_id || hit.id)}</span>
        ${meta.chunk_index !== undefined ? `<span>块 ${Number(meta.chunk_index) + 1}/${meta.chunk_count}</span>` : ''}
      </div>
      <p class="hit-text">${highlight(hit.document, queryText)}</p>`;
    ol.appendChild(li);
  }
}

async function doSearch(queryText) {
  const q = String(queryText || '').trim();
  if (!q) return;
  const meta = $('#search-meta');
  meta.textContent = '第一步：浏览器本地计算查询向量…';
  meta.classList.remove('error');
  try {
    const emb = await ensureEmbedder();
    const { vector, ms: embedQueryMs } = await emb.embedQuery(q);
    meta.textContent = `第二步：把 query 向量交给 seekdb 做混合检索（全文路 ${$('#ftmode').value}）…`;
    const t0 = performance.now();
    const data = await api('/api/search', {
      queryText: q,
      queryEmbedding: vector,
      topK: Number($('#topk').value) || 10,
      ftMode: $('#ftmode').value,
    });
    const e2e = performance.now() - t0 + embedQueryMs;

    renderHits(data, q);
    const timing = {
      query: q,
      backend: { device: emb.device, dtype: emb.dtype },
      fulltext_query: data.fulltextQuery,
      params: data.params,
      timings: {
        query_embed_ms: embedQueryMs,
        seekdb_search_ms: data.timings.seekdb_search_ms,
        bff_roundtrip_ms: data.timings.server_roundtrip_ms,
        e2e_query_ms: e2e,
      },
      hits: data.hits.map((h) => ({ rank: h.rank, id: h.id, score: h.score, title: h.metadata?.title })),
    };
    $('#search-timing').textContent = JSON.stringify(timing, null, 2);
    state.queries.push(timing);
    $('#sql-content').textContent = '展开时自动向上取 SQL…';
    state.lastQuery = q;
    saveSession({ lastQuery: q, importedCount: state.session.importedCount });
    meta.textContent = `命中 ${data.hits.length} 条 · 查询向量化 ${fmt(embedQueryMs)}ms · seekdb 检索 ${fmt(data.timings.seekdb_search_ms)}ms · 端到端 ${fmt(e2e)}ms`;
  } catch (err) {
    meta.textContent = `检索失败：${err?.message || err}`;
    meta.classList.add('error');
  }
}

async function loadExplainSql() {
  const q = state.lastQuery || $('#query').value || '';
  try {
    const data = await api(`/api/explain?query=${encodeURIComponent(q)}`);
    $('#sql-content').textContent = data ? `-- 表：${data.table}\n${data.sql}\n\n-- search_parm:\n${JSON.stringify(data.search_parm, null, 2)}` : '未取到 SQL';
  } catch (err) {
    $('#sql-content').textContent = `取 SQL 失败：${err.message}`;
  }
}

// ── 事件绑定 ───────────────────────────────────────────────
function bind() {
  $('#btn-corpus').addEventListener('click', async () => {
    try {
      const data = await api('/api/corpus');
      await importDocs(data.documents.map((d) => ({ ...d, id: d.id })), '示例语料（16 篇）');
    } catch (err) {
      setStatus('#import-status', `读取示例语料失败：${err.message}`, true);
    }
  });

  $('#file-input').addEventListener('change', async (ev) => {
    const files = [...(ev.target.files || [])];
    const docs = [];
    for (const f of files) {
      const text = await f.text();
      if (f.name.endsWith('.json')) {
        try {
          const parsed = JSON.parse(text);
          const arr = Array.isArray(parsed) ? parsed : parsed.documents || [];
          for (const [i, d] of arr.entries()) {
            docs.push({ id: d.id || `${f.name}-${i}`, text: d.text ?? d.document ?? '', metadata: { source: f.name, title: d.title || f.name } });
          }
          continue;
        } catch { /* 当作纯文本 */ }
      }
      docs.push({ id: f.name, text, metadata: { source: f.name, title: f.name } });
    }
    await importDocs(docs, files.map((f) => f.name).join(', '));
  });

  $('#btn-manual').addEventListener('click', async () => {
    const raw = $('#manual-text').value.trim();
    if (!raw) return;
    const docs = raw.split(/\n\s*\n/).filter(Boolean).map((t, i) => ({
      id: `manual-${Date.now()}-${i}`,
      text: t.trim(),
      metadata: { source: 'manual', title: `粘贴文本 #${i + 1}` },
    }));
    await importDocs(docs, '粘贴文本');
  });

  $('#btn-refresh').addEventListener('click', async () => {
    try {
      setStatus('#import-status', '调用 refresh_index() …');
      const res = await api('/api/refresh', {});
      setStatus('#import-status', `✅ refresh_index 完成，耗时 ${fmt(res.refresh_ms)}ms：新增内容现在可被检索。`);
    } catch (err) {
      setStatus('#import-status', `刷新失败：${err.message}`, true);
    }
  });

  $('#btn-stats').addEventListener('click', async () => {
    try {
      const s = await api('/api/stats');
      $('#kb-status').textContent = JSON.stringify(s, null, 2);
      saveSession({ collection: s.collection, importedCount: s.count });
    } catch (err) {
      $('#kb-status').textContent = `读取失败：${err.message}`;
    }
  });

  $('#btn-reset').addEventListener('click', async () => {
    if (!confirm('确认清空当前集合（drop collection）？此操作不可恢复。')) return;
    try {
      await api('/api/reset', {});
      saveSession({ importedCount: 0 });
      setStatus('#import-status', '集合已清空，请重新导入。');
      await refreshHealth();
    } catch (err) {
      setStatus('#import-status', `清空失败：${err.message}`, true);
    }
  });

  $('#btn-reload').addEventListener('click', async () => {
    state.embedder = null;
    setStatus('#import-status', '按新的后端/精度重新加载模型…');
    await ensureEmbedder({ force: true });
    setStatus('#import-status', `模型已重新加载：${state.embedder.device} / ${state.embedder.dtype}`);
  });

  $('#search-form').addEventListener('submit', (ev) => {
    ev.preventDefault();
    doSearch($('#query').value);
  });

  $('#sql-fold').addEventListener('toggle', (ev) => {
    if (ev.target.open) loadExplainSql();
  });

  $('#device-select').addEventListener('change', async () => {
    if (state.embedder) setStatus('#import-status', '后端选择已变更，点「重新加载模型」生效。');
  });
}

async function main() {
  bind();
  renderSession();
  try {
    state.config = await api('/api/config');
    $('#dtype-select').value = 'auto';
    $('#device-select').value = state.config.defaultDevice || 'auto';
    setStatus('#import-status', '就绪。首次导入会自动下载模型权重（仅权重下载，推理在本地执行）。');
    const probe = await probeDevice();
    if (!probe.webgpu) {
      setBadge('#badge-device', '后端：待加载（WebGPU 不可用 → 将用 WASM）', 'warn', probe.reason);
    } else {
      setBadge('#badge-device', '后端：待加载（WebGPU 可用）', 'ok', probe.reason);
    }
    setBadge('#badge-model', `模型：${state.config.model.split('/').pop()}`, 'pending', `${state.config.model} · ${state.config.dimension} 维`);
    await refreshHealth();
  } catch (err) {
    setStatus('#import-status', `初始化失败：${err.message}（确认 BFF 已启动：npm start）`, true);
  }
}

main();
