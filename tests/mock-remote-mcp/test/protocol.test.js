// test/protocol.test.js —— mock-remote-mcp 协议自检（node:test，零依赖）
// 运行：node --test test/            （Node >= 24）
//
// 依赖契约（src/server.js 导出 createApp 工厂）：
//   import { createApp } from '../src/server.js'
//   const app = createApp({ autoApprove, stateful, defaultScope, logDir })
//   const res = await app.handle(method, path, headers, bodyString)
//   res = { status:number, headers:object, body:string }
// 该契约是纯内存注入，不监听端口、不写日志文件，因此测试可并行且不留残留。

import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { createApp } from '../src/server.js';

const ORIGIN = 'http://127.0.0.1:18080';
const RESOURCE = `${ORIGIN}/mcp`;
const JSON_ACCEPT = 'application/json, text/event-stream';

const mkApp = (opts = {}) =>
  createApp({ autoApprove: false, stateful: true, defaultScope: 'mcp:read', logSink: () => {}, ...opts });

const s256 = (v) => createHash('sha256').update(v).digest('base64url');

// 统一 JSON-RPC 调用
async function rpc(app, { token, session, body, headers = {} } = {}) {
  const h = {
    'content-type': 'application/json',
    accept: JSON_ACCEPT,
    ...headers,
  };
  if (token) h.authorization = `Bearer ${token}`;
  if (session) h['mcp-session-id'] = session;
  const res = await app.handle('POST', '/mcp', h, JSON.stringify(body));
  let json = null;
  try { json = JSON.parse(res.body); } catch { /* 非 JSON 响应 */ }
  return { ...res, json };
}

// 完整 OAuth 授权码 + PKCE 链路，返回 token 响应
async function login(app, { scope = 'mcp:read', authMethod = 'none' } = {}) {
  const verifier = 'v'.repeat(43);
  const challenge = s256(verifier);
  const redirectUri = 'http://127.0.0.1:54321/callback';

  const reg = await app.handle(
    'POST', '/register',
    { 'content-type': 'application/json' },
    JSON.stringify({
      redirect_uris: [redirectUri],
      client_name: 'pi-cpp-test',
      grant_types: ['authorization_code', 'refresh_token'],
      response_types: ['code'],
      token_endpoint_auth_method: authMethod,
      application_type: 'native',
      scope,
    }),
  );
  assert.equal(reg.status, 201, 'DCR 必须返回 201');
  const client = JSON.parse(reg.body);

  const q = new URLSearchParams({
    response_type: 'code',
    client_id: client.client_id,
    redirect_uri: redirectUri,
    state: 'st-1',
    code_challenge: challenge,
    code_challenge_method: 'S256',
    scope,
    resource: RESOURCE,
  });
  const ap = await app.handle('GET', `/authorize?${q}`, { accept: 'text/html' }, null);
  assert.equal(ap.status, 200, 'AUTO_APPROVE=0 时必须返回 Approve 页');
  assert.match(ap.body, /Approve/i, 'Approve 页必须含 Approve 按钮');

  const ap2 = await app.handle('GET', `/authorize/approve?${q}`, { accept: 'text/html' }, null);
  assert.equal(ap2.status, 302, 'approve 必须 302');
  const loc = new URL(ap2.headers.location);
  const code = loc.searchParams.get('code');
  assert.ok(code, '回调必须带 code');
  assert.equal(loc.searchParams.get('state'), 'st-1', 'state 必须原样回显');
  assert.equal(loc.pathname, '/callback', 'loopback 回调路径必须是 /callback');

  const tok = await app.handle(
    'POST', '/token',
    { 'content-type': 'application/x-www-form-urlencoded' },
    new URLSearchParams({
      grant_type: 'authorization_code',
      code,
      redirect_uri: redirectUri,
      code_verifier: verifier,
      client_id: client.client_id,
    }).toString(),
  );
  assert.equal(tok.status, 200, 'token 交换必须 200');
  return { client, token: JSON.parse(tok.body), redirectUri, verifier };
}

