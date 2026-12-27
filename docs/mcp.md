# pi-cpp MCP 客户端（stdio + Streamable HTTP）

实现 Model Context Protocol 的 **stdio** 与 **Streamable HTTP** transport，将服务器工具注册为
`mcp__<server>__<tool>`，支持 MCP OAuth（DCR/预注册/CIMD/refresh/401 重试/step-up scope）、项目级 trusted `mcp.json`、
`pi-cpp mcp add/remove/list/login/logout`、MCP resources/templates/read 工具、prompts（`prompts/list/get`）、
服务端发起的 sampling/elicitation、动态 `tools/list_changed` 刷新、stdio/HTTP 自动重连、`lazy: true`
延迟连接与 `mcp-cache.json` 缓存，以及 `list_mcp_servers`/`list_mcp_tools`/`call_mcp_tool` 按需工具。
核心已内置 `codemode` JS 脚本工具，MCP 默认按 `codemode` exposure 暴露（可配置 `direct`/`deferred`/
`hidden` 覆盖）；`deferred` 工具由 `tool_search` 加载，`codemode` 工具通过 `codemode` 的 namespace/搜索 API
调用并自动激活。MCPApps UI 渲染仍不做。

## 配置文件

启动时读取：

1. `<piAgentDir>/mcp.json`（回退读取原版 pi 的用户配置）
2. `<piCppConfigDir>/mcp.json`（pi-cpp 自己的配置，或 `--agent-dir` 指定目录；同名 server 覆盖前者）
3. 仅当项目受信任（`--approve`、`trust.json` 记录为 true，或 `defaultProjectTrust: "always"`）时：
   `<cwd>/.pi/mcp.json`、`<cwd>/.pi-cpp/mcp.json`（后者覆盖前者；项目条目可覆盖全局 server 的
   `enabled`/`exposure`/`toolExposure`，但不能设置 `auth`）

格式与 pi / 常见 MCP 客户端一致：

```json
{
  "mcpServers": {
    "filesystem": {
      "command": "python3",
      "args": ["/path/to/server.py"],
      "env": {"TOKEN": "${MY_TOKEN}"},
      "cwd": "/path/to/workdir",
      "timeout": 60,
      "enabled": true,
      "exposure": "direct",
      "toolExposure": {"dangerous_*": "hidden"}
    },
    "remote": {
      "type": "http",
      "url": "https://example.com/mcp",
      "headers": {
        "X-Custom": "${MY_HEADER}",
        "X-Token": "!pass show mcp-token"
      },
      "auth": {"provider": "openai"},
      "timeout": 60
    }
  }
}
```

字段支持：

- `command`（stdio 必需）、`url`（HTTP 必需）、`timeout`（秒，默认 60）、`enabled`（默认 true）
- stdio：`args`、`env`、`cwd`
- HTTP：`type`（可省略，或 `http`/`streamable-http`；`sse` 明确拒绝）、`headers`、`auth.provider`
- `env`/`headers` 字符串值支持 `${VAR}` 环境变量展开，以及 `!command`（执行 shell 命令取输出）；
  `cwd` 支持 `~/`；相对路径相对当前会话 cwd 解析；默认会话 cwd
- `auth.provider` 引用 pi provider id：从已加载配置的 provider apiKey 注入
  `Authorization: Bearer <key>`；只允许 https URL（localhost 例外），避免明文发送凭据
- `exposure`/`toolExposure` 接受 `direct` / `deferred` / `codemode` / `codemode-deferred` / `hidden`；
  默认 `codemode`（与上游一致），存在 codemode 工具时自动激活核心 `codemode` 工具；`deferred` 由
  `tool_search` 加载；`hidden` 或 `toolExposure` 匹配为 `hidden` 的工具不注册。
- server 名只允许字母、数字、`_`、`-`；仅 `-`/`_` 不同的名称视为冲突，保留先加载者
- 无效条目、启动失败、initialize 失败、tools/list 失败均打印诊断并跳过，不影响其他 server

`--no-mcp` 完全禁用 MCP 客户端。

## 协议流程

1. 启动 `command args...`，通过 stdio 行分隔 JSON-RPC 2.0 通信
2. 发送 `initialize`：
   - `protocolVersion: "2025-11-25"`
   - `clientInfo: {name: "pi-cpp", version: "pi-cpp-mcp/phase-2b"}`
   - `capabilities: {}`
