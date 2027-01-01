# 认证与 OAuth

Phase 4A 实现 pi 兼容的凭据存储、凭据解析统一入口、通用 OAuth 协议工具和 `pi-cpp auth` 子命令。
Phase 4B 起在 `OAuthFlowRegistry` 注册内置 provider 的 OAuth 登录/刷新流程；当前已内置
OpenAI ChatGPT（`openai`）与 OpenAI Codex（`openai-codex`）。

## 凭据文件 `auth.json`

位置：

- 默认写入：`~/.config/.pi-cpp/auth.json`（Windows 为 `%APPDATA%/.pi-cpp/auth.json`，macOS 为
  `~/Library/Application Support/pi-cpp/auth.json`；可用 `PI_CPP_AGENT_DIR` 覆盖）
- 默认只读回退：`~/.pi/agent/auth.json`（或 `PI_CODING_AGENT_DIR` 指定目录）
- 使用 `--agent-dir <dir>` 时读写该目录下的 `auth.json`，可与 pi 共享凭据

文件为 JSON 对象，key 为 provider id；兼容 pi 的两种凭据结构：

```json
{
  "anthropic": {
    "type": "api_key",
    "key": "sk-ant-...",
    "env": {"PROVIDER_SCOPED_VAR": "value"}
  },
  "openai": {
    "type": "oauth",
    "access": "access-token",
    "refresh": "refresh-token",
    "expires": 1760000000000,
    "clientId": "provider-specific-extra-field"
  }
}
```

- `expires` 为绝对 Unix 毫秒时间戳（与 pi 相同，通常已减去 provider 的提前刷新余量）。
- 保留未知的 provider 条目和凭据字段；所有写入经过 `auth.json.lock` 目录锁（30 秒 stale 视为超时），
  使用临时文件替换并尽量设置为 `0600` 权限。
- API key 的值支持 `!command`（shell 执行，10 秒超时，进程内缓存）以及 `$VAR` / `${VAR}` 模板
  （`$$` / `$!` 转义；引用的环境变量缺失视为无法解析）。
- 写操作后保留文件中的其他 provider 条目。

## 凭据解析顺序

`resolveProviderCredential(provider, store, flows, options)`（`pi/runtime/auth.hpp`）：

1. 若存在 `auth.json` 条目：
   - `api_key`：解析 `key`（含 `!command` / 模板）→ Ready (source `stored credential`)；
     解析失败 → Invalid（`stored key did not resolve`）。
   - `oauth`：检查 `expires`（`minExpiryMs` 可要求最小剩余有效期）。
     - 需要刷新且允许刷新：在文件锁内执行 flow 的 `refresh`；若其他进程已刷新则复用当前值；
       刷新结果校验为 `oauth` 后写回 `auth.json`；失败返回 Invalid 且保留原条目。
     - 无 flow 且已过期/剩余不足 → Invalid；`--no-refresh` 时跳过刷新，直接返回已存 access。
     - 刷新后调用 flow 的 `applyAuth` 派生 apiKey/headers/baseUrl；否则以 access 作为 bearer token。
2. 无可用存储条目时：检查 provider 的 API key 环境变量（含 Anthropic 的
   `ANTHROPIC_OAUTH_TOKEN`/`ANTHROPIC_AUTH_TOKEN`、GitHub Copilot 的 `COPILOT_GITHUB_TOKEN` 等）。
3. 再回退到调用方传入的 `models.json` provider `apiKey`（同样支持 `!command` / 模板）。
4. 都没有 → NotReady（`credentials_not_configured`）；provider 不存在 → NotReady（`provider_not_found`）。

`loadConfig` 对每个 provider 使用该解析器，把结果写入 `ProviderConfig.apiKey`/headers/baseUrl，
Invalid 时清空 apiKey 并记录到 `RuntimeConfig.authErrors`，prompt 预检会直接返回该错误。

## 通用 OAuth 工具（`pi/ai/oauth.hpp`）

- **PKCE**：`generatePkce()`（32 字节随机 verifier → base64url，S256 challenge）、
  `randomBase64Url`、`base64UrlEncode`、`formUrlEncode`。
- **Token 端点**：`requestOAuthToken(OAuthTokenRequestOptions, OAuthTokens*, error)` POST
  `application/x-www-form-urlencoded`，解析 `access_token`、`refresh_token`、`expires_in`（按
  `expiryMarginMs` 默认 3 分钟提前量计算 `expiresAt`）；错误响应解析 `error`/`error_description`。
  `refreshOAuthToken(...)` 为 `refresh_token` grant 的便捷封装。
- **Loopback 回调服务器**：`OAuthCallbackServer` 使用独立 Asio io_context 线程监听
  `host:port`（`port=0` 自动分配），解析 GET `path` 的 `code`/`state`/`error` 查询参数，
  校验 state、返回 HTML 页面、支持 `start/waitForCode/cancel/close` 与超时；
  `authorizationCodeFromRedirect` 可从手动粘贴的完整回调 URL 提取 code 并校验 state/error。
- **设备码轮询**：`pollOAuthDeviceCode(poll, options, outValue, error)` 实现 RFC 8628 的
  pending/slow_down/failed/complete、间隔与 slow_down 增量和过期/取消处理。

## `pi-cpp auth` 子命令

```
pi-cpp auth login <provider> [--api-key] [--no-browser] [--agent-dir <dir>]
pi-cpp auth logout <provider> [--agent-dir <dir>]
pi-cpp auth print-api-key (--provider <id> | --model <id>) [--agent-dir <dir>]
pi-cpp auth print-bearer-token (--provider <id> | --model <id>)
                              [--min-expiry 30m] [--agent-dir <dir>]
pi-cpp auth check (--provider <id> | --model <id>)
                 [--json] [--credentials] [--no-refresh] [--agent-dir <dir>]
```

行为与上游 pi 对齐：

- `login --api-key`：从 stdin 读取 API key（交互终端关闭回显；非终端可直接管道输入），写入
  `auth.json`；`login <provider>` 若注册了 OAuth flow 则执行 flow，否则提示使用 `--api-key`。
- `logout <provider>`：只删除可写 `auth.json` 中的条目；环境变量与 `models.json` 不变；
  没有存储条目时成功退出；若凭据只存在于只读回退目录则报错提示使用 `--agent-dir`。
- `check`：输出 `ready` / `not_ready` / `invalid`，退出码分别为 `0` / `1` / `2`；
  `--json` 输出 `{status, provider, authType?, reason?, credentials?}`；`--credentials` 输出凭据值；
  `--no-refresh` 跳过 OAuth 刷新。
- `print-api-key`：解析并打印 API key；存储为 OAuth 时报错 "configured with OAuth, not an API key"。
- `print-bearer-token`：解析并打印 OAuth access token；默认要求至少 30 分钟剩余有效期（`--min-expiry`
  可覆盖，如 `30m` / `1h`），不足时尝试刷新；非 OAuth 凭据报错。
- 命令需要 `--provider` 或 `--model`；`--model` 支持 `provider/model` 或唯一模型名。

TUI 内可直接使用本地 `/login [provider] [--api-key] [--no-browser]`：无参数先选择 provider，
后台线程复用 `runAuthLoginInteractive` / `AuthLoginUi` 执行 OAuth（method 选择、AuthUrl/设备码、
text/secret/manual-code 输入）或 API key 输入；成功写入同一 `auth.json` 后刷新 RPC 子进程。
`PI_CPP_OAUTH_NO_BROWSER=1` 可禁止自动打开浏览器；`/logout <provider>` 仍只删除可写 `auth.json`。

## 测试覆盖

- `tests/test_ai_client.cpp`：PKCE/base64url/form 编码、凭据 JSON 往返与未知字段保留、token
  exchange/refresh/error 端点、回调服务器成功/state 错/错误参数/超时/取消/手动 URL 解析、设备码轮询。
- `tests/test_core.cpp`：`AuthStore` 锁读写/删除/未知条目保留/回退读取、api_key 写读删、OAuth 过期
  自动刷新与写回、已有效不重复刷新、刷新失败保留原凭据、`allowRefresh=false`、`!command` 成功/失败。
- `tests/rpc_test.py`：`test_auth_cli` 覆盖 `pi-cpp auth` 全部子命令、退出码、JSON 输出、权限、
  OAuth 过期/最小有效期、`!command`、环境变量回退、未知 provider；`test_openai_oauth` 覆盖
  ChatGPT 回调/手动 URL/state mismatch/刷新（保留未知字段）、Codex device code/browser 手动 code/
  刷新与 JWT accountId 提取；`test_anthropic_oauth` 覆盖 copy-code 与 browser 回调、state mismatch、
  刷新保留未知字段；`test_github_copilot_oauth` 覆盖 device flow、模型目录/策略启用、刷新；
  `test_google_ai_ultra_oauth` 覆盖缺少 client 报错、browser 回调、手动 state 错、DPoP 签名验证、
  nonce/时钟重试与刷新；`test_extra_oauth_flows` 覆盖 OpenRouter 手动/回调/刷新透传、
  Kimi Code device flow + 可重试 refresh、Meta device + API key mint/refresh/401/action_url、
  xAI untrusted URI + device flow + 不轮换 refresh_token、Radius browser PKCE + device flow +
  refresh + 网关 origin 校验。

## 内置 Provider OAuth Flow

### OpenAI（ChatGPT 订阅，provider id `openai`）

对应上游 `openai-chatgpt.ts`：

- 动态客户端注册：authorize 使用 `client_id=dynamic_agent_client`，回调必须携带 OpenAI 颁发的
  `client_id`；授权范围包含 `chatgpt.tokens.use.direct`。
- 要求稳定的安装设备 ID（UUID）：从 `<agent-dir>/settings.json` 的 `deviceId` 读取，缺失时生成
  UUID v4 并写回（保留 settings.json 其他字段）；授权 URL 携带 `ext_agent_host_id=urn:uuid:<id>`。
- PKCE S256 + state + nonce；固定回调 `http://127.0.0.1:1455/auth/callback`（端口可用
  `PI_CPP_OAUTH_CALLBACK_PORT` 覆盖，host 可用 `PI_OAUTH_CALLBACK_HOST` 覆盖）。
- 浏览器回调与手动粘贴最终 redirect URL 同时竞争，先完成者继续；state 校验失败/缺 `client_id`
  会报错并保留原凭据。
- Token exchange/refresh 使用 `https://auth.openai.com/api/accounts/oauth/token`，字段含
  `resource=https://api.openai.com/v1`；凭据保存 `access`/`refresh`/`expires`/`clientId`/`scopes`。
- 刷新要求已保存的 `clientId`，并保留未知字段；`applyAuth` 将 access 作为 API key（Bearer）使用。

### OpenAI Codex（ChatGPT Plus/Pro，provider id `openai-codex`）

对应上游 `openai-codex.ts`：

- 登录时选择 `browser`（默认）或 `device_code`；`--no-browser` 时若仅有另一个方法（device_code）
  自动选择该方法。
- Browser 登录：固定客户端 `app_EMoamEEZ73f0CkXaXp7hrann`、PKCE S256、state，回调
  `http://localhost:1455/auth/callback`（端口可覆盖）；回调端口被占用时回退为仅手动输入。
  手动输入支持完整 redirect URL、`code#state`、`code=...&state=...` 或纯 code；校验 state。