test('1. 无认证 /mcp 返回 401 且带 resource_metadata', async () => {
  const app = mkApp();
  const res = await rpc(app, { body: { jsonrpc: '2.0', id: 1, method: 'ping' } });
  assert.equal(res.status, 401);
  const www = res.headers['www-authenticate'] || '';
  assert.match(www, /Bearer/);
  assert.match(www, /resource_metadata="http:\/\/127\.0\.0\.1:18080\/\.well-known\/oauth-protected-resource\/mcp"/);
  assert.match(www, /scope="mcp:read"/);
});

test('2. 错误 token 同样 401', async () => {
  const app = mkApp();
  const res = await rpc(app, { token: 'bogus', body: { jsonrpc: '2.0', id: 1, method: 'ping' } });
  assert.equal(res.status, 401);
});

test('3. Protected Resource Metadata 双路径一致', async () => {
  const app = mkApp();
  for (const p of ['/.well-known/oauth-protected-resource/mcp', '/.well-known/oauth-protected-resource']) {
    const res = await app.handle('GET', p, { accept: 'application/json' }, null);
    assert.equal(res.status, 200, p);
    const j = JSON.parse(res.body);
    assert.equal(j.resource, RESOURCE, 'resource 必须与 MCP URL 完全一致');
    assert.deepEqual(j.authorization_servers, [ORIGIN]);
    assert.deepEqual(j.scopes_supported, ['mcp:read', 'mcp:write']);
  }
});

test('4. AS metadata / OIDC 双路径，issuer 同 origin', async () => {
  const app = mkApp();
  for (const p of ['/.well-known/oauth-authorization-server', '/.well-known/openid-configuration']) {
    const res = await app.handle('GET', p, { accept: 'application/json' }, null);
    assert.equal(res.status, 200, p);
    const j = JSON.parse(res.body);
    assert.equal(j.issuer, ORIGIN);
    assert.equal(j.authorization_endpoint, `${ORIGIN}/authorize`);
    assert.equal(j.token_endpoint, `${ORIGIN}/token`);
    assert.equal(j.registration_endpoint, `${ORIGIN}/register`);
    assert.deepEqual(j.code_challenge_methods_supported, ['S256']);
    assert.equal(j.client_id_metadata_document_supported, false, '首轮不做 CIMD');
    assert.ok(j.token_endpoint_auth_methods_supported.includes('none'));
  }
});

test('5. DCR 返回 201 + client_id + 原样回显 redirect_uris', async () => {
  const app = mkApp();
  const ru = 'http://127.0.0.1:9999/callback';
  const res = await app.handle(
    'POST', '/register',
    { 'content-type': 'application/json' },
    JSON.stringify({ redirect_uris: [ru], token_endpoint_auth_method: 'none', scope: 'mcp:read' }),
  );
  assert.equal(res.status, 201);
  const j = JSON.parse(res.body);
  assert.match(j.client_id, /^mock-client-/);
  assert.deepEqual(j.redirect_uris, [ru]);
  assert.equal(j.token_endpoint_auth_method, 'none');
});

test('6. 预注册客户端 + 静态 Bearer 直通', async () => {
  const app = mkApp();
  const st = await rpc(app, { token: 'static-test-token', headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'whoami', arguments: {} } } });
  assert.equal(st.status, 200);
  const txt = st.json.result.content[0].text;
  assert.equal(txt, 'remote-auth:static:none');
});

test('7. initialize 返回协议版本与 Mcp-Session-Id', async () => {
  const app = mkApp();
  const res = await rpc(app, {
    token: 'static-test-token',
    body: { jsonrpc: '2.0', id: 1, method: 'initialize', params: { protocolVersion: '2025-11-25', capabilities: {}, clientInfo: { name: 'pi-cpp', version: 'test' } } },
  });
  assert.equal(res.status, 200);
  assert.equal(res.json.result.protocolVersion, '2025-11-25');
  assert.equal(res.json.result.serverInfo.name, 'mock-remote-mcp');
  assert.equal(res.json.result.capabilities.tools.listChanged, true);
  assert.ok(res.headers['mcp-session-id'], 'initialize 必须下发 Mcp-Session-Id');
});

