#!/usr/bin/env node
/**
 * mock-remote-mcp — 零依赖「远程 MCP + OAuth 2.1」本地模拟靶场
 * 运行时：Node.js >= 24（仅用内置模块）
 *
 * 启动：node src/server.js [--port 18080] [--log-dir logs] [--auto-approve] [--no-tls] ...
 * 说明：HTTP 监听 P，HTTPS 监听 P+1；端口被占用时自动顺延。
 */
import http from 'node:http';
import https from 'node:https';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { Readable } from 'node:stream';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const VERSION = '1.0.0';
const SERVER_NAME = 'mock-remote-mcp';
const PROTOCOL_DEFAULT = '2025-11-25';
const SUPPORTED_PROTOCOLS = ['2024-11-05', '2025-03-26', '2025-06-18', '2025-11-25', '2026-07-28'];
const NO_SESSION_PROTOCOLS = new Set(['2026-07-28']);
const STATIC_TOKEN = 'static-test-token';
const PRE_CLIENT_ID = 'mock-preclient';
const PRE_CLIENT_SECRET = 'mock-secret';
const CALLBACK_PATH = '/callback';

// ---------------------------------------------------------------- 配置
function printHelp() {
  console.log(`mock-remote-mcp v${VERSION}

用法: node src/server.js [选项]
  --port <n>              起始端口（默认 18080，被占用则顺延）
  --log-dir <dir>         日志目录（默认 logs，日志文件 mock-remote-mcp.log）
  --auto-approve          /authorize 直接 302 回调（默认关闭，返回 Approve 页）
  --no-auto-approve       强制返回 Approve 页
  --default-scope <s>     首次登录默认 scope（默认 mcp:read）
  --stateful / --no-stateful   是否强校验 Mcp-Session-Id（默认强校验）
  --cert-dir <dir>        自签证书目录（默认 certs）
  --state-dir <dir>       端口文件输出目录（默认项目根目录）
  --no-tls                只启动 HTTP，不启动 HTTPS
  -h, --help              显示本帮助

环境变量: PORT LOG_DIR AUTO_APPROVE STATEFUL DEFAULT_SCOPE TLS CERT_DIR STATE_DIR
`);
}

function parseArgs(argv) {
  const o = {
    port: 18080, logDir: 'logs', autoApprove: false, stateful: true,
    defaultScope: 'mcp:read', tls: true, certDir: 'certs', stateDir: ''
  };
  if (process.env.PORT) o.port = Number(process.env.PORT);
  if (process.env.LOG_DIR) o.logDir = process.env.LOG_DIR;
  if (process.env.AUTO_APPROVE) o.autoApprove = process.env.AUTO_APPROVE !== '0';
  if (process.env.STATEFUL) o.stateful = process.env.STATEFUL !== '0';
  if (process.env.DEFAULT_SCOPE) o.defaultScope = process.env.DEFAULT_SCOPE;
  if (process.env.TLS) o.tls = process.env.TLS !== '0';
  if (process.env.CERT_DIR) o.certDir = process.env.CERT_DIR;
  if (process.env.STATE_DIR) o.stateDir = process.env.STATE_DIR;

  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const next = () => argv[++i];
    if (a === '--port') o.port = Number(next());
    else if (a === '--log-dir') o.logDir = next();
    else if (a === '--auto-approve') o.autoApprove = true;
    else if (a === '--no-auto-approve') o.autoApprove = false;
    else if (a === '--default-scope') o.defaultScope = next();
    else if (a === '--stateful') o.stateful = true;
    else if (a === '--no-stateful') o.stateful = false;
    else if (a === '--cert-dir') o.certDir = next();
    else if (a === '--state-dir') o.stateDir = next();
    else if (a === '--no-tls') o.tls = false;
    else if (a === '--help' || a === '-h') { printHelp(); process.exit(0); }
    else { console.error(`未知参数: ${a}`); process.exit(2); }
  }
  if (!Number.isInteger(o.port) || o.port < 1 || o.port > 65000) {
    console.error(`端口非法: ${o.port}`); process.exit(2);
  }
  return o;
}

const ROOT = path.resolve(__dirname, '..');