- Device code 登录：POST JSON 到 `/api/accounts/deviceauth/usercode` 获取 `device_auth_id`/
  `user_code`/`interval`，通知 `DeviceCode`（verification URI `https://auth.openai.com/codex/device`，
  15 分钟超时），轮询 `/api/accounts/deviceauth/token`（403/404 或
  `deviceauth_authorization_pending` 视为 pending，`slow_down` 增加间隔），成功后用返回的
  `authorization_code` + `code_verifier` 交换 token（redirect_uri 为
  `https://auth.openai.com/deviceauth/callback`）。
- 从 access JWT 的 `https://api.openai.com/auth.chatgpt_account_id` 提取 `accountId` 并存入凭据；
  刷新时重新提取；`applyAuth` 设置 API key 并添加 `chatgpt-account-id` 请求头。

### OpenAI Codex Responses 适配器（api `openai-codex-responses`）

对应上游 `api/openai-codex-responses.ts`（SSE 与 WebSocket 路径）：

- 请求 URL：`<baseUrl>/codex/responses`；baseUrl 已以 `/codex/responses` 结尾则原样使用，以 `/codex`
  结尾则追加 `/responses`，空则默认 `https://chatgpt.com/backend-api`。
- 请求头：默认 `originator: pi`，`User-Agent` 由统一 `identity` 生成（detailed/short/custom 或
  provider/request headers 覆盖，见 `pi/ai/identity.hpp`），随后强制设置
  `Authorization: Bearer <token>`、`chatgpt-account-id`（从 access JWT 的
  `https://api.openai.com/auth.chatgpt_account_id` 提取）、`OpenAI-Beta: responses=experimental`、
  `accept: text/event-stream`、`content-type: application/json`；有 sessionId 时设置
  `session-id`/`x-client-request-id`（均截断到 64 字符）。
- 请求体：`model`、`store: false`、`stream: true`、`input`（system 作为前导 developer item）、
  `text: {verbosity: "low"}`、`include: ["reasoning.encrypted_content"]`、`tool_choice: "auto"`、
  `parallel_tool_calls: true`、可选 `prompt_cache_key`（截断 64）、`max_output_tokens`（至少 16）、
  `temperature`、`tools`，以及按 thinkingLevelMap 映射的 `reasoning: {effort, summary: "auto"}`；
  off/未指定时对 reasoning 模型发送 `effort: "none"`（`thinkingLevelMap.off` 可覆盖/null 则省略）。
- WebSocket transport（仅 Codex 适配器使用）：`transport` 支持 `sse` / `websocket` /
  `websocket-cached` / `auto`（默认 `auto` 优先 WS），由 `pi/ai/websocket.hpp` 的 libcurl
  WebSocket 客户端实现。连接 `ws(s)://<baseUrl>/codex/responses`，握手携带
  `OpenAI-Beta: responses_websockets=2026-02-06`、认证/session 头；发送未压缩的
  `{"type":"response.create", ...body}` 文本帧，逐帧解析 Responses 事件，收到
  `response.completed`/`response.done`/`response.incomplete` 结束，提前关闭报
  `WebSocket stream closed before response.completed`。支持 connect/idle timeout、AbortSignal、
  代理与 ping/pong/close；连接按 `(sessionId, accountId, baseUrl)` 缓存（5 分钟 idle / 45 分钟
  最大年龄），`websocket-cached`/`auto` 通过 `previous_response_id` + 增量 `input` 续写；
  `websocket_connection_limit_reached` 与 `previous_response_not_found`（全量重试）各重试一次；
  流开始前失败记录 session fallback 并本次走 SSE，流开始后失败直接报错；WS 不触发 HTTP
  `onResponse`。`websocketConnectTimeoutMs` 可配置（默认 15000）。
- 流解析：复用 Responses SSE 解码器，额外支持 `response.done`、忽略 `data: [DONE]`、Codex 顶层
  `error` 事件映射为 `Codex error: <message|code|json>`、`response.failed` 使用 `error.message`
  或 `Codex response failed`；`response.done` 的 `incomplete_details.reason=max_output_tokens`
  映射为 `length`；usage/cost 与工具调用解析沿用 Responses（WebSocket 路径复用同一事件映射）。
- 内置模型列表：当 registry 中没有 `openai-codex` provider 且 auth 中存在可用凭据时，自动注册上游
  catalog 的 11 个模型（含 contextWindow、标准价格、`thinkingLevelMap: {minimal:"low", xhigh:"xhigh"}`）；
  如已有 `models.json`/`models-store.json` 定义则优先使用外部定义。
- 当前实现/限制：Codex Responses SSE 请求体始终使用 `Content-Encoding: zstd` 压缩（构建要求系统 libzstd）；WebSocket 帧按上游保持未压缩；
  不实现 `supportsMidConvoEffort`/`configuration_update`、`tool_search`/`additional_tools`、
  grammar tools、`service_tier` 成本倍率、context-window maxTokens clamp、
  完整跨 provider tool-call-id 归一化与 `endTurn` 字段；真实 ChatGPT 账号仍未实机验收。

### Anthropic（Claude Pro/Max，provider id `anthropic`）

对应上游 `anthropic.ts`：

- 登录选择 `browser`（默认）或 `copy_code`（headless；`--no-browser` 时自动选择唯一非默认项）。
- PKCE S256、state=code_verifier；授权 URL `https://claude.ai/oauth/authorize`，token URL
  `https://platform.claude.com/v1/oauth/token`（JSON POST）。
- Browser 登录优先回调 `http://localhost:53692/callback`（可用
  `PI_CPP_OAUTH_ANTHROPIC_CALLBACK_PORT` 覆盖；被占用时回退随机端口；均失败时仅手动粘贴），
  支持回调与手动粘贴 `code#state` / redirect URL / 纯 code 竞争；校验 state。
- Copy-code 登录 redirect_uri 为 `https://platform.claude.com/oauth/code/callback`，提示粘贴 Anthropic
  显示的 code（支持 `code#state` 等格式）。
- Token exchange 字段含 `grant_type`/`client_id`/`code`/`state`/`redirect_uri`/`code_verifier`；
  刷新仅发送 `grant_type=refresh_token`/`client_id`/`refresh_token`（不带 scope），有效期提前 5 分钟。
- `applyAuth` 将 access 作为 API key；`anthropic-messages` 适配器检测 `sk-ant-oat` token 后改用
  `Authorization: Bearer`、`user-agent: claude-cli/2.1.322`、`x-app: cli`、
  `anthropic-beta: claude-code-20250219,oauth-2025-04-20`（启用 thinking 且非 forced adaptive 时追加
  `interleaved-thinking-2025-05-14`），并在 system 前加入 Claude Code identity block。
  注：Claude Code tool-name casing 归一化与完整 stealth 行为尚未实现（后续适配器补齐）。

### GitHub Copilot（provider id `github-copilot`）

对应上游 `github-copilot.ts`：

- 先提示 GitHub Enterprise URL/domain（留空为 `github.com`，可自动从 URL/域名规范化）。
- OAuth Device Flow：POST form `https://<domain>/login/device/code`（`client_id=Iv1.b507a08c87ecfe98`，
  `scope=read:user`），校验 `verification_uri` 仅允许 http/https；提示 user code 后以
  `urn:ietf:params:oauth:grant-type:device_code` 轮询 `/login/oauth/access_token`，处理
  `authorization_pending` / `slow_down` / 错误与超时。
- 用 GitHub access token GET `https://api.<domain>/copilot_internal/v2/token`（带 Copilot 固定 headers）
  获取 Copilot token 与 `expires_at`，有效期提前 5 分钟。
- GET 账号 `/models` 目录并按 picker/disabled/tool_calls 规则筛选 `availableModelIds`、
  `availableClassifierModelIds`（decisions 模型）；对 unconfigured 且可用的模型调用
  `POST /models/<id>/policy` 启用，并将成功项加入可用列表。
- 从 Copilot token 的 `proxy-ep` 推导 `baseUrl`（`proxy.` → `api.`；企业回退
  `https://copilot-api.<domain>`）；`applyAuth` 同时设置 apiKey 与 baseUrl。刷新复用 refresh token
  重新获取 Copilot token 与账号模型目录。

### Google AI Ultra plan（provider id `google-ai-ultra`）

对应上游 `google-ai-ultra.ts`：

- 需要单独的 Google `Desktop app` OAuth client（上游为 pi 批准的 client，不供 fork 复用）：
  通过 `PI_CPP_GOOGLE_AI_ULTRA_CLIENT_ID` / `PI_CPP_GOOGLE_AI_ULTRA_CLIENT_SECRET` 配置，缺失时明确报错。
- 授权 URL `https://accounts.google.com/o/oauth2/v2/auth`，scope 含
  `https://www.googleapis.com/auth/generative-language.peruserquota`；固定 loopback 随机端口
  `/oauth2callback`（10 分钟超时），PKCE S256 + state + nonce，先展示授权链接，再显示 Google
  Unpaid Services terms 提示与链接；支持回调与手动粘贴完整 URL 竞争。
- 生成 P-256（ES256）DPoP key（存为 `dpopKey` JWK `{kty,crv,x,y,d}`），token 端点
  `https://oauth2.googleapis.com/token` 使用 form + `DPoP` proof：
  - 授权码交换 proof 的 `jti = base64url(SHA-256(code))`；
  - 刷新 proof 使用随机 `jti`（24 字节 base64url），保存/复用 `dpopNonce`，支持
    `use_dpop_nonce` 与 `invalid_dpop_proof`（使用响应 `Date` 头校准 `iat`）各重试一次；
  - 拒绝 scope 缺失、ID token iss/aud/nonce/exp 校验失败；`invalid_grant`/`unauthorized_client`
    提示重新登录（`Run /login to sign in again.`）。
- `applyAuth` 添加 `Authorization: Bearer <access>` 请求头。纯 C++ 内嵌 P-256/ECDSA 签名
  （`pi/ai/p256.hpp`，无 OpenSSL 依赖）。


### Google AI Ultra Interactions 适配器（`google-interactions`）

对应上游 `google-interactions.ts` 与 `google-ai-ultra.ts`：

- 仅当模型中存在 `google-ai-ultra` 凭据且 registry 未定义该 provider 时，自动注册内置 5 个模型
  （`gemini-helium`、`gemini-4-hydrogen`、`gemini-4-neon`、`gemini-4-carbon`、
  `gemini-3.5-flash-lite`），含上下文窗口/上限/thinkingLevelMap 与 0 费用；用户 `models.json` 可覆盖。
- `POST <baseUrl>/interactions:createPerUserQuota`（默认 baseUrl
  `https://generativelanguage.googleapis.com/v1beta`），要求请求头含 `Authorization`（由 OAuth
  `applyAuth` 注入），缺失报 `No credentials for provider: ...`；发送无状态 `store:false`、`stream:true`。
- 请求体：`system_instruction`、`tools`（function/name/description/parameters）、
  `generation_config`（`thinking_level` + `thinking_summaries:"auto"`、`max_output_tokens`；不发温度等
  采样参数）、typed `input` steps（`user_input`、`thought`、`model_output`、`function_call`、
  `function_result`）。
- 历史回放：仅同 provider/api/model 的 assistant 保留 signed thought；跨模型回放丢弃 thinking，
  并在 function_call 前插入 `{"type":"thought","signature":"skip_thought_signature_validator"}`；
  consecutive assistant text 合并入同一 `model_output`；toolResult 文本/图片映射为 function_result。
