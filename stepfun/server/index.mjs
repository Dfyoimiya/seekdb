// Node BFF：静态托管 web/ + 转发 seekdb 的写入/刷新/混合检索。
//
// 为什么要 BFF：seekdb 走 MySQL 协议（2881），浏览器无法直连；且题面要求"检索由 seekdb 完成"，
// 因此浏览器只负责「本地推理出向量」，数据面全部经 BFF 进 seekdb。浏览器端不做任何检索融合。
//
// 依赖：仅 Node 内置模块 + seekdb（不引入 express，减少安装/构建负担）。
import http from 'node:http';
import fs from 'node:fs';
import fsp from 'node:fs/promises';
import path from 'node:path';
import { config, publicConfig, ROOT, WEB_ROOT } from './config.mjs';
import * as store from './seekdb-store.mjs';

const MAX_BODY = Number(process.env.MAX_BODY_BYTES || 32 * 1024 * 1024); // 32MB：足够一次导入上千分块

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
  '.woff2': 'font/woff2',
  '.map': 'application/json; charset=utf-8',
};

function sendJson(res, status, payload) {
  const body = JSON.stringify(payload);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'content-length': Buffer.byteLength(body),
    'cache-control': 'no-store',
  });
  res.end(body);
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on('data', (c) => {
      size += c.length;
      if (size > MAX_BODY) {
        reject(Object.assign(new Error(`请求体超过 ${MAX_BODY} 字节上限`), { statusCode: 413 }));
        req.destroy();
        return;
      }
      chunks.push(c);
    });
    req.on('end', () => {
      const raw = Buffer.concat(chunks).toString('utf8');
      if (!raw) return resolve({});
      try {
        resolve(JSON.parse(raw));
      } catch (err) {
        reject(Object.assign(new Error(`JSON 解析失败: ${err.message}`), { statusCode: 400 }));
      }
    });
    req.on('error', reject);
  });
}

async function serveStatic(req, res, urlPath) {
  const rel = decodeURIComponent(urlPath === '/' ? '/index.html' : urlPath);
  const abs = path.normalize(path.join(WEB_ROOT, rel));
  if (!abs.startsWith(WEB_ROOT)) {
    res.writeHead(403).end('forbidden');
    return;
  }
  try {
    const st = await fsp.stat(abs);
    if (!st.isFile()) throw new Error('not a file');
    const ext = path.extname(abs).toLowerCase();
    res.writeHead(200, {
      'content-type': MIME[ext] || 'application/octet-stream',
      'content-length': st.size,
      'cache-control': 'no-cache',
      // 允许页面启用 SharedArrayBuffer 类优化（WASM 多线程）
      'cross-origin-opener-policy': 'same-origin',
      'cross-origin-embedder-policy': 'credentialless',
    });
    fs.createReadStream(abs).pipe(res);
  } catch {
    // SPA 兜底：未知路径回 index.html
    const indexPath = path.join(WEB_ROOT, 'index.html');
    if (await fsp.stat(indexPath).then((s) => s.isFile()).catch(() => false)) {
      res.writeHead(200, { 'content-type': MIME['.html'], 'cache-control': 'no-cache' });
      fs.createReadStream(indexPath).pipe(res);
    } else {
      res.writeHead(404, { 'content-type': 'text/plain; charset=utf-8' }).end('404 not found');
    }
  }
}