// ---------------------------------------------------------------- 应用工厂（可纯内存测试，不监听端口/不写文件）
export function createApp(options = {}) {
  const cfg = {
    autoApprove: options.autoApprove ?? false,
    stateful: options.stateful ?? true,
    defaultScope: options.defaultScope ?? 'mcp:read',
    logSink: typeof options.logSink === 'function' ? options.logSink : ((line) => console.log(line)),
  };

  function log(line) {
    const s = `[${new Date().toISOString()}] ${line}`;
    cfg.logSink(s);
  }
  const rand = (n = 16) => crypto.randomBytes(n).toString('base64url');
  const now = () => Date.now();
  const b64url = (buf) => Buffer.from(buf).toString('base64url');
  const s256 = (v) => b64url(crypto.createHash('sha256').update(String(v)).digest());

  // ---------------------------------------------------------------- 内存状态
  const clients = new Map();       // client_id -> client 记录
  const codes = new Map();         // code -> 授权码绑定
  const tokens = new Map();        // access_token -> {client_id, scope, exp}
  const refreshTokens = new Map(); // refresh_token -> {client_id, scope, exp, used}
  const sessions = new Map();      // session_id -> {protocolVersion, clientInfo, created}
  const sseClients = new Set();
  let lastAccessToken = null;
  let issuedCount = 0;

  function resetAll(reason) {
    clients.clear(); codes.clear(); tokens.clear(); refreshTokens.clear(); sessions.clear();
    lastAccessToken = null;
    issuedCount = 0;
    registerPreClient();
    log(`STATE RESET reason=${reason} clients=${clients.size} codes=0 tokens=0 sessions=0`);
  }

  function registerPreClient() {
    clients.set(PRE_CLIENT_ID, {
      client_id: PRE_CLIENT_ID,
      client_secret: PRE_CLIENT_SECRET,
      redirect_uris: ['http://127.0.0.1:9000/callback', 'http://localhost:9000/callback'],
      token_endpoint_auth_method: 'client_secret_basic',
      client_name: 'mock-preclient'
    });
  }

  // ---------------------------------------------------------------- 自签证书（Node 内置无法生成 X.509，调用 openssl）
  function ensureCert(certDir) {
    const key = path.join(certDir, 'key.pem');
    const crt = path.join(certDir, 'cert.pem');
    if (fs.existsSync(key) && fs.existsSync(crt)) return { key, crt };
    fs.mkdirSync(certDir, { recursive: true });
    const r = spawnSync('openssl', [
      'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
      '-keyout', key, '-out', crt, '-days', '3650',
      '-subj', '/CN=127.0.0.1',
      '-addext', 'subjectAltName=DNS:127.0.0.1,DNS:localhost,IP:127.0.0.1,IP:::1'
    ], { encoding: 'utf8' });
    if (r.status !== 0 || !fs.existsSync(crt)) {
      log(`TLS ERROR 无法生成自签证书（openssl 不可用）：${(r.stderr || '').split('\n')[0]}`);
      return null;
    }
    log(`TLS CERT 已生成 self-signed cert: ${crt}`);
    return { key, crt };
  }

// ---------------------------------------------------------------- HTTP 工具
const originOf = (req, isTls) => `${isTls ? 'https' : 'http'}://${req.headers.host}`;

function sendJson(req, res, status, obj, extraHeaders = {}) {
  const body = JSON.stringify(obj);
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': Buffer.byteLength(body),
    'Cache-Control': 'no-store',
    ...extraHeaders
  });
  res.end(body);
}
function sendText(req, res, status, text, extraHeaders = {}) {
  const body = String(text);
  res.writeHead(status, {
    'Content-Type': 'text/plain; charset=utf-8',
    'Content-Length': Buffer.byteLength(body),
    ...extraHeaders
  });
  res.end(body);
}
function sendHtml(req, res, status, html) {
  res.writeHead(status, { 'Content-Type': 'text/html; charset=utf-8', 'Cache-Control': 'no-store' });
  res.end(html);
}
function redirect(res, location, extraHeaders = {}) {
  res.writeHead(302, { Location: location, 'Content-Length': 0, ...extraHeaders });
  res.end();
}
function readBody(req, limit = 1024 * 1024) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let size = 0;
    req.on('data', (c) => {
      size += c.length;
      if (size > limit) { reject(new Error('payload too large')); req.destroy(); return; }
      chunks.push(c);
    });
    req.on('end', () => resolve(Buffer.concat(chunks).toString('utf8')));
    req.on('error', reject);
  });
}
function parseForm(s) {
  const out = {};
  for (const pair of String(s).split('&')) {
    if (!pair) continue;
    const i = pair.indexOf('=');
    const k = i < 0 ? pair : pair.slice(0, i);
    const v = i < 0 ? '' : pair.slice(i + 1);
    out[decodeURIComponent(k.replace(/\+/g, ' '))] = decodeURIComponent(v.replace(/\+/g, ' '));
  }
  return out;
}
const bearerOf = (req) => {
  const m = /^Bearer\s+(.+)$/i.exec(String(req.headers['authorization'] || ''));
  return m ? m[1].trim() : null;
};
function isLoopback(uri) {
  try {
    const u = new URL(uri);
    return ['127.0.0.1', 'localhost', '::1', '[::1]'].includes(u.hostname);
  } catch { return false; }
}
function redirectUriAllowed(client, redirectUri) {
  const list = (client && client.redirect_uris) || [];
  if (list.includes(redirectUri)) return true;
  // RFC 8252: loopback 客户端允许任意端口，但路径必须为 /callback
  let p;
  try { p = new URL(redirectUri).pathname; } catch { return false; }
  if (p !== CALLBACK_PATH || !isLoopback(redirectUri)) return false;
  return list.some((r) => { try { return new URL(r).pathname === p; } catch { return false; } });
}

// ---------------------------------------------------------------- OAuth 元数据
const protectedResourceMeta = (origin) => ({
  resource: `${origin}/mcp`,
  authorization_servers: [origin],
  scopes_supported: ['mcp:read', 'mcp:write']
});
const authServerMeta = (origin) => ({
  issuer: origin,
  authorization_endpoint: `${origin}/authorize`,
  token_endpoint: `${origin}/token`,
  registration_endpoint: `${origin}/register`,
  response_types_supported: ['code'],
  grant_types_supported: ['authorization_code', 'refresh_token'],
  code_challenge_methods_supported: ['S256'],
  token_endpoint_auth_methods_supported: ['none', 'client_secret_basic', 'client_secret_post'],
  scopes_supported: ['mcp:read', 'mcp:write'],
  client_id_metadata_document_supported: false
});

// ---------------------------------------------------------------- 鉴权
function authResult(req) {
  const t = bearerOf(req);
  if (!t) return { ok: false, kind: 'none', scope: '', status: 401 };
  if (t === STATIC_TOKEN) return { ok: true, kind: 'static', scope: 'mcp:read mcp:write', token: t };
  const rec = tokens.get(t);
  if (!rec) return { ok: false, kind: 'invalid', scope: '', status: 401 };
  if (rec.exp <= now()) { tokens.delete(t); return { ok: false, kind: 'expired', scope: '', status: 401 }; }
  return { ok: true, kind: 'oauth', scope: rec.scope || 'mcp:read', token: t, clientId: rec.client_id };
}
function hasScope(auth, s) {
  if (!auth.ok) return false;
  if (auth.kind === 'static') return true;
  return (auth.scope || '').split(/\s+/).filter(Boolean).includes(s);
}
const wwwAuth401 = (origin) =>
  `Bearer resource_metadata="${origin}/.well-known/oauth-protected-resource/mcp", scope="mcp:read"`;
const wwwAuth403 = (origin) =>
  `Bearer error="insufficient_scope", scope="mcp:write", resource_metadata="${origin}/.well-known/oauth-protected-resource/mcp"`;

// ---------------------------------------------------------------- MCP 能力面
const TOOLS = [
  { name: 'echo', description: 'Echo back the provided text', inputSchema: { type: 'object', properties: { text: { type: 'string' } }, required: ['text'] } },
  { name: 'whoami', description: 'Report auth kind and token scope', inputSchema: { type: 'object', properties: {} } },
  { name: 'write_note', description: 'Write a note (requires OAuth scope mcp:write)', inputSchema: { type: 'object', properties: { value: { type: 'string' } }, required: ['value'] } },
  { name: 'fail_tool', description: 'Always returns isError=true', inputSchema: { type: 'object', properties: {} } },
  { name: 'image_tool', description: 'Return a tiny base64 PNG image content', inputSchema: { type: 'object', properties: {} } }
];
const RESOURCES = [
  { uri: 'mock://remote/info', name: 'info', mimeType: 'text/plain', description: 'mock resource' },
  { uri: 'mock://remote/notes', name: 'notes', mimeType: 'text/plain', description: 'mock notes' }
];
const PROMPTS = [{ name: 'hello', description: 'hello prompt', arguments: [{ name: 'name', required: true }] }];
const PAGE_SIZE = 2;
const TINY_PNG = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFAAH/q842iQAAAABJRU5ErkJggg==';

