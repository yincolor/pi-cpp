# mock-remote-mcp · 远程 MCP + OAuth 2.1 本地模拟靶场

零 npm 依赖，仅用 Node.js 内置模块（engines 声明 `>=20`；实测 Node 22.22 与 24 均可运行）。用于验证 pi-cpp 的远程 MCP 客户端链路：
Streamable HTTP 传输、静态 Bearer、OAuth 2.1（RFC 9728 + RFC 8414 + DCR + PKCE）、
401 重试、insufficient_scope step-up、tools/resources/prompts 发现与调用。

> 仅用于本地测试，不接入生产数据、不要求真实账号。

## 一、目录

```
mock-remote-mcp/
├── src/server.js          # 服务实现 + createApp() 测试工厂（零依赖）
├── package.json
├── http_port.txt          # 启动后写入：HTTP 端口
├── http_ports.txt         # 启动后写入：HTTP,HTTPS 两个端口
├── certs/                 # 自签证书（首次启动自动生成，需 openssl）
├── logs/mock-remote-mcp.log
├── scripts/smoke.sh       # 一键冒烟（15 组断言）
├── test/protocol.test.js  # 协议自检（22 条，node:test）
├── mcp.sample.json        # 客户端配置样例
├── mcp-auth.sample.json   # 授权数据样例
└── ACCEPTANCE.md          # 验收记录模板
```

## 二、启动 / 重启 / 重置

```bash
node src/server.js                       # 默认 18080，HTTPS 18081（或 npm start）
node src/server.js --port 18080          # 指定起始端口，被占用自动顺延
node src/server.js --auto-approve        # /authorize 直接 302（默认是 Approve 页）
node src/server.js --no-tls              # 只跑 HTTP
node src/server.js --log-dir /tmp/mlog   # 指定日志目录
node src/server.js --state-dir /tmp/mstate # 指定端口文件输出目录（测试隔离用）
node src/server.js --default-scope "mcp:read mcp:write"
node src/server.js --no-stateful         # 关闭 Mcp-Session-Id 强校验
```

启动后终端会打印两行地址与端口，并写入 `http_port.txt`（HTTP）与 `http_ports.txt`（HTTP,HTTPS）。

- 重启：`Ctrl+C` 后重新 `node src/server.js`（token/client/session 在内存，重启即清空，需要重新 `mcp login`）
- 重置：`curl -X POST http://127.0.0.1:<port>/_test/revoke_all`
- 只废 access token（验 refresh）：`curl -X POST http://127.0.0.1:<port>/_test/revoke_access`
- 工具变更推送：`curl -X POST http://127.0.0.1:<port>/_test/notify_tools_changed`
- 状态看板：`http://127.0.0.1:<port>/_test/state`（浏览器出 HTML，curl 出 JSON）

## 三、端点清单（origin 随实际端口变化）

| 用途 | 路径 |
|---|---|
| MCP 入口 | `POST /mcp`（JSON 优先，Accept 协商 SSE）、`GET /mcp`（SSE 或 405）、`DELETE /mcp` |
| Protected Resource Metadata | `/.well-known/oauth-protected-resource/mcp`、`/.well-known/oauth-protected-resource` |
| Authorization Server Metadata | `/.well-known/oauth-authorization-server`、`/.well-known/openid-configuration` |
| DCR | `POST /register` |
| 授权 | `GET /authorize`（Approve 页）、`GET /authorize/approve`、`GET /authorize/deny` |
| Token | `POST /token`（authorization_code / refresh_token） |
| 控制台 / 健康 | `GET /`、`GET /healthz` |

预注册客户端：`client_id=mock-preclient`，`client_secret=mock-secret`（client_secret_basic / post）。
静态 Bearer：`static-test-token`。

## 四、用 curl 走一遍授权码（--no-browser 场景）