const routes = {
  'GET /api/config': async () => ({ ...publicConfig(), version: '1.0.0' }),

  'GET /api/health': async () => {
    const h = await store.health();
    return h;
  },

  'GET /api/stats': async () => {
    const s = await store.stats();
    return s;
  },

  // 浏览器算好向量后批量写入（含 refresh_index）
  'POST /api/import': async (body) => {
    const { docs, embeddings, refresh = true, mode = 'upsert' } = body || {};
    if (!Array.isArray(docs) || !docs.length) throw Object.assign(new Error('docs 为空'), { statusCode: 400 });
    const ids = docs.map((d, i) => String(d.id ?? `doc-${Date.now()}-${i}`));
    const documents = docs.map((d) => String(d.text ?? ''));
    const metadatas = docs.map((d) => d.metadata ?? {});
    const res = await store.addDocuments({ ids, documents, metadatas, embeddings, refresh, mode });
    return { ...res, mode, ids };
  },

  // 示例语料（与 scripts/corpus.mjs 同源，浏览器导入时直接取用）
  'GET /api/corpus': async () => {
    const { CORPUS, buildChunks } = await import('../scripts/corpus.mjs');
    return {
      docs: CORPUS.length,
      chunks: buildChunks(CORPUS).length,
      documents: buildChunks(CORPUS),
    };
  },

  // 向量 + 全文混合检索（融合在 seekdb 内完成）
  'POST /api/search': async (body) => {
    const t0 = performance.now();
    const out = await store.hybridSearch({
      queryText: body?.queryText ?? '',
      queryEmbedding: body?.queryEmbedding,
      topK: body?.topK,
      candidateLimit: body?.candidateLimit,
      rrf: body?.rrf,
      ftMode: body?.ftMode,
      explain: Boolean(body?.explain),
    });
    out.timings.server_roundtrip_ms = performance.now() - t0;
    return out;
  },

  'POST /api/refresh': async () => store.refreshIndex(),

  'POST /api/reset': async () => store.reset(),

  // 反查 seekdb 生成的混合检索 SQL（取证：证明融合发生在 DB 内）
  'GET /api/explain': async (_body, url) => {
    const q = url.searchParams.get('query') || '';
    const dim = config.embed.dimension;
    // 仅用于打印 SQL，用一个占位单位向量即可
    const fake = Array.from({ length: dim }, (_, i) => (i === 0 ? 1 : 0));
    return store.explainHybridSql(q, fake, {
      topK: Number(url.searchParams.get('topK')) || config.search.topK,
    });
  },
};

const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`);
  const key = `${req.method} ${url.pathname}`;
  try {
    if (url.pathname.startsWith('/api/')) {
      const handler = routes[key];
      if (!handler) {
        sendJson(res, 404, { ok: false, error: `未实现的路由 ${key}` });
        return;
      }
      const body = req.method === 'POST' ? await readBody(req) : {};
      const data = await handler(body, url);
      sendJson(res, 200, { ok: true, data, ts: Date.now() });
      return;
    }
    if (req.method !== 'GET' && req.method !== 'HEAD') {
      sendJson(res, 405, { ok: false, error: 'method not allowed' });
      return;
    }
    await serveStatic(req, res, url.pathname);
  } catch (err) {
    const status = err?.statusCode || 500;
    if (status >= 500) console.error(`[bff] ${key} failed:`, err?.message);
    sendJson(res, status, {
      ok: false,
      error: err?.message || String(err),
      hint: status >= 500 ? '检查 seekdb 连接（SEEKDB_HOST/PORT/USER/PASSWORD）与集合维度' : undefined,
    });
  }
});

server.listen(config.http.port, config.http.host, () => {
  const addr = `http://${config.http.host}:${config.http.port}`;
  console.log(`[bff] listening ${addr}`);
  console.log(`[bff] web root   ${WEB_ROOT}`);
  console.log(`[bff] seekdb     ${config.seekdb.user}@${config.seekdb.host}:${config.seekdb.port}/${config.seekdb.database} (collection=${config.collection}, dim=${config.embed.dimension})`);
  console.log(`[bff] embedding  model=${config.embed.model} dtype=${config.embed.dtype} device=${config.embed.device}（推理在浏览器执行）`);
  console.log(`[bff] rrf        window=${config.search.rrf.rankWindowSize} constant=${config.search.rrf.rankConstant}`);
  console.log(`[bff] 打开 ${addr} 开始使用`);
});

for (const sig of ['SIGINT', 'SIGTERM']) {
  process.on(sig, async () => {
    console.log(`\n[bff] ${sig}，正在关闭 seekdb 连接…`);
    await store.close().catch(() => {});
    server.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 1500);
  });
}