function decodeCursor(c) {
  if (!c) return 0;
  try {
    const n = Number(Buffer.from(String(c), 'base64url').toString('utf8'));
    return Number.isInteger(n) && n >= 0 ? n : 0;
  } catch { return 0; }
}
const encodeCursor = (i) => b64url(String(i));

function toolResult(name, args, auth) {
  switch (name) {
    case 'echo':
      return { content: [{ type: 'text', text: `remote-echo:${args.text ?? ''}` }], structuredContent: { echo: args.text ?? '' }, isError: false };
    case 'whoami':
      return { content: [{ type: 'text', text: `remote-auth:${auth.kind}:${auth.kind === 'static' ? 'none' : (auth.scope || 'none')}` }], isError: false };
    case 'write_note':
      return { content: [{ type: 'text', text: `note:${args.value ?? ''}` }], structuredContent: { note: args.value ?? '' }, isError: false };
    case 'fail_tool':
      return { content: [{ type: 'text', text: 'expected failure' }], isError: true };
    case 'image_tool':
      return { content: [{ type: 'image', data: TINY_PNG, mimeType: 'image/png' }], isError: false };
    default:
      return null;
  }
}

// ---------------------------------------------------------------- MCP 分发
function rpcError(id, code, message, data) {
  const e = { code, message };
  if (data !== undefined) e.data = data;
  return { jsonrpc: '2.0', id: id ?? null, error: e };
}

async function dispatchMcp(req, res, body, auth, origin) {
  let msg;
  try { msg = JSON.parse(body); } catch { return sendJson(req, res, 400, rpcError(null, -32700, 'Parse error')); }
  const id = msg.id ?? null;
  const method = msg.method;
  const params = msg.params || {};
  res._mcpMethod = typeof method === 'string' ? method : 'invalid';

  if (id === null && typeof method === 'string' && method.startsWith('notifications/')) {
    log(`MCP NOTIFY method=${method} auth=${auth.kind}`);
    res.writeHead(202, { 'Content-Length': 0 }); res.end(); return;
  }

  const headerVer = req.headers['mcp-protocol-version'];
  const sidHeader = req.headers['mcp-session-id'];
  const session = sidHeader ? sessions.get(sidHeader) : null;

  if (method === 'initialize') {
    const pv = params.protocolVersion || PROTOCOL_DEFAULT;
    if (!SUPPORTED_PROTOCOLS.includes(pv)) {
      log(`MCP initialize REJECT protocolVersion=${pv} auth=${auth.kind}`);
      return sendJson(req, res, 400, rpcError(id, -32602, 'Unsupported protocol version', { supported: SUPPORTED_PROTOCOLS }));
    }
    const sid = NO_SESSION_PROTOCOLS.has(pv) ? null : `sess_${rand(8)}`;
    if (sid) sessions.set(sid, { protocolVersion: pv, clientInfo: params.clientInfo || {}, created: now() });
    log(`MCP initialize protocolVersion=${pv} session=${sid || 'none'} client=${(params.clientInfo && params.clientInfo.name) || '?'}`);
    return sendJson(req, res, 200, {
      jsonrpc: '2.0', id,
      result: {
        protocolVersion: pv,
        capabilities: { tools: { listChanged: true }, resources: {}, prompts: {} },
        serverInfo: { name: SERVER_NAME, version: VERSION }
      }
    }, sid ? { 'Mcp-Session-Id': sid } : {});
  }

  if (headerVer && !SUPPORTED_PROTOCOLS.includes(headerVer)) {
    log(`MCP REJECT bad Mcp-Protocol-Version=${headerVer}`);
    return sendJson(req, res, 400, rpcError(id, -32602, 'Unsupported protocol version', { supported: SUPPORTED_PROTOCOLS }));
  }
  const activePv = session ? session.protocolVersion : (headerVer || PROTOCOL_DEFAULT);
  if (headerVer && session && headerVer !== session.protocolVersion) {
    log(`MCP REJECT version mismatch header=${headerVer} session=${session.protocolVersion}`);
    return sendJson(req, res, 400, rpcError(id, -32602, 'Mcp-Protocol-Version mismatch'));
  }

  // 会话强校验（2026-07-28 取消 initialize 与 session）
  if (cfg.stateful && !NO_SESSION_PROTOCOLS.has(activePv)) {
    if (!sidHeader || !sessions.has(sidHeader)) {
      log(`MCP REJECT session missing/invalid sid=${sidHeader || 'none'} method=${method}`);
      return sendJson(req, res, 400, rpcError(id, -32001, 'Session not found'));
    }
  }

  switch (method) {
    case 'ping':
      return sendJson(req, res, 200, { jsonrpc: '2.0', id, result: {} });

    case 'tools/list': {
      const start = decodeCursor(params.cursor);
      const slice = TOOLS.slice(start, start + PAGE_SIZE);
      const next = start + PAGE_SIZE < TOOLS.length ? encodeCursor(start + PAGE_SIZE) : undefined;
      const result = { tools: slice };
      if (next) result.nextCursor = next;
      log(`MCP tools/list count=${slice.length} next=${next || 'none'} auth=${auth.kind}`);
      return sendJson(req, res, 200, { jsonrpc: '2.0', id, result });
    }

    case 'tools/call': {
      const name = params.name;
      res._toolName = name;
      if (name === 'write_note' && !hasScope(auth, 'mcp:write')) {
        log(`MCP 403 method=tools/call tool=${name} auth=${auth.kind} scope=${auth.scope || 'none'}`);
        return sendJson(req, res, 403, rpcError(id, -32003, 'Insufficient scope'),
          { 'WWW-Authenticate': wwwAuth403(origin) });
      }
      const r = toolResult(name, params.arguments || {}, auth);
      if (!r) return sendJson(req, res, 200, rpcError(id, -32602, `Unknown tool: ${name}`));
      log(`MCP tools/call tool=${name} isError=${r.isError} auth=${auth.kind}`);
      return sendJson(req, res, 200, { jsonrpc: '2.0', id, result: r });
    }

    case 'resources/list': {
      const start = decodeCursor(params.cursor);
      const slice = RESOURCES.slice(start, start + PAGE_SIZE);
      const next = start + PAGE_SIZE < RESOURCES.length ? encodeCursor(start + PAGE_SIZE) : undefined;
      const result = { resources: slice };
      if (next) result.nextCursor = next;
      log(`MCP resources/list count=${slice.length} next=${next || 'none'}`);
      return sendJson(req, res, 200, { jsonrpc: '2.0', id, result });
    }

    case 'resources/templates/list':
      log('MCP resources/templates/list count=1');
      return sendJson(req, res, 200, {
        jsonrpc: '2.0', id,
        result: { resourceTemplates: [{ uriTemplate: 'mock://remote/items/{id}', name: 'item', mimeType: 'text/plain' }] }
      });

    case 'resources/read': {
      const uri = String(params.uri || '');
      let text = null;
      if (uri === 'mock://remote/info') text = 'remote-resource';
      else if (uri === 'mock://remote/notes') text = 'remote-notes';
      else { const m = /^mock:\/\/remote\/items\/(.+)$/.exec(uri); if (m) text = `remote-item:${m[1]}`; }
      if (text === null) return sendJson(req, res, 200, rpcError(id, -32002, `Resource not found: ${uri}`));
      log(`MCP resources/read uri=${uri}`);
      return sendJson(req, res, 200, {
        jsonrpc: '2.0', id,
        result: { contents: [{ uri, mimeType: 'text/plain', text }] }
      });
    }

    case 'prompts/list':
      log('MCP prompts/list count=1');
      return sendJson(req, res, 200, { jsonrpc: '2.0', id, result: { prompts: PROMPTS } });

    case 'prompts/get': {
      const name = params.name;
      if (name !== 'hello') return sendJson(req, res, 200, rpcError(id, -32602, `Unknown prompt: ${name}`));
      const who = (params.arguments && params.arguments.name) || 'World';
      log(`MCP prompts/get name=${name}`);
      return sendJson(req, res, 200, {
        jsonrpc: '2.0', id,
        result: { description: 'hello prompt', messages: [{ role: 'user', content: { type: 'text', text: `Hello ${who}` } }] }
      });
    }

    default:
      log(`MCP REJECT method=${method}`);
      return sendJson(req, res, 200, rpcError(id, -32601, `Method not found: ${method}`));
  }
}