- SSE 解码：`step.start`/`step.delta`/`step.stop`（`text`、`thought_summary`、`thought_signature`、
  `arguments_delta`）→ 文本/thinking/toolCall 事件；`interaction.completed` 映射
  `completed→stop`、`requires_action→toolUse`、`incomplete→length`，其他为 error，并记录
  `rawStopReason`/usage（`input = total_input_tokens - cached`、`output = total_output_tokens + thought`、
  `reasoning = thought`；无需 `total_cached_tokens` 字段的 cost）；`error` event 报错；
  `[DONE]` 忽略；未收到 `interaction.completed` 结束报
  `Google stream ended before interaction.completed`。
- HTTP 错误分类覆盖 allowance/not-on-plan/per-minute 429、400 不在套餐、401/403 scope/服务禁用/
  套餐提示，消息格式与上游一致（含 `Resets in ...`、`Learn more: https://ai.dev/connect`）。
  暂未实现请求级自动重试（由后续 Agent 自动重试统一处理）。

### Azure（`azure`：`azure-openai-responses` + `openai-completions`）

对应上游 `api/azure-openai-responses.ts`、`api/azure-openai-config.ts` 与 `providers/azure.ts`：

- 内置 provider 回退：存在 `azure` auth 凭据或 `AZURE_OPENAI_API_KEY` 且 models.json 未定义
  `azure` 时自动注册 6 个模型（`gpt-4o`、`gpt-4o-mini`、`gpt-5`、`gpt-5-mini`、`gpt-5.4`
  走 `azure-openai-responses`；`deepseek-v4-pro` 走 `openai-completions`），包含上游成本、
  contextWindow、输入模态、thinkingLevelMap 与 DeepSeek compat 配置。
- 端点解析（`pi/ai/azure.hpp`，环境变量先读 `provider.env` 再回退进程环境）：
  - base URL 顺序：`AZURE_OPENAI_BASE_URL` → `AZURE_OPENAI_RESOURCE_NAME`（生成
    `https://<resource>.openai.azure.com/openai/v1`）→ `model.baseUrl` → `provider.baseUrl`；
    缺失报 `Azure OpenAI base URL is required...`，无效 URL 报 `Invalid Azure OpenAI base URL: ...`。
  - `*.openai.azure.com` / `*.cognitiveservices.azure.com` / `*.ai.azure.com`（含
    `*.services.ai.azure.com`）根路径、`/openai`、`/openai/v1/responses` 归一化为 `/openai/v1`
    并丢弃 query；其他代理 URL 保持路径且保留 query。
  - 模型名默认用 model id，可用 `AZURE_OPENAI_DEPLOYMENT_NAME_MAP=model=deployment,...` 映射；
    `provider.env` 优先于进程环境。
- **Entra ID / Managed Identity**：`fillAzureCredential` 支持 `AZURE_OPENAI_AD_TOKEN` /
  `AZURE_AD_TOKEN` / `AZURE_ACCESS_TOKEN`、`AZURE_TENANT_ID`+`AZURE_CLIENT_ID`+`AZURE_CLIENT_SECRET`
  client credentials、`IDENTITY_ENDPOINT`+`IDENTITY_HEADER`（App Service/Functions）、
  `MSI_ENDPOINT`、`AZURE_OPENAI_IMDS_ENDPOINT`/IMDS；解析结果以 `authScheme: "entra"` 注入凭据。
  Responses 路径在 `authScheme=="entra"` 时发送 `Authorization: Bearer <token>` 且不附加 api-key。
- **Responses 路径**：请求 URL 为 `<base>/responses?api-version=<AZURE_OPENAI_API_VERSION 或 v1>`
  （已有 query 时追加 `&`）。API key 模式请求头强制 `api-key: <key>`（Entra 模式改为 Bearer，见上）。
  请求体复用 OpenAI
  Responses 转换（developer/system instruction、input、tools、`store:false`、`stream:true`、
  `max_output_tokens >= 16`、`prompt_cache_key` 截断 64 且支持 compat
  `promptCacheKeyMode:"disabled"`、reasoning effort/summary/include）；响应流复用 Responses SSE
  解码器与 usage/cost 计算。
- **OpenAI Completions 路径**（如 `deepseek-v4-pro`）：请求 URL 为 `<base>/chat/completions`，
  使用 Bearer Authorization（内置 provider 为 bearer；models.json 显式 `authScheme:"api-key"`
  仍支持 api-key）；body 的 `model` 使用 deployment 映射名但 assistant message 保留 catalog id。
  不发送 prompt cache 参数；支持 `supportsMidConvoSystemMessages`（保留会话中间 system 消息位置）；
  `supportsMidConvoToolAdditions` 当前为显式边界：接受 compat 字段但 transcript 无 per-message 工具声明，
  不生成 Kimi 风格 tools 系统消息，顶层 tools 列表保持权威；
  `requiresReasoningContentOnAssistantMessages`（assistant thinking 回放为 `reasoning_content`）、
  `thinkingFormat:"openai"`（顶层 `reasoning_effort`，off 省略）、`supportsDeveloperRole:false`
  （使用 system 而非 developer）。
- 错误格式：`Azure OpenAI API error (<status>): ...`；JSON `error` 对象输出其紧凑 JSON，
  否则使用 message 或 `<status> <body>` / `<status> status code (no body)`。

### Mistral Conversations 适配器（`mistral-conversations`）

对应上游 `api/mistral-conversations.ts` 与 `providers/mistral.ts`：

- 请求：`POST <baseUrl 去尾斜杠>/v1/chat/completions`（保留 baseUrl 路径前缀），要求 API key，
  否则报 `No API key for provider: <provider>`。
- 请求头：默认 `content-type: application/json`、`accept: text/event-stream`、
  `authorization: Bearer <key>`，`user-agent` 由统一 `identity` 生成（可被 provider/request headers
  覆盖）；随后 overlay 模型级 `Model.headers`（支持 `null` 删除同名默认/已有头、字符串覆盖）、provider headers
  （环境模板解析）与 request extraHeaders。
  开启 prompt caching 且未显式覆盖 `x-affinity` 时添加 `x-affinity: <sessionId>`。
- 请求体：`model`、`stream: true`、`messages`、`tools`（`function.strict` 当前固定 false）、
  `temperature`、`max_tokens`（request.maxTokens 或 model.maxTokens）、`prompt_cache_key`
  （sessionId 且 `PI_CACHE_RETENTION != "none"`）；推理控制按上游：
  - 有 `thinkingLevelMap`：非 off 映射到 `reasoning_effort`（未映射/空值回退 `"high"`），off 取
    `thinkingLevelMap.off`（null/缺失省略）；
  - 无 map 的 reasoning 模型：非 off 时发送 `prompt_mode: "reasoning"`；
  - 非 reasoning 模型不发送推理控制。
- 消息转换：
  - system：合并到首个 system（`supportsMidConvoSystemMessages` 为 true 时保留后续 system）；
  - user：纯文本输出字符串，含图片时输出 `text`/`image_url` data URL 数组；模型不支持图片时输出
    `(image omitted: model does not support images)`；
  - assistant：thinking → `{type:"thinking",thinking:[{type:"text",text}]}`、text、`tool_calls`
    （`prefix:false`、`index:0`、arguments 序列化为字符串），空消息省略；
  - toolResult：转 role `tool`，包含 error 前缀/图片省略提示、`tool_call_id`、`name`、内容数组；
  - toolCallId 归一化：非 alnum 去除，若恰好 9 位保留，否则按上游 `shortHash` 派生 9 位 alnum，
    并在 assistant tool call 与 tool result 间保持一致映射。
- SSE 解码：支持字符串或内容数组 delta（thinking/text、忽略空 delta）、分片 tool_calls、
  `id` 记录 `responseId`、usage 多种 cached token 字段形式（`prompt_tokens_details.cached_tokens` 等）
  与 cost 计算；stop reason 映射 `stop→stop`、`length/model_length→length`、
  `tool_calls→toolUse`，未知/`error` → Error 并保留 `rawStopReason` 及
  `Provider stopped with: <reason>`；缺少 finish reason 报
  `Mistral stream ended without a finish reason`。
- HTTP 错误格式：`Mistral API error (<status>): <body trimmed，最多 4000 字符>`。

### pi-messages 适配器（`pi-messages`）

对应上游 `api/pi-messages.ts`：Radius 网关与任何实现该协议的 `models.json` provider
（`"api": "pi-messages"`）。

- 请求：`POST <baseUrl 去尾斜杠>/messages`，要求 API key，否则报
  `No API key for provider: <provider>`。
- 请求头：`content-type: application/json`、`accept: text/event-stream`、
  `authorization: Bearer <key>`，统一 `identity` 头随后可被 provider/model/request headers 覆盖。
- 请求体：`{model, context, options}`：
  - `context.messages` 为 pi 原生消息（`TranscriptContext`）：`systemPrompt` 与 `tools` 折叠为
    首个 `{role:"system", content, toolsAdded?, timestamp:0}`；user/assistant/toolResult 的
    content 用 `text`/`thinking`/`image`/`toolCall` 块（assistant 带 api/provider/model、
    零 usage 与 `stopReason:"stop"` 以保证形状完整，toolResult 带
    `toolCallId`/`toolName`/`isError`）。
  - `options`：`temperature`、`maxTokens`、`reasoning`、`cacheRetention`（未设置时按
    `PI_CACHE_RETENTION=long` 映射）、`sessionId`、`toolChoice`（`auto|none|required` 或
    `{type:"function",function:{name}}`）。
- SSE 解码：`start`、`text_*`/`thinking_*`（`contentIndex` 由线上给出并索引 content 数组，
  越界即报错）、`toolcall_*`（delta 累积 JSON，`toolcall_end.toolCall` 为权威值）、
  `done`（`reason`: `stop|length|toolUse`，usage/responseId/responseModel/providerThinkingLevel）
  与 `error`（`aborted|error` + `errorMessage`）。`rewrite` 影响记录为
  `pi_messages_rewrite` 诊断；流结束仍无终止事件时报
  `<provider> stream ended without a terminal event`。
- HTTP 错误格式：`HTTP <status>: <error.message> (<error.code>)`（无 envelope 时退回 body，
  最多 4000 字符）。

### OpenRouter（provider id `openrouter`）

对应上游 `oauth/openrouter.ts`：

- 浏览器 PKCE 登录：authorize `https://openrouter.ai/auth` 带 `callback_url`（临时 loopback 端口
  `127.0.0.1:0`、随机 `/oauth/callback/<uuid>` 路径）、`code_challenge`/`code_challenge_method=S256`；
  回调与手动粘贴最终 URL/code/`code=...` 竞争完成。
- 用 authorization code + verifier POST `https://openrouter.ai/api/v1/auth/keys` 换永久 API key
  （字段 `code`、`code_verifier`、`code_challenge_method:"S256"`）；凭据保存
  `{"type":"oauth","access":key,"refresh":"","expires":9007199254740991}`。
- `refresh` 原样返回当前凭据；`applyAuth` 将 `access` 作为 API key。
- 覆盖变量：`PI_CPP_OAUTH_OPENROUTER_AUTHORIZE_URL`、`PI_CPP_OAUTH_OPENROUTER_TOKEN_URL`；
  callback host 沿用 `PI_OAUTH_CALLBACK_HOST`。