```bash
BASE=http://127.0.0.1:$(cat http_port.txt)
CID=$(curl -s -X POST $BASE/register -H 'Content-Type: application/json' \
  -d '{"redirect_uris":["http://127.0.0.1:45678/callback"],"token_endpoint_auth_method":"none"}' \
  | node -pe 'JSON.parse(require("fs").readFileSync(0)).client_id')

V="verifier-$(date +%s)-abcdefghijklmnopqrstuvwxyz"
C=$(node -pe 'require("crypto").createHash("sha256").update(process.argv[1]).digest("base64url")' "$V")
Q="response_type=code&client_id=$CID&redirect_uri=http%3A%2F%2F127.0.0.1%3A45678%2Fcallback&state=st1&code_challenge=$C&code_challenge_method=S256&scope=mcp:read"

LOC=$(curl -s -D - -o /dev/null "$BASE/authorize/approve?$Q" | grep -i '^location:' | tr -d '\r' | sed 's/.*: *//')
CODE=$(node -pe 'new URL(process.argv[1]).searchParams.get("code")' "$LOC")

curl -s -X POST $BASE/token -d "grant_type=authorization_code&code=$CODE&redirect_uri=http%3A%2F%2F127.0.0.1%3A45678%2Fcallback&code_verifier=$V&client_id=$CID"
```

## 五、HTTPS 自签证书信任

证书在 `certs/cert.pem`（CN=127.0.0.1，SAN 含 127.0.0.1/localhost/::1，10 年），指纹在启动日志 `TLS FINGERPRINT`。

- Linux（Debian/Ubuntu）：`sudo cp certs/cert.pem /usr/local/share/ca-certificates/mock-remote-mcp.crt && sudo update-ca-certificates`
- 或在 pi-cpp 侧使用其提供的 CA / 跳过校验开关（仅限测试环境）
- 仅本机测试时优先用 HTTP 入口，可完全绕过证书问题

## 六、协议行为要点

- 版本：缺省 `2025-11-25`；支持 `2024-11-05 / 2025-03-26 / 2025-06-18 / 2025-11-25 / 2026-07-28`；
  不支持的 `protocolVersion` 或 `Mcp-Protocol-Version` → HTTP 400 + `-32602 Unsupported protocol version`
- `2026-07-28`：取消 initialize 与 session，可直连 `tools/list`，不校验 `Mcp-Session-Id`
- 会话：`initialize` 下发 `Mcp-Session-Id`；缺失/未知 → HTTP 400 + `-32001 Session not found`
- Accept 检查顺序：415（Content-Type）→ 406（Accept）→ 401/403（鉴权）
- 响应模式：`Accept` 含 `application/json` 出 JSON；仅 `text/event-stream` 出 `event: message\ndata: <json>\n\n`
- 分页：`tools/list`、`resources/list` 返回 `nextCursor`（base64url 偏移量），可自动翻页
- 工具：`echo` / `whoami` / `write_note`(需 mcp:write) / `fail_tool`(isError) / `image_tool`(base64 PNG)
- 403 头：`WWW-Authenticate: Bearer error="insufficient_scope", scope="mcp:write", resource_metadata="..."`

## 七、自测

```bash
npm test                       # 22 条协议自检（纯内存，不监听端口、不写文件）
bash scripts/smoke.sh          # 15 组冒烟断言（需先启动服务，读取 http_port.txt）
```

在 pi-cpp 仓库中已接入 `ctest`：

```bash
ctest --test-dir build --output-on-failure -R '^mock_remote_mcp'
# mock_remote_mcp_protocol: node --test test/protocol.test.js（22 条）
# mock_remote_mcp: tests/mock_remote_mcp_test.py（随机端口 + 临时目录的 pi-cpp OAuth/MCP 集成）
```

## 八、已知边界

- client / code / token / session 全在内存，重启即失效（验收标准 7 走「重新登录恢复」路径）
- 自签证书生成依赖 `openssl` 可执行文件；缺失时只启动 HTTP 并在日志给出 `TLS ERROR`
- CIMD、sampling/elicitation 首轮不实现（metadata 中 `client_id_metadata_document_supported: false`）
- 服务仅监听 `127.0.0.1`，不对外暴露