// ---------------------------------------------------------------- /mcp 入口
async function handleMcp(req, res, isTls) {
  const origin = originOf(req, isTls);

  if (req.method === 'GET') {
    const accept = String(req.headers['accept'] || '');
    if (!accept.includes('text/event-stream')) {
      log(`MCP GET 405 accept=${accept || 'none'}`);
      return sendJson(req, res, 405, rpcError(null, -32000, 'Method Not Allowed'), { Allow: 'POST, DELETE' });
    }
    const auth = authResult(req);
    if (!auth.ok) {
      res._authKind = 'none';
      log('MCP SSE 401');
      return sendJson(req, res, 401, rpcError(null, -32001, 'Unauthorized'), { 'WWW-Authenticate': wwwAuth401(origin) });
    }
    res._authKind = auth.kind;
    res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive' });
    res.write(': stream open\n\n');
    sseClients.add(res);
    log(`MCP SSE open auth=${auth.kind} clients=${sseClients.size}`);
    const hb = setInterval(() => { try { res.write(': ping\n\n'); } catch { /* ignore */ } }, 25000);
    const killer = setTimeout(() => {
      clearInterval(hb);
      try { res.end(); } catch { /* ignore */ }
      sseClients.delete(res);
    }, 3600000);
    req.on('close', () => { clearInterval(hb); clearTimeout(killer); sseClients.delete(res); log('MCP SSE close'); });
    return;
  }

  if (req.method === 'DELETE') {
    const sid = req.headers['mcp-session-id'];
    if (sid) sessions.delete(sid);
    log(`MCP DELETE session=${sid || 'none'}`);
    res.writeHead(204); res.end(); return;
  }

  if (req.method !== 'POST') {
    return sendJson(req, res, 405, rpcError(null, -32000, 'Method Not Allowed'), { Allow: 'POST, GET, DELETE' });
  }

  const ctype = String(req.headers['content-type'] || '').toLowerCase();
  if (!ctype.startsWith('application/json')) {
    log(`MCP 415 content-type=${ctype || 'none'}`);
    return sendJson(req, res, 415, rpcError(null, -32000, 'Unsupported Media Type'));
  }
  const accept = String(req.headers['accept'] || '');
  if (!accept.includes('application/json') && !accept.includes('text/event-stream') && !accept.includes('*/*')) {
    log(`MCP 406 accept=${accept || 'none'}`);
    return sendJson(req, res, 406, rpcError(null, -32000, 'Not Acceptable'));
  }

  const auth = authResult(req);
  res._authKind = auth.kind;
  if (!auth.ok) {
    log(`MCP 401 path=/mcp auth=${auth.kind}`);
    return sendJson(req, res, 401, rpcError(null, -32001, 'Unauthorized'), { 'WWW-Authenticate': wwwAuth401(origin) });
  }

  let body;
  try { body = await readBody(req); } catch { return sendJson(req, res, 413, rpcError(null, -32000, 'Payload too large')); }

  const wantSse = !accept.includes('application/json') && accept.includes('text/event-stream');
  if (!wantSse) return dispatchMcp(req, res, body, auth, origin);

  let payload;
  try {
    let raw = '';
    const sink = {
      writeHead() { return this; },
      setHeader() { return this; },
      end(chunk) { if (chunk) raw += chunk; return this; }
    };
    await dispatchMcp(req, sink, body, auth, origin);
    res._mcpMethod = sink._mcpMethod;
    res._toolName = sink._toolName;
    payload = raw;
  } catch (e) {
    payload = JSON.stringify(rpcError(null, -32603, String((e && e.message) || e)));
  }
  res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache' });
  res.end(`event: message\ndata: ${payload}\n\n`);
  log(`MCP SSE response auth=${auth.kind}`);
}