3. 校验 `initialize` result（`protocolVersion`、`capabilities`、`serverInfo.name`、`serverInfo.version`），
   发送 `notifications/initialized`
4. `tools/list` 支持 `nextCursor` 分页（最多 1000 页），校验每个工具 `name`/`inputSchema`
5. `tools/call` 发送 `{name, arguments}`，转换 `CallToolResult`：
   - `text` → 文本内容
   - `image` → 图片内容（base64 data + mimeType）
   - `audio` → `[audio <mimeType> omitted]`
   - `resource_link` → `<name>: <uri>`
   - `resource`：文本内容直接输出；`image/*` blob 作为图片；其他 binary 输出占位说明
   - 无 `content` 但有 `structuredContent` → JSON 文本
   - `isError` 映射到 `ToolResult.isError`
6. 工具名：`mcp__<server>__<tool>`，非 `[A-Za-z0-9_]` 字符替换为 `_`；
   超过 64 字符或重名时截断并追加 `sha256(server + "\0" + tool)` 前 8 位十六进制
7. 等待响应期间：
   - 收到 `notifications/message` 写 stderr；`notifications/progress` 重置请求超时
   - 收到 server 发起请求：`ping` 返回 `{}`，`roots/list` 返回 `{roots: []}`，其他返回 -32601 错误
8. 退出时关闭 stdin，等待 150ms，再 terminate → kill

Streamable HTTP 细节：

- 每个 JSON-RPC 消息 POST 到配置的 `url`，`Content-Type: application/json`，
  `Accept: application/json, text/event-stream`
- 保存响应头 `Mcp-Session-Id`，后续请求携带；初始化后携带 `MCP-Protocol-Version`
- 支持 JSON 响应与 SSE 响应流（逐行解析 `data:` 事件，处理流内通知与 server 发起请求）
- 网络错误/HTTP 408/429/5xx 自动重试最多 2 次，并记录诊断
- server 发起请求（如 `ping`）在等待响应期间即时回发 JSON-RPC 响应
- 无 stdio 子进程，关闭时无需终止进程

## OAuth 登录与凭证

当 HTTP server 既没有配置 `auth.provider`，也没有自定义 `Authorization` 请求头时，pi-cpp
使用 MCP OAuth：

- 配置 `oauth` 对象支持：
  - `clientId`、`clientSecret`（支持环境变量与 `!command`，仅用于预注册客户端）
  - `callbackPort`、`callbackUrl`（仅允许 localhost / 127.0.0.1 / [::1] 的 http 回环）
  - `scope`、`clientName`（默认 `pi-cpp`，用于动态客户端注册）
  - `clientRegistration`：`auto`（默认）、`dcr` 或 `cimd`。`auto` 在授权服务器声明
    `client_id_metadata_document_supported` 且支持 public client `token_endpoint_auth_method=none`、
    重定向 URI 被 pi 的 Client ID Metadata Documents 列出且未配置 `clientId`/`clientName` 时优先使用
    CIMD，否则回退 DCR；`cimd` 强制 CIMD（服务器不支持时明确报错），`dcr` 强制动态注册
  - `authServerMetadataUrl`（HTTPS 或 localhost，跳过 issuer 自动发现并信任该文档）
- 发现：RFC 9728 protected resource metadata（按 server path 的 well-known 及根路径回退），
  RFC 8414 / OIDC authorization server metadata（校验 issuer）；若没有 metadata，回退
  `<origin>/authorize`、`<origin>/token`、`<origin>/register`。
- 客户端：配置了 `clientId` 时使用预注册客户端（按服务端能力选择 `client_secret_basic` /
  `client_secret_post` / `none`）；支持 CIMD 时使用 pi 的元数据文档
  `https://pi.dev/oauth/client.json`；授权服务器未支持 RFC 9207 `iss` 响应参数时使用
  server-specific 文档 `https://pi.dev/oauth/<callbackId>/client.json` 与回调路径
  `<callback>/<callbackId>`（`callbackId` 为规范化 server URL 的 SHA-256 前 9 字节 base64url），
  且不把 `clientInformation` 写入 `mcp-auth.json`；否则做动态客户端注册（`application_type: native`、
  `redirect_uris`、`grant_types`、`response_types`、`token_endpoint_auth_method`）。CIMD 的
  refresh 同样通过元数据文档 URL 作为 `client_id`，无需动态注册客户端。