### Kimi Code（订阅，provider id `kimi-coding`）

对应上游 `oauth/kimi-coding.ts`：

- 默认 host `https://auth.kimi.com`（`PI_CPP_OAUTH_KIMI_HOST` / `KIMI_CODE_OAUTH_HOST` /
  `KIMI_OAUTH_HOST` 可覆盖）；client id `17e5f671-d194-4dfb-9706-5516cb48c098`。
- RFC 8628 device authorization：POST form `{client_id}` 到 `/api/oauth/device_authorization`，
  校验 `verification_uri`/`verification_uri_complete` 为 http(s) URL；轮询 `/api/oauth/token`
  （`authorization_pending`/`slow_down`/`expired_token`/`access_denied` 与 5xx 错误语义对齐）。
- token 响应需含非空 `access_token`/`refresh_token` 与正数 `expires_in`。
- refresh：POST form `grant_type=refresh_token`、`client_id`、`refresh_token`；429/5xx/传输失败最多
  3 次重试（1s/2s/4s 退避）；401/403 或 `invalid_grant` 立即失败并保留原文错误；
  `applyAuth` 写入 `Authorization: Bearer <access>` header。

### Meta（Muse 订阅，provider id `meta`）

对应上游 `oauth/meta.ts`：

- client id `1031625952748946`；POST form `client_id` 到
  `https://auth.meta.com/oidc/device/authorization/`，轮询 `/oidc/device/token/`（先 JSON 字段
  校验与 trusted URL 校验），获得 identity token。
- 将 identity token 作为 refresh 字段；POST JSON `{}` 到 `https://api.meta.ai/muse-code/key`
  （`Authorization: Bearer <identityToken>`、`x-api-version: 1.0.0`）换取约 24 小时有效的 API key
  作为 access；`applyAuth` 使用该 API key。
- refresh 重新调用 key mint；401/403 报
  ``Meta session expired (status N). Run `/login meta` to sign in again.``；
  缺少 `api_key` 但带 `action_url` 时报 `Meta did not issue an API key. Complete setup at <url>`。
- 覆盖变量：`PI_CPP_OAUTH_META_DEVICE_AUTHORIZATION_URL`、`PI_CPP_OAUTH_META_DEVICE_TOKEN_URL`、
  `PI_CPP_OAUTH_META_KEY_URL`。

### xAI（Grok/X 订阅，provider id `xai`）

对应上游 `oauth/xai.ts`：

- client id `b1a00492-073a-47ea-816f-4c329264a828`；POST form（`client_id`、`scope`、
  `referrer=pi`）到 `https://auth.x.ai/oauth2/device/code`；强制
  `verification_uri`/`verification_uri_complete` 为 `https://`（否则报
  `Untrusted verification URI in xAI OAuth response`）。
- 轮询 `https://auth.x.ai/oauth2/token`（device_code grant）；token 响应缺少 `expires_in` 时
  默认 3600s，`expires = now + expires_in*1000 - 5min`；refresh 时若响应省略 `refresh_token`
  沿用旧 refresh token（否则使用返回的新值）；`applyAuth` 使用 access 作为 API key。
- 覆盖变量：`PI_CPP_OAUTH_XAI_DEVICE_CODE_URL`、`PI_CPP_OAUTH_XAI_TOKEN_URL`。

### Radius Gateway（provider id `radius`）

对应上游 `oauth/radius.ts`、`providers/radius-config.ts`：

- gateway 默认 `https://radius.pi.dev`，优先取 `PI_CPP_OAUTH_RADIUS_GATEWAY`，否则取
  provider baseUrl（models.json 可配置）；请求使用 gateway origin 的 `/v1/oauth`（发现
  `authorizationEndpoint`）、`/v1/oauth/device`、`/v1/oauth/token`。
- 登录时选择 `browser`（推荐）或 `device-code`（`--no-browser` 自动选 device-code）；browser 使用
  PKCE S256 + state，回调默认监听 `127.0.0.1:1456/oauth/callback`（`PI_CPP_OAUTH_RADIUS_CALLBACK_PORT`
  可覆盖，被占用回退随机端口），支持粘贴完整 redirect URL；device-code 轮询支持
  `authorization_pending`/`slow_down`/`expired_token`/`access_denied`。可选 `product` 来自
  `PI_CPP_OAUTH_RADIUS_PRODUCT`（否则省略）。
- 凭据保存 `access`/`refresh`/`expires`（`now + expires_in*1000 - 60s`）、可选 `scope` 与
  `gateway`（gateway origin）。refresh/applyAuth 前校验 `credential.gateway` 与当前 gateway origin；
  不一致时报
  `This Radius sign-in is from <旧>, not <新>. Sign in to Radius again.`。
- OAuth flow 上下文：`OAuthLoginInteraction.providerBaseUrl` 传入 login；`OAuthFlow` 新增
  `refreshWithBaseUrl`/`applyAuthWithBaseUrl`，`ResolveOptions.configuredBaseUrl` 由 models.json/
  cli 传入，用于 gateway 配置与凭据 origin 校验。

### 测试/开发端点覆盖

为避免真实登录测试依赖外网，以下环境变量可覆盖内置 flow 的端点（仅用于测试/开发）：

- `PI_CPP_OAUTH_OPENAI_AUTHORIZE_URL`、`PI_CPP_OAUTH_OPENAI_TOKEN_URL`
- `PI_CPP_OAUTH_OPENAI_CODEX_AUTHORIZE_URL`、`PI_CPP_OAUTH_OPENAI_CODEX_TOKEN_URL`
- `PI_CPP_OAUTH_OPENAI_CODEX_DEVICE_USERCODE_URL`、`PI_CPP_OAUTH_OPENAI_CODEX_DEVICE_TOKEN_URL`
- `PI_CPP_OAUTH_ANTHROPIC_AUTHORIZE_URL`、`PI_CPP_OAUTH_ANTHROPIC_TOKEN_URL`、
  `PI_CPP_OAUTH_ANTHROPIC_CALLBACK_PORT`
- `PI_CPP_OAUTH_GITHUB_DEVICE_CODE_URL`、`PI_CPP_OAUTH_GITHUB_ACCESS_TOKEN_URL`、
  `PI_CPP_OAUTH_GITHUB_COPILOT_TOKEN_URL`、`PI_CPP_OAUTH_GITHUB_MODELS_BASE_URL`
- `PI_CPP_OAUTH_GOOGLE_AUTHORIZE_URL`、`PI_CPP_OAUTH_GOOGLE_TOKEN_URL`
- `PI_CPP_OAUTH_OPENROUTER_AUTHORIZE_URL`、`PI_CPP_OAUTH_OPENROUTER_TOKEN_URL`
- `PI_CPP_OAUTH_KIMI_HOST`（及上游 `KIMI_CODE_OAUTH_HOST`/`KIMI_OAUTH_HOST`）
- `PI_CPP_OAUTH_META_DEVICE_AUTHORIZATION_URL`、`PI_CPP_OAUTH_META_DEVICE_TOKEN_URL`、
  `PI_CPP_OAUTH_META_KEY_URL`
- `PI_CPP_OAUTH_XAI_DEVICE_CODE_URL`、`PI_CPP_OAUTH_XAI_TOKEN_URL`
- `PI_CPP_OAUTH_RADIUS_GATEWAY`、`PI_CPP_OAUTH_RADIUS_CALLBACK_PORT`、`PI_CPP_OAUTH_RADIUS_PRODUCT`
- `PI_CPP_OAUTH_CALLBACK_PORT`（覆盖 1455 回调端口）、`PI_OAUTH_CALLBACK_HOST`

## Cloudflare（AI Gateway / Workers AI）

- **认证与凭据**（`src/runtime/src/auth.cpp`、`auth_cli.cpp`）：
  - `CLOUDFLARE_API_KEY` 来自 auth.json `api_key.key` 或环境变量；`CLOUDFLARE_ACCOUNT_ID`
    与 AI Gateway 的 `CLOUDFLARE_GATEWAY_ID` 优先取凭据 `env`，缺失时回退环境变量；
    缺任一必需字段时 `not_ready/credentials_not_configured`。
  - `pi auth login cloudflare-workers-ai --api-key` 依次询问 API key、account ID；
    `cloudflare-ai-gateway` 额外询问 gateway ID，并写入 `{"type":"api_key","key":...,
    "env":{...}}`。
  - AI Gateway 认证使用 `cf-aig-authorization: Bearer <key>`，同时抑制适配器默认的
    `Authorization` 与 `x-api-key`（后端通过 `ProviderConfig.suppressedHeaders` 生效）。
- **URL 占位符**：模型/baseUrl 中的 `{CLOUDFLARE_ACCOUNT_ID}`、
  `{CLOUDFLARE_GATEWAY_ID}` 在请求构建时用 `ProviderConfig.env`（由凭据 env 写入）或环境变量
  物化；缺失时保留原占位符（对齐上游 `cloudflareStreams`）。
- **协议/兼容**：
  - `openai-completions`：Cloudflare AI Gateway 默认 `max_tokens`、禁用 `reasoning_effort`；
    支持模型 `compat.supportsDeveloperRole`、`compat.maxTokensField`、
    `compat.supportsReasoningEffort`、`compat.requiresNonNullAssistantContent`；
    `compat.sendSessionAffinityHeaders` 发送 `session_id`/`x-client-request-id`/
    `x-session-affinity`（OpenRouter 格式为 `x-session-id`）；`PI_CACHE_RETENTION=none` 跳过。
  - `anthropic-messages`：兼容 Cloudflare Claude gateway，支持 `cf-aig-authorization` + 抑制
    `x-api-key`/`Authorization`，以及 `compat.sendSessionAffinityHeaders` 的
    `x-session-affinity`（OpenRouter 为 `x-session-id`）。
  - `openai-responses`：占位符物化后走 `<gateway>/openai/responses`，沿用 session 头。
- **内置模型回退**（`src/runtime/src/config.cpp`）：当 registry 无对应 provider 且已配置凭据
  （auth.json 条目或完整环境变量）时，注册 `cloudflare-workers-ai` 与 `cloudflare-ai-gateway`
  各 2 个 GLM-5.3 模型（与上游 models.json 的 api/baseUrl/cost/compat/thinkingLevelMap 对齐）。
- **测试**：`tests/test_ai_client.cpp::testCloudflare` 覆盖 URL 物化/保留、Gateway 的
  OpenAI Responses/Anthropic/Completions 请求头与 body、Workers AI Bearer 与
  `requiresNonNullAssistantContent`；`tests/rpc_test.py::test_cloudflare` 覆盖两个 provider 的
  端到端 RPC prompt、session 头、gateway 认证与 `auth login/check/print-api-key` 及内置模型列表。
- **已知限制**：内置目录来自 pi-ai 1.11.0 生成数据（Workers AI 14 / AI Gateway 50 模型），仍保留
  少量 legacy GLM-5.3 合成模型兼容；`cloudflare-ai-binding`
  （Worker `env.AI.fetch` 通道）与图像/分类模型（System One Clef/Jev、Workers AI 图像生成）
  尚未实现；未实现 Cloudflare AI Gateway 的 grammar tools/cache_control 全量 compat 与多形态
  thinkingFormat；`openai-completions` 已补齐 `prompt_cache_key`/`prompt_cache_retention`/
  Anthropic cache_control/grammar custom tools/strict schema 与 session affinity 矩阵；未对真实
  Cloudflare API 实机验收。