// ---------------------------------------------------------------- OAuth 路由
async function handleRegister(req, res) {
  let raw;
  try { raw = await readBody(req); } catch { return sendJson(req, res, 400, { error: 'invalid_request' }); }
  let doc;
  try { doc = JSON.parse(raw); } catch { return sendJson(req, res, 400, { error: 'invalid_client_metadata' }); }
  const cid = `mock-client-${rand(6)}`;
  const rec = {
    client_id: cid,
    client_secret: undefined,
    redirect_uris: Array.isArray(doc.redirect_uris) ? doc.redirect_uris : [],
    client_name: doc.client_name || 'pi-cpp',
    grant_types: doc.grant_types || ['authorization_code', 'refresh_token'],
    response_types: doc.response_types || ['code'],
    token_endpoint_auth_method: doc.token_endpoint_auth_method || 'none',
    application_type: doc.application_type || 'native',
    scope: doc.scope || cfg.defaultScope
  };
  clients.set(cid, rec);
  log(`REGISTER client_id=${cid} auth_method=${rec.token_endpoint_auth_method} redirect_uris=${rec.redirect_uris.join(',')}`);
  return sendJson(req, res, 201, {
    client_id: cid,
    client_secret: rec.client_secret,
    client_id_issued_at: Math.floor(now() / 1000),
    redirect_uris: rec.redirect_uris,
    token_endpoint_auth_method: rec.token_endpoint_auth_method,
    grant_types: rec.grant_types,
    response_types: rec.response_types,
    client_name: rec.client_name,
    scope: rec.scope
  });
}

const PAGE_CSS = `
  :root{--bg:#f6f7fb;--card:#ffffff;--ink:#1b1f2a;--muted:#5b6478;--line:#e3e7ef;--brand:#2f6df6}
  *{box-sizing:border-box}
  body{margin:0;background:linear-gradient(180deg,#eef2fb 0%,#f8f9fc 340px);color:var(--ink);
    font-family:'PingFang SC','HarmonyOS Sans SC','Microsoft YaHei',sans-serif;line-height:1.6}
  .wrap{max-width:760px;margin:0 auto;padding:28px 18px 56px}
  .hd{display:flex;align-items:baseline;gap:10px;flex-wrap:wrap;border-bottom:1px solid var(--line);padding-bottom:14px}
  .hd h1{font-size:22px;margin:0;letter-spacing:-.2px}
  .hd span{font-size:12px;color:var(--muted);font-family:'SF Mono',Menlo,Consolas,monospace}
  .card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:18px;margin-top:18px;
    box-shadow:0 1px 2px rgba(16,24,40,.04)}
  h2{font-size:16px;margin:0 0 12px}
  dl{display:grid;grid-template-columns:132px 1fr;gap:8px 14px;margin:0;font-size:15px}
  dt{color:var(--muted);font-size:13px}
  dd{margin:0;font-family:'SF Mono',Menlo,Consolas,monospace;font-size:13px;word-break:break-all}
  .acts{display:flex;gap:10px;flex-wrap:wrap;margin-top:16px}
  a.btn{display:inline-block;padding:10px 18px;border-radius:10px;text-decoration:none;font-size:15px;
    border:1px solid var(--brand);background:var(--brand);color:#fff;font-weight:600}
  a.btn.ghost{background:#fff;color:var(--brand)}
  a.btn.deny{border-color:#d9dee8;background:#fff;color:#8a1c1c}
  code{background:#f1f3f8;border:1px solid var(--line);border-radius:6px;padding:1px 6px;font-size:13px;
    font-family:'SF Mono',Menlo,Consolas,monospace}
  .ft{margin-top:22px;font-size:12px;color:var(--muted)}
`;

function layout(title, bodyHtml) {
  return `<!DOCTYPE html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>${title} · ${SERVER_NAME}</title><style>${PAGE_CSS}</style></head>
<body><div class="wrap">
<div class="hd"><h1>${title}</h1><span>${SERVER_NAME} v${VERSION}</span></div>
${bodyHtml}
<div class="ft">仅用于本地测试验证，不接入生产数据，不要求真实账号。</div>
</div></body></html>`;
}

function authorizeFail(req, res, q, desc, status = 400) {
  log(`AUTHORIZE FAIL desc=${desc} client=${q.client_id || '?'}`);
  return sendHtml(req, res, status, layout('授权失败', `<div class="card"><h2>请求无效</h2><dl>
<dt>原因</dt><dd>${desc}</dd><dt>client_id</dt><dd>${q.client_id || '-'}</dd>
<dt>redirect_uri</dt><dd>${q.redirect_uri || '-'}</dd></dl></div>`));
}

function validateAuthorizeQuery(q) {
  if (q.response_type !== 'code') return { desc: 'response_type 必须为 code' };
  const client = clients.get(q.client_id);
  if (!client) return { desc: '未知 client_id（请先 DCR 或重启服务）', client };
  if (!q.redirect_uri || !redirectUriAllowed(client, q.redirect_uri)) {
    return { desc: 'redirect_uri 不在白名单（loopback 任意端口需路径 /callback）', client };
  }
  if (q.code_challenge_method !== 'S256' || !q.code_challenge) return { desc: 'code_challenge_method 必须为 S256', client };
  return { ok: true, client, scope: q.scope || cfg.defaultScope };
}

function issueAuthorizeCode(q, origin) {
  const scope = q.scope || cfg.defaultScope;
  const code = `mock-code-${rand(12)}`;
  codes.set(code, {
    client_id: q.client_id, redirect_uri: q.redirect_uri, code_challenge: q.code_challenge,
    scope, resource: q.resource || `${origin}/mcp`, exp: now() + 5 * 60 * 1000, used: false
  });
  return { code, scope };
}

function handleAuthorize(req, res, url, origin) {
  const q = Object.fromEntries(url.searchParams.entries());
  const v = validateAuthorizeQuery(q);
  if (!v.ok) return authorizeFail(req, res, q, v.desc);

  const { code, scope } = issueAuthorizeCode(q, origin);
  log(`AUTHORIZE OK client=${q.client_id} scope=${scope} code=${code.slice(0, 18)}...`);

  if (cfg.autoApprove) {
    log('AUTHORIZE auto-approve 302');
    return redirect(res, `${q.redirect_uri}?code=${encodeURIComponent(code)}&state=${encodeURIComponent(q.state || '')}`);
  }

  const approveUrl = `${origin}/authorize/approve?${url.searchParams.toString()}`;
  const denyUrl = `${origin}/authorize/deny?${url.searchParams.toString()}`;
  return sendHtml(req, res, 200, layout('授权确认', `<div class="card">
<h2>模拟授权服务器请求授权</h2>
<dl>
<dt>client_id</dt><dd>${q.client_id}</dd>
<dt>redirect_uri</dt><dd>${q.redirect_uri}</dd>
<dt>scope</dt><dd>${scope}</dd>
<dt>code_challenge</dt><dd>${q.code_challenge}</dd>
<dt>resource</dt><dd>${q.resource || '-'}</dd>
</dl>
<div class="acts">
<a class="btn" href="${approveUrl}">Approve 授权</a>
<a class="btn deny" href="${denyUrl}">Deny 拒绝</a>
</div>
<p style="font-size:13px;color:var(--muted);margin:14px 0 0">
curl 取授权码：<code>curl -sI "${approveUrl}" | grep -i location</code></p>
</div>`));
}