- 授权码 + PKCE S256：启动本地回环回调服务器，或通过 `--no-browser` / TTY 粘贴浏览器完整
  redirect URL。校验 `state`；token exchange 使用相同 `redirect_uri`、`code_verifier`、
  可选 `resource`。
- 凭证保存在 `<agent-dir>/mcp-auth.json`，key 为 `mcp__<server>|<normalized url>`（兼容旧版
  仅 URL 的 key 迁移）；每个 server 状态包含 `clientInformation`、`tokens`、`tokensExpireAt`、
  `discovery` 与临时 `oauthState`/`codeVerifier`，写文件使用锁与 0600 权限。
- 运行请求时：
  - 读取 `Authorization: Bearer <access_token>`；若 `tokensExpireAt - 30s <= now` 且有
    `refresh_token`，先刷新再请求（proactive refresh）。
  - 收到 401（或 403 + `WWW-Authenticate: Bearer error="insufficient_scope"`）时解析
    `WWW-Authenticate`。若为 `insufficient_scope`，保留现有 token 和 pending sign-in 状态，并把
    challenge（`resource_metadata`/`scope`/`error`）记录为 `mcp-auth.json` 的 `lastChallenge`，
    连接标记为 `needs-auth`；否则刷新 token（若另一进程已替换当前 token 则直接使用新 token），
    重试原请求一次。
  - 在 session 内执行 `pi-cpp mcp login <server>` 时会读取 `lastChallenge` 执行 step-up：
    跳过 refresh，授权 `scope` 合并已授予 scope 与 challenge scope（例如 `read write`），
    成功后代币记录合并后的 scope 并清除 `lastChallenge`。当前 session 在下一轮 prompt 开始前会
    检测 `mcp-auth.json` 代币变化，自动重连 `needs-auth` 连接并重新加载工具；启动时因缺少凭据
    失败的 server 也会在外部完成登录后自动重连。
  - 无 token 或刷新失败时诊断示例：
    `MCP server '<name>' requires OAuth sign-in. Run \`pi-cpp mcp login <name>\`.`

CLI：

- `pi-cpp mcp login <server> [--no-browser] [--timeout <seconds>] [--agent-dir <dir>]`
  执行发现/登录并把 token 写入 `mcp-auth.json`
- `pi-cpp mcp logout <server> [--agent-dir <dir>]` 删除该 server 的 OAuth 凭证
- `pi-cpp mcp list [--json] [--agent-dir <dir>]` 主动连接已启用的 server 并显示状态、工具、资源与错误；
  任一启用 server 未连接时退出码为 1。`--json` 输出
  `{servers: [{name, scope, source, override?, enabled, exposure, transport, authProvider?,
  state, tools, toolExposure?, resources?, error?, lazy?, url?, status}], errors: [], note?}`，
  其中 `tools` 为 server 原始工具名，`resources: true` 表示声明了 resources 能力。
- `pi-cpp mcp add <server> [options] (--url <url> | -- <command> [args...])`：
  写入全局 `mcp.json`（`-l/--local` 写入 `<cwd>/.pi/mcp.json`）；支持 `--env`、`--cwd`、
  `--header`、`--bearer-token-env-var`、`--oauth-client-id/-secret/-callback-port/-name/-registration`、
  `--exposure`、`--description`，保留文件内其他 server 与未知顶层字段；同名 server 会被替换。
- `pi-cpp mcp remove <server> [-l]`：删除全局或项目条目，错误会区分所在 scope。

## MCP resources 工具

当任一已连接 server 在 `initialize.capabilities` 中声明 `resources` 且 exposure 非 `hidden` 时，
自动注册三个直接工具（对齐上游 pi 1.11 / Codex 命名）：

资源工具、prompt 工具与 lazy 工具会按当前可用 server 动态注册/清理：当最后一个提供 resources/prompts
的 server 被移除或 `unregisterMcpServer` 后，对应 meta 工具会从 `tools()` 与 session 工具表中移除；
不会覆盖或删除已保留的 reserved/extension 工具名（MCP 工具名冲突时会追加 hash 后缀）。