## llama.cpp（本地 router）

- **配置与认证**（`src/ai/include/pi/ai/llama_cpp.hpp`、`src/ai/src/llama_cpp.cpp`、
  `src/runtime/src/auth.cpp`、`auth_cli.cpp`）：
  - server URL 来自 auth.json `llama.cpp` credential 的 `env.LLAMA_BASE_URL`，否则回退环境变量
    `LLAMA_BASE_URL`；未配置时 `auth check` 返回 `not_ready/credentials_not_configured`。
  - URL 归一化：仅允许 http/https，去除 query/fragment、尾斜杠与尾 `/v1`；推理 baseUrl 为
    `<serverUrl>/v1`。
  - API key 取 credential `key`（支持 `!command`/env 展开），否则 `LLAMA_API_KEY`，否则默认
    `"local"`；source 为 `stored credential` 或 `LLAMA_BASE_URL`。
  - `pi auth login llama.cpp` 依次询问 server URL（默认 `http://127.0.0.1:9931` 或
    `LLAMA_BASE_URL`）与可选 API key，调用 router `GET /models` 验证可达后保存
    `{"type":"api_key","key"?:...,"env":{"LLAMA_BASE_URL":...}}`。
- **动态模型目录**：
  - `loadConfig` 在 registry 无 `llama.cpp` 且存在 server URL 时调用 `GET /models`（3s 超时），
    解析 router catalog；请求失败打印诊断并跳过注册。
  - 可选模型规则对齐上游：`loaded`/`sleeping` 总是可选；`unloaded` 仅在 `GET /props` 报告
    `models_autoload:true` 且 `status.failed` 为 false 时可选；`failed` 不可选。
  - 仅 chat 模型进入 provider；纯 decision 模型（`architecture.output_modalities` 仅含
    `decisions`）暂不提供。
  - loaded/sleeping 模型逐个请求 `GET /props?model=<id>&autoload=false` 读取 thinking 能力：
    - `chat_template_caps.reasoning_effort_levels` 含任一 effort 等级 -> `thinkingFormat:
      "chat-template"`，`chatTemplateKwargs` 使用 `thinking.enabled`/`thinking.effort` 变量，
      `thinkingLevelMap` 按可用等级映射（含 `none` 时 off -> `none`，缺失等级为 null）；
    - 否则 `chat_template` 文本包含 `enable_thinking` -> `thinkingFormat:
      "qwen-chat-template"`，`thinkingLevelMap` 为 off/medium；
    - 否则非 reasoning。
  - 上下文窗口优先级：`meta.n_ctx` -> `status.args` 的 `--ctx-size`/`-c`/`-ctx` ->
    `meta.n_ctx_train`/`context_length` -> 默认 128000；`maxTokens = contextWindow`。
  - 模型元数据：api `openai-completions`，cost 全 0，input 根据 `architecture.input_modalities`
    是否含 `image` 设 text/image，compat 设 `supportsStore:false`、`supportsUsageInStreaming:true`、
    `supportsStrictMode:false`、`maxTokensField:"max_tokens"`、`supportsReasoningEffort:false`。
- **`openai-completions` thinkingFormat 支持**：
  - `qwen-chat-template`：发送 `chat_template_kwargs: {"enable_thinking": <effort 非空>,
    "preserve_thinking": true}`；
  - `chat-template`：按 `compat.chatTemplateKwargs` 解析 `$var`（`thinking.enabled` 布尔、
    `thinking.effort` 经 `thinkingLevelMap` 映射；`omitWhenOff`/null 省略；无映射时回退原始等级），
    空对象不发送；两者均不发送顶层 `reasoning_effort`。
- **测试**：`tests/test_ai_client.cpp::testLlamaCpp` 覆盖 URL 归一化、catalog 解析与过滤、
  autoload、contextWindow/thinking 推导、OpenAI Completions 请求体（两种 thinkingFormat 的
  high/off 映射、`max_tokens`、无 store）、错误 catalog 与不可达错误；
  `tests/rpc_test.py::test_llama_cpp` 覆盖基于 auth.json 的自动发现、RPC prompt（off/high 请求校验）、
  `--list-models`、`auth check/print-api-key`、`auth login llama.cpp` 与空 key 默认 `local`。
- **已知限制**：未实现上游内置扩展的 `/llama` 下载/加载/卸载管理 UI 与 `llama-cpp-classify`/
  `typesafe-system-one` 分类模型；模型目录仅在加载配置时刷新、无 SSE 实时刷新/持久化缓存；
  `/props` 失败时该模型降级为非 reasoning；`chat_template_kwargs` 仅支持当前内置的两种格式。

## 已知限制与后续

- 统一 `identity`：`src/ai/src/identity.cpp` 实现 ClientIdentity/UA/attribution/OpenCode session 头；
  所有 HTTP 适配器接入，RPC 默认 coding-agent identity，`PI_ATTRIBUTION` 可覆盖 attribution。
- 已内置 flow：`openai`、`openai-codex`、`anthropic`、`github-copilot`、`google-ai-ultra`、
  `openrouter`、`kimi-coding`、`meta`、`xai`、`radius`；均以 mock 端点覆盖登录/刷新/applyAuth。
- `openai-codex-responses`、`google-interactions`、`azure-openai-responses`、
  `mistral-conversations`、`pi-messages`、Cloudflare（AI Gateway / Workers AI）与 llama.cpp 本地 provider
  集成已实现；图像/分类模型 API 与工具/RPC 已实现；完整内置模型目录（44 provider / 1964 模型）
  已内嵌，支持 models.json overrides 与 `models-store.json`/`pi-cpp update models` 刷新。
  Mistral 使用内置目录回退并保留 models.json 覆盖；strict tool 采样 opt-in、
  toolChoice/responseFormat/randomSeed/topP 等 Mistral 选项未暴露在 StreamRequest；
  `pi-messages` 的 `debug=1`（rewrite 调试元数据）与请求级 `onPayload` 改写未暴露在 StreamRequest；
  请求级重试已由 StreamClient 统一提供（可配置 `retry.provider.*`）。
- Anthropic OAuth 已支持 Bearer/beta/system identity 与 Claude Code tool-name casing 归一化/回写
  （`compat.claudeCodeToolNames=false` 可关闭）。
- GitHub Copilot 已按内置目录 + 凭据 `availableModelIds`/`availableClassifierModelIds` 过滤（目录外
  账户模型合成兼容条目）；HTTP 批量策略更新 429/Retry-After 仍未统一重试。
- Google AI Ultra 未内置 pi 的获批 client，需要部署者配置自己的 client（与上游 fork 要求一致）。
- 无 RPC 侧 `/login` 交互流程（TUI 本地 `/login` 已实现）；/logout、外部账户模型列表（除 GitHub
  Copilot 与 OpenRouter 外）刷新仍受限；`openai-codex`、`google-ai-ultra` 等内置 provider 的模型目录
  始终存在，但仅在凭据可用时进入可用模型列表。
- Google Interactions 已支持 `tool_choice` 透传、thinking 级别钳制、服务端工具步骤
  （search/code_execution/url_context 步骤转换为文本输出）展示与 429 final/非 final 分类
  （allowance/not-on-plan 不重试）；暂未实现温度等采样参数与 WebSocket/更多 Google API 特性；
  跨 provider orphaned tool call 自动补空结果等 transformMessages 细节仅在 Google Interactions
  侧实现 thinking 回放规则。
- Azure 已适配 `azure-openai-responses` 与 `azure/openai-completions`（内置 pi-ai 1.11.0 的 40 个
  Azure 模型 + 少量 legacy 合成条目；模型 tier 定价随目录保留）；
  新增 Entra ID/Managed Identity 凭据链：`AZURE_OPENAI_AD_TOKEN` / `AZURE_ACCESS_TOKEN`、
  `AZURE_TENANT_ID`+`AZURE_CLIENT_ID`+`AZURE_CLIENT_SECRET` client credentials、
  `IDENTITY_ENDPOINT`+`IDENTITY_HEADER`、`MSI_ENDPOINT`、`AZURE_OPENAI_IMDS_ENDPOINT` IMDS；
  获取到的 bearer token 通过 `authScheme: "entra"` 供 `azure-openai-responses` 发送
  `Authorization: Bearer`（不再附加 `api-key`），completions 仍按 Bearer 发送；`AZURE_OPENAI_API_KEY`
  与 auth.json 中的 API key 行为保持不变。请求级重试由 StreamClient 统一提供。
- MCP OAuth 已实现（`mcp-auth.json`、`mcp login/logout/list`、DCR/预注册客户端、PKCE/回环/手动回调、proactive/401 刷新）；仍不支持 CIMD 与 session 内 step-up scope 浏览器流程，详见 `docs/mcp.md`。
- 真实账号登录未在本机验收（按用户要求以 mock/logic 验证为准）；mock 测试覆盖回调/手动/设备码/
  DPoP 重试与刷新、JWT/ID token 校验及错误路径。

## 图像生成与分类模型（C++ AI API）

`pi-cpp-ai` 新增图像生成与分类模型契约及协议实现，模型类型通过 `models.json` / `models-store.json`
条目的 `type` 字段区分（默认 `"chat"`）：

- `"image"`：`Model.type = "image"`，解析 `input`/`output` modalities 与模型级 `headers`；
  运行时聊天模型选择/`--list-models` 只使用 `chatModels()`，不会混入图像/分类模型。
- `"classifier"`：`Model.type = "classifier"`，解析 `input`（含 `"image"` 时允许图片输入）。

### 图像生成（`pi/ai/image_generation.hpp`）

- `generateImages(model, input, options)` 一次性生成，失败返回 `AssistantImages` 且
  `stopReason = "error"`/`"aborted"`（不抛异常，除非内部未捕获异常则转为 error）。
- 支持 API：
  - `openrouter-chat-images`：`POST {baseUrl}/chat/completions`，`stream:false`、`modalities`
    依据模型 `output` 含 `text` 与否、`image_config.aspect_ratio`/`image_size`；
    解析 `choices[0].message.content` 与 `images[].image_url`（data URL）、`finish_reason`、
    responseId、usage（含 cached/cache_write/reasoning/image_tokens 与 OpenRouter 报表成本）。
  - `openrouter-images`：`POST {baseUrl}/images`，`prompt`（文本拼接且非空校验）、
    `response_format:"b64_json"`、`aspect_ratio`、`resolution`、`input_references`；
    解析 `data[].b64_json`（支持 data URL 或 `media_type`）与 usage（允许直接 `usage.cost`）。
  - `pi-image`：`POST {baseUrl}/image`，请求 `{model, context:{input}, options?}`，
    支持 `aspectRatio`/`size`/`sessionId`/`metadata`；校验模型 `input` 是否支持图片；
    解析 `{output, usage?, responseId?}`，`usage` 遵循 pi canonical（含 provider cost 信任）。
- `ImagesOptions` 支持 `apiKey`、headers、`aspectRatio`、`size`、`sessionId`、`metadata`、
  `timeoutMs`、取消回调；未指定 apiKey 时按 provider 环境变量解析。
- `assistantImagesToJson` 输出 wire 形状便于扩展/测试。

### 分类（`pi/ai/classifier.hpp`）