function handleApprove(req, res, url, origin) {
  const q = Object.fromEntries(url.searchParams.entries());
  const v = validateAuthorizeQuery(q);
  if (!v.ok) return authorizeFail(req, res, q, v.desc);
  const { code } = issueAuthorizeCode(q, origin);
  log(`APPROVE 302 client=${q.client_id}`);
  return redirect(res, `${q.redirect_uri}?code=${encodeURIComponent(code)}&state=${encodeURIComponent(q.state || '')}`);
}

function handleDeny(req, res, url) {
  const q = Object.fromEntries(url.searchParams.entries());
  const client = clients.get(q.client_id);
  if (!client || !q.redirect_uri || !redirectUriAllowed(client, q.redirect_uri)) {
    return authorizeFail(req, res, q, 'redirect_uri 不在白名单');
  }
  log(`DENY 302 client=${q.client_id}`);
  return redirect(res, `${q.redirect_uri}?error=access_denied&state=${encodeURIComponent(q.state || '')}`);
}

function clientAuth(req, form) {
  const basic = /^Basic\s+(.+)$/i.exec(String(req.headers['authorization'] || ''));
  if (basic) {
    const [id, sec] = Buffer.from(basic[1], 'base64').toString('utf8').split(':');
    return { method: 'client_secret_basic', client_id: id, client_secret: sec };
  }
  if (form.client_secret) return { method: 'client_secret_post', client_id: form.client_id, client_secret: form.client_secret };
  return { method: 'none', client_id: form.client_id };
}
function checkClient(ca) {
  if (ca.client_id === PRE_CLIENT_ID) {
    if (ca.method === 'none') return { ok: false };
    return ca.client_secret === PRE_CLIENT_SECRET ? { ok: true, id: PRE_CLIENT_ID } : { ok: false };
  }
  const rec = clients.get(ca.client_id);
  if (!rec) return { ok: false };
  const m = rec.token_endpoint_auth_method || 'none';
  if (ca.method === 'none') return m === 'none' ? { ok: true, id: rec.client_id } : { ok: false };
  if (m === 'none') return { ok: false };
  return ca.client_secret === rec.client_secret ? { ok: true, id: rec.client_id } : { ok: false };
}

async function handleToken(req, res) {
  let raw;
  try { raw = await readBody(req); } catch { return sendJson(req, res, 400, { error: 'invalid_request' }); }
  const f = parseForm(raw);
  const ca = clientAuth(req, f);
  const ck = checkClient(ca);
  if (!ck.ok) {
    log(`TOKEN 401 grant=${f.grant_type} auth_method=${ca.method} client=${ca.client_id || '?'}`);
    return sendJson(req, res, 401, { error: 'invalid_client' });
  }

  if (f.grant_type === 'authorization_code') {
    const rec = codes.get(f.code);
    if (!rec || rec.used || rec.exp <= now()) {
      log('TOKEN 400 invalid_grant code=expired/used');
      return sendJson(req, res, 400, { error: 'invalid_grant', error_description: 'code invalid or expired' });
    }
    if (rec.client_id !== ck.id) return sendJson(req, res, 400, { error: 'invalid_grant', error_description: 'client mismatch' });
    if (rec.redirect_uri !== f.redirect_uri) return sendJson(req, res, 400, { error: 'invalid_grant', error_description: 'redirect_uri mismatch' });
    if (!f.code_verifier || s256(f.code_verifier) !== rec.code_challenge) {
      log('TOKEN 400 invalid_grant pkce=FAIL');
      return sendJson(req, res, 400, { error: 'invalid_grant', error_description: 'PKCE verification failed' });
    }
    rec.used = true;
    const scope = rec.scope || cfg.defaultScope;
    const at = `mock-access-${rand(16)}`;
    const rt = `mock-refresh-${rand(16)}`;
    tokens.set(at, { client_id: ck.id, scope, exp: now() + 3600 * 1000 });
    refreshTokens.set(rt, { client_id: ck.id, scope, exp: now() + 30 * 24 * 3600 * 1000, used: false });
    lastAccessToken = at; issuedCount++;
    log(`TOKEN OK grant=authorization_code client=${ck.id} scope=${scope} access=${at.slice(0, 18)}...`);
    return sendJson(req, res, 200, { access_token: at, token_type: 'Bearer', expires_in: 3600, refresh_token: rt, scope });
  }

  if (f.grant_type === 'refresh_token') {
    const rec = refreshTokens.get(f.refresh_token);
    if (!rec || rec.used || rec.exp <= now()) {
      log('TOKEN 400 invalid_grant refresh=invalid');
      return sendJson(req, res, 400, { error: 'invalid_grant', error_description: 'refresh token invalid' });
    }
    if (rec.client_id !== ck.id) return sendJson(req, res, 400, { error: 'invalid_grant', error_description: 'client mismatch' });
    rec.used = true;
    const scope = f.scope || rec.scope;
    const at = `mock-access-${rand(16)}`;
    const rt = `mock-refresh-${rand(16)}`;
    tokens.set(at, { client_id: ck.id, scope, exp: now() + 3600 * 1000 });
    refreshTokens.set(rt, { client_id: ck.id, scope, exp: now() + 30 * 24 * 3600 * 1000, used: false });
    lastAccessToken = at; issuedCount++;
    log(`TOKEN OK grant=refresh_token client=${ck.id} scope=${scope} rotated=true`);
    return sendJson(req, res, 200, { access_token: at, token_type: 'Bearer', expires_in: 3600, refresh_token: rt, scope });
  }

  log(`TOKEN 400 unsupported_grant_type=${f.grant_type}`);
  return sendJson(req, res, 400, { error: 'unsupported_grant_type' });
}

function stateSummary(origin) {
  const last = lastAccessToken ? tokens.get(lastAccessToken) : null;
  return {
    origin,
    auto_approve: cfg.autoApprove,
    stateful: cfg.stateful,
    default_scope: cfg.defaultScope,
    static_token: STATIC_TOKEN,
    pre_registered_client: { client_id: PRE_CLIENT_ID, client_secret: PRE_CLIENT_SECRET },
    clients: [...clients.values()].map((c) => ({
      client_id: c.client_id, redirect_uris: c.redirect_uris,
      token_endpoint_auth_method: c.token_endpoint_auth_method
    })),
    registered_clients: [...clients.keys()].filter((id) => id !== PRE_CLIENT_ID).length,
    issued_tokens: issuedCount,
    active_access_tokens: tokens.size,
    active_refresh_tokens: refreshTokens.size,
    active_sessions: sessions.size,
    last_token: last ? {
      client_id: last.client_id, scope: last.scope,
      expires_in: Math.max(0, Math.round((last.exp - now()) / 1000))
    } : null,
    sse_clients: sseClients.size
  };
}