test('8. 不支持的 protocolVersion → 400 + -32602', async () => {
  const app = mkApp();
  const res = await rpc(app, {
    token: 'static-test-token',
    body: { jsonrpc: '2.0', id: 1, method: 'initialize', params: { protocolVersion: '1999-01-01', capabilities: {} } },
  });
  assert.equal(res.status, 400);
  assert.equal(res.json.error.code, -32602);
  assert.match(res.json.error.message, /Unsupported protocol version/);
});

test('9. 2026-07-28 免 initialize、免 session 直接 tools/list', async () => {
  const app = mkApp();
  const res = await rpc(app, {
    token: 'static-test-token',
    headers: { 'mcp-protocol-version': '2026-07-28' },
    body: { jsonrpc: '2.0', id: 1, method: 'tools/list' },
  });
  assert.equal(res.status, 200, '2026-07-28 无 session 也应放行');
  assert.ok(Array.isArray(res.json.result.tools));
});

test('10. 会话强校验：缺失/未知 session → 400 + -32001', async () => {
  const app = mkApp();
  const init = await rpc(app, {
    token: 'static-test-token',
    body: { jsonrpc: '2.0', id: 1, method: 'initialize', params: { protocolVersion: '2025-11-25', capabilities: {} } },
  });
  const sid = init.headers['mcp-session-id'];
  const bad = await rpc(app, { token: 'static-test-token', session: 'nope', body: { jsonrpc: '2.0', id: 2, method: 'ping' } });
  assert.equal(bad.status, 400);
  assert.equal(bad.json.error.code, -32001);
  const ok = await rpc(app, { token: 'static-test-token', session: sid, body: { jsonrpc: '2.0', id: 3, method: 'ping' } });
  assert.equal(ok.status, 200);
  assert.deepEqual(ok.json.result, {});
});

test('11. Accept 协商：406 与 415 的先后顺序正确', async () => {
  const app = mkApp();
  const badAccept = await app.handle('POST', '/mcp',
    { 'content-type': 'application/json', accept: 'text/plain', authorization: 'Bearer static-test-token' },
    JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'ping' }));
  assert.equal(badAccept.status, 406, 'Accept 不含 json/event-stream 必须 406');

  const badCt = await app.handle('POST', '/mcp',
    { 'content-type': 'text/plain', accept: JSON_ACCEPT, authorization: 'Bearer static-test-token' },
    '{}');
  assert.equal(badCt.status, 415, 'Content-Type 非 json 必须 415');
});

test('12. SSE 响应模式：仅 text/event-stream 时走 event: message', async () => {
  const app = mkApp();
  const res = await app.handle('POST', '/mcp',
    { 'content-type': 'application/json', accept: 'text/event-stream', authorization: 'Bearer static-test-token', 'mcp-protocol-version': '2026-07-28' },
    JSON.stringify({ jsonrpc: '2.0', id: 1, method: 'ping' }));
  assert.equal(res.status, 200);
  assert.match(res.headers['content-type'], /text\/event-stream/);
  assert.match(res.body, /^event: message\ndata: /);
});

test('13. tools/list 分页 cursor 可翻完，且含 5 个必需工具', async () => {
  const app = mkApp();
  const names = [];
  let cursor;
  do {
    const res = await rpc(app, {
      token: 'static-test-token',
      headers: { 'mcp-protocol-version': '2026-07-28' },
      body: { jsonrpc: '2.0', id: 1, method: 'tools/list', params: cursor ? { cursor } : {} },
    });
    assert.equal(res.status, 200);
    names.push(...res.json.result.tools.map((t) => t.name));
    cursor = res.json.result.nextCursor;
  } while (cursor);
  for (const n of ['echo', 'whoami', 'write_note', 'fail_tool', 'image_tool']) {
    assert.ok(names.includes(n), `缺少工具 ${n}`);
  }
});

test('14. tools/call：echo 成功、fail_tool isError、image_tool 二进制', async () => {
  const app = mkApp();
  const echo = await rpc(app, { token: 'static-test-token', headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'echo', arguments: { text: 'hi' } } } });
  assert.equal(echo.json.result.content[0].text, 'remote-echo:hi');
  assert.equal(echo.json.result.isError, false);
  assert.deepEqual(echo.json.result.structuredContent, { echo: 'hi' });

  const fail = await rpc(app, { token: 'static-test-token', headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 2, method: 'tools/call', params: { name: 'fail_tool', arguments: {} } } });
  assert.equal(fail.json.result.isError, true);
  assert.match(fail.json.result.content[0].text, /expected failure/);

  const img = await rpc(app, { token: 'static-test-token', headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 3, method: 'tools/call', params: { name: 'image_tool', arguments: {} } } });
  const kinds = img.json.result.content.map((c) => c.type);
  assert.ok(kinds.includes('image') || kinds.includes('resource_link'), 'image_tool 必须返回 image 或 resource_link');
});