- 公共类型：`ClassifierQuestion`（`choice` criteria 有序 map / `score` 列表 / `bool` criteria）、
  `ClassifierContext {state, images?, questions}`、`ClassifierAnswer`（choice/score/bool）、
  `ClassifierResult`、`ClassifierOptions {apiKey, headers, sessionId, temperature, env, timeoutMs}`。
- `classify(model, context, options)` 失败同样以 `stopReason "error"/"aborted"` 返回结果。
- 支持 API：
  - `pi-decision`：`POST {baseUrl}/decision`，请求 `{model, context:{state,images?,questions}, options?}`；
    严格校验答案类型、choice 概率键/区间、score 范围、bool/confidence 区间与缺失答案。
  - `openai-decisions`：`POST {baseUrl}/decisions`，`state` 为 JSON 文本；带图片时 input 为
    user message `input_text` + 最多 128 个 `input_image` data URL；choice/score/predicate 映射，
    bool predicate 将 true/false 含义附加 instructions；解析 `answers` 数组（含 refusal -> 错误）、
    usage `input_tokens/output_tokens`；504 使用专用错误文案。
  - `typesafe-system-one`：`POST {baseUrl}/systemone`，请求 `{model, state, questions, assets?/images?}`；
    bool 问题 wire 类型 `noul`、答案字段 `noul`；图片三种形态（`assets` + opt-in 头
    `TypeSafe-Danger-Zone-Images`、`images` data URL、`state-image-urls` 前缀），由
    `compat.imageInput` 或 provider/baseUrl 自动检测。
  - `cloudflare-workers-ai-system-one`：`POST <baseUrl>/run`（物化 `{CLOUDFLARE_ACCOUNT_ID}`），
    请求 `{model, input:{state, questions, images?}}`；Clef 使用最多 4 张 PNG/JPEG/WebP data URL，
    TypeSafe Jev 使用 assets（无 opt-in 头）；解析 Cloudflare `{success,result}` 包装（含第三方
    run record `state:"Completed"` 与错误 errors 消息）；answers/usage 同 System One。
  - `llama-cpp-classify`：本地 llama-server 分类 fallback：
    - `POST /tokenize` 解析标签单 token（带换行再测、缓存按 root/model/label）；
    - `POST /apply-template` 使用模型 chat template 且 `enable_thinking:false`，闭合 `<think>`；
    - `POST /completion` `n_predict:1`, 预采样 `n_probs`（初始 `max(256,16*labels)`，不足升级
      4096/32768）、`temperature:0`，softmax 标签 logprobs（按 options.temperature 缩放）；
    - 支持 choice 2..62、score 2..10、bool Yes/No；返回 peak confidence / 期望 score / bool 概率；
    - 图片输入与非法 temperature 在请求前报错。
- `ClassifierQuestion::toJson` / `ClassifierContext::toJson` / `ClassifierResult::toJson` 提供 wire
  转换；模型级 headers、cancel/超时、usage cost 计算与 `Pi Decision` canonical usage 均支持。

### 已知限制

- 图像/分类 API 已接入 RPC 命令（`generate_images`/`classify`）与 Agent 工具（见
  `docs/media-tools.md`）；尚未接入扩展宿主高层 API 或核心 codemode 脚本入口（pi-cpp 不实现核心
  codemode JS 脚本运行时；上游通过扩展/codemode 的 `models.*` 调用这些模型）。
- 未内置完整图像/分类模型目录回退（依赖 models-store/models.json 自定义条目）；未实现
  `openrouter-chat-images` 的 `onPayload`/`onResponse` hooks 与请求级重试（默认 0 次）；
  System One 对 OpenRouter/Vercel/OpenCode 的 provider 专属检测只覆盖 provider/baseUrl 规则；
  `imageOutput` cost 定价依赖模型 `cost.imageOutput`；未对真实 OpenRouter/OpenAI/Cloudflare/
  TypeSafe/llama.cpp 服务实机验收。

## 内置模型目录、models.json overrides 与网络刷新

- **内置目录**：`src/runtime/src/builtin_catalog_data.inc` 由 `scripts/generate_builtin_catalog.py`
  从 pi-ai 1.11.0 模型数据生成（44 provider / 1964 模型，含 chat/image/classifier 与 compat、
  thinkingLevelMap、inputLimits、cost tiers 等字段）。`builtin_catalog.cpp` 在首次访问时按顶层
  provider 分片解析内嵌 JSON（逐 provider 构建并释放临时对象，避免一次性整份目录 DOM），转换为
  `ProviderConfig`；`Model.raw` 以紧凑形式只保留类型化字段之外的兼容扩展字段
  （`compat`、`thinkingLevelMap`、`promptCache`、`inputLimits`、`samplingParams`、`headers`、
  `baseUrl`、非标准 `cost` 字段及未知键等），需要完整模型 JSON 时通过 `modelToFullJson()` 重建。
  `loadConfig` 将这些只读 provider 以共享条目注册到 `ModelRegistry`（`addSharedProvider`）；
  registry 复制共享 provider，仅在凭据解析结果或 models.json/扩展覆盖实际改变某个 provider 时
  复制该 provider（写时复制）。只有凭据解析成功（env/auth.json/models.json apiKey/OAuth）或
  models.json 显式配置的内置 provider 才进入可用模型列表。未配置凭据的 provider 仍可通过显式
  `--provider/--model` 选择（配合 `--api-key`）。
- **models.json 叠加**：
  - provider 级 `name`/`baseUrl`/`api`/`apiKey`/`authScheme`/`authHeader`/`headers`/`compat` 覆盖
    内置 provider；`baseUrl` 应用于其全部模型（`oauth: "radius"` 除外），`compat` 与模型自身 compat
    深度合并；
  - `models` 中的自定义条目按 type/id 替换或追加，缺省 api/baseUrl 依次从同 id/同 api 模型与 provider
    继承，默认 input `["text"]`、聊天下 contextWindow 128000/maxTokens 16384、cost 0；
  - `modelOverrides`（chat）、`imageModelOverrides`、`classifierModelOverrides` 最后应用；合并前先
    通过 `modelToFullJson()` 还原完整模型 JSON（保证 partial cost/compat/thinkingLevelMap 等合并
    保留目录原值），解析后重新生成紧凑 raw。支持
    `name`、`input`、`inputLimits`（images.resize 深度合并）、`cost` 部分字段、`headers`、
    `reasoning`、`thinkingLevelMap`、`promptCache`、`contextWindow`、`maxTokens`、`samplingParams`、
    `samplingParamsByThinkingLevel`、`compat`（嵌套对象合并）、image `output` 与 classifier
    `contextWindow`/`compat`。
- **models-store.json 与刷新**：`models-store.json` 按 provider 存储 `{models,lastModified,checkedAt,etag}`。
  内置 provider 只在 `lastModified` 新于内置目录生成时间（`2026-12-21T22:00:08.926Z`）时用存储模型
  合并/覆盖；OpenRouter 的个性化条目（无 lastModified）非空时直接替换内置 OpenRouter 目录。
  `pi-cpp update models` 对每个已配置凭据的内置 provider 请求
  `/api/models/providers/<id>?types=chat,image,classifier`，支持 `ETag`/`If-None-Match`（304 只更新
  `checkedAt`）、404/501 缓存空目录、瞬时失败保留旧条目与校验器；OpenRouter 额外拉取
  `/models/user` 按可用模型过滤并用账号价格/上下文更新；GitHub Copilot 登录后按
  `availableModelIds`/`availableClassifierModelIds` 过滤内置目录。
- **默认模型**：未指定 CLI/settings 模型时优先使用各 provider 的上游默认模型（`defaultModelPerProvider`），
  再回退首个可用聊天模型。
- **真实 provider E2E**：`scripts/real_provider_e2e.py` 按 `OPENAI_API_KEY`/`ANTHROPIC_API_KEY`/
  `GEMINI_API_KEY`/`OPENROUTER_API_KEY`/`MISTRAL_API_KEY`/`GROQ_API_KEY`/`DEEPSEEK_API_KEY`/
  `XAI_API_KEY`/`CEREBRAS_API_KEY`/Azure env 自动选择 provider，未配置 key 的 provider 跳过；
  支持 `PI_E2E_PROVIDERS`、`PI_E2E_MODEL_<PROVIDER>`、`--agent-dir`（OAuth `auth.json`）、
  `--json-out`、`--dry-run`。
  `--dry-run` 在凭据检查之前为每个选中 provider 输出 `would-run` 计划（模型、鉴权方式、已配置/
  缺失的凭据与必需环境变量、OAuth `authStoreAvailable`），不发网络请求、不启动子进程；
  缺少真实 key/OAuth 时也可用于验证脚本与 CI 流程。
  手动触发 `.github/workflows/real-provider.yml` 时可选择 `dry_run` 输入。
  完整凭据矩阵、命令与验收记录模板见 [acceptance-runbook.md](acceptance-runbook.md)。

## models.json 配置值解析（`!command` / 环境变量 / headers）

- `models.json` 中 provider `apiKey`、provider/model `headers` 的值支持：
  - `$NAME` / `${NAME}` 环境变量插值（`$$` -> 字面 `$`，`$!` -> 字面 `!`；缺失变量报错）
  - 前导 `!command`：通过 `/bin/sh -c`（Windows `cmd /c`）执行，10s 超时，读取 stdout 并 trim；
    非零退出、超时、空输出均报错
- 解析时机与缓存：
  - `auth.json` 内 stored api_key 的 `$NAME`/`!command` 仍在进程内缓存
  - `models.json` 的 provider `apiKey` 为 `!command` 时**不在启动/check 阶段执行**，
    `auth check` 直接视为 `ready`（source `models.json`）；每次请求时无缓存执行；
    `auth print-api-key` 也会无缓存执行并输出结果
  - provider/model headers 在每个请求构建时无缓存解析；解析失败抛错并附带 header 名
- Header 覆盖顺序：适配器默认 headers（含统一 `identity` User-Agent/attribution）→ provider `headers` → model `headers` → request extraHeaders；
  模型级 `headers` 值为 `null` 时删除同名（大小写不敏感）已有 header（对齐上游 `ProviderHeaders`/Mistral `applyMistralHeaderOverrides` 的 null suppression 语义；
  上游 `models.json` schema 只声明字符串，但运行时 header 合并支持 `null`），字符串值覆盖；
  Cloudflare/Copilot 等由认证流程注入的 headers 通过同一覆盖机制生效
- 兼容性：`models.json` 自定义 provider/model 的 `baseUrl`、`api`、`apiKey`、`headers`、
  `type`/`input`/`output`、model `headers` 均已支持；provider `env` 供 Cloudflare/llama.cpp 等模板使用


## Google Vertex ADC / OAuth 凭据

- 认证解析优先级：
  1. 存储/环境 API key：`GOOGLE_CLOUD_API_KEY`（仍走 Vertex Express API key 路径，`x-goog-api-key`）
  2. Application Default Credentials（ADC）：
     - 凭据文件：`GOOGLE_APPLICATION_CREDENTIALS`（auth.json credential env 或环境变量），
       否则默认 `~/.config/gcloud/application_default_credentials.json`（Windows 为
       `%APPDATA%\gcloud\application_default_credentials.json`）
     - 必须同时提供项目 `GOOGLE_CLOUD_PROJECT` / `GCLOUD_PROJECT` 与位置 `GOOGLE_CLOUD_LOCATION`
       （auth.json credential env 优先，其次环境变量）