// ---------------------------------------------------------------- 测试控制面
async function handleTest(req, res, url, origin) {
  const p = url.pathname;
  if (p === '/_test/state' && req.method === 'GET') {
    const s = stateSummary(origin);
    if (String(req.headers['accept'] || '').includes('text/html')) {
      const rows = Object.entries(s)
        .map(([k, v]) => `<dt>${k}</dt><dd>${typeof v === 'object' ? JSON.stringify(v) : String(v)}</dd>`)
        .join('');
      return sendHtml(req, res, 200, layout('运行状态', `<div class="card"><h2>当前状态</h2><dl>${rows}</dl>
<div class="acts"><a class="btn ghost" href="/">返回首页</a></div></div>`));
    }
    return sendJson(req, res, 200, s);
  }
  if (req.method !== 'POST') return sendJson(req, res, 405, { error: 'method_not_allowed' });

  if (p === '/_test/revoke_access') {
    const revoked = lastAccessToken ? tokens.delete(lastAccessToken) : false;
    log(`TEST revoke_access revoked=${revoked}`);
    return sendJson(req, res, 200, { ok: true, revoked });
  }
  if (p === '/_test/revoke_all') { resetAll('revoke_all'); return sendJson(req, res, 200, { ok: true }); }
  if (p === '/_test/reset') { resetAll('reset'); return sendJson(req, res, 200, { ok: true }); }
  if (p === '/_test/notify_tools_changed') {
    const n = { jsonrpc: '2.0', method: 'notifications/tools/list_changed' };
    let sent = 0;
    for (const c of sseClients) {
      try { c.write(`event: message\ndata: ${JSON.stringify(n)}\n\n`); sent++; } catch { /* ignore */ }
    }
    log(`TEST notify_tools_changed sse_clients=${sent}`);
    return sendJson(req, res, 200, { ok: true, notified: sent });
  }
  return sendJson(req, res, 404, { error: 'not_found' });
}

// ---------------------------------------------------------------- 首页
function handleHome(req, res, origin) {
  const s = stateSummary(origin);
  const rows = Object.entries(s)
    .map(([k, v]) => `<dt>${k}</dt><dd>${typeof v === 'object' ? JSON.stringify(v) : String(v)}</dd>`)
    .join('');
  return sendHtml(req, res, 200, layout('模拟远程 MCP 控制台', `<div class="card">
<h2>端点</h2><dl>
<dt>MCP 入口</dt><dd>${origin}/mcp</dd>
<dt>Protected Resource</dt><dd>${origin}/.well-known/oauth-protected-resource/mcp</dd>
<dt>Auth Server</dt><dd>${origin}/.well-known/oauth-authorization-server</dd>
<dt>authorize / token</dt><dd>${origin}/authorize · ${origin}/token</dd>
<dt>DCR</dt><dd>${origin}/register</dd>
<dt>静态 Bearer</dt><dd>${STATIC_TOKEN}</dd>
</dl></div>
<div class="card"><h2>运行状态</h2><dl>${rows}</dl>
<div class="acts"><a class="btn ghost" href="/_test/state">刷新状态</a></div>
<p style="font-size:13px;color:var(--muted);margin:14px 0 0">
重置：<code>curl -X POST ${origin}/_test/revoke_all</code> ·
撤销 access：<code>curl -X POST ${origin}/_test/revoke_access</code></p>
</div>`));
}

// ---------------------------------------------------------------- 主路由
async function route(req, res, isTls) {
  const origin = originOf(req, isTls);
  const url = new URL(req.url, origin);
  const p = url.pathname;
  const t0 = now();
  const trace = crypto.randomBytes(3).toString('hex');
  res.on('finish', () => {
    const authKind = res._authKind || 'none';
    const mcpInfo = res._mcpMethod
      ? ` mcp=${res._mcpMethod}${res._toolName ? ` tool=${res._toolName}` : ''}`
      : '';
    log(`REQ trace=${trace} ${req.method} ${p} auth=${bearerOf(req) ? 'bearer' : 'none'} authKind=${authKind} status=${res.statusCode}${mcpInfo} ${now() - t0}ms`);
  });

  try {
    if (p === '/healthz' && req.method === 'GET') return sendText(req, res, 200, 'ok');
    if (p === '/' && req.method === 'GET') return handleHome(req, res, origin);

    if (p === '/.well-known/oauth-protected-resource/mcp' || p === '/.well-known/oauth-protected-resource') {
      return sendJson(req, res, 200, protectedResourceMeta(origin));
    }
    if (p === '/.well-known/oauth-authorization-server' || p === '/.well-known/openid-configuration') {
      return sendJson(req, res, 200, authServerMeta(origin));
    }
    if (p === '/register' && req.method === 'POST') return handleRegister(req, res);
    if (p === '/authorize' && req.method === 'GET') return handleAuthorize(req, res, url, origin);
    if (p === '/authorize/approve' && req.method === 'GET') return handleApprove(req, res, url, origin);
    if (p === '/authorize/deny' && req.method === 'GET') return handleDeny(req, res, url);
    if (p === '/token' && req.method === 'POST') return handleToken(req, res);
    if (p === '/mcp') return handleMcp(req, res, isTls);
    if (p.startsWith('/_test/')) return handleTest(req, res, url, origin);

    return sendJson(req, res, 404, { error: 'not_found', path: p });
  } catch (e) {
    log(`ERROR trace=${trace} ${p} ${(e && e.stack) || e}`);
    if (!res.headersSent) sendJson(req, res, 500, { error: 'internal_error' });
    else try { res.end(); } catch { /* ignore */ }
  }
}

  // ---------------------------------------------------------------- 纯内存调用入口（测试用）
  async function handle(method, pathname, headers = {}, body = '') {
    const h = {};
    for (const [k, v] of Object.entries(headers || {})) h[k.toLowerCase()] = v;
    if (!h.host) h.host = options.host || '127.0.0.1:18080';
    const req = Readable.from(body == null || body === '' ? [] : [Buffer.from(String(body))]);
    req.method = method;
    req.url = pathname;
    req.headers = h;
    req.socket = { remoteAddress: '127.0.0.1' };

    const outHeaders = {};
    const chunks = [];
    const finishCbs = [];
    let ended = false;
    const res = {
      statusCode: 200,
      headersSent: false,
      writeHead(code, hdrs = {}) {
        this.statusCode = code;
        this.headersSent = true;
        for (const [k, v] of Object.entries(hdrs)) outHeaders[k.toLowerCase()] = v;
        return this;
      },
      setHeader(k, v) { outHeaders[k.toLowerCase()] = v; },
      getHeader(k) { return outHeaders[k.toLowerCase()]; },
      write(chunk) {
        if (chunk != null) chunks.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(String(chunk)));
        return true;
      },
      end(chunk) {
        if (chunk != null) this.write(chunk);
        if (!this.headersSent) this.headersSent = true;
        if (!ended) {
          ended = true;
          for (const cb of finishCbs) { try { cb(); } catch { /* ignore */ } }
        }
        return this;
      },
      on(ev, cb) {
        if (ev === 'finish') { if (ended) cb(); else finishCbs.push(cb); }
        return this;
      },
      once(ev, cb) { return this.on(ev, cb); }
    };

    await route(req, res, false);
    return {
      status: res.statusCode,
      headers: outHeaders,
      body: Buffer.concat(chunks).toString('utf8')
    };
  }

  return {
    handle,
    route,
    log,
    ensureCert,
    cfg,
    store: { clients, codes, tokens, refreshTokens, sessions, sseClients },
    reset: (reason = 'manual') => resetAll(reason),
    stateSummary: (origin = 'http://127.0.0.1:18080') => stateSummary(origin),
  };
}