test('15. resources 与 prompts 发现/读取', async () => {
  const app = mkApp();
  const t = 'static-test-token';
  const headers = { 'mcp-protocol-version': '2026-07-28' };
  const r = await rpc(app, { token: t, headers, body: { jsonrpc: '2.0', id: 1, method: 'resources/read', params: { uri: 'mock://remote/info' } } });
  assert.equal(r.json.result.contents[0].text, 'remote-resource');
  const it = await rpc(app, { token: t, headers, body: { jsonrpc: '2.0', id: 2, method: 'resources/read', params: { uri: 'mock://remote/items/123' } } });
  assert.equal(it.json.result.contents[0].text, 'remote-item:123');
  const tp = await rpc(app, { token: t, headers, body: { jsonrpc: '2.0', id: 3, method: 'resources/templates/list' } });
  assert.ok(tp.json.result.resourceTemplates.length >= 1);
  const p = await rpc(app, { token: t, headers, body: { jsonrpc: '2.0', id: 4, method: 'prompts/get', params: { name: 'hello', arguments: { name: 'Alice' } } } });
  assert.equal(p.json.result.messages[0].content.text, 'Hello Alice');
});

test('16. 默认只授 mcp:read → write_note 403 insufficient_scope', async () => {
  const app = mkApp();
  const { token } = await login(app, { scope: 'mcp:read' });
  const res = await rpc(app, { token: token.access_token, headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'write_note', arguments: { value: 'x' } } } });
  assert.equal(res.status, 403, '缺 mcp:write 必须 403');
  const www = res.headers['www-authenticate'] || '';
  assert.match(www, /error="insufficient_scope"/, '错误名必须是下划线 insufficient_scope');
  assert.match(www, /scope="mcp:write"/);
});

test('17. 二次登录合并 mcp:write 后 write_note 成功', async () => {
  const app = mkApp();
  const { token } = await login(app, { scope: 'mcp:read mcp:write' });
  assert.match(token.scope, /mcp:write/);
  const res = await rpc(app, { token: token.access_token, headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'write_note', arguments: { value: 'ok' } } } });
  assert.equal(res.status, 200);
  assert.equal(res.json.result.content[0].text, 'note:ok');
});

test('18. refresh_token 轮换：旧 refresh 失效、新 access 可用', async () => {
  const app = mkApp();
  const { token } = await login(app);
  const r1 = await app.handle('POST', '/token',
    { 'content-type': 'application/x-www-form-urlencoded' },
    new URLSearchParams({ grant_type: 'refresh_token', refresh_token: token.refresh_token, client_id: 'mock-preclient' }).toString(),
  );
  // 上一步故意用错误 client_id 且无 secret，认证必须失败
  assert.equal(r1.status, 401, '错误 client 必须 401 invalid_client');

  const clientId = JSON.parse((await app.handle('GET', '/_test/state', { accept: 'application/json' }, null)).body)
    .clients.find((c) => c.client_id !== 'mock-preclient').client_id;
  const r2 = await app.handle('POST', '/token',
    { 'content-type': 'application/x-www-form-urlencoded' },
    new URLSearchParams({ grant_type: 'refresh_token', refresh_token: token.refresh_token, client_id: clientId }).toString(),
  );
  assert.equal(r2.status, 200);
  const n1 = JSON.parse(r2.body);
  assert.notEqual(n1.access_token, token.access_token, 'access 必须轮换');

  const r3 = await app.handle('POST', '/token',
    { 'content-type': 'application/x-www-form-urlencoded' },
    new URLSearchParams({ grant_type: 'refresh_token', refresh_token: token.refresh_token, client_id: clientId }).toString(),
  );
  assert.equal(r3.status, 400, '旧 refresh_token 必须失效');
});

