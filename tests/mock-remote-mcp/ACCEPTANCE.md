# 验收记录模板 · pi-cpp 远程 MCP + OAuth 本地模拟

- 测试日期：2026-12-31
- 被测方：pi-cpp（版本/commit：____________）
- 搭建方：mock-remote-mcp v1.0.0（Node __________）
- HTTP 地址/端口：`http://127.0.0.1:____`（见 `http_port.txt`）
- HTTPS 地址/端口：`https://127.0.0.1:____`（见 `http_ports.txt`，自签证书）
- MCP 入口：`http://127.0.0.1:____/mcp`
- 日志文件：`logs/mock-remote-mcp.log`
- auto-approve：否（默认 Approve 页）；stateful：是；默认 scope：`mcp:read`

## 通过标准逐条留痕

### 1. 无认证/错误 token 返回 401，pi-cpp 明确诊断且不崩溃
- 命令：`build/pi-cpp mcp list --json --agent-dir <dir>`
- 期望：401 + `WWW-Authenticate` 含 `resource_metadata`，客户端提示清晰、进程不退出
- 实测：____________
- 证据（日志行）：`REQ trace=____ POST /mcp auth=none status=401`
- 结论：☐ 通过 ☐ 不通过

### 2. DCR + PKCE 登录成功，mcp-auth.json 保存 client/tokens/scope，mcp list connected
- 命令：`build/pi-cpp mcp login mock-remote --no-browser --agent-dir <dir>`
- 期望：生成 `<agent-dir>/mcp-auth.json`；`mcp list` 显示 connected；tools/call echo、resources/read、prompts/get 成功
- 实测：____________
- 证据：`REGISTER client_id=____` / `TOKEN OK grant=authorization_code scope=mcp:read`
- 结论：☐ 通过 ☐ 不通过

### 3. 静态 Bearer header 模式成功
- 配置：`mcp.json` 中 `headers: {"Authorization": "Bearer static-test-token"}`
- 期望：whoami 返回 `remote-auth:static:none`
- 实测：____________
- 结论：☐ 通过 ☐ 不通过

### 4. access token 失效后自动 refresh 并重试原请求一次成功
- 命令：`curl -X POST http://127.0.0.1:____/_test/revoke_access` 后重跑 `mcp list` 或工具调用
- 期望：客户端收到 401 → 用 refresh_token 轮换 → 重试成功，用户无感
- 实测：____________
- 证据：`TEST revoke_access revoked=true` / `TOKEN OK grant=refresh_token rotated=true`
- 结论：☐ 通过 ☐ 不通过

### 5. 403 insufficient_scope 后 mcp login 合并 scope，write_note 成功
- 步骤：首次仅授 `mcp:read` → 调 write_note 得 403 → 再次 `mcp login` → 调 write_note
- 期望：403 头含 `error="insufficient_scope"`（下划线）；二次登录后 scope 含 `mcp:write`
- 实测：____________
- 证据：`MCP 403 method=tools/call tool=write_note scope=mcp:read` → `TOKEN OK ... scope=mcp:read mcp:write`
- 结论：☐ 通过 ☐ 不通过

### 6. isError、分页、SSE/JSON 至少覆盖一种，日志可追溯
- 期望：`fail_tool` 透传 isError；tools/list 按 nextCursor 自动翻完；Accept 协商 JSON/SSE 均正确
- 实测：____________
- 证据：`MCP tools/list count=2 next=____` / `MCP SSE response`
- 结论：☐ 通过 ☐ 不通过

### 7. 重启后可按已有 token 或重新登录恢复；可重置后重跑
- 注意：当前实现 token/ client / session 均在内存，**重启即清空**，需重新 `mcp login`
- 期望：客户端在 401 后重新登录可恢复；`/_test/revoke_all` 后可完整重跑
- 实测：____________
- 结论：☐ 通过 ☐ 不通过

### 8. 仅用于测试，不接入生产数据、不要求真实账号
- 结论：☐ 通过 ☐ 不通过

## 备注 / 缺陷

- ____________
- ____________