- `list_mcp_resources {server?, cursor?}`：列出资源；不传 `server` 时汇总所有有 resources 的
  server（按名称排序），分页拉取全部并由 `server` 字段标注来源；单个 server 上支持 `cursor`；
  过滤 `ui://` 与 `profile=mcp-app` 资源，移除 `_meta`/`icons`；返回文本 JSON 与 `structuredContent`。
- `list_mcp_resource_templates {server?, cursor?}`：同上，用于 `resources/templates/list` 的
  `resourceTemplates`。
- `read_mcp_resource {server, uri}`：调用 `resources/read`，返回 `{server, uri, contents}`，
  `contents` 仅保留 `uri/mimeType/text/blob`；文本/图片内容映射为模型内容块，二进制给出占位文本；
  `structuredContent` 为完整 JSON payload；`details` 记录 server 与 tool。

## 已知限制

- 仅 stdio 与 Streamable HTTP；旧式 SSE transport 拒绝
- OAuth：支持 CIMD（含 server-specific 文档/回调路径和 RFC 9207 iss 场景）、`insufficient_scope`
  step-up scope 合并（通过 `pi-cpp mcp login`，session 下一轮自动重连）、外部重新登录后的自动
  重连（含启动时 needs-auth 的 server）；stdio/HTTP 连接在进程退出或 HTTP session 失效时自动
  重连并重新握手；凭证刷新锁为整文件锁（非 per-server）且没有跨进程 token 可靠性测试之外的高并发压测
- 项目 trust 已统一用于项目级 MCP 配置、settings、SYSTEM/APPEND、extensions、skills、prompts 与
  native packages（未信任时跳过并输出 stderr 诊断）；上下文文件按上游 pi 1.11 行为不受 trust 门控；
  TUI 通过统一 `/trust` 选择器与启动期自动 trust 询问授权，无独立 MCP 授权界面
- MCP 服务默认 exposure 为 `codemode`（与上游一致，可配置覆盖）；codemode 暴露的工具不直接进入模型
  工具列表，而是由核心 `codemode` 工具的 namespace/prompt 与搜索 API 调用；`deferred` 工具通过
  `tool_search` 加载，详见 `docs/tool-search.md`
- QuickJS 扩展可通过 `pi.registerMcpServer(name, config)` 注册 MCP 服务：启动时接入 `McpHost`
  （与 `mcp.json` 同名时 `mcp.json` 优先），运行时 `registerMcpServer`/`unregisterMcpServer`
  经 bridge 调用 `addServer`/`removeServer` 并同步 session 工具表；运行时注册会避开 reserved
  tool 名，`removeServer` 清理该 server 的工具、缓存、状态及不再需要的 resource/prompt/lazy meta 工具
- 核心已内置 `codemode` JS 工具（独立 worker、硬超时、内存上限、工具/模型/搜索/store API）；
  MCPApps UI 渲染仍明确不实现
- 已支持 MCP prompts：`list_mcp_prompts` / `get_mcp_prompt` 工具（`prompts/list`、`prompts/get`）；
  已支持服务端发起的 `sampling/createMessage`（经当前模型执行并返回结果）与 `elicitation/create`
  （无 UI handler 时返回 `{"action":"decline"}`），并处理 `notifications/tools/list_changed`
  触发工具列表重新枚举/注册；`lazy: true` 服务延迟连接并提供 `list_mcp_servers` /
  `list_mcp_tools` / `call_mcp_tool` 三个按需工具，工具元数据缓存到 `mcp-cache.json`
- `mcp list --json` 已输出连接后的 state/tools/resources/error/override 等结构化报告；不主动列出
  每个 resource 的具体条目（由 `list_mcp_resources` 按需获取）
- HTTP 请求使用阻塞客户端；长时间/进度超时依赖配置 `timeout`，不做逐 progress 重置


## 状态查询与 TUI / 斜杠命令

- `pi-cpp mcp list --json` 输出 JSON 对象：`{servers: [...], errors: [...], note?}`；
  每个 server 含 `name/scope/source/enabled/exposure/transport/state/tools` 以及
  `override/url/authProvider/toolExposure/resources/error/lazy/status` 等可选字段。
- RPC 新增 `get_mcp_status`，返回 `{servers:[{name, transport, endpoint, connected, tools:[...]}],
  serverCount, toolCount}`（仅已成功连接的服务器，不包含连接失败/禁用条目）。
- RPC prompt / TUI 内建 `/mcp` 展示已连接 MCP 服务器与工具列表。