test('19. PKCE 校验：verifier 不匹配 → invalid_grant', async () => {
  const app = mkApp();
  const verifier = 'v'.repeat(43);
  const redirectUri = 'http://127.0.0.1:54321/callback';
  const reg = JSON.parse((await app.handle('POST', '/register',
    { 'content-type': 'application/json' },
    JSON.stringify({ redirect_uris: [redirectUri], token_endpoint_auth_method: 'none' }))).body);
  const q = new URLSearchParams({
    response_type: 'code', client_id: reg.client_id, redirect_uri: redirectUri,
    state: 's', code_challenge: s256(verifier), code_challenge_method: 'S256', scope: 'mcp:read',
  });
  const code = new URL((await app.handle('GET', `/authorize/approve?${q}`, {}, null)).headers.location).searchParams.get('code');
  const bad = await app.handle('POST', '/token',
    { 'content-type': 'application/x-www-form-urlencoded' },
    new URLSearchParams({ grant_type: 'authorization_code', code, redirect_uri: redirectUri, code_verifier: 'w'.repeat(43), client_id: reg.client_id }).toString(),
  );
  assert.equal(bad.status, 400);
  assert.equal(JSON.parse(bad.body).error, 'invalid_grant');
});

test('20. loopback 任意端口 + /callback 匹配放行，非 loopback 拒绝', async () => {
  const app = mkApp();
  const reg = JSON.parse((await app.handle('POST', '/register',
    { 'content-type': 'application/json' },
    JSON.stringify({ redirect_uris: ['http://127.0.0.1:1/callback'], token_endpoint_auth_method: 'none' }))).body);
  const ok = await app.handle('GET', `/authorize?${new URLSearchParams({
    response_type: 'code', client_id: reg.client_id, redirect_uri: 'http://127.0.0.1:61234/callback',
    state: 's', code_challenge: s256('v'.repeat(43)), code_challenge_method: 'S256', scope: 'mcp:read',
  })}`, {}, null);
  assert.equal(ok.status, 200, 'RFC 8252 loopback 任意端口必须放行');

  const bad = await app.handle('GET', `/authorize?${new URLSearchParams({
    response_type: 'code', client_id: reg.client_id, redirect_uri: 'https://evil.example.com/callback',
    state: 's', code_challenge: s256('v'.repeat(43)), code_challenge_method: 'S256', scope: 'mcp:read',
  })}`, {}, null);
  assert.ok(bad.status >= 400, '非 loopback 且未注册必须拒绝');
});

test('21. 控制面：revoke_access 后 401，reset 后全清', async () => {
  const app = mkApp();
  const { token } = await login(app);
  const ok = await rpc(app, { token: token.access_token, headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 1, method: 'ping' } });
  assert.equal(ok.status, 200);

  const rv = await app.handle('POST', '/_test/revoke_access', {}, null);
  assert.equal(rv.status, 200);
  const after = await rpc(app, { token: token.access_token, headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 2, method: 'ping' } });
  assert.equal(after.status, 401, '撤销后必须 401，客户端应刷新重试');

  await app.handle('POST', '/_test/reset', {}, null);
  const st = JSON.parse((await app.handle('GET', '/_test/state', { accept: 'application/json' }, null)).body);
  assert.equal(st.active_access_tokens, 0, 'reset 后 token 清零');
  assert.equal(st.registered_clients, 0, 'reset 后 DCR client 清零');
});

test('22. 日志：每行含 method/path/auth/mcpMethod/结果摘要', async () => {
  const lines = [];
  const app = createApp({ autoApprove: false, stateful: true, defaultScope: 'mcp:read', logSink: (l) => lines.push(l) });
  await rpc(app, { token: 'static-test-token', headers: { 'mcp-protocol-version': '2026-07-28' }, body: { jsonrpc: '2.0', id: 1, method: 'tools/call', params: { name: 'echo', arguments: { text: 'log' } } } });
  const line = lines.at(-1) || '';
  assert.match(line, /POST/);
  assert.match(line, /\/mcp/);
  assert.match(line, /static|oauth|none/);
  assert.match(line, /tools\/call/);
  assert.match(line, /echo/);
});