- 支持的 ADC 文件类型：
  - `authorized_user`：用 `client_id` / `client_secret` / `refresh_token` 向 `token_uri`
    （默认 `https://oauth2.googleapis.com/token`）刷新 access token
  - `service_account`：使用 `client_email` + `private_key` 构造 RS256 JWT bearer assertion
    （依赖可选 OpenSSL；CMake 找到 OpenSSL 时启用，否则返回明确错误）
  - `quota_project_id` 或环境变量 `GOOGLE_CLOUD_QUOTA_PROJECT` 会作为 `x-goog-user-project` 发送
- 无凭据文件且检测到 Google Cloud 环境时回退 GCE metadata server
  （`GCE_METADATA_HOST` / `GCE_METADATA_IP` / `METADATA_SERVER_DETECTION=assume-present` 等，
  header `Metadata-Flavor: Google`）；access token 进程内缓存至过期前 5 分钟
- 请求 URL：
  - 自定义 baseUrl（不含 `{location}`）用于集合作用域：
    `<base>/v1/publishers/google/models/<id>:streamGenerateContent?alt=sse`
  - 默认/模板 baseUrl 使用项目路径：
    `https://<location>-aiplatform.googleapis.com/v1/projects/<project>/locations/<location>/publishers/google/models/<id>:streamGenerateContent?alt=sse`
    （`location=global` 用 `https://aiplatform.googleapis.com`；`us`/`eu` 用
    `https://aiplatform.<location>.rep.googleapis.com`）
  - ADC 请求使用 `Authorization: Bearer <access_token>`，不发送 `x-goog-api-key`
- `pi auth login google-vertex` 提供与上游对应的三种方式：
  1. Google Cloud API key → 保存 `{type:"api_key", key}`
  2. Application Default Credentials → 询问 project/location，保存 env-only credential
  3. Service account credentials file → 询问 project/location/文件路径，保存
     `GOOGLE_APPLICATION_CREDENTIALS` 到 credential env
- `pi auth check/print-api-key --provider google-vertex` 在 ADC 模式返回合成标记
  `gcp-vertex-credentials`（与上游 `GCP_VERTEX_CREDENTIALS_MARKER` 对齐）
- 测试：`tests/test_ai_client.cpp::testGoogleVertexAdc` 覆盖 authorized_user 刷新、刷新失败错误、
  service_account RS256 JWT、项目/位置缺失错误、Bearer token 与 quota header；
  `tests/rpc_test.py::test_google_vertex_adc` 覆盖 auth check/print-api-key、RPC 端到端请求、
  `auth login google-vertex` 的 ADC 与 API key 路径

已知限制：
- 未实现 `impersonated_service_account`、`external_account`、`external_account_authorized_user`
  及 executable 凭据源
- service_account 的 RS256 签名依赖可选系统 OpenSSL；无 OpenSSL 的构建会明确报错
- metadata server 回退代码已实现但尚未用 mock 端到端覆盖
- Vertex 仍使用 REST `streamGenerateContent` 而非官方 SDK；未实现 Gemini 专用工具严格模式差异、
  `thinkingConfig` 的所有 SDK 边界细节

## Amazon Bedrock 完整凭据链与认证（`amazon-bedrock`）

对齐上游 `providers/amazon-bedrock.ts`、`env-api-keys.ts` 与 AWS SDK 默认 provider chain：

- **认证解析优先级**（`auth.cpp` / `bedrock.cpp`）：
  1. auth.json stored API key 非空 → 作为 Bearer token（`Authorization: Bearer <key>`）
  2. `AWS_BEARER_TOKEN_BEDROCK` → Bearer token
  3. `AWS_PROFILE` / stored credential `env.AWS_PROFILE` → shared config profile
  4. `AWS_ACCESS_KEY_ID` + `AWS_SECRET_ACCESS_KEY`（可含 `AWS_SESSION_TOKEN`、
     `AWS_CREDENTIAL_EXPIRATION`）→ SigV4
  5. `AWS_CONTAINER_CREDENTIALS_RELATIVE_URI` / `AWS_CONTAINER_CREDENTIALS_FULL_URI`（ECS/EKS）
  6. `AWS_WEB_IDENTITY_TOKEN_FILE` + `AWS_ROLE_ARN`（IRSA）
  7. EC2 IMDSv2（`AWS_EC2_METADATA_SERVICE_ENDPOINT`；`AWS_EC2_METADATA_DISABLED` 可禁用）
- **Shared config / credentials 文件**（`pi/ai/aws_auth`）：
  - 支持 `AWS_CONFIG_FILE`、`AWS_SHARED_CREDENTIALS_FILE`、`HOME` 默认路径；
    解析 `[default]`、`[profile name]`、`[sso-session name]`，credentials 文件覆盖 config
  - Profile 凭据类型：静态 key、`role_arn` + `source_profile`（递归 + 循环检测）、
    `role_arn` + `credential_source`（`Environment` / `Ec2InstanceMetadata` / `EcsContainer`）、
    `role_arn` + `web_identity_token_file`、`credential_process`（Version 1）、
    `login_session`（`~/.aws/login/cache/<sha256>.json`）、`sso_*` / `sso_session`
    （`~/.aws/sso/cache/*.json` 缓存 token + `GetRoleCredentials`）
  - STS `AssumeRole` 使用 SigV4 签名；`AssumeRoleWithWebIdentity` 不带 Authorization 头；
    `AWS_ENDPOINT_URL_STS` / `AWS_ENDPOINT_URL_SSO` / `AWS_ENDPOINT_URL` 可覆盖端点
  - 临时凭据进程内缓存，过期前 5 分钟刷新（`clearAwsCredentialCache()` 供测试/重载）
  - ECS container 支持 `AWS_CONTAINER_AUTHORIZATION_TOKEN` /
    `AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE`
  - IMDSv2：PUT `/latest/api/token` -> GET role list -> GET role credentials
- **Region 解析**：ARN 内嵌 region > `AWS_REGION` > `AWS_DEFAULT_REGION` > profile `region` >
  标准 endpoint 内嵌 region > `us-east-1`；自定义 baseUrl（VPC/proxy）保留，标准
  `bedrock-runtime` endpoint 在配置 region/profile region 时按 region 重建
- **`AWS_BEDROCK_SKIP_AUTH=1`**：与上游一致使用 dummy credentials 进行 SigV4 签名（不发送真实凭据）
- **`pi auth login amazon-bedrock`**：
  - 交互选择 1) Bearer token（写 `key`）；2) AWS profile（写 `env.AWS_PROFILE`）；
    3) Existing AWS credential chain（写空 api_key credential）
  - `--api-key` 直接保存 Bearer token
  - `pi auth check --provider amazon-bedrock` 对 stored chain 或环境 AWS 凭据链返回 ready
- **测试**：
  - `tests/test_ai_client.cpp::testAwsCredentialChain` 覆盖 env keys、profile 优先、AssumeRole
    （签名 STS）、循环检测、`credential_process`、web identity、ECS container + token、
    IMDSv2、login cache、SSO cache、Bedrock adapter profile+STS 端到端签名请求
  - `tests/rpc_test.py::test_bedrock_auth_cli` 覆盖 auth check、交互/--api-key 登录、stored profile
    env 注入 RPC 请求并经由 STS + SigV4 完成 Bedrock 流式响应、logout、环境 Bearer
  - `tests/mock_http_test.py` 新增 `/sts`、`/ecs/creds`、`/imds/*`、`/sso/federation/credentials`、
    `/bedrock-profile/model/mock-model/converse-stream` mock 路由与签名校验

已知限制：
- Profile MFA（`mfa_serial`）返回明确错误，不支持交互输入 MFA code
- SSO 仅使用已有缓存 token；未实现过期 SSO token 的 OIDC refresh 流程（会提示重新 `aws sso login`）
- 未实现 AWS config 的 `credential_source` 中 `WebIdentityToken` 等所有 SDK 边角来源；
  `AWS_BEDROCK_FORCE_HTTP1`/代理环境变量等 Node SDK 特有选项不适用
- `model.requestMetadata`、guardrails、performance config 等 Bedrock 高级请求字段仍未实现；
  strict tool schema（`compat.supportsStrictMode` + `constrainedSampling`）、preferred strict
  的 400 降级重试/诊断、`cacheRetention`/`PI_CACHE_RETENTION`/`AWS_BEDROCK_FORCE_CACHE` cachePoint
  已在后续批次补齐
- 未对真实 AWS 账号/Bedrock 服务做端到端验收


## 设置、模型作用域与 thinking budgets（Phase 4B.4b）

- 支持 settings.json：`defaultThinkingLevel`（回退旧 `thinkingLevel`）、`modelThinkingLevels`、`thinkingBudgets`、`enabledModels`、`disabledProviders`。
- 启动模型选择优先级：显式 CLI model/provider > `enabledModels` 作用域首个匹配 > `defaultProvider/defaultModel` > 首个可用聊天模型。
- thinking 优先级：CLI `--thinking` > `--models`/`--model` 的 `:thinking` 后缀 > `modelThinkingLevels["provider/model"]` > `defaultThinkingLevel`；最终按模型 `reasoning`/`thinkingLevelMap` clamp。
- `--models` 支持逗号分隔模式、glob（`*`/`?`/`[...]`，对 `provider/id` 与 `id` 大小写不敏感）、`provider/model:level` / `model:level`；`enabledModels` 用于 `get_available_models`、`cycle_model`（`isScoped: true`）与 `--list-models` 过滤。
- `disabledProviders` 从可用模型选择、`--list-models`、`get_available_models` 与 `cycle_model` 中隐藏，但保留其凭据。
- `thinkingBudgets`（minimal/low/medium/high；xhigh/max 归一到 high）传递到 Anthropic、Bedrock、Google 及 OpenAI Completions 的 `chat-template thinking.budget` 与 `thinkingTokenBudgetField`（默认 `thinking_token_budget`，clamp 到 `max_tokens - 1024`）。
- GitHub Copilot 登录/刷新后根据凭据的 `availableModelIds` 注册内置 provider 模型列表（chat 模型；classifier 列表仅保存，尚未接入分类 API 调用路径）。

### 限制

- 模型作用域模糊匹配与上游仍有细节差异（自定义模型回退、ambiguous 诊断提示未完全实现）。
- `samplingParams`/`cacheRetention`/`metadata`/`timeoutMs` 已消费；OpenAI Completions/Responses
  已补齐 grammar custom tools、strict schema 转换与 fallback、Anthropic cache_control 标记
  （system/最后工具/最后对话消息）、prompt_cache_key/prompt_cache_retention/prompt_cache_options
  与 session affinity 格式矩阵；Google GenAI/Vertex 已补齐 Gemini 3 VALIDATED 工具模式、strict
  schema/const->enum 与 server-side executableCode/codeExecutionResult 输出；Anthropic/Bedrock
  strict-tool 降级诊断、Cloudflare/Bedrock cache/strict 已补齐（见下节）；剩余边缘见 GAPS。
- 账户模型列表覆盖 GitHub Copilot `availableModelIds` 与 OpenRouter `/models/user` 个性化；
  `pi-cpp update models` 负责其余内置 provider 的 pi.dev 目录刷新，实时网络与真实账户待实机验收。


## Provider compat 矩阵补全（P0-5 第三批）