// ---------------------------------------------------------------- 端口探测与启动
function listen(server, port) {
  return new Promise((resolve, reject) => {
    const onError = (e) => { server.removeListener('listening', onListening); reject(e); };
    const onListening = () => { server.removeListener('error', onError); resolve(server.address().port); };
    server.once('error', onError);
    server.once('listening', onListening);
    server.listen(port, '127.0.0.1');
  });
}
async function findPort(server, start) {
  let p = start;
  while (p <= start + 30) {
    try { return await listen(server, p); }
    catch (e) {
      if (e.code === 'EADDRINUSE') { log(`PORT ${p} 被占用，尝试 ${p + 1}`); p++; continue; }
      throw e;
    }
  }
  throw new Error('无可用端口（已尝试 31 个）');
}

function banner(httpPort, httpsPort, certInfo, cfg, logFile, stateDir) {
  const lines = [
    '',
    '============================================================',
    ` ${SERVER_NAME} v${VERSION}  已启动（Node ${process.version}）`,
    '------------------------------------------------------------',
    ` HTTP  地址: http://127.0.0.1:${httpPort}    监听端口: ${httpPort}`,
    ` HTTPS 地址: https://127.0.0.1:${httpsPort}   监听端口: ${httpsPort}` + (certInfo ? '  (自签证书)' : '  (未启用)'),
    ` MCP 入口: http://127.0.0.1:${httpPort}/mcp  |  https://127.0.0.1:${httpsPort}/mcp`,
    ` 控制台:   http://127.0.0.1:${httpPort}/`,
    ` 日志文件: ${logFile}`,
    ` 端口文件: ${path.join(stateDir, 'http_port.txt')} (HTTP) / ${path.join(stateDir, 'http_ports.txt')} (HTTP,HTTPS)`,
    ` auto-approve=${cfg.autoApprove}  stateful=${cfg.stateful}  default-scope=${cfg.defaultScope}`,
    '============================================================',
    ''
  ];
  console.log(lines.join('\n'));
  try { fs.appendFileSync(logFile, lines.join('\n') + '\n'); } catch { /* ignore */ }
}

async function main() {
  const CFG = parseArgs(process.argv.slice(2));
  const LOG_DIR = path.resolve(process.cwd(), CFG.logDir);
  const LOG_FILE = path.join(LOG_DIR, 'mock-remote-mcp.log');
  const CERT_DIR = path.resolve(ROOT, CFG.certDir);
  const STATE_DIR = path.resolve(CFG.stateDir || ROOT);
  fs.mkdirSync(LOG_DIR, { recursive: true });
  fs.mkdirSync(STATE_DIR, { recursive: true });

  const app = createApp({
    autoApprove: CFG.autoApprove,
    stateful: CFG.stateful,
    defaultScope: CFG.defaultScope,
    logSink: (line) => {
      console.log(line);
      try { fs.appendFileSync(LOG_FILE, line + '\n'); } catch { /* ignore */ }
    }
  });
  const { log, route } = app;
  log(`BOOT ${SERVER_NAME} v${VERSION} node=${process.version} cwd=${process.cwd()}`);
  app.reset('boot');

  const httpServer = http.createServer((req, res) => {
    route(req, res, false).catch(() => { try { res.end(); } catch { /* ignore */ } });
  });
  const httpPort = await findPort(httpServer, CFG.port);

  let httpsPort = null;
  let certInfo = null;
  if (CFG.tls) {
    certInfo = app.ensureCert(CERT_DIR);
    if (certInfo) {
      const httpsServer = https.createServer(
        { key: fs.readFileSync(certInfo.key), cert: fs.readFileSync(certInfo.crt) },
        (req, res) => { route(req, res, true).catch(() => { try { res.end(); } catch { /* ignore */ } }); }
      );
      httpsPort = await findPort(httpsServer, httpPort + 1);
    }
  }

  fs.writeFileSync(path.join(STATE_DIR, 'http_port.txt'), `${httpPort}\n`);
  fs.writeFileSync(path.join(STATE_DIR, 'http_ports.txt'), httpsPort ? `${httpPort},${httpsPort}\n` : `${httpPort}\n`);

  banner(httpPort, httpsPort, certInfo, CFG, LOG_FILE, STATE_DIR);
  if (certInfo) {
    try {
      const fp = crypto.createHash('sha256').update(fs.readFileSync(certInfo.crt)).digest('hex')
        .match(/.{1,2}/g).join(':');
      log(`TLS FINGERPRINT sha256=${fp}`);
    } catch { /* ignore */ }
  }

  const shutdown = (sig) => {
    log(`SHUTDOWN signal=${sig}`);
    for (const c of app.store.sseClients) { try { c.end(); } catch { /* ignore */ } }
    httpServer.close(() => process.exit(0));
    setTimeout(() => process.exit(0), 800);
  };
  process.on('SIGINT', () => shutdown('SIGINT'));
  process.on('SIGTERM', () => shutdown('SIGTERM'));
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) main().catch((e) => { console.error('FATAL', e); process.exit(1); });