### OpenAI Completions（`openai-completions`）
- **Grammar custom tools**：`constrainedSampling.type == "grammar"` 且 `compat.supportsOpenAIGrammarTools`
  为 true 时，工具转换为 `{type:"custom", custom:{name, description, format:{type:"grammar",
  grammar:{syntax, definition}}}}`；优先 `variants.openai_lark`，否则 `variants.openai_regex`；
  要求参数 schema 为 object 且恰好一个 required string 属性（作为 `inputProperty`）；无可用 variant
  或 schema 不合法时抛出带工具名的错误。流式 `tool_calls[].custom.input` 增量转换为对应参数
  JSON 字符串增量并最终写入 `{inputProperty: input}`；历史 assistant 工具调用按 custom 类型回放。
- **Strict JSON schema**：`supportsStrictMode` 默认 false（可由 compat 开启）。开启时对
  `json_schema` 约束工具生成 strict 子集（全部属性 required、additionalProperties=false、可选
  非 null 属性包成 anyOf[prop, null]、拒绝 $ref/$defs/anyOf 对象等不支持关键字）；`strict:"prefer"`
  不兼容时回退非 strict，`strict:"require"` 报错。未开启 strict 时仅 `require` 报错，其余忽略。
- **cache_control**：`compat.cacheControlFormat == "anthropic"`（OpenRouter `anthropic/*` 模型自动
  启用）时在 system/developer 首条消息文本、最后工具定义、最后 user/assistant/tool 文本内容上加
  `cache_control:{type:"ephemeral"}`；`cacheRetention == "long"` 且 `supportsLongCacheRetention`
  时附加 `ttl:"1h"`；`cacheRetention == "none"` 时完全省略。`PI_CACHE_RETENTION` 环境变量可作为
  `long`/`none` 默认值。
- **Prompt cache**：`compat.promptCacheKeyMode`（auto/enabled/disabled；兼容旧
  `supportsPromptCacheKey`）控制 `prompt_cache_key`，auto 仅在 `api.openai.com` 或 long retention
  且 `supportsLongCacheRetention` 时发送；key 按 Unicode 码点截断 64；long retention 且支持时发送
  `prompt_cache_retention:"24h"`；Azure 路径显式省略。`supportsStore`（按 provider/URL 自动检测）
  控制 `store:false`；`supportsUsageInStreaming` 控制 `stream_options.include_usage`。
- **Session affinity**：`sendSessionAffinityHeaders` 默认仅 OpenRouter 开启；格式支持
  `openrouter`（`x-session-id`）、`openai`（`session_id` + `x-client-request-id` +
  `x-session-affinity`）、`openai-nosession`（后两者）；`cacheRetention=="none"` 时全部省略。
- **Reasoning effort 默认矩阵**：xAI/Grok、Z.AI、Moonshot、Together、Cloudflare AI Gateway、
  NVIDIA、Ant Ling 默认关闭 `supportsReasoningEffort`。

### OpenAI Responses / Codex / Azure Responses
- Grammar custom tools 转换为 Responses 的 `{type:"custom", name, description, format:{type:"grammar",
  syntax, definition}}`；历史回放生成 `custom_tool_call`（`id` 仅保留 `ctc_` 前缀）与
  `custom_tool_call_output`；流式处理 `response.output_item.added` 的 custom_tool_call、
  `response.custom_tool_call_input.delta/.done` 与 `output_item.done`，参数以 JSON 字符串增量输出。
- `compat.supportsStrictMode`（默认 false）开启时输出 `strict` 与 strict 参数转换；
  `supportsOpenAIGrammarTools` 控制 grammar 工具。
- Prompt cache：`prompt_cache_key`（按 64 码点截断；none/disabled 省略）、
  `prompt_cache_retention:"24h"`（long + supportsLongCacheRetention 且未开启 explicit mode）、
  `supportsExplicitPromptCacheMode` 下分别发送 `prompt_cache_options:{ttl:"30m"}`（long）或
  `{mode:"explicit"}`（none）；session affinity 头格式支持 openai/openai-nosession/openrouter，
  cacheRetention none 时省略。

### Google GenAI / Vertex（`google-generative-ai` / `google-vertex`）
- Gemini 3+（或 `compat.supportsStrictMode=true`）启用 `VALIDATED` function calling：
  strict `json_schema` 工具生成 strict schema 并发送 `toolConfig.functionCallingConfig.mode="VALIDATED"`；
  `toolChoice` none/any 映射 `NONE`/`ANY`，auto/其他映射 `AUTO`；`parametersJsonSchema` 递归将
  string/number `const` 改写为单值 `enum`（保持 `properties`/$defs 等名字映射）。
- 服务端工具结果：流式 `part.executableCode` 以 fenced code 文本输出（```lang\ncode\n```），
  `part.codeExecutionResult` 输出 `output`（空则 `outcome`）。

### Google Interactions（`google-interactions`）
- 支持服务端工具步骤类型（`google_search*`、`code_execution*`、`url_context*`、`server_tool*`）：
  步骤文本转为可见文本块（step.start/delta/stop 正常发 text 事件）。
- HTTP 错误分类返回 `{message, final}`：429 的 per-minute 限流可重试；月度 allowance（含
  `Retry-After >= 300s` 或 allowance 文案/QuotaFailure）与 not-on-plan（limit=0 / 套餐外模型）
  为 final，`shouldSkipHttpRetry` 使 provider 级重试循环直接失败而不重试；400 not-on-plan 也给出
  套餐提示。

### Provider 错误分类边缘
- Socket 错误码（ECONNRESET/ECONNABORTED/ECONNREFUSED/ETIMEDOUT/EPIPE）匹配时把下划线也视作
  标识符字符，避免 `ERR_EPIPE_ID` 误判；状态码匹配仍按上游字母数字边界。
- Context overflow 的 `request_too_large` 改为手工边界匹配（避免 std::regex 不支持 lookbehind），
  保持在 `xrequest_too_largey` 中不误判。


## Provider 剩余边缘补全（Anthropic/Bedrock strict-tool 诊断、Cloudflare/Bedrock cache/strict）

### Anthropic prompt caching 与 strict tools（含 Cloudflare AI Gateway Anthropic 路由）
- `cacheRetention`（request 优先，未指定时 `PI_CACHE_RETENTION=long/none`，否则 `short`）：
  - `none`：完全不发送 `cache_control` / session affinity；
  - `short`：`{type:"ephemeral"}`；
  - `long` 且 `compat.supportsLongCacheRetention`（默认 true）：附加 `ttl:"1h"`。
- Cache 断点：system 文本块（OAuth 身份块 + system prompt 块，或非 OAuth system 数组；非 OAuth
  system 改为与上游一致的 `[{type:"text",text,cache_control?}]`）、最后一个工具定义
  （`compat.supportsCacheControlOnTools` 默认 true，false 时仅省略工具标记）、最后一条 user 消息
  的最后一个 text/image/tool_result 块（字符串内容会包装为文本块数组）。
- Strict tools：`compat.supportsStrictTools` 开启时使用 `resolveJsonSchemaStrictSampling` 并带
  Anthropic 专属关键字检查（`minimum`/`maximum`/`multipleOf`/`maxItems`/`uniqueItems`/
  `minContains`/`maxContains`/`minProperties`/`maxProperties` 拒绝；`minItems` 仅接受 0/1；
  `format` 仅接受 date-time/time/date/duration/email/hostname/uri/ipv4/ipv6/uuid）；`prefer` 不兼容
  时回退非 strict，`require` 报错。`input_schema` 非 strict 时仅保留 type/properties/required/
  additionalProperties/$schema/$defs/definitions，strict 时在完整 strict schema 上覆盖这些根字段。
- Session 级 strict 降级：共享 `strict_tool_rejections`（最多记录 10000 个 session）。收到 HTTP 400
  且错误消息匹配 strict limits（“The compiled grammar is too large” / “Too many strict tools (” /
  “Schemas contains too many parameters with union types (”）或非 JSON Schema 关键字错误时，自动以
  preferred strict 关闭状态重发请求一次，并把 `anthropic_strict_tools_fallback` 诊断（含
  `error.message` 与 `details.reason`）写入最终 AssistantMessage；后续同 session 请求直接发送非 strict。
  `schema_enforcement_failed` stop reason 也会记录 `anthropic_strict_tools_fallback`
  （`details.reason="schema_enforcement_failed"`）并标记 session，错误文本为
  `Claude's output did not match a strict schema (schema_enforcement_failed); the request can be sent again`。
- Cloudflare AI Gateway 的 Anthropic 路由复用上述 cache_control/strict/session affinity；Cloudflare
  Workers/Gateway OpenAI Completions/Responses 继续按模型 compat 的 `supportsStrictMode` 与
  `supportsLongCacheRetention=false` 发送 strict 工具且不发送 long retention/prompt cache retention。

### Bedrock cache/strict 与诊断
- CachePoint：retention 解析为 request.cacheRetention > provider.env/环境 `PI_CACHE_RETENTION` >
  `short`；`none` 禁用；`long` 在 cachePoint 上附 `ttl:"ONE_HOUR"`；支持模型判定复用上游规则
  （Claude 5/4.x/3.7/3.5 Haiku 或 `AWS_BEDROCK_FORCE_CACHE=1`，provider.env 优先）。System 与最后一条
  user 消息各加一个 cachePoint。
- Strict tools：`compat.supportsStrictMode` 开启时转换 `json_schema` 约束工具并设置
  `toolSpec.strict:true`；`prefer` 不兼容时回退、`require` 报错；`toolChoice` 映射
  auto→`{auto:{}}`、any/required→`{any:{}}`、工具名→`{tool:{name}}`，`none` 时省略 toolConfig。
- 自动降级：HTTP 400 且匹配 strict 拒绝原因时重发非 strict 请求并记录
  `bedrock_strict_tools_fallback` 诊断（含 `error.message` + `details.reason`），同一 session 后续
  直接非 strict。
- `bedrock_response_failure` 诊断：Bedrock HTTP 错误时在 AssistantMessage 附加
  `{type:"bedrock_response_failure",timestamp,details:{status?,errorCode?,requestId?}}`
  （`errorCode` 仅保留以 `Exception` 结尾的 `x-amzn-errortype`/body `__type`，`requestId` 取
  `x-amzn-requestid`/`x-amz-request-id`，均限 200 字符）。
- AssistantMessage 新增 `diagnostics` 字段，随 agent message JSON / RPC 事件 / session JSONL
  持久化与恢复；旧的正文/JSON Schema strict 转换共享 helper 也支持 provider 自定义关键字检查。

### 测试
- `tests/test_ai_client.cpp::testProviderRemainingEdges` 覆盖 Anthropic cache_control 矩阵
  （long/ttl、supportsCacheControlOnTools=false、none、session affinity）、Anthropic 关键字失败
  回退/报错、strict 400 自动降级 + 诊断 + session 记忆、schema_enforcement_failed 诊断与精确错误
  文本、Bedrock cachePoint/toolChoice/strict 与 400 降级诊断、Cloudflare Gateway Anthropic /
  Workers Completions / Gateway Responses strict+cache 矩阵；
  `testBedrockErrorAndMissingCredentials` 校验 `bedrock_response_failure` 诊断。
- `tests/mock_http_test.py` 新增 `/anthropic-strict`、`/anthropic-schema`、`/bedrock-strict` mock
  路由并更新 Anthropic system 数组/ cache_control 断言。
