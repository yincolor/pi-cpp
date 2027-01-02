# Done — pi-cpp

> 只追加的完成台账：记录已完成项、验证命令与结果、遗留风险。本文件不删改历史条目；
> 新条目追加在末尾（或在时间顺序末尾继续追加）。进度与后续计划见 `ToDo.md`，目标与标准见 `Goal.md`。

## 2026-12-24 — 记录体系迁移

- **完成项**：将原 `TODO.md`、`GAPS.md`、`docs/phase3.md` 中的进度/路线/缺口/完成记录迁移为
  `Goal.md`（任务合约）、`ToDo.md`（当前与后续清单）、`Done.md`（只追加完成台账）。
- **验证**：`ls Goal.md ToDo.md Done.md`；三份文件存在且结构符合“Goal 只写合约、ToDo 四态 + Observation、
  Done 记录证据与风险”。
- **遗留风险**：旧文档 `TODO.md`、`GAPS.md`、`docs/phase3.md` 尚未移出项目（由用户移出）；
  模块参考文档 `docs/{auth,bedrock,extensions,mcp}.md` 保留。

## 2026-12-24 — Phase 4A：认证与 OAuth 基础设施

- **完成项**：
  - `src/ai/include/pi/ai/oauth.hpp`、`src/ai/src/oauth.cpp`：pi 兼容 `Credential`（api_key/oauth + extra
    字段保留）、PKCE/base64url/form 编码、token exchange/refresh（错误/expiry margin）、Asio loopback
    回调服务器（state/error/超时/取消/HTML/手动 redirect URL 解析）、RFC 8628 设备码轮询。
  - `src/runtime/include/pi/runtime/auth.hpp`、`src/runtime/src/auth.cpp`：`AuthStore`（`auth.json`
    兼容、目录锁、临时文件替换、0600 权限、未知 provider/字段保留、写路径与只读回退分离）、
    `resolveConfigValue`（`!command` 10s 超时缓存、`$VAR` 模板）、`OAuthFlowRegistry`、
    `resolveProviderCredential`（api_key/oauth 自动刷新/applyAuth/env/models.json 回退、
    ready/not_ready/invalid 原因）；接入 `loadConfig` 与 prompt 预检 `authErrors`；补全
    `apiKeyEnvVar` provider 表。
  - `src/runtime/src/auth_cli.{hpp,cpp}` + `rpc.cpp` 分发：`pi-cpp auth login/logout/check/
    print-api-key/print-bearer-token`，支持 `--provider/--model/--agent-dir/--json/--credentials/
    --no-refresh/--min-expiry/--api-key/--no-browser`，退出码 0/1/2。
  - 文档：`docs/auth.md`；`--help` 增加 auth 行。
  - 测试：`tests/test_ai_client.cpp` 增加 OAuth helpers/token HTTP/callback/device；
    `tests/test_core.cpp` 增加 AuthStore/刷新/失败保留/`!command`；`tests/rpc_test.py` 增加
    `test_auth_cli`；`tests/mock_http_test.py` 增加 `/oauth/token|refresh|error-token` mock。
- **验证命令与结果**：
  - `cmake -S . -B build && cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**
    （sse / core / agent / tools / session / ai_mock_sse / rpc）。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：`builtinOAuthFlows()` 为空，尚未有内置 provider 登录/刷新 flow（Phase 4B）；
  尚无 `/login` TUI 入口、模型目录拉取/MCP OAuth；真实供应商 OAuth 登录未实机验收；
  `auth login --api-key` 非 TTY 管道输入为本实现的脚本化扩展行为。

## 2026-12-24 — Phase 3：全量 RPC、多模式、会话增强、Prompt Templates、扩展命令/UI、MCP HTTP、上下文与 Prompt History

- **完成项**：
  - 全部 33 个 pi 文档化 RPC 命令（含 `clear_queue`、`new_session`、`cycle_model`、模型/thinking
    levels、`bash`/`abort_bash`、`get_session_stats`、`export_html`、`fork`/`clone`/`get_fork_messages`、
    `get_entries`/`get_tree`、`get_last_assistant_text`、`set_session_name`、`get_commands`、
    `compact` 自定义指令、`switch_session` 对齐不存在路径创建新 session 等）。
  - 多模式：`-p/--print`、`--mode text/json/rpc`、piped stdin、`--export` HTML、`--list-models`；
    新 CLI 参数 `--thinking/--api-key/--name/--session/--session-id/--session-dir/--skill/
    --prompt-template/--no-skills/--no-prompt-templates/--no-context-files/--`.
  - `src/session/include/pi/session/prompt_templates.hpp` + `src/session/src/prompt_templates.cpp`；
    frontmatter、shell-like 参数、`$1/$@/$ARGUMENTS/${N:-default}/${@:N}` 替换、多来源加载。
  - `src/session/include/pi/session/prompt_history.hpp` + `src/session/src/prompt_history.cpp`：
    会话重建、去重、previous/next/reset，接入 RpcServer。
  - MCP Streamable HTTP：`url`/`type: http|streamable-http`、`headers` `${VAR}`/`!command`、
    `auth.provider` Bearer、JSON/SSE 响应、`Mcp-Session-Id`/`MCP-Protocol-Version`、流内 server
    ping/roots、408/429/5xx 重试、旧式 SSE 拒绝诊断。
  - 扩展命令/UI：manifest `commands[]`、`command/execute` 的 prompt/error 结果；
    `ui/select|confirm|input|editor|notify|setStatus|setWidget|setTitle|setEditorText`；
    RPC `extension_ui_request`/`extension_ui_response` 双向协议。
  - 上下文与系统提示词：全局+祖先链 AGENTS/CLAUDE override、`SYSTEM.md`/`APPEND_SYSTEM.md`、
    `--system-prompt`/`--append-system-prompt`、`project_context`/`addendum` sections；
    修复 `--mode rpc` 完整应用全部 CLI 选项。
  - 文档：`docs/phase3.md`（本轮迁移后可由用户移出）、`docs/mcp.md`、`docs/extensions.md`。
  - 测试：`tests/rpc_test.py` 增加 `test_extension_commands_and_ui`、`test_context_and_system_prompt`、
    `test_mcp_http`、`test_phase3_commands`；`tests/test_session.cpp` 增加 prompt templates/
    bashExecution projection/`testPromptHistory`；`tests/test_tools.cpp` 增加 `executeBashCommand` 等。
- **验证命令与结果**：
  - `cmake --build build -j`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：MCP OAuth、resources/prompts、动态工具、项目级 `mcp.json`、codemode/tool_search 未做；
  压缩为确定性摘要、自动重试为占位；内建斜杠命令/TUI 未实现；packages 延后。

## 2026-12-24 — Phase 2C：Bedrock ConverseStream 适配器

- **完成项**：`src/ai/include/pi/ai/bedrock.hpp`、`src/ai/src/bedrock.cpp`；`StreamDecoder::rawTransport()/
  onBytes()` 与原始 stream 支持；SigV4（AWS4-HMAC-SHA256）与 Bearer/skip-auth、region/endpoint 解析；
  ConverseStream 请求转换（system/messages/toolConfig/inferenceConfig/additionalModelRequestFields/
  Claude cache/reasoning）；`application/vnd.amazon.eventstream` 二进制帧 CRC 解析与全部事件分派；
  thinking/signature/redactedContent、toolUse 参数流、usage/cacheWrite1h/cost、exception/HTTP 错误映射；
  SHA-256/HMAC 移至 `pi/ai/sha256.hpp` 共享；runtime Bedrock 凭据预检；`docs/bedrock.md`。
- **验证**：mock server 增加 eventstream 帧与 SigV4 服务端复算校验；`tests/test_ai_client.cpp`、
  `tests/test_core.cpp` 增加覆盖；`ctest --test-dir build --output-on-failure` 当时 **7/7 通过**。
- **遗留风险**：AWS profile/ECS/IRSA/Web Identity 凭据链、Claude tool-result 图片后置、guardrails/
  performance config、strict schema 降级重试未实现。

## 2026-12-24 — Phase 2B：MCP stdio 客户端

- **完成项**：`src/runtime/src/stdio_json.{hpp,cpp}`、`mcp.{hpp,cpp}`、`sha256.{hpp,cpp}`（后移至 ai）；
  `mcp.json` 读取、`--no-mcp`、stdio 初始化/分页 tools/list/tools/call 内容映射、进度与 ping/roots 应答、
  工具命名 `mcp__<server>__<tool>`（冲突/超长 sha256 后缀）；`docs/mcp.md`。
- **验证**：`tests/rpc_test.py::test_mcp_stdio` 覆盖分页、env 展开、文本/图片/isError、禁用；
  `tests/test_core.cpp` 覆盖 SHA-256/HMAC 已知向量；CTest 7/7 通过。
- **遗留风险**：MCP HTTP/SSE、OAuth、resources/prompts、动态工具与 codemode 暴露留待后续（其中 HTTP 已在 Phase 3 完成）。

## 2026-12-24 — Phase 2A / 2D：可执行扩展宿主与自动压缩

- **完成项**：
  - Phase 2A：`src/runtime/src/extensions.{hpp,cpp}`、`docs/extensions.md`；扫描
    `<cwd>/.pi-cpp/extensions` 与 `<agentDir>/extensions`；manifest tools/wrappers；严格 JSONL JSON-RPC
    `tool/call`、`wrapper/before`、`wrapper/after`；`--no-extensions`。
  - Phase 2D：解析 `settings.json` compaction；`RpcServer::maybeAutoCompact()` 在 prompt 后触发并发出
    `compaction_start/compaction_end(reason=threshold)`、持久化 compaction 并重建上下文；
    `get_state.autoCompactionEnabled` 反映配置。
- **验证**：`test_extension_host`、`test_auto_compaction`（`tests/rpc_test.py`）通过；真实 pi 1.11 手动
  通过 `switch_session` 读取 pi-cpp session 文件成功（messageCount=3、角色/模型恢复正确）；
  CTest 7/7、`compare_rpc.py` 0 diff。
- **遗留风险**：扩展事件/资源/provider API、信任/沙箱未实现；压缩为确定性摘要且无 `willRetry` 重试。

## 2026-12-24 — Phase 1：Session、Skills 与 AI 适配器

- **完成项**：
  - `pi-cpp-session`：严格 LF JSONL 读写/切分（接受 CRLF、不按 U+2028/U+2029 切行）、pi session
    format v3 兼容（header + 树形 id/parentId + 各 entry 类型）、v1/v2 基础迁移、fork/switch leaf、
    上下文投影、压缩（estimateTokens/shouldCompact/prepareCompaction/compactSession/
    CompactionSettings，确定性/可注入 summarizer）、skills（`SKILL.md` frontmatter、递归发现、
    `<available_skills>`、`/skill:<name> [args]`）。
  - runtime session 持久化 `<agent-dir>/sessions/--<cwd>--/`、`get_state` sessionFile/sessionName、
    `switch_session`、`compact` RPC、skills sections。
  - AI：`google.hpp/.cpp`（generative-ai + vertex API key）、`openai_responses.hpp/.cpp`、
    工厂注册、`apiKeyEnvVar` 补全。
  - 修复 session 测试中 assistant empty content 越界、`nowIso8601` 缓冲 40→96。
- **验证**：真实 pi 会话文件（529 messages）经 `switch_session` 加载验证；`test_session`、
  `test_ai_client` 及 mock HTTP 测试通过；当时 CTest 7/7。
- **遗留风险**：Vertex 仅 API key（无 ADC/OAuth）；OpenAI Responses 高级特性不完整；
  LLM 压缩摘要未实现。

## 2026-12-24 — Phase 0：项目骨架、AI/Agent/Tools 核心与最小 RPC

- **完成项**：CMake 五静态库 + `pi-cpp`；`third_party` vendored asio/reproc/simdjson；
  `pi-cpp-ai`（Json/simdjson、SseParser、libcurl HttpClient、ProtocolAdapter/Azure authScheme、
  StreamClient、ModelRegistry、usage/cost）；`pi-cpp-agent`（CancelToken、AgentEvent、双循环、
  steering/follow-up、并行工具、before/after hooks）；`pi-cpp-tools`（read/write/edit/bash/grep/find/ls、
  截断、D1 bash 解析、gitignore）；`pi-cpp-runtime`（RPC 严格 JSONL、9 个最小命令、合成 system 消息、
  `agent_settled`、queue_update）；`scripts/compare_rpc.py`/`check_rpc_schema.py`；测试框架
  sse/core/agent/tools/rpc + `test_ai_client`。
- **验证**：`cmake` 构建无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` 默认场景 0 diff。
- **遗留风险**：最初 `switch_session` 对不存在路径差异已在 Phase 3 对齐；部分 provider compat 字段、
  tools schema 校验、LLM 摘要与重试等见 ToDo。

## 2026-12-24 — Phase 4B.1a：OpenAI ChatGPT 与 OpenAI Codex OAuth flows

- **完成项**：
  - `src/runtime/src/oauth_flows.cpp` 注册 `builtinOAuthFlows()` 的首批 flow：
    - `openai`（ChatGPT 订阅）：动态 `client_id=dynamic_agent_client` 注册回调、设备 ID（UUID，
      读取/写回 `<agent-dir>/settings.json` 的 `deviceId` 并保留其他字段）、PKCE/state/nonce、
      浏览器回调与手动 redirect URL 竞争、token exchange/refresh、`clientId`/`scopes` 持久化、
      未知字段保留、`applyAuth` 输出 Bearer access。
    - `openai-codex`（ChatGPT Plus/Pro）：browser（固定 client id、PKCE、localhost 回调、回调不可用
      回退手动输入、支持 URL/`code#state`/`code=...`/纯 code）与 device code（JSON 设备码起止 +
      RFC 8628 轮询）两种登录；token exchange/refresh；access JWT 提取 `chatgpt_account_id` 存储为
      `accountId`；`applyAuth` 设置 API key 与 `chatgpt-account-id` 头。
  - OAuth 基础设施增强：`OAuthCallbackServer::callbackParams()`、`oauthRedirectParams()`、
    `base64UrlDecode`、`randomUuidV4`；`OAuthLoginInteraction` 增加 `agentName`/`getDeviceId`，
    prompt 支持竞争取消回调；`auth_cli` 的输入读取支持可取消轮询（POSIX poll/Windows kbhit），
    `--no-browser` 在 select 只有一个非默认方法时按上游行为自动选择，并修复 auth login/logout
    错误信息未打印的问题。
  - 文档：`docs/auth.md` 增加两个内置 flow、端点覆盖环境变量与限制说明。
  - 测试：`tests/rpc_test.py` 增加 `test_openai_oauth`（ChatGPT 回调登录/手动 URL/state
    mismatch/刷新保留 customField；Codex device code/browser 手动 code/刷新与 JWT accountId）；
    mock server 增加 `/oauth/openai/*` token/device 端点与校验。
- **验证命令与结果**：
  - `cmake -S . -B build && cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：真实 OpenAI/ChatGPT OAuth 登录未实机验收（使用 mock OAuth server）；
  `openai-codex-responses` 适配器与账号模型列表尚未实现（Phase 4B.2）；Anthropic/Google/GitHub
  Copilot flow 尚未实现（Phase 4B.1 剩余）；固定回调端口 1455 在冲突时 ChatGPT 明确报错、Codex
  回退手动输入；`auth_cli` 非 TTY 下使用管道输入为脚本化测试扩展行为。

## 2026-12-24 — 测试稳定性修复（`test_agent` 并行时序）

- **完成项**：`tests/test_agent.cpp` 并行工具测试不再依赖紧墙钟阈值，改用条件变量确认两个工具同时进入
  执行态；同时保留宽裕耗时上限，避免容器/CI 调度抖动导致偶发失败。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：连续 3 次 **7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：无功能变化；并行工具行为本身未改，仅移除测试对绝对调度时延的敏感性。

## 2026-12-24 — Phase 4B.1b：Anthropic / GitHub Copilot / Google AI Ultra OAuth flows

- **完成项**：
  - `src/runtime/src/oauth_flows.cpp` 注册 `anthropic`、`github-copilot`、`google-ai-ultra` flow：
    - Anthropic：browser（首选 53692，回退随机端口/手动粘贴，state/verifier，PKCE，JSON token endpoint，
      5 分钟提前量）与 copy-code（`https://platform.claude.com/oauth/code/callback`）两种登录；
      refresh 不带 scope；保留未知字段；`applyAuth` 输出 access。
    - GitHub Copilot：企业域名提示与规范化；RFC 8628 device flow（固定 client id/`read:user`、待处理/
      slow_down/错误处理）；Copilot token 获取（固定 headers、proxy-ep 推导 baseUrl、5 分钟提前量）；
      账号 `/models` 目录筛选 available/classifier/policy 列表、POST policy 启用 unconfigured 模型；
      刷新重新获取 token 与模型目录。
    - Google AI Ultra：需部署者提供 client id/secret；PKCE/state/nonce + loopback `/oauth2callback`
      （10 分钟超时）+ 手动粘贴竞争；Unpaid Services 提示；P-256 DPoP（ES256）proof，authorization
      code 的 `jti=SHA256(code)`；刷新 `use_dpop_nonce`/`invalid_dpop_proof` 各重试一次；scope/ID token
      校验；`applyAuth` 输出 Authorization Bearer header。
  - 新增 `src/ai/include/pi/ai/p256.hpp`、`src/ai/src/p256.cpp`：纯 C++ 内嵌 NIST P-256 密钥生成、
    公钥推导、ECDSA-SHA256 raw R||S 签名（无 OpenSSL 依赖）；`HttpClient::get` 支持 Copilot 的 GET 请求。
  - Anthropic 适配器检测 `sk-ant-oat` token：`Authorization: Bearer`、`user-agent`/`x-app`、
    `anthropic-beta`（Claude Code/OAuth/interleaved-thinking）与 system 前 Claude Code identity block。
  - 凭据解析默认 OAuth 最小剩余有效期改为 5 分钟（对齐上游 `resolve.ts`；显式 `minExpiry` 仍可更高）。
  - 测试：`tests/rpc_test.py` 新增 `test_anthropic_oauth`、`test_github_copilot_oauth`、
    `test_google_ai_ultra_oauth`（mock 中用纯 Python P-256 验签 DPoP proof、校验 ID token/JWT/头/表单/
    状态错误/刷新重试）；`tests/test_core.cpp` 增加 Anthropic OAuth 请求构建断言。
  - 文档：`docs/auth.md` 更新三个 flow、端点覆盖与限制。
- **验证命令与结果**：
  - `cmake -S . -B build && cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：真实账号登录未实机验收（按用户要求做逻辑/mock 验证）；Anthropic tool-name casing
  归一化未实现；Copilot policy 未按内置模型目录过滤未知模型；Google 需部署者配置 OAuth client；
  `openai-codex-responses` / `google-interactions` 适配器待 Phase 4B.2/3。


## 2026-12-24 — Phase 4B.2：OpenAI Codex Responses 适配器

- **完成项**：
  - `src/ai/include/pi/ai/openai_responses.hpp` 与 `src/ai/src/openai_responses.cpp` 新增
    `OpenAiCodexResponsesAdapter` 并注册到工厂 `openai-codex-responses`：
    - URL `<baseUrl>/codex/responses`（兼容已带 `/codex` 或 `/codex/responses` 的 baseUrl）；
    - 默认 `originator: pi`、`User-Agent: pi-cpp`（可被 provider/request headers 覆盖）；
      强制 Bearer、从 access JWT 提取 `chatgpt-account-id`（缺失报
      `Failed to extract accountId from token`）、`OpenAI-Beta: responses=experimental`、session 头
      （截断 64）；
    - 请求体对齐上游：`store:false`、`stream:true`、`text.verbosity:"low"`、`include:[reasoning.encrypted_content]`、
      `tool_choice:"auto"`、`parallel_tool_calls:true`、`prompt_cache_key`、`max_output_tokens >= 16`、
      `tools`、`reasoning {effort, summary:"auto"}`（off→`none` 或 `thinkingLevelMap.off`，null 省略）；
    - SSE 解码复用 Responses 解码器并增加 Codex 差异：`response.done`、忽略 `[DONE]`、
      `error` → `Codex error: ...`、`response.failed` 使用 `error.message`、incomplete→length；
  - `src/runtime/src/config.cpp` 增加 `openai-codex` 内置模型回退：registry 无该 provider 且 auth 中
    存在凭据时注册上游 catalog 的 11 个模型（contextWindow/价格/thinkingLevelMap）。
  - 测试：`tests/mock_http_test.py` 增加 `/codex/v1`、`/codex-incomplete/v1`、`/codex-error/v1`
    路由与严格请求校验；`tests/test_ai_client.cpp` 增加 `testOpenAiCodexResponses`（请求头/体、
    流事件、usage、off reasoning、缺失 accountId、incomplete、error）；`tests/rpc_test.py`
    `test_openai_oauth` 增加凭据存在时 `--list-models` 输出 11 个 Codex 模型校验。
  - 文档：`docs/auth.md` 增加 Codex 适配器说明、模型回退与限制。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：未实现 Codex WebSocket 传输、zstd 请求压缩、mid-convo effort/configuration_update、
  tool_search/additional_tools/grammar tools、service_tier 成本倍率、context-window maxTokens clamp、
  完整跨 provider tool-call-id 归一化与 endTurn；真实 ChatGPT 账号未实机验收。


## 2026-12-24 — Phase 4B.3：Google Interactions 适配器与 Google AI Ultra 模型回退

- **完成项**：
  - 新增 `src/ai/include/pi/ai/google_interactions.hpp`、`src/ai/src/google_interactions.cpp` 并注册
    `google-interactions`：
    - 无状态 POST `<baseUrl>/interactions:createPerUserQuota`，要求 Authorization 头，默认 baseUrl
      `https://generativelanguage.googleapis.com/v1beta`；
    - 请求转换：system_instruction、function tools、generation_config（thinking_level/
      thinking_summaries/max_output_tokens，无采样参数）、typed input steps（user_input/thought/
      model_output/function_call/function_result），同模型 signed thought 回放与跨模型 skip sentinel，
      连续 assistant text 合并；
    - SSE 解码：step.start/step.delta/step.stop（text/thought_summary/thought_signature/arguments_delta）、
      interaction.completed 状态/usage/responseId、error event、[DONE] 忽略、未完成流报错；
    - HTTP 错误分类：429 allowance/per-minute/not-on-plan、Retry-After/QuotaFailure/ErrorInfo、
      400/401/402/403 提示与耗时格式化，与上游消息一致。
  - `ChatMessage` 增加 assistant 来源字段（sourceProvider/sourceApi/sourceModel），
    `AgentMessage::toChatMessage` 填充，供跨模型回放规则使用。
  - `src/runtime/src/config.cpp` 增加 `google-ai-ultra` 内置 5 模型回退（存在 auth 凭据且 registry
    未定义时注册），含 upstream thinkingLevelMap 与默认 baseUrl/api。
  - `StreamClient` 对空 sink 提供 no-op 包装，避免错误路径触发 bad_function_call。
  - 测试：`tests/mock_http_test.py` 增加 google-interactions 成功/foreign/incomplete/SSE error 与
    429 allowance/not-on-plan、401 路由及严格请求断言；`tests/test_ai_client.cpp` 增加
    `testGoogleInteractions`；`tests/rpc_test.py` 在 Google AI Ultra 登录后校验 `--list-models`
    输出 5 个内置模型。
  - 文档：`docs/auth.md` 增加 Google Interactions 说明与限制。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：7/7 通过（其中 rpc 首次因既有 MCP 测试偶发超时，
    单独及复跑通过）。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    **OK: 6 records compared, structures match**（0 diff）。
- **遗留风险**：Google Interactions 未实现请求级重试、采样参数/tool_choice、服务端工具步骤展示、
  orphaned tool call 自动补结果；真实 Google AI Ultra 账号未实机验收。


## 2026-12-24 — Phase 4B.3：Azure OpenAI Responses 适配器

- **完成项**：
  - 新增 `src/ai/include/pi/ai/azure.hpp`、`src/ai/src/azure.cpp`：Azure base URL 归一化（Azure
    域名根路径/`/openai`/`/openai/v1/responses` → `/openai/v1` 且清 query；非 Azure 代理保留路径与
    query）、`AZURE_OPENAI_BASE_URL`/`AZURE_OPENAI_RESOURCE_NAME`/model/provider 解析、部署名映射
    `AZURE_OPENAI_DEPLOYMENT_NAME_MAP`、API 版本 `AZURE_OPENAI_API_VERSION`（默认 `v1`）与
    `/responses?api-version=...` URL 构建。
  - `src/ai/include/pi/ai/openai_responses.hpp`、`src/ai/src/openai_responses.cpp` 新增并注册
    `AzureOpenAiResponsesAdapter`（`azure-openai-responses`）：
    - 复用 OpenAI Responses 请求体构建（抽取 `buildResponsesBody`）与 SSE 解码器；
    - 请求头强制 `api-key`、移除 Authorization、设置 `User-Agent: pi-cpp` 与可覆盖自定义头；
    - 请求体 model 使用部署名；`prompt_cache_key` 支持 compat `promptCacheKeyMode:"disabled"`；
    - `formatHttpError` 对齐上游/pi-rust：`Azure OpenAI API error (<status>): ...`，处理 JSON
      `error` 对象、message、纯文本与空 body。
  - 测试：`tests/mock_http_test.py` 增加 Azure Responses 成功/JSON 错误/纯文本 502 路由与严格请求
    校验（path/query、api-key、无 Authorization、User-Agent、部署名、reasoning、include、session key、
    max_output_tokens、tools）；`tests/test_ai_client.cpp` 增加 `testAzureResponses`（base URL
    归一化 9 组、资源名/默认版本、代理 query 追加、请求/流/usage/cost、JSON/纯文本错误、缺 key、
    无效/缺失 base URL）；`tests/test_core.cpp` 增加 factory 断言（含 codex/google-interactions/azure）。
  - 文档：`docs/auth.md` 增加 Azure 适配器说明与限制。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff，见随附验证）。
- **遗留风险**：`azure/openai-completions` 尚未做 Azure 端点/部署/Bearer 适配；无内置 Azure 模型
  目录回退；无 Entra/Managed Identity；未支持请求级重试；真实 Azure 资源未实机验收。


## 2026-12-24 — Phase 4B.3：Mistral Conversations 适配器

- **完成项**：
  - 新增 `src/ai/include/pi/ai/mistral.hpp`、`src/ai/src/mistral.cpp` 并注册
    `mistral-conversations`（`src/ai/src/adapter.cpp`、`CMakeLists.txt`）。
  - 请求构建：`/v1/chat/completions`（保留 baseUrl 路径）、Bearer key 校验、默认头与
    model/provider/request headers 覆盖、prompt caching 的 `x-affinity`（会话/环境开关/显式覆盖）、
    tools（strict:false）、temperature、max_tokens、`prompt_cache_key`、thinkingLevelMap →
    `reasoning_effort`（含 off 映射/缺省 high）与无 map 时 `prompt_mode: "reasoning"`。
  - 消息转换：system/合并/中段 system compat、user 文本与图片/不支持图片省略提示、assistant
    thinking/text/tool_calls（prefix:false、index:0）、toolResult role tool 与错误/图片提示、
    9 位 alnum Mistral tool call ID 归一化（与上游 `shortHash` 一致的派生规则，assistant 与
    toolResult 映射一致）。
  - SSE 解码：字符串/数组 content delta（thinking/text、忽略空 delta）、分片 tool_calls、
    responseId、多形态 cached token usage/cost、finish reason 映射与 rawStopReason/错误消息、
    缺少 finish reason 报错；HTTP 错误格式 `Mistral API error (<status>): <trimmed body>`。
  - 测试：`tests/mock_http_test.py` 增加 `/mistral/v1/chat/completions`、
    `/mistral-error/...`、`/mistral-http-error/...` 与严格请求断言；
    `tests/test_ai_client.cpp` 增加 `testMistralConversations`（请求/事件序列/usage/cost/缓存开关/
    x-affinity 覆盖/ID 归一化/prompt_mode/thinking map/错误格式/缺 key）；`tests/test_core.cpp`
    增加 factory 断言。
  - 文档：`docs/auth.md` 增加 Mistral 适配器说明与限制。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：无内置 Mistral 模型目录回退（依赖 models.json/models-store.json）；strict tool 采样
  opt-in、toolChoice/responseFormat/randomSeed/topP 等选项未暴露；未实现请求级重试；真实 Mistral
  API 未实机验收。

## 2026-12-24 — Phase 4B.3：Cloudflare（AI Gateway / Workers AI）

- **完成项**：
  - 新增 `src/ai/include/pi/ai/cloudflare.hpp`、`src/ai/src/cloudflare.cpp`（CMake 加入）：
    `isCloudflareProvider` 与 `resolveCloudflareBaseUrl`（用 `ProviderConfig.env` 或环境变量物化
    `{CLOUDFLARE_ACCOUNT_ID}`/`{CLOUDFLARE_GATEWAY_ID}`，缺失保留占位符）。
  - `ProviderConfig` 增加 `env`、`suppressedHeaders`；新增 `modelCompatBool`/`modelCompatString`/
    `isHeaderSuppressed`（`types.hpp/.cpp`）；`appendAuthHeaders` 与 Anthropic 默认认证头支持抑制。
  - `auth.cpp`：Cloudflare 凭据解析（key/account/gateway 来自凭据或环境，缺字段 not_ready），
    AI Gateway 返回 `cf-aig-authorization: Bearer <key>` 并抑制 `Authorization`/`x-api-key`；
    `apiKeyEnvVar` 增加 cloudflare provider 映射；`config.cpp` 应用 resolved env/suppressedHeaders。
  - `auth_cli.cpp`：`cloudflare-workers-ai`/`cloudflare-ai-gateway` API-key 登录交互询问
    account ID（gateway 再询问 gateway ID）并写入 credential `env`；provider 已知性/环境判断支持。
  - 适配器：`openai_completions.cpp` 物化 Cloudflare URL、compat `supportsDeveloperRole`/
    `maxTokensField`/`supportsReasoningEffort`/`requiresNonNullAssistantContent`/
    `sendSessionAffinityHeaders`（session 头格式与 `PI_CACHE_RETENTION=none` 跳过）、Gateway 默认
    `max_tokens` 与禁用 reasoning_effort；`anthropic_messages.cpp` 物化 URL、认证头抑制与
    session affinity 头；`openai_responses.cpp` 物化 URL。
  - `config.cpp`：新增 `builtinCloudflareWorkersAiProvider()` / `builtinCloudflareAiGatewayProvider()`
    （各 2 个 GLM-5.3 模型，含 api/baseUrl/cost/compat/thinkingLevelMap），在存在 auth.json 凭据或
    完整 Cloudflare 环境变量且 registry 未定义时自动注册。
  - 测试：`tests/test_ai_client.cpp::testCloudflare` 覆盖 URL 物化/保留、Gateway 三种协议请求头/
    body/session 亲和头、Workers AI Bearer 与非空 assistant content；`tests/rpc_test.py::test_cloudflare`
    覆盖 gateway/workers 端到端 RPC（mock server `/cf/...` 严格校验）、auth login/check/print-api-key
    及内置模型列表。
  - 文档：`docs/auth.md` 增加 Cloudflare 章节与限制。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：仅内置 GLM-5.3 代表模型（非完整目录）；未实现 `cloudflare-ai-binding`、Workers AI
  System One 分类器（Clef/Jev）与图像生成；未完整实现 Cloudflare prompt cache/grammar tools 等
  compat；未对真实 Cloudflare API 实机验收。

## 2026-12-24 — Phase 4B.3：llama.cpp 本地 provider

- **完成项**：
  - 新增 `src/ai/include/pi/ai/llama_cpp.hpp`、`src/ai/src/llama_cpp.cpp`（CMake 加入）：
    - `normalizeLlamaServerUrl` / `llamaInferenceUrl`（仅 http/https，去除 query/fragment、尾斜杠、
      尾 `/v1`；非法 URL 抛错）；
    - `fetchLlamaCatalog`（`GET /models`，解析 router catalog 全字段；错误对齐上游
      `Could not reach llama.cpp server at ...`、`Server is not running in llama.cpp router mode`、
      `llama.cpp returned an invalid model catalog`、HTTP error `error.message`）；
    - `fetchLlamaProps`（`GET /props[?model=&autoload=false]`）与 `buildLlamaProvider`
      （loaded/sleeping 可选、router autoload 下 unloaded 且非 failed 可选、纯 decision 不进 chat；
      `/props` thinking 推导 chat-template/qwen-chat-template；上下文窗口优先级
      `meta.n_ctx` > args `--ctx-size/-c/-ctx` > `n_ctx_train/context_length` > 128000；
      内置模型元数据 / compat / input modalities）。
  - `openai_completions.cpp`：支持 `compat.thinkingFormat` 的 `chat-template`（按
    `chatTemplateKwargs` 定义解析 `thinking.enabled`/`thinking.effort`/`thinkingLevelMap`/
    `omitWhenOff`/null 省略）与 `qwen-chat-template`（`enable_thinking` + `preserve_thinking`），
    两者不发送顶层 `reasoning_effort`。
  - `auth.cpp`：`llama.cpp` 凭据解析（`LLAMA_BASE_URL` 来自 credential env 或环境变量；
    `LLAMA_API_KEY`/默认 `local`；默认返回 `baseUrl: <server>/v1`；无 URL -> not_ready；
    非法 URL/`!command` 解析失败 -> invalid）。
  - `auth_cli.cpp`：`pi auth login llama.cpp` 询问 server URL 与可选 API key，校验 `GET /models`
    后写入 credential env；provider 已知性支持 `llama.cpp`。
  - `config.cpp`：registry 无 `llama.cpp` 且配置了 server URL 时在加载配置阶段发现动态模型并注册
    provider（3s HTTP 超时，失败打印诊断）。
  - 测试：`tests/test_ai_client.cpp::testLlamaCpp`（URL 归一化、catalog 解析/错误、autoload、
    thinking 推导、请求体 high/off、max_tokens、无 store）；`tests/mock_http_test.py` 新增
    `/llama/*` GET/POST 路由；`tests/rpc_test.py::test_llama_cpp`（自动发现、RPC off/high prompt、
    `--list-models`、auth check/print-api-key、auth login 与默认 `local` key）；
    `tests/rpc_test.py` 新增 `/llama/v1/chat/completions` mock 校验。
  - 文档：`docs/auth.md` 增加 llama.cpp 章节与限制；`ToDo.md` 更新下一步为图像/分类模型。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：未实现 `/llama` 下载/加载/卸载管理 UI 与分类模型 API；动态目录仅配置加载时刷新；
  `/props` 失败降级非 reasoning；未对真实 llama.cpp router 实机验收。


## 2026-12-24 — Phase 4B.3：图像生成与分类模型

- **完成项**：
  - `Model` 增加 `type`（`chat`/`image`/`classifier`）、`input`/`output` modalities 与模型级 `headers`；
    `models.json`/`models-store.json` 解析非 chat 模型并保留；`ModelRegistry` 增加
    `findModelOfType`/`chatModels()`，聊天模型选择、`--list-models`、auth model 解析与配置回退均
    使用 `chatModels()`，确保图像/分类模型不进入聊天路径。
  - 新增 `src/ai/include/pi/ai/image_generation.hpp`、`src/ai/src/image_generation.cpp`：
    - `ImagesOptions` / `AssistantImages` / `assistantImagesToJson`；
    - `openrouter-chat-images`（chat completions + modalities/image_config/images data URL/usage）、
      `openrouter-images`（`/images` + prompt/input_references/usage direct cost）、
      `pi-image`（`/image` canonical request/output/usage provider cost）；
    - 客户端校验图片输入支持、未知 API/错误模型类型、HTTP 错误详情解析与取消/错误状态返回。
  - 新增 `src/ai/include/pi/ai/classifier.hpp`、`src/ai/src/classifier.cpp`：
    - `ClassifierQuestion`/`ClassifierContext`/`ClassifierAnswer`/`ClassifierResult`/`ClassifierOptions`
      与 JSON 转换；
    - `pi-decision` 严格答案校验（choice 概率键/区间、score 范围、bool/confidence、缺失答案）；
    - `openai-decisions`（choice/score/predicate wire、bool 含义附 instructions、图片 <=128、
      refusal -> 错误、usage input/output tokens、504 专用错误）；
    - `typesafe-system-one` 与 `cloudflare-workers-ai-system-one`（`noul` 问题/答案、assets/images/
      state-image-urls 三种图片形态、`TypeSafe-Danger-Zone-Images` opt-in、Cloudflare `{success,result}`
      包装与 data URL 限制、URL 占位符物化）；
    - `llama-cpp-classify`（`/tokenize` 标签 token 解析与缓存、`/apply-template`、`/completion`
      logprobs 深度升级、softmax/temperature/peak confidence/score 计算、图片与非法温度校验）；
    - 公共 `classify()` 分发、错误/取消结果与 usage cost 计算。
  - 新增私有公共辅助 `src/ai/src/media_common.hpp`（HTTP JSON POST、错误详情、usage 解析、
    data URL 解析、headers 覆盖），复用 `HttpClient::post` 与 `Json`。
  - 测试：
    - `tests/mock_http_test.py`：新增图像/分类 mock 路由与严格请求校验（or-chat/or-img/pi-image/
      pi-decision/openai-decisions/systemone/cfclassify/llama-classify）。
    - `tests/test_ai_client.cpp`：新增 `testImageGeneration`、`testClassification`、
      `testMediaModelRegistry`，覆盖三种图像 API、五种分类 API、错误/取消/温度/图片拒绝、
      models.json 类型解析与 chat 过滤。
    - `tests/test_sse.cpp` 更新模型注册断言：provider 保留 image 模型，`findModel` 默认 chat 过滤。
  - 文档：`docs/auth.md` 增加图像生成/分类章节与限制；`ToDo.md` 将 4B.3 标 done 并推进 Phase 4B.4。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：图像/分类目前为 C++ 库能力，未接入 RPC/扩展/codemode；无内置完整图像/分类模型目录；
  未实现 onPayload/onResponse hooks、请求级重试、完整目录探测与真实服务实机验收。

## 2026-12-24 — Phase 4B.4a：models.json 配置值解析（`!command` / 环境变量 / headers）

- **完成项**：
  - 新增 `src/ai/include/pi/ai/config_value.hpp`、`src/ai/src/config_value.cpp`（CMake 加入
    `pi-cpp-ai`，`pi-cpp-ai` 链接 reproc）：`isCommandConfigValue`、`resolveConfigValue`（支持 cached
    与 uncached `!command`、`$NAME`/`${NAME}`、`$$`/`$!`、缺失 env/空输出/超时/非零退出报错）；
    runtime `auth.cpp` 复用该实现，删除重复 shell/配置值解析代码。
  - `ProviderConfig` 新增 `apiKeyUncached`；`resolveApiKey` 改为通过 `resolveConfigValue` 解析并以
    provider 错误上下文抛错；`auth.cpp` 对 models.json `!command` 在 check/加载时返回 Ready + `isCommand`
    而不执行，`config.cpp` 保留原命令并标记 uncached；`auth_cli print-api-key` 无缓存执行命令并输出。
  - `appendProviderHeaders` 支持传入 `Model*`：provider/model headers 每请求无缓存解析（支持
    `!command` 与环境插值，失败附带 header 名报错），顺序为适配器默认 → provider → model →
    request extraHeaders；OpenAI Completions / Responses / Codex / Azure / Anthropic / Google /
    Google Interactions / Bedrock / Mistral 与 media_common（图像/分类）均接入模型级 headers。
  - 测试：`tests/rpc_test.py` 新增 `test_models_json_config_values`（mock `/cfgprov/v1/chat/completions`
    严格校验 apiKey 命令、provider/model headers 命令、env 插值、覆盖顺序；两次请求验证命令无缓存执行；
    auth check 不执行命令；print-api-key 无缓存执行）；`tests/rpc_test.py` mock 增加
    `handle_cfgprov` 路由。
  - 文档：`docs/auth.md` 新增 models.json 配置值解析章节；`ToDo.md` 标记 4B.4a 完成、4B.4b doing。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：models.json `baseUrl` 未做 `!command` 解析（上游文档仅承诺 apiKey/headers）；
  compat 字段仍仅部分消费；Cloudflare configured key 分支仍按加载时解析（非通用 models.json
  provider）；未对真实 provider 验收。

## 2026-12-24 — Phase 4B.4b.1：Google Vertex ADC / OAuth 凭据

- **完成项**：
  - 新增 `src/ai/include/pi/ai/google_vertex_auth.hpp`、`src/ai/src/google_vertex_auth.cpp`（CMake
    加入 `pi-cpp-ai`；CMake 可选 `find_package(OpenSSL QUIET)`，找到时为 service_account RS256
    签名启用 `PI_CPP_HAS_OPENSSL` 并链接 `OpenSSL::Crypto`）：
    - ADC 文件发现：`GOOGLE_APPLICATION_CREDENTIALS` / `~/.config/gcloud/application_default_credentials.json`
      （Windows `%APPDATA%`）；GCE metadata server 回退（`Metadata-Flavor: Google`，含
      `METADATA_SERVER_DETECTION` / `GCE_METADATA_HOST` / serverless 环境检测）
    - `authorized_user` refresh token 交换；`service_account` RS256 JWT bearer assertion（`alg:RS256`，
      iss/scope/aud/exp/iat）；`token_uri` 默认 `https://oauth2.googleapis.com/token`；quota project
      解析（`quota_project_id` / `GOOGLE_CLOUD_QUOTA_PROJECT`）；进程内 token 缓存（提前 5 分钟刷新）
    - 与 pi-rust 对齐的错误信息（`Failed to refresh Google access token (<status>): ...`、
      `Google token response did not include an access_token` 等）
  - `src/ai/src/google.cpp` `GoogleVertexAdapter`：
    - 保留 API key 路径（`x-goog-api-key`）
    - 新增 ADC 路径：项目/位置解析与错误、自定义 baseUrl 集合作用域与默认 location 项目路径构造、
      `Authorization: Bearer`、`x-goog-user-project`、provider/model 自定义 headers
  - `src/runtime/src/auth.cpp` 新增 `fillVertexCredential`：API key / 存储 env / ADC 文件 + project +
    location 解析；返回合成 marker `gcp-vertex-credentials`；无存储凭据时同样支持环境变量与
    models.json configuredApiKey fallback
  - `src/runtime/src/auth_cli.cpp`：`providerKnown` 接受 `google-vertex`；`auth login google-vertex`
    三种方式（API key / ADC / service account file），输出与上游对应的提示与链接；保存 env-only
    credential
  - 测试：
    - `tests/mock_http_test.py` 新增 `/gcp/token`（authorized_user + service_account JWT 结构校验）、
      `/gcp/token-error`、metadata GET token 路由、`/google-vertex-adc` 与 `/google-vertex-sa` SSE
      路由（校验 Bearer token、无 `x-goog-api-key`、quota project）
    - `tests/test_ai_client.cpp::testGoogleVertexAdc` 覆盖 authorized_user、刷新失败、service_account、
      项目/位置缺失错误
    - `tests/rpc_test.py::test_google_vertex_adc` 覆盖 auth check/print-api-key、RPC 端到端请求与
      `auth login google-vertex`（ADG 默认文件 + API key 路径）
  - 文档：`docs/auth.md` 新增 Google Vertex ADC/OAuth 章节与限制。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：未实现 impersonated_service_account / external_account / executable 凭据源；
  service_account 依赖可选 OpenSSL；metadata 回退未做 mock 端到端；未对真实 GCP 实机验收。

## 2026-12-24 — Phase 4B.4b.2：Azure provider 完善（Responses + OpenAI Completions）

- **完成项**：
  - `src/ai/src/azure.cpp`：环境变量解析优先 `provider.env` 再回退进程环境；
    `resolveAzureDeploymentName(model, provider)`、`resolveAzureApiVersion(provider)` 支持 provider.env；
    保留单参数重载；Azure host 归一化兼容 `*.services.ai.azure.com`（经 `.ai.azure.com` 后缀）。
  - `src/ai/src/openai_completions.cpp`：`provider.id == "azure"` / `"azure-openai-responses"` 时使用
    `resolveAzureBaseUrl` 与 deployment 映射名作为请求 `model`（assistant message 仍保留 catalog id）；
    assistant 历史中将 thinking 回放为 `reasoning_content`（`requiresReasoningContentOnAssistantMessages`
    且 reasoning 模型），支持 `thinkingFormat:"openai"` + `supportsDeveloperRole:false` +
    中间 system 消息保序，Azure 路径不发送 prompt cache 参数。
  - `src/ai/src/openai_responses.cpp`：deployment 映射改用带 provider 的重载。
  - `src/runtime/src/config.cpp`：`builtinAzureProvider()` 内置 6 个模型（`gpt-4o`、`gpt-4o-mini`、
    `gpt-5`、`gpt-5-mini`、`gpt-5.4` 走 `azure-openai-responses`；`deepseek-v4-pro` 走
    `openai-completions`，含上游成本/上下文/thinkingLevelMap/compat），存在 `azure` auth 凭据或
    `AZURE_OPENAI_API_KEY` 且 registry 未定义时自动注册。
  - 测试：`tests/mock_http_test.py` 新增 `/azure-chat/v1/chat/completions` 严格校验 handler；
    `tests/test_ai_client.cpp::testAzureCompletions` 覆盖 Bearer、deployment 映射、历史
    system/user/assistant/system/user 顺序、`reasoning_content` 回放、`reasoning_effort`、
    无 prompt cache 参数、`services.ai.azure.com` 归一化与缺失端点错误；
    `tests/rpc_test.py::test_azure_builtin` 覆盖内置模型列表、auth check/print-api-key、
    RPC high/off thinking 端到端请求。
  - 文档：`docs/auth.md` Azure 章节更新为 Responses/Completions 双路径与限制；`ToDo.md` 更新。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：仅内置 6 个代表模型（非完整 49 模型目录及 tier 定价）；未实现 Entra/Managed
  Identity（上游 1.11 亦无）；未对真实 Azure 验收；请求级重试仍由后续 Agent 补。

## 2026-12-24 — Phase 4B.4b.3：Bedrock 完整 AWS 凭据链

- **完成项**：
  - 新增 `src/ai/include/pi/ai/aws_auth.hpp` + `src/ai/src/aws_auth.cpp`（CMake 加入）：
    - Shared config/credentials INI 解析（config/credentials/sso-session、profile 合并）
    - AWS provider chain：环境 key/session token、profile 静态 key、`role_arn` + `source_profile`
      递归（循环检测）、`credential_source`（Environment/Ec2InstanceMetadata/EcsContainer）、
      profile web identity、`credential_process`、`login_session` 缓存、SSO 缓存 token
    - STS `AssumeRole`（SigV4 签名）/ `AssumeRoleWithWebIdentity`（无签名）、XML 响应解析、
      临时凭据缓存（5 分钟提前刷新）
    - ECS container 凭据（relative/full URI + authorization token/file）、EC2 IMDSv2
      （PUT token -> role list -> role credentials）、端点覆盖与 RFC3339 解析
    - 通用 `signAwsRequest` SigV4（规范化 headers/date/session token/Authorization）
  - `src/ai/src/bedrock.cpp`：改用它解析凭据与 region（ARN > env > profile region > endpoint >
    us-east-1），provider.env 优先于进程 env；Bearer / skip-auth dummy 签名 / SigV4 路径；
    移除旧 env-only 签名器
  - `src/runtime/src/auth.cpp`：`amazon-bedrock` 专用凭据解析（stored key 作 Bearer、
    env-only credential/env AWS 链检测、source 标记、空 key chain Ready）
  - `src/runtime/src/auth_cli.cpp`：`amazon-bedrock` 已知 provider；交互选择 Bearer token /
    AWS profile / existing chain；`--api-key` 保存 Bearer；`auth check/print-api-key/logout` 支持
  - `src/runtime/src/rpc.cpp`：prompt readiness 检查改为识别 provider.env 与完整 AWS 凭据链
    （profile/container/web identity/keys/bearer/skip-auth）
  - 测试：
    - `tests/mock_http_test.py`：新增 `/sts`、`/ecs/creds`、`/imds/*`、`/sso/federation/credentials`、
      `/bedrock-profile/model/mock-model/converse-stream` mock（含 STS/AssumeRole 与 Bedrock profile
      签名校验）
    - `tests/test_ai_client.cpp::testAwsCredentialChain`：覆盖全部凭据链分支与 Bedrock profile 端到端
    - `tests/rpc_test.py::test_bedrock_auth_cli`：auth CLI 全流程 + stored profile env 注入 RPC
      请求，通过 STS + SigV4 完成 Bedrock 流式响应
  - 文档：`docs/auth.md` 新增 Amazon Bedrock 凭据链章节与限制；`ToDo.md` 更新。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**7/7 通过**。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`（0 diff）。
- **遗留风险**：MFA profile 不支持；SSO 仅使用缓存 token、未做 OIDC refresh；未对真实 AWS/Bedrock
  账号验收；剩余 Phase 4B.4b 项为 compat 字段、账户模型列表与更多 settings。

## 2026-12-24 Phase 4B.4b.4: settings/model scope/thinking budgets/account model list

- Completed settings support: `defaultThinkingLevel`, `modelThinkingLevels`, `thinkingBudgets`, `enabledModels`, `disabledProviders`, CLI `--models` glob patterns and `:thinking` suffix; model selection/thinking precedence aligned with pi 1.11; `cycle_model` scoped flag; available/list-models filtering.
- Added custom thinking budgets threading (`StreamRequest.thinkingBudgets`, AgentOptions) into Anthropic, Bedrock, Google, and OpenAI Completions (`thinking.budget` / `thinkingTokenBudgetField`, clamped to `max_tokens - 1024`).
- Added builtin GitHub Copilot provider registration from stored `availableModelIds` (chat models with Copilot headers/api/baseUrl), exposed in `--list-models`.
- Tests: `tests/rpc_test.py::test_settings_scope_and_thinking` (scope/thinking precedence/disabled providers/CLI overrides/thinking budget wire body), Copilot login test extended to verify account model list.
- Verification: `cmake --build build -j4` clean; `ctest --test-dir build --output-on-failure` 7/7 passed; `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK (6 records, 0 diff).
- Risks/limits: fuzzy/ambiguous model scope diagnostics incomplete; `defaultTools`/tool filtering and `samplingParams` remain; Copilot account models use synthesized metadata (not full catalog), classifier list not wired to classifier API.


## 2026-12-24 Phase 4B.5: MCP OAuth (discovery, DCR, PKCE, refresh, CLI)

- Added `src/runtime/src/mcp_oauth.{hpp,cpp}` + `mcp_cli.{hpp,cpp}`:
  - `mcp-auth.json` store keyed `mcp__<server>|<normalized url>` with file lock, 0600 permissions, legacy URL key migration, write-path + fallback read path.
  - Discovery: RFC 9728 protected resource metadata (path well-known + root fallback), RFC 8414/OIDC metadata with issuer validation, configured `authServerMetadataUrl`, fallback `<origin>/authorize|token|register`.
  - OAuth client: configured `clientId`/`clientSecret` (basic/post/none) or dynamic client registration; PKCE S256 + state; loopback callback or pasted redirect URL; token exchange with resource/scope.
  - Token lifecycle: proactive refresh when `tokensExpireAt - 30s <= now`, 401 refresh + single retry, changed-token check, `insufficient_scope` diagnostic, authorization-required message.
  - CLI `pi-cpp mcp login|logout|list` with `--no-browser`, `--timeout`, `--agent-dir`.
- `src/runtime/src/mcp.cpp/.hpp`: HTTP OAuth config parsing/validation (`oauth` fields, loopback constraints, cimd/conflict errors); Connection resolves bearer token per request, refreshes on expiry/401, passes OAuth store; `McpHost` creates store from config/fallback agent dirs.
- `src/runtime/src/rpc.cpp`: intercepts `mcp` CLI; help updated.
- Tests: `tests/rpc_test.py::test_mcp_oauth` covers CLI login with DCR + PKCE URL params + pasted redirect + token exchange + mcp-auth.json contents/0600, configured pre-registered client without DCR, RPC session using stored bearer token, logout/state preservation/list, 401 stale-token refresh + retry, proactive expiry refresh. MockHandler adds well-known metadata, register, token, and OAuth MCP JSON-RPC endpoints.
- Docs: `docs/mcp.md` OAuth section + limitations; `ToDo.md` updated; this entry appended.
- Verification: `cmake --build build -j4` clean; `ctest --test-dir build --output-on-failure` **7/7 passed**; `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK (6 records, 0 diff).
- Limits/risks: no CIMD (`clientRegistration: cimd` error), no `pi mcp add/remove`, no project-level `mcp.json`/trust, no in-session reconnection after external login, no scope step-up browser flow, no resources/prompts/dynamic tool list, whole-file refresh lock; real remote OAuth servers not tested.

## 2026-12-24 — Phase 4B.5 MCP 完善批：项目配置/trust、CLI add/remove、resources 工具

- 新增 `src/runtime/include/pi/runtime/trust.hpp` + `src/runtime/src/trust.cpp`：
  `canonicalizeTrustPath`、`hasTrustRequiringProjectResources`、`ProjectTrustStore`（`<agent-dir>/trust.json`，
  最近祖先决策、加锁、`trust.json.lock`、原子写）。
- `config.hpp/.cpp`：`--approve/-a`、`--no-approve/-na`、settings `defaultProjectTrust`
  (`always|never|ask`)、`RuntimeConfig.projectTrusted`；`rpc.cpp` 传入 `McpHost`。
- `mcp.cpp/.hpp`：
  - `McpHost` 支持 trusted 项目级 `.pi/mcp.json` 与 `.pi-cpp/mcp.json`（覆盖全局同名 server 的
    `enabled/exposure/toolExposure`，拒绝项目 `auth` 与越界覆盖字段，输出诊断）。
  - Connection 记录 `capabilities.resources`；新增 `resourcesPage`/`readResource`。
  - 自动注册三个 MCP resources 工具：`list_mcp_resources`、`list_mcp_resource_templates`、
    `read_mcp_resource`；支持分页/汇总/错误数组、过滤 `ui://` 与 `mcp-app`、移除 `_meta`/`icons`、
    返回 `structuredContent` 与文本/图片内容块。
  - OAuth server 无本地 token 时先发无 Authorization 请求，401 再走刷新/登录提示（对齐上游）。
  - `mcp_cli.cpp`：`pi-cpp mcp add <server>` / `remove <server>`（`-l/--local`、URL/命令、env/cwd、
    headers、bearer-token-env-var、oauth-*、exposure、description；保留其他配置字段）；list/login
    读取 trust 后的项目配置；未 trust 时输出忽略提示。
- 测试：`tests/rpc_test.py::test_mcp_resources_cli_and_project` 覆盖 CLI add/replace/remove/本地写入、
  未 trust 忽略与 trust 后生效、`--approve` 加载项目 server、`/mcp-res` mock 的 resources 分页/过滤/
  templates/read 与三个工具端到端；MockHandler 新增 `/mcp-res` 路由与 chat resource 分支。
- 文档：`docs/mcp.md` 更新配置发现、trust、add/remove、resources 与限制；`ToDo.md` 更新剩余项。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` **7/7 通过**；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
  **OK: 6 records compared, structures match**（0 diff）。
- 遗留：动态 tools/list_changed、lazy reconnect/登录后自动重连、CIMD、session 内 step-up scope、
  `/mcp` 斜杠命令、`mcp list --json` 完整报告；以上已记录在 `ToDo.md`/`docs/mcp.md`。

## 2026-12-24 Agent 核心：Agent 级自动重试/退避与重试事件

- 新增 `src/ai/include/pi/ai/retry.hpp` + `src/ai/src/retry.cpp`：`RetryPolicy`、`retryDelayMs`（指数退避 + 上限）、
  `isRetryableErrorMessage`（对齐 pi-ai `retry.ts` 的非重试配额/账单排除 + 瞬态错误模式，含 429/5xx 与 socket
  错误边界 token），以及 `isRetryableAssistantError` 重载。
- `config.hpp/.cpp`：解析 settings `retry`（enabled/maxRetries/baseDelayMs/maxAgentDelayMs/provider.*），
  `RuntimeConfig.autoRetry` 与 `retry.enabled` 同步。
- `rpc.cpp`：实现 `runAgentPromptWithRetry`（失败 assistant 通过 `context_edit` 省略并保留原始 session 记录、
  可中止退避、`auto_retry_start`/`auto_retry_end` 事件、成功/耗尽/不可重试/取消分支、`agent_end.willRetry`），
  接入 RPC prompt、扩展命令 prompt 与一次性 json/text 模式；实现 `abort_retry` 真实取消退避；`handleAbort`、
  shutdown/stop 同时打断退避等待；`set_auto_retry` 同步设置。
- 测试：`tests/rpc_test.py::test_auto_retry` 覆盖两次失败后成功、重试耗尽、不可重试错误、`abort_retry`、
  `set_auto_retry false`、session `context_edit` 投影与原始历史保留、一次性 JSON 模式重试事件。
- 文档：新增 `docs/retry.md`；`ToDo.md` 更新当前焦点与下一项 LLM 压缩。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK（6 records，0 diff）。
- 风险/限制：未实现 provider 级重试与 Retry-After；未处理错误前已产生 tool results 的省略；真实 provider
  自动重试需用户实机验收。


## 2026-12-24 Agent 核心：LLM 驱动压缩/overflow 恢复与 branch summary 基础设施

- `src/ai/include/pi/ai/overflow.hpp` + `src/ai/src/overflow.cpp`：`isContextOverflow`（错误模式/非溢出排除/silent usage/零输出 length）与 `isRecoverableLength`。
- `src/session`：`serializeConversationForSummary`（thinking 省略、tool call 描述、tool result 2000 字符截断）、摘要/turn-prefix/branch 提示词、`formatCompactionFileOperations`；`prepareCompaction` 增加 recovery omission suffix、split-turn、文件操作累积与 `readFiles`/`modifiedFiles`；`compactSessionWithSummarizer` 支持 usage/details 持久化；`appendCompaction`/`appendBranchSummary` 增加 usage/details 字段；`prepareBranchSummary`/`buildBranchSummaryPrompt` 与 branch preamble。
- `src/runtime/src/rpc.cpp`：LLM 摘要客户端调用（system prompt、conversation 序列化、previous-summary 更新提示、customInstructions、thinking/budgets、无工具）、`runAutoCompaction`（threshold/overflow）、手动 `compact` 发送 compaction_start/end 与 LLM 摘要、`runAgentPromptWithRetry` 集成 overflow/length 一次性恢复（context_edit omission -> compaction -> continueRun，失败错误消息）。
- 测试：`tests/rpc_test.py::test_llm_compaction_and_overflow` 覆盖手动压缩（prompt/custom instructions/usage/details/持久化/第二次 update 提示）与 overflow 恢复（error -> omit edit -> compaction willRetry=true -> retry 成功 -> context summary）；`tests/test_session.cpp::testCompactionHelpersAndBranchSummary` 覆盖序列化截断、文件追踪、branch 准备/提示/append/投影。
- 文档：`docs/compaction.md` 新增；`ToDo.md` 当前焦点转到工具 schema 校验与 CLI 过滤。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` **7/7 通过**；`python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK（6 records，0 diff）。
- 风险/限制：无 extension compaction hooks；手动 compact 同步执行不能中断；未强制禁用 prompt cache；未解析 compaction `modelOverrides`；branch summary 未接入 TUI tree 导航。


## 2026-12-24 Agent 核心：工具参数 JSON Schema 校验与 CLI/设置工具选择

- 新增 `src/ai/include/pi/ai/tool_schema.hpp` + `src/ai/src/tool_schema.cpp`：
  `validateToolArguments` / `validateJsonSchema`，支持常用 JSON Schema 子集与 pi-schema 风格
  coercion（字符串数字/布尔、单值数组、数字布尔转字符串、JSON object 字符串、可选 null 省略），
  本地 `$ref` 解析、格式化路径与 `Received arguments` 错误。
- `src/agent/src/agent.cpp`：`prepareToolCall` 先查找工具、包装残缺 `argumentsError`，
  再在 `beforeToolCall` 前执行 schema 校验；校验失败直接返回工具错误不执行工具，
  hook 与 `execute` 收到转换后的参数。
- `src/runtime/src/config.hpp/.cpp`：`CliOptions`/`RuntimeConfig` 增加 `noTools`、`noBuiltinTools`、
  `toolPatterns`、`excludeToolPatterns`、settings `defaultTools`；`parseCli` 支持
  `--tools/-t`、`--exclude-tools/-xt`、`--no-tools/-nt`、`--no-builtin-tools/-nbt`；
  `filterToolNames` 实现默认内建 4 工具、`defaultTools`/modifier、CLI allowlist/glob、modifier、
  exclude 与 no-tools 规则；非法混合/带模式 modifier 在 `loadConfig` 报错。
- `src/runtime/src/rpc.cpp`：构建 `AgentOptions.tools` 前按 `filterToolNames` 过滤所有工具。
- 测试：`tests/test_core.cpp` 新增 schema/coercion/required/additionalProperties/路径/anyOf/$ref 断言；
  `tests/test_agent.cpp::testToolArgumentValidation` 验证 validation 在 hook 前、失败不执行及结果文本；
  `tests/rpc_test.py::test_tool_filters_and_validation` 覆盖默认工具、`--tools` allowlist/modifier、
  exclude、no-builtin/no-tools、非法混合退出码、settings `defaultTools` 及 RPC schema 校验错误回传。
- 文档：新增 `docs/tool-validation.md`；`ToDo.md` 更新下一项 CLI 会话 continuation/fork 与 @path。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` **7/7 通过**；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK（6 records，0 diff）。
- 风险/限制：未实现完整 JSON Schema（remote `$ref`、format、if/then/else、default 应用等）；
  未实现 tool_search/deferred/codemode 激活；默认内建从 7 工具调整为上游默认 4 工具。


## 2026-12-24 CLI 会话选择与 @file 附件

- 新增 `src/runtime/src/session_resolve.{hpp,cpp}`：`validateSessionId`、`sanitizeSessionTimestamp`、
  `readSessionFileHeader`、`listSessionsInDir`、`listSessions`、`listAllSessions`、
  `resolveSessionArgument`（路径/本地精确与前缀/全局精确与前缀排序）、`forkSessionFile`
  （复制非 header 条目、新 header `parentSession`/目标 `cwd`/可选新 ID、目标目录解析）。
- 新增 `src/runtime/src/file_args.{hpp,cpp}`：`processFileArguments` 支持 `@path` 相对/`~/`/引号/空格路径，
  内容嗅探 JPEG/静态 PNG/GIF/WebP、base64 附件、空文件跳过、UTF-8 BOM 去除、
  `<file name="...">` 包装与精确错误消息。
- `src/runtime/src/config.hpp/.cpp`：`CliOptions` 增加 `continueRecent`/`resume`/`forkSession`/`fileArgs`；
  `parseCli` 支持 `-c/--continue`、`-r/--resume`、`--fork`、位置参数 `@path`（含 `--` 之后）；
  `loadConfig` 校验冲突与 session ID，解析 `--fork`/`--session`（含跨项目报错与 header cwd 切换）、
  `--continue` 最近会话、交互 `--resume` 编号选择器；`config.sessionPath`/`cwd` 在所有上下文/项目发现前更新。
- `src/runtime/src/rpc.cpp`：`runOneShot` 支持首条消息初始图片附件；`initSession` 对不存在/空的显式
  `--session` 路径创建新会话并写入 header/模型/thinking/名称；`runCli` 在加载配置后处理 `@file`、
  按 stdin+fileText+首条消息组合、`--mode rpc` 拒绝 `@file`；help 增加新参数。
- `CMakeLists.txt` 添加 `file_args.cpp`、`session_resolve.cpp`。
- 测试：`tests/rpc_test.py::test_cli_sessions_and_file_args` 覆盖 `--session-id`/`--continue`/
  `--session`（ID、前缀、路径、跨 cwd 路径、跨项目 ID、缺失）、`--fork`（ID/路径/新 ID/冲突/源不变）、
  `--resume` 非交互与 pty 选择器、`@file` 文本 BOM/空文件/PNG/空格路径/stdin 顺序/缺失/RPC 拒绝。
- 文档：新增 `docs/cli-sessions.md`；`ToDo.md` 更新该行 done；功能实现无告警。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` **7/7 通过**；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK（6 records，0 diff）。
- 风险/限制：`--resume` 为简单编号选择器，无 TUI 搜索/重命名/删除/跨项目 Tab；未实现交互式跨项目
  fork 确认（非交互直接报错引导 `--fork`）；`@image` 不做缩放/格式转换，BMP/动画 PNG 等未支持；
  文本文件不校验 UTF-8，无 macOS Unicode 空格路径回退。


## 2026-12-24 grep/find 接入 mtgrep 与 fnd 原生后端

- Vendor：将 `~/.code/C/mtgrep` 的核心源码/嵌入式资源/LICENSE/NOTICE 复制到 `third_party/mtgrep`，
  将 `~/.code/C/fnd` 的源码/LICENSE 复制到 `third_party/fnd`；许可证为 AGPL-3.0。
- 构建：`CMakeLists.txt` 在 Linux 且依赖满足时构建 `pi_mtgrep_core`/`mtgrep` 与
  `pi_fnd_core`/`fnd`，输出到构建目录，并作为 `pi-cpp` 与 `pi-cpp-test-tools` 构建依赖；
  依赖缺失或非 Linux 时自动禁用并回退内置实现。
- 工具：`src/tools/src/search.cpp` 增加原生后端查找（`PI_CPP_MTGREP`/`PI_CPP_FND` → 可执行文件
  同目录 → `PATH`）与 reproc 捕获执行（取消/终止/错误处理）；`grep` 调用
  `mtgrep --mode ripgrep --json --hidden --no-config --sort path` 解析 match 事件，工具层过滤 `.git`、
  应用 glob/limit/行截断/context/输出截断与 details；`find` 调用
  `fnd --mode=fd --hidden --no-require-git --color=never`，工具层过滤 `.git`、应用 glob/limit/排序与截断。
- 测试：`tests/test_tools.cpp::testNativeSearchBackends` 使用伪后端脚本验证环境变量覆盖、JSON 解析、
  路径过滤与 limit；原有 `testGrepFindLs` 在原生后端存在时通过。
- 文档：新增 `docs/search-backends.md`。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` **7/7 通过**；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK（6 records，0 diff）。
- 风险/限制：后端为 Linux 专用，需要系统 pcre2/lzma/zlib/liburing/jemalloc；每次调用启动子进程且
  全量捕获输出（未做流式早停）；AGPL-3.0 许可需在分发时遵守。

## 2026-12-24 — edit fuzzy matching / diff details / Unicode path candidates

- `edit` now normalizes smart quotes/dashes/Unicode spaces/trailing whitespace for fuzzy matching
  when exact matching fails, widens fuzzy replacements to affected lines, preserves untouched line
  endings and BOM via original-content splicing, and returns `details.diff`, `details.patch`,
  `details.firstChangedLine`.
- Shared `findExistingPath` path candidates (macOS narrow no-break AM/PM, typographic apostrophe,
  Unicode spaces to ASCII) are used by `read` and `edit`; messages report the found spelling.
- Added tool tests covering diff/patch/firstChangedLine, fuzzy smart-quote/dash/NBSP matching,
  fuzzy CRLF preservation, Unicode-space/apostrophe paths, and macOS screenshot narrow-space paths.
- Docs: `docs/edit-and-paths.md`. Verification: build clean; `ctest --test-dir build
  --output-on-failure` 7/7; `compare_rpc.py` 0 diff. Known limits: no full Unicode normalization,
  no `file://` candidates, no image resize.

## 2026-12-24 — read 图片处理 / 缩放 / EXIF / 可选编解码库

- 新增 `src/ai/include/pi/ai/image.hpp`、`src/ai/src/image.cpp`（CMake 加入 pi-cpp-ai）：
  `probeImageSize`（PNG/JPEG/GIF/WebP/BMP）、`processImage`（默认 2000x2000、4.5MB base64、
  JPEG quality 80 等上游默认）、`imageBase64Encode/Decode`；PNG/JPEG/WebP 通过可选系统库
  libpng/libjpeg/libwebp 编译（CMake `find_package`/`find_path`，定义 `PI_CPP_HAS_LIBPNG`/
  `JPEG`/`LIBWEBP`），BMP 24/32-bit 与 GIF 首帧 LZW 为内置解码器；JPEG EXIF Orientation 1-8
  在 XMP APP1 位于 EXIF 之前时也能解析并应用；Lanczos3 可分离缩放，PNG/JPEG 候选择优并附
  维度/转换提示。
- `ReadToolOptions{autoResizeImages, resizeOptions}` 与 `createReadTool(cwd, options)`；`read`
  工具改为调用 `processImage`，失败时输出省略说明，成功时输出提示行 + 图像块及 structuredContent；
  原有 `testReadWriteEdit` 使用真实 2x2 PNG。
- 测试：`tests/test_tools.cpp::testImageProcessing` 覆盖原样返回、100x100→50x50 缩放提示、
  BMP→PNG 转换、EXIF orientation 6（XMP 在前）方向与维度、read 工具缩放输出。
- 文档：新增 `docs/image-processing.md`；`docs/edit-and-paths.md` 中“无 image resize”限制已被本项覆盖。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7；
  `compare_rpc.py` 6 records 0 diff。
- 风险/限制：GIF 仅首帧、无色彩管理/元数据保留、`@path` 图片未接 processImage、模型级
  `inputLimits` 未传入、缺少可选系统库时无法缩放对应格式。PowerShell 工具按用户要求跳过
  （Windows 用户使用 WSL/Git Bash）；剩余 codemode、tool_search/deferred。


## 2026-12-24 — tool_search / deferred 与 MCP、扩展工具暴露

- 新增 `src/runtime/src/tool_search.hpp`、`src/runtime/src/tool_search.cpp`（CMake 加入 runtime）：
  `DeferredToolRegistry` 保存延迟工具及其 exposure/namespace；`tool_search` 工具支持
  `query`/`limit` 参数、BM25 排序（k1=1.2/b=0.75，名称 3x、namespace 0.5x、描述与参数 schema
  文本归一化、本地名精确匹配与覆盖度优先）、返回 `Loaded N tool(s)...` 文本与 `details.loaded`；
  搜索命中后通过回调将工具动态 `addTool` 到 Agent，下一次模型请求即声明并可直接调用。
- 暴露解析：MCP `exposure`/`toolExposure`（`direct`/`deferred`/`codemode`/`hidden`）记录到
  `McpHost::toolExposures()`；可执行扩展 `tools[].exposure` 支持 `direct`/`model-only`/
  `deferred`/`codemode`/`hidden`（hidden 不注册，非法值诊断并跳过），记录到
  `ExtensionHost::toolExposures()`。
- `RpcServer` 构建工具时拆分 direct 与 deferred/codemode：延迟工具进入 registry 不初始声明；
  当存在延迟工具且未 `--no-tools`/显式 `-tool_search`/`--exclude-tools` 排除时自动激活
  `tool_search`，也支持 settings `defaultTools` / `--tools` 显式选择；`codemode` 暴露因无 JS
  运行时由 tool_search 作为兼容入口。`filterToolNames` 特殊处理 `tool_search`（不会默认随
  非内建工具自动启用，也不受 `--no-builtin-tools` 误删）。
- 测试：`tests/rpc_test.py::test_tool_search_and_exposure` 使用 MCP deferred 服务（含
  `toolExposure: add=direct`）与扩展 direct/deferred/hidden 工具，覆盖初始声明、自动激活、
  搜索后下一轮声明、MCP/扩展工具调用、`--tools +read,-tool_search` 禁用自动激活；
  `DEFERRED_EXT_SCRIPT` 为测试扩展脚本。
- 文档：新增 `docs/tool-search.md`，更新 `docs/mcp.md`、`docs/extensions.md`。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` OK
  （6 records，0 diff）。
- 风险/限制：不实现 codemode JS 脚本运行时；MCP 默认 exposure 仍为 direct（上游 codemode）；
  tool_search 加载状态未写入 session/分支；未实现 pending namespace 等待与动态 tools/list_changed。


## 2026-12-24 — 项目级 settings、信任 gating 与 worktree 上下文回退

- `config.cpp`：
  - 在 trust 判定前读取用户/项目 `settings.json`（`.pi` 先、`.pi-cpp` 覆盖）用于
    `sessionDir`（`--session-dir` > `PI_CODING_AGENT_SESSION_DIR` > 项目 setting > 用户 setting，
    支持 `~`/相对 cwd）。
  - 提前计算 `projectTrusted`（`--approve/-na` > 无信任资源默认 > trust.json 最近祖先 >
    用户级 `defaultProjectTrust`；非交互 `ask` 视为 false）；项目级 `defaultProjectTrust` 忽略。
  - 项目 `SYSTEM.md` / `APPEND_SYSTEM.md` 仅在 `projectTrusted` 时优先于用户级发现。
  - 支持 `.pi/settings.json` 与 `.pi-cpp/settings.json` 深度合并：标量覆盖、`defaultTools`
    层级 modifier 语义、`thinkingBudgets`/`modelThinkingLevels` 合并、`compaction`/`retry`
    递归合并、`enabledModels`/`disabledProviders` 替换；解析错误打印 stderr 诊断。
  - `loadProjectContextFiles`：实现 linked worktree 嵌套布局的 `findShadowedContextFile` 语义
    （解析 `.git` 文件 / `commondir` / canonical 路径），worktree 自有 AGENTS/CLAUDE 文件存在时
    跳过主仓库根同名 context 文件避免重复；普通仓库/sibling worktree/submodule/bare 保持原行为。
- 测试：`tests/rpc_test.py::test_project_settings_and_worktree`（未受信任忽略项目
  settings/SYSTEM.md 且项目 `defaultProjectTrust` 无效、项目 sessionDir 预读生效、`--approve`
  后 SYSTEM.md 生效、`defaultTools +edit` 叠加用户 `read,bash`、项目 steeringMode 覆盖、
  worktree context shadowing）。`test_context_and_system_prompt` 增加 `--approve` 以符合项目
  SYSTEM.md 需要 trust 的语义。
- 文档：新增 `docs/project-settings.md`（信任顺序、合并语义、已支持 settings 键、worktree
  回退规则、限制）。`ToDo.md` 更新项目配置完成，新增剩余 settings 键事项。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过
  （rpc 约 10s）；`compare_rpc.py` 6 records 0 diff。
- 风险/限制：尚未覆盖全部上游 settings 键（shellPath/shellCommandPrefix、images.* 接入 read、
  compaction.modelOverrides、branchSummary、httpProxy/httpIdleTimeoutMs、transport、资源数组、
  `/reload` 热重载）。


## 2026-12-24 — settings 键补齐（shell/images/compaction overrides/branchSummary/http/resources）

- `config.hpp/.cpp`：新增并解析 `shellPath`、`shellCommandPrefix`、`images.{autoResize,blockImages}`、
  `compaction.modelOverrides`、`branchSummary.{reserveTokens,skipPrompt}`、用户级 `httpProxy`、
  `httpIdleTimeoutMs`（支持 `"disabled"`/0）、`transport`（兼容旧 `websockets`）、资源数组
  `extensions`/`skills`/`prompts`（`+path`、`-path`、`!glob`，用户/项目相对基目录解析）。
- `pi/ai/http`：新增 `HttpGlobalOptions`/`setHttpGlobalOptions`；libcurl 接入代理、全局低速空闲超时
  与禁用超时语义；`RpcServer` 在启动时应用 settings。
- 工具与 Agent：`BashOptions.commandPrefix` 前置到 bash/RPC 命令；`ReadToolOptions.autoResizeImages`
  由 `images.autoResize` 接入默认工具；`AgentOptions.blockImages` 在 buildRequest 将图片替换为
  `Image reading is disabled.`。
- 资源加载：skills/prompts 支持排除路径与 glob 模式；ExtensionHost 支持额外 manifest 路径与排除。
- 压缩：`effectiveCompactionSettings()` 应用 `provider/modelId` 覆盖并用于 manual/auto/overflow compaction。
- 测试：`tests/test_core.cpp::testSettingsKeysParsing`；`tests/rpc_test.py::test_remaining_settings_keys`
  （shellPath 包装脚本 + prefix、资源 include/exclude、blockImages 请求体、compaction override）。
- 文档：更新 `docs/project-settings.md`（键行为与限制）。
- 验证：构建无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；`compare_rpc.py` 0 diff。
- 风险/限制：`/reload` 热重载、websocket transport、`packages`/`builtin:` 扩展名、TUI settings 键尚未实现；
  `branchSummary.*` 已解析但 tree/branch 交互仍未接线。


## 2026-12-24 — `/reload` 热重载

- `rpc.cpp`：`RpcServer` 保存 CLI options；新增 `performReload()`、RPC `reload` 命令与 prompt `/reload` 内建斜杠处理；
  忙碌（running/streaming/compacting/扩展命令）拒绝并返回上游对应错误文本。
  - 重载 settings（保持 projectTrusted、cleared session CLI 参数、当前 cwd），重新加载认证/registry；
    保持当前 model 选择，仅刷新 provider/model 认证与元数据。
  - 重新加载 skills/prompt templates，刷新 system prompt sections；更新并持久化新的 system message。
  - 重建 ExtensionHost 与 McpHost（重新读取 mcp.json 与项目受信任配置），更新 Agent tools/hooks；
    defaultTools 新加工具启用、移除的旧 active 工具保留；CLI `--tools` allowlist/modifier/exclude/no-tools/no-builtin
    规则继续生效；`tool_search` 自动暴露逻辑保留。
  - 同步 settings 的 queue modes/thinkingBudgets/blockImages/http 全局选项。
- `agent.hpp/.cpp`：新增 `setThinkingBudgets`、`setBlockImages`、`setToolHooks`。
- 测试：`tests/rpc_test.py::test_reload_hot_reload`（SYSTEM.md/skills/prompts/extension/settings 修改后 RPC reload、
  steeringMode 更新、工具保留/新增/扩展工具调用、`/reload` 本地处理不触发模型请求与 system prompt 更新）。
- 文档：新增 `docs/reload.md`；更新 `docs/project-settings.md`、`ToDo.md`。
- 验证：构建无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；`compare_rpc.py` 6 records 0 diff。
- 风险/限制：不重载 keybindings/themes/packages；无扩展 session_shutdown/start reload 事件；settings 解析
  错误仅 stderr 诊断；不重新解析 CLI session 参数。

## 2026-12-24 生态 CLI 批次

- 实现 `sessions list/rm/prune`、`stats`、`doctor`、`completion`（bash/zsh/fish/powershell），以及 `--export` 的 Markdown/JSONL 输出。
- 文档：新增 `docs/ecosystem-cli.md`。
- 测试：`tests/rpc_test.py::test_ecosystem_cli`。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-24 Batch A：原生 packages + extensions CLI

- 新增 `packages.hpp/.cpp`、`packages_cli.cpp`：`pi-package.json` manifest 解析/安全资源路径、packages.json 文件锁/保留未知字段、本地目录原地引用、zip/tar/tar.gz 安全解压到 managed 目录、user/project 冲突跳过与诊断、project trust 门控。
- 新增 CLI `packages add/remove/list/info/enable/disable/update/validate` 与 `extensions list/info/validate`；集成 config 资源路径、`/reload`、doctor、trust、completion 与 `--help`。
- 新增测试 `tests/rpc_test.py::test_packages_and_extensions_cli` 与文档 `docs/packages.md`。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-24 三增强插件包夹具 + Batch B（import / prompt history）

- 新增 `examples/packages/` 本地包夹具：`billion-context`（skill+prompt）、`pi-caveman`（skill+prompt）、`pi-squeeze`（executable extension wrapper/after 压缩 bash 输出），文档 `examples/packages/README.md`，测试 `test_example_plugin_packages`。
- 新增 `src/runtime/src/prompt_history_store.{hpp,cpp}`：prompt-history.jsonl 目录锁/原子写、按 text 去重移到末尾、1000 条裁剪；RpcServer 启动/重建加载并与 session 历史合并，所有 prompt/steer/follow_up/扩展 prompt 写入。
- 新增 `pi-cpp import` CLI：`runImportCli`（`--agent-dir`/`--session-dir`/`--session-id`/`--json`），保留 id/cwd/timestamp/entries，ID 冲突诊断与覆盖。
- 文档：`docs/import-and-history.md`；测试：`tests/rpc_test.py::test_import_and_prompt_history`。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-24 可选 Batch B：run limits 与 output-schema

- AgentOptions 增加 `maxTurns`/`maxCost`，Agent run loop 在每次模型请求前检查并返回合成 Error（`Run limit exceeded: ...`）。
- CLI 新增 `--max-turns <n>`、`--max-cost <usd>`、`--output-schema <json|file>`；RuntimeConfig 解析校验。
- `runOneShot` 对最终 assistant 文本做 JSON 解析+JSON Schema 校验，失败发送纠正消息最多重试 2 次，最终失败 stderr 报错且 text 模式 stdout 为空，退出码 4。
- 新增测试 `tests/rpc_test.py::test_run_limits_and_output_schema` 与文档 `docs/run-limits.md`。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-24 内建斜杠命令（RPC prompt 分发）

- 新增 `handleBuiltinSlashPrompt`：`/help`、`/reload`、`/compact`、`/model`、`/thinking`、`/name`、`/new`、`/status`；参数化 `handleCompact`/`handleNewSession` 以复用逻辑并返回 `prompt` 响应。
- 文档：`docs/slash-commands.md`；测试：`tests/rpc_test.py::test_builtin_slash_commands`。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-24 扩展通用事件 API

- `extensions.hpp/.cpp`：Instance 解析 manifest `events` 订阅集并新增 `notify`；`ExtensionHost::emitEvent` 向已订阅扩展发送 `event/<name>` 无 id 通知（500ms 写超时、失败忽略）。
- `rpc.cpp`：session 生命周期事件（启动、reload、new/switch/fork/clone 的 shutdown/start、关闭 shutdown）、所有 AgentEvent 转发、model_changed、thinking_level_changed。
- `packages_cli.cpp`：extensions info/validate/list JSON 支持 events。
- 文档：`docs/extension-events.md`、`docs/extensions.md`；测试 `test_extension_event_api`。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-24 TUI Phase 5 起步：FTXUI vendoring

- 将 `tmp/libs/FTXUI-7.0.3` 复制到 `third_party/ftxui`（2.7M，含 LICENSE）。
- `CMakeLists.txt` 增加 `PI_CPP_ENABLE_TUI`（默认 ON），以 `EXCLUDE_FROM_ALL` add_subdirectory 接入 ftxui screen/dom/component 目标。
- 新增 `docs/tui.md` 记录最小 TUI 架构与后续清单；ToDo 标记 vendoring 完成。
- 验证：重新 cmake 配置并构建/CTest 7/7、compare_rpc 0 diff（TUI 代码尚未链接，默认构建时间无影响）。

## 2026-12-24 Phase 5 最小可用 TUI（RPC 桥接）

- 新增 `src/runtime/src/tui.{hpp,cpp}`：FTXUI Fullscreen TUI 启动 `pi-cpp --mode rpc` 子进程并桥接状态/消息/工具/压缩/扩展 UI/事件；提供输入、历史导航、Tab slash 补全、/quit 与内建 slash 命令复用。
- `CMakeLists.txt`：FTXUI 目标提前并链接 `pi-cpp-runtime`，编译定义 `PI_CPP_HAVE_FTXUI`；交互模式无 `-p`/`--mode` 时进入 TUI。
- 文档：更新 `docs/tui.md`；测试：`tests/rpc_test.py::test_tui_bridge`（pty 端到端：启动、prompt 流式、/help、扩展 confirm 模态 + 响应、Ctrl-C 退出）。
- 验证：构建无警告；CTest 7/7；compare_rpc 0 diff。

## 2026-12-25 会话交接检查点（进度已保存）

- 当前已验证基线：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；`compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` 输出 `OK: 6 records compared, structures match`。
- 进度快照与下一步清单已写入 `ToDo.md`；完整完成历史见本文件；待交接的未完成/后续事项见 `ToDo.md` 与 `GAPS.md`。
- 关键最近交付：原生 packages + extensions CLI（含 `examples/packages/` 三增强插件夹具）、session import、prompt history 持久化、run limits/output-schema、内建 slash 命令、扩展通用事件 API、FTXUI 最小可用 TUI（RPC 子进程桥接，`test_tui_bridge`）。
- 新会话继续时请先读 `Goal.md`（合约不变）、`ToDo.md`（当前状态与下一步）、`GAPS.md`（差异/缺口），然后按 `ToDo.md` 顺序推进。

## 2026-12-25 项目 trust 门控统一

- Session 资源加载：
  - `LoadSkillsOptions` 新增 `projectTrusted`（默认 true 保持库 API 兼容）；未信任时跳过
    `cwd/.pi/skills`、`cwd/.pi-cpp/skills` 与 cwd/祖先 `.agents/skills`；受信任时从 cwd 向上扫描
    `.agents/skills` 到 git 仓库根（无 git 到文件系统根），按规范化路径排除 `~/.agents/skills`。
  - `LoadPromptTemplatesOptions` 新增 `projectTrusted`（默认 true）；未信任时跳过
    `cwd/.pi/prompts` 与 `cwd/.pi-cpp/prompts`；显式 `promptPaths`/`skillPaths` 仍加载。
- Runtime：`ExtensionHost` 新增 `projectTrusted` 参数，未信任时不扫描 `cwd/.pi-cpp/extensions`；
  `RpcServer::loadResources`/`buildToolSet` 把 `config_.projectTrusted` 传入；`loadConfig` 新增
  `trustDiagnostics`，未信任且存在被跳过资源时输出 `pi-cpp: trust: <资源> ignored because project is not trusted`
  （启动与 reload 均输出）；reload 保留当前 trust 判定。
- `extensions` CLI：`discoverExtensions` 未信任时同时跳过 `.pi-cpp/extensions` 与 `.pi/extensions` 并产生诊断。
- 上游对齐确认：核对了 `tmp/pi-1.11.0` 的 `loadProjectContextFiles`（不受 trust 门控）与
  package-manager/skills/prompts 发现逻辑；上下文文件保持不门控，文档明确说明。
- 测试：新增 `tests/rpc_test.py::test_project_trust_gating`（未信任隐藏项目 skills/prompts/extension
  与祖先 `.agents/skills` 且 stderr 有诊断、AGENTS.md 仍加载；`--approve` 后全部加载）；
  更新依赖项目资源的既有测试加 `--approve`。
- 文档：更新 `docs/project-settings.md`、`docs/extensions.md`、`docs/mcp.md`、`docs/reload.md`、
  `GAPS.md`、`ToDo.md`。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`
  → `OK: 6 records compared, structures match`。
- 遗留风险：仍无 TUI 交互授权界面/`/trust` 命令与 doctor 信任诊断汇总；未受信任资源提示仅 stderr；
  `.pi/extensions` 仍只在 packages/extensions CLI 中列出，运行时只加载 `.pi-cpp/extensions`。

## 2026-12-25 图片生成与分类器接入 RPC 与工具

- 新增 `src/runtime/src/media_tools.{hpp,cpp}`（加入 CMake `pi-cpp-runtime`）：
  - `resolveMediaModel`：`provider`/`model`（支持 `provider/id`）解析、只给 provider 取首个同类型
    模型、只给 model 按 id+type 查找、都不给取首个未禁用同类型模型；区分“未配置该类型模型”/“模型
    类型不匹配 (type: chat)”/`disabledProviders`/模型不存在等错误。
  - `hasMediaModel`、`mediaProviderHeaders`（过滤 `suppressedHeaders`）、`parseMediaInputBlocks`
    （text/image 块）、`parseClassifierContextJson`（state/images/questions；choice 对象 criteria、
    score 数组、bool `{true,false}` 或 `whenTrue/whenFalse`）。
  - Agent 工具 `generate_images` / `classify`：仅在模型目录存在对应类型未禁用模型时注册；RPC
    构建工具集时将两名称加入 `reservedToolNames` 防扩展冲突；工具结果返回 content/details/
    structuredContent/usage，失败 `isError`。
- RPC（`src/runtime/src/rpc.cpp`）：`handleLine` 新增 `generate_images` 与 `classify`，同步处理；
  `generate_images` 支持 prompt/input/aspectRatio/size/sessionId/metadata/timeoutMs，成功 data 为
  `assistantImagesToJson`；`classify` 支持 `context` 或顶层 state/images/questions + sessionId/
  temperature/timeoutMs，成功 data 为 `ClassifierResult::toJson()`；错误统一 `success:false`。
  默认 sessionId 使用活动会话/运行时 session id；RPC 命令不写 transscript。
- 测试：`tests/rpc_test.py` MockHandler 新增 `/media/image`（pi-image）与 `/media/decision`
  （pi-decision）端点与 mock chat 分支；新增 `test_media_rpc_and_tools`（RPC 双命令成功/请求体/
  顶层与 context/错误路径 + Agent 工具调用 generate_images→classify），已注册 main。
- 文档：新增 `docs/media-tools.md`；更新 `docs/auth.md` 限制说明、`GAPS.md`、`ToDo.md`。
- 验证：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`
  → `OK: 6 records compared, structures match`。
- 遗留风险：RPC 图像/分类为同步调用，长耗时生成会阻塞事件循环且无 RPC 取消/进度事件；未接入
  扩展宿主高层 API/codemode（不实现 JS 运行时）与 TUI 专用展示；未对真实第三方图像/分类服务验收。

## 2026-12-25 TUI 完善批次（选择器 / Markdown / 多行 / 滚动 / stderr）

- **本地选择器**（`src/runtime/src/tui.cpp`）：
  - `/model`（无参数）通过 `get_available_models` 展示 `provider/model` 列表，选中后 `set_model`；
  - `/thinking`（无参数）通过 `get_available_thinking_levels` 列出可用级别并 `set_thinking_level`；
  - `/resume`（别名 `/sessions`）及启动参数 `--resume` 扫描 `session_resolve` 会话列表，
    选中后 `switch_session` 并刷新 state/messages/commands；
  - `/session` 通过 `get_session_stats` 展示只读会话信息与统计；`/tree` 通过 `get_tree`
    展示只读树形视图（缩进、叶子 `*`、消息摘要、label）；
  - `/help` 改为 TUI 本地汇总内建（含新命令）与扩展命令；选择器支持 PageUp/PageDown/Home/End、
    分页显示 `↑/↓ N more`；`/model`、`/thinking` 带参数仍走 RPC slash。
- **Markdown 基础渲染**：assistant 文本支持标题、无序列表、引用、围栏代码块（隐藏标记/浅灰显示）、
  行内 `**bold**` 与 `` `code` ``；对话区改为按时间顺序渲染并自动滚动到底部（修复新消息在顶部
  被隐藏的问题）。
- **多行输入**：Enter 发送、Ctrl+J 换行、Shift+Enter（CSI 13;2u / modifyOtherKeys CSI 27;2;13~ /
  ESC CR）换行；多行时上下键留给光标移动。vendored FTXUI
  `third_party/ftxui/src/ftxui/component/terminal_input_parser.cpp` 最小补丁：保留 `\r` 与 `\n`
  区别并识别 Shift+Enter 序列。
- **扩展 UI select 滚动**：选项超过 8 行时分页，选中项移动自动调整 `scrollOffset`，显示上下更多提示。
- **子进程 stderr 捕获**：`JsonlProcess` 新增可选 `captureStderr`（默认 false，不影响其他调用方）
  与非阻塞 `readStderrLine`（poll 后读取，避免阻塞）；TUI 启动 RPC 子进程时启用，reader 线程将
  stderr 行转为 `stderr: ...` 通知（含 error/failed 标红），不再污染全屏画面。
- **测试**：扩展 `tests/rpc_test.py::test_tui_bridge` 覆盖模型/thinking 选择器、`/session`、
  `/tree`、`/resume` 历史加载、Ctrl+J 与 Shift+Enter 多行、Markdown 渲染（断言隐藏 ```）、
  confirm/select 模态与 select 10 项滚动选择、untrusted 进程 stderr 捕获；同步补充 mock 分支与
  10 项 select 扩展脚本。
- **文档**：重写 `docs/tui.md`；更新 `GAPS.md`、`ToDo.md`。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7 通过；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` 0 diff。
- **遗留风险**：`/resume` 未读取 settings.json 自定义 sessionDir；`/tree` 只读（RPC 无 leaf 切换）；
  Markdown 仅行级基础语法且行内标记长行不折行；stderr 仅显示最近一行通知不落日志；未做实机
  Windows/macOS 终端验收。

## 2026-12-25 TUI 斜杠 / 生态命令与分发 / 工具细节收尾批次

- **TUI 与斜杠命令**：
  - RPC prompt 内建新增 `/export [html|md|jsonl] [path]`、`/mcp`、`/settings`、`/copy`、
    `/logout <provider>`、`/login`（返回 CLI 登录指引）；`/help` 列表同步。
  - 新增 RPC 命令 `get_mcp_status` 与 `switch_leaf`（切换当前 session leaf 并重建上下文/prompt
    history；仅在进程内生效，未持久化 leaf 选择）。
  - TUI 新增 `/settings`、`/mcp`、`/copy`（调用 `get_last_assistant_text` 并以 OSC 52 写剪贴板）、
    `/export`、`/fork`（用户消息选择器 → RPC `fork`）、`/clone`、`/logout`、`/login` 指引；
    `/tree` 支持 Enter 切换分支；Ctrl+R 打开 prompt history 选择器；图片内容块显示
    `[image: mime WxH]` 占位。
  - `McpHost` 记录已连接 server/工具摘要并暴露 `statusJson()`；`pi mcp list --json` 输出完整
    JSON 条目（name/transport/status/enabled/url/oauth）。
- **生态命令与分发**：
  - 新增 `pi-cpp usage`（离线本地用量聚合，`byProvider`/`byModel`/`byDay`，明确不查询订阅额度）、
    `pi-cpp share`（会话导出可分享 HTML；`--gist` 调 `gh gist create --public=false`）、
    `pi-cpp bug`（本地脱敏诊断报告，支持 Markdown/JSON/输出文件，不上传）、
    `pi-cpp update`（`self|pi|models|packages|extensions|all|<name>`，支持
    `PI_SELF_UPDATE_COMMAND`/`PI_MODELS_UPDATE_COMMAND`/settings 命令与 `--dry-run`）。
  - CMake 增加 `install(TARGETS pi-cpp ...)` 与 install.sh 安装；新增 `scripts/install.sh`
    （`--prefix/--build-dir/--no-build/--uninstall`）及 `docs/install.md`。
  - CLI help 与 shell completion 补入 `share/bug/usage/update`。
- **工具细节**：
  - JSON Schema 校验新增 `if/then/else`、`not`、对象属性 `default` 应用、`format`
    （date-time/date/time/email/uri/url/uuid/ipv4/hostname，未知忽略）、`patternProperties`；
    仍缺 remote `$ref`、`dependentRequired`/`dependentSchemas`、`contains`。
  - `bash` 工具结果新增与上游字段对齐的 `structuredContent`：`output`（1 MiB 截断）、`truncated`、
    `full_output_path`/`full_output_error`、`exit_code`、`wall_time_seconds`。
- **测试**：
  - `test_core` 新增扩展 schema 关键词用例；
  - `test_builtin_slash_commands` 覆盖 `/help` 新列表、`/settings`、`/mcp`、`get_mcp_status`、
    `/login`、`/copy`、`/export md/html/jsonl`、`/logout` 凭据删除；
  - `test_tui_bridge` 覆盖 `/settings`、`/mcp`、`/copy`、`/export md`、`/fork` 选择器、Ctrl+R、
    `/clone`；
  - `test_ecosystem_cli` 覆盖 `usage`、`mcp list --json`、`share`、`bug`、`update`；
  - 同步更新 `docs/slash-commands.md`、`docs/tui.md`、`docs/ecosystem-cli.md`、
    `docs/tool-validation.md`、`docs/mcp.md`、新增 `docs/install.md`，更新 `GAPS.md`、`ToDo.md`。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure` 7/7；
  `scripts/compare_rpc.py` 0 diff；`scripts/install.sh --no-build --prefix /tmp/...` 安装验证通过。
- **遗留限制**：TUI 内 OAuth 登录仍走 CLI；`/copy` 依赖 OSC 52；tree leaf 切换不持久化、
  branch summary 未接线；`share --gist` 依赖 `gh`；`bug` 不上传；`update` 无内置远程自更新/发布包；
  线上订阅额度、MCP CIMD/list_changed/step-up、扩展动态注册与真实账号验收仍待后续。

## 2026-12-25 方案变更：QuickJS 扩展运行时立项（文档批次，无代码改动）

- **决策**：废弃自研可执行扩展协议（extension.json + JSONL JSON-RPC），学习 pi-rust 引入
  内嵌 QuickJS（quickjs-ng），直接兼容 pi-agent（pi 1.11）TS/JS 扩展。
- **调研结论**（已核实源码）：
  - pi-rust 架构 = vendored quickjs-ng（含 top-level await/bytecode/require-ESM 补丁）+
    pi-js crate（Node 22 内建模块 JS 层 + 原生层 + oxc 转译 + 可选 node 后端）+
    pi-coding-agent/src/extensions（虚拟模块表、48 个 host JS 模块、ext.sync/async op 分发表、
    ExtensionRunner 每会话一 runtime、registry 快照、loader 兼容上游 loader.ts、
    上游 MIT JS vendoring via vendor.json.gz）。
  - pi 1.11 扩展 API 面：Extension 接口（handlers/tools/commands/flags/shortcuts/renderers）、
    ExtensionContext/CommandContext/ReplacedSessionContext、defineTool（exposure/namespace/
    prepare*/render*/outputSchema/constrainedSampling）、40+ 事件、ExtensionUIContext、
    虚拟模块（typebox、pi-ai(+compat/models/oauth/providers/all)、pi-agent-core、pi-tui、
    pi-coding-agent、@mariozechner 别名）、发现规则（package.json `pi.extensions` / index.ts /
    目录扫描 / `pi.native`）。
- **产出**：`docs/plan-quickjs-extensions.md`（目标架构、vendoring 清单与许可、TS 转译两级方案、
  Node 内建与 pi SDK op 分级、旧实现迁移对照表、M0–M5 分阶段计划、迁移策略与开放问题、
  验收标准）；`Goal.md` 更新（撤销“永不做 TS/JS 运行时”，改立 QuickJS 目标，约束与完成标准
  同步）；`ToDo.md` 第 0 项置顶 M0–M5 任务清单；`GAPS.md` 扩展运行时/通用 API 行改为“已立项”；
  `docs/extensions.md`、`docs/extension-events.md` 加废弃横幅（M4 删除）。
- **待用户确认的开放问题**（记录在方案 §10）：旧协议 M4 一次性删除（推荐，未发布无存量用户）；
  native 扩展协议本轮不做；node 后端 M5 可选；MSVC 构建风险与 MinGW 兜底；
  TS 转译采用 vendored ts-blank-space（QuickJS 上运行 + 磁盘缓存）或 C++ 词法剥离器。
- **下一步**：交由其他 AI 按 `docs/plan-quickjs-extensions.md` M0 开始实施。

## 2026-12-25 QuickJS 扩展方案：用户决策确认（文档更新，无代码改动）

- 用户对 `docs/plan-quickjs-extensions.md` 第 10 节开放问题的四项决策已落实进文档：
  1. 旧协议相关文档和代码文件在 M4 **移入 `tmp/废弃自研协议/` 目录，不直接删除**；
     （`tmp/` 只读约束仅针对上游参考实现，自研归档目录由用户指定允许。）
  2. **不做 pi-rust native 协议**——引入 QuickJS 只为对齐原版 pi-agent 插件扩展能力；
     `pi.native` 仅输出不支持诊断（Goal.md 明确永不做、GAPS.md 明确不做清单同步）。
  3. node 后端（`--extension-runtime node`）M5 可选：用户同意，保留。
  4. **TS 转译直接用 C++ 实现**：新增自研库 `third_party/ts-strip/`（语义等价于
     ts-blank-space，词法状态机剥离、无 QuickJS 依赖），加大测试：规则单测 +
     从 `tmp/pi-1.11.0`/`tmp/pi-rust-0.13.9` 抽取真实 TS 的差分语料（开发期用 tsc/
     ts-blank-space 生成期望输出，commit 进夹具由 ctest 比对）+ 运行时等价抽样。
- 更新文件：`docs/plan-quickjs-extensions.md`（第 1/2/4/5/8/9/10/11 节）、`Goal.md`
  （依赖清单/明确永不做/扩展运行时变更）、`ToDo.md`（M1/M4/永久边界）、`GAPS.md`
  （明确不做清单）、`docs/extensions.md`、`docs/extension-events.md` 横幅。

## 2026-12-25 QuickJS 扩展运行时 M0：引擎 vendoring 与 RAII 封装

- **Vendoring**：`third_party/quickjs/` 从 `tmp/pi-rust-0.13.9/vendor/rquickjs-sys/quickjs`
  拷贝 quickjs-ng（MIT，含 pi-rust 的 top-level await/bytecode/require-ESM 补丁与 LICENSE/CMakeLists）。
  根 `CMakeLists.txt` 以 `QJS_ENABLE_INSTALL=OFF`、`QJS_BUILD_EXAMPLES=OFF`、
  `QJS_BUILD_CLI_STATIC=OFF`、`QJS_BUILD_LIBC=OFF`、`QJS_BUILD_WERROR=OFF` 加
  `add_subdirectory(third_party/quickjs EXCLUDE_FROM_ALL)`，静态库目标 `qjs`，不构建 CLI/示例、
  不产生安装规则。
- **C++ 封装**：新增 `pi-cpp-js` 目标（`src/runtime/src/js/js_runtime.{hpp,cpp}`，位于 runtime 层），
  链接 `pi-cpp-ai` + `qjs`；`pi-cpp-runtime` 以 PUBLIC 链接该目标。
  - `JsError`（message/stack）、`JsValue`（RAII 引用计数：adopt/borrow/copy/move/release，
    类型查询，绑定单一 JSContext）。
  - `JsRuntime`：runtime/context RAII；`eval`/`evalModule`；`globalObject`；
    `toJson`/`fromJson`（pi::ai::Json ⇄ JSValue，JSON.stringify 形状语义：对象省略
    undefined/function/symbol，数组转 null；BigInt/function/symbol 顶层拒绝、循环深度 128 拒绝、
    取属性异常转为 JsError、跨上下文拒绝；嵌入 NUL 字符串与对象键支持）；`toString`；
    `runPendingJobs`（promise microtasks，异常传播）；全局 `setTimeout`/`clearTimeout`
    （参数/延迟/非函数类型检查）+ `runDueTimers` + `runUntilIdle`（含未来 timer 等待与
    max_steps 保护）；`requestInterrupt`/`clearInterrupt`（JS 中断处理器）；
    `setMemoryLimit`/`setMaxStackSize`。
  - 所有 JS 对象/字符串引用经 RAII 释放，异常路径（递归转换、getter/timer/job 异常、
    循环引用、内存限制）经验证不会触发 QuickJS `JS_FreeRuntime` GC 泄漏断言。
- **测试**：新增 `tests/test_js_runtime.cpp`（可执行目标 `pi-cpp-test-js`，ctest 名称
  `js_runtime`），覆盖：整数/字符串/嵌套对象 eval；RAII copy/move/release/borrow 与跨上下文
  拒绝；`toString`；Json→JS→Json 往返（含 NUL 字符与嵌套）；fromJson 值在 JS 中可用；
  promise microtask/链；setTimeout 参数/嵌套顺序/clearTimeout/延迟等待；Error stack 与语法
  错误恢复；JSON 形状语义、BigInt、循环引用深度、getter 异常；timer 回调异常后恢复；
  interrupt 打断死循环并恢复；setTimeout 非函数报错；内存限制触发错误；带挂起 timer 的
  析构；基本 `evalModule`。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure`
  **8/8 通过**（新增 js_runtime 0.02s）；`python3 scripts/compare_rpc.py --pi-bin pi
  --pi-cpp-bin ./build/pi-cpp --timeout 15` → `OK: 6 records compared, structures match`。
- **更新文档**：`docs/plan-quickjs-extensions.md`（状态 + M0 完成明细/限制）、`ToDo.md`
  （基线 8/8 + M0 完成）、`GAPS.md`（扩展运行时行 M0 已启动）。
- **遗留限制（M1 范围）**：`JsRuntime` 非线程安全；无模块加载器/虚拟模块表/TS 转译
  （`evalModule` 无 host loader，静态 import 暂不可用）；Node 内建仅 `setTimeout`/`clearTimeout`。

## 2026-12-25 QuickJS 扩展运行时 M1：TS 剥离库 / 模块加载 / 事件循环

- **`third_party/ts-strip/`（C++17 独立库 `pi-ts-strip`）**：`ts_strip.{hpp,cpp}` 实现 TS 类型剥离，
  保留字节长度/换行/列位置（类型范围替换为空格）；覆盖类型注解、interface/type alias/declare、
  泛型与类型参数、`as`/`satisfies`、非空 `!`、import/export type（含 inline type specifier）、
  类修饰符/类型参数/implements、`this` 参数、函数/箭头/方法/对象方法签名、catch 注解、for 变量、
  类型断言 `<T>x`、泛型调用类型实参等；对 enum、runtime namespace、parameter properties、
  decorators、import-equals 输出带行列号诊断失败（JSX 不支持）。单测
  `tests/test_ts_strip.cpp` 覆盖规则集；差分语料 `tests/fixtures/ts-strip/` 包含 10 个 pi 1.11
  真实 TS 文件（MIT，README 记录来源与生成方式），expected 由本地 tsc 7 ESNext 生成，测试比较
  去注释/去尾逗号后的代码等价并校验字节长度/换行数（ctest `ts_strip` 0.07s）。
- **`js_ts_transpile.{hpp,cpp}`**：`TsTranspiler` 封装 ts-strip；内容寻址缓存
  `<cache_dir>/<sha256(version+source)>.js`（coarse 目录创建 0700、临时文件+rename 原子写、
  失败不影响主流程、`.d.ts` 拒绝、诊断含文件名）。
- **`js_module.{hpp,cpp}`**：`VirtualModules`（source/json/alias 注册与查询）+
  `JsModuleSystem`（安装 QuickJS module loader，构造登记 `globalThis.__pi_js_module.loadCjs`
  内部钩子、析构清理缓存/loader/钩子）：
  - ESM 导入：`JS_LoadModule` + 泵 jobs/timers 至 promise settle（支持 top-level await；
    rejected 通过 `JS_Throw` 还原 stack 抛 JsError）；
  - CJS：wrapper `(function(exports,require,module,__filename,__dirname){...})`，
    `require` 用闭包数据绑定当前模块 key，模块缓存支持循环依赖；`require` ESM 走
    `JS_RequireModule` 补丁，require JSON 走 `JS_ParseJSON`；ESM 导入 CJS/JSON 生成
    default-export facade；
  - 虚拟模块：别名、JSON、source、虚拟路径相对解析与扩展探测；文件解析：路径归一化、
    扩展/目录 index 探测、`node_modules` 向上查找、package.json `exports`
    （import/require/node/default 条件、子路径、`./*` 基础模式）、`module`/`main`/index；
  - TS 文件经 TsTranspiler 自动转译；`.js`/`.ts` 按顶层 import/export 检测 ESM，否则 CJS；
    `.mjs/.mts`/`.cjs/.cts`/`.json` 固定格式；hashbang 转为 `//`、NUL 替换；
  - 测试 `tests/test_js_module.cpp`（ctest `js_module`）覆盖缓存与上述模块场景，
    含缺失模块/TS 错误/ESM、CJS 求值异常/语法错误传播。
- **`js_loop.{hpp,cpp}`**：线程拥有的 `JsRuntime` 事件循环；`post`/`runSync`/`callSync<R>`
  （线程安全队列 + cv + future，异常回传，同线程直接执行，stop drain 队列）；
  timer 唤醒回调与 `nextTimerDue`、循环泵 jobs/due timers；`newPromise(PromiseResolver*)` +
  线程安全 `PromiseResolver::resolve(Json)/reject(string)`（循环线程 settle，重复 settle 忽略，
  停机释放 pending resolving funcs）；`requestInterrupt()/clearInterrupt()` 通过
  `JsRuntime::setInterruptFlag` 与外部 `std::atomic<bool>` 打断忙 JS；`setErrorHandler`
  捕获 timer/job/plain task 异常（默认 stderr）。测试 `tests/test_js_loop.cpp`（ctest `js_loop`）
  覆盖 callSync/post 顺序与线程、C++/JS 异常、timer/嵌套 timer、promise resolve/reject/
  跨线程/move/重复 resolve、timer 异常恢复、忙循环 interrupt 与恢复、stop 幂等与停止后行为。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure`
  **11/11 通过**（新增 ts_strip/js_module/js_loop）；`compare_rpc.py` 仍 0 diff（本次未改 RPC）。
- **文档**：`docs/plan-quickjs-extensions.md`（M1 完成明细与限制）、`ToDo.md`（基线 11/11 +
  M1 完成）、`GAPS.md`（扩展运行时 M0+M1 已完成）、`tests/fixtures/ts-strip/README.md`。
- **遗留限制（M2/M3/M5）**：无字节码缓存、无 import attributes/import maps/远程 URL；
  Node 内建模块未实现（`node:` 报错，M3）；ESM 导入 CJS 仅 default export（无命名导出探测）；
  TS paths/`.js`→`.ts` 映射未做；JSX/decorators/enum/namespace 不支持；PromiseResolver 仅
  Json 值；timer 异常走 error handler 不 reject promise。

## 2026-12-25 QuickJS 扩展运行时 M2（M2-A MVP：宿主 / 虚拟模块 / rpc 接入）

- **PiExtHost**（`src/runtime/src/pi_ext/pi_ext_host.{hpp,cpp}`）：
  - 发现：`<cwd>/.pi/extensions`（项目，受 trust 门控）、`<agentDir>/extensions`（用户）、
    extraPaths；直接 `*.ts/*.js/*.mts/*.cts/*.mjs/*.cjs`、子目录 `index.*`、
    `package.json` `pi.extensions` 数组；排除 paths/glob；`pi.native` 输出不支持诊断；
    legacy `extension.json` 被忽略（旧宿主迁移期继续处理 `.pi-cpp/extensions`）。
  - 每宿主按需创建 `JsLoop` 线程 + 独立 `JsRuntime` + `JsModuleSystem`（cwd + agentDir/cache/pi-ext-js）；
    loop 线程内加载扩展（import TS/JS → default factory(api) → await 工厂 Promise），
    宿主线程生成 tools/commands 快照；析构时先在 loop 线程释放 module system 再 stop。
  - `Core` 同步 op 分发（`piHost.call`）：tool.register/tool.update、command.register/commands.list、
    tools.list/set、flag/session/host 占位、ui 9 方法（经既有 UI handler → RPC
    `extension_ui_request/response`）、log.error、node.process/chdir/stdout/stderr/os/base64/
    crypto/child_process 与 node.fs（read/write/append/exists/readdir/mkdir/rm/unlink/stat/
    realpath/copy/rename/mkdtemp/chmod）；预留 reserved 工具名/重名跳过。
  - `ExtTool` 适配 `pi::agent::Tool`：执行经 `loop.callSync` 调 JS `__pi_call_tool` 并 await；
    `onUpdate` 经 `tool.update` op 回调 `ToolUpdateCallback`；`toolResultFromJson` 解析
    content/details/structuredContent/isError/terminate；待清理 update 回调。
  - 事件：`emitEvent` 异步 post 到 loop 线程 → JS `__pi_dispatch_event` 逐扩展 await 处理器
    （注入 `event.type`；异常记 stderr）；命令 `executeCommand` 同步调 JS `__pi_call_command`
    并 await；`beforeToolCallHook`/`afterToolCallHook` 当前 allow/no-op（wrapper API 归 M2-B）。
- **虚拟模块与 bootstrap**（`src/runtime/src/pi_ext/pi_ext_virtual_modules.{hpp,cpp}`）：
  - bootstrap 安装进程对象（host op 提供 cwd/env/platform/versions 等）、Buffer（Uint8Array 实现）、
    TextEncoder/Decoder、EventEmitter、timers/interval/queueMicrotask、`piHost.call`
    异步包装，定义 `__pi_create_api`（`on`/`registerTool`/`registerCommand`/`registerFlag`/
    `registerShortcut`/`getCommands`/`getActiveTools`/`setActiveTools`/sendMessage 等）、
    `__pi_call_tool`（onUpdate）、`__pi_call_command`（命令 ctx 补充方法）、`__pi_dispatch_event`；
    ctx 含 ui 9 方法（select/confirm/input/editor/notify/setStatus/setWidget/setTitle/
    setEditorText；custom 明确不支持）、sessionManager/modelRegistry 最小只读视图、isIdle/
    isProjectTrusted/getSystemPrompt 等。
  - 虚拟模块：`typebox` / `typebox/value` / `typebox/compile`（Type 构造器 + required 处理 +
    最小 Check/Compile）、`@earendil-works/pi-coding-agent`（VERSION/defineTool/getAgentDir/
    withFileMutationQueue/formatReadLineRange/占位 create*ToolDefinition）、`@earendil-works/pi-ai`
    （Type/StringEnum/uuidv7/内容辅助 + compat/models/oauth/providers 空模块）、
    `@earendil-works/pi-agent-core`（最小占位）、`@earendil-works/pi-tui`（Text/Box/Editor/
    CustomEditor/Key/matchesKey/visibleWidth/truncateToWidth/wrapTextWithAnsi 等最小占位）、
    `@mariozechner/*` 与 `@sinclair/typebox*` 别名；Node 内建最小集：`node:process`/`process`、
    `node:buffer`/`buffer`、`node:path`/`path`（POSIX）、`node:os`/`os`、`node:fs`、
    `node:fs/promises`、`node:events`/`events`、`node:util`/`util`、`node:url`/`url`、
    `node:child_process`/`child_process`（execSync/spawnSync 最小）、`node:crypto`/`crypto`
    （randomBytes/randomUUID/createHash sha256/timingSafeEqual）、`node:timers`/`timers`、
    `node:assert`/`assert`、`node:stream` 空模块。
- **rpc 接入（迁移期双宿主）**：`RpcServer` 同时持有旧 `ExtensionHost` 与 `PiExtHost`；
  `buildToolSet` 创建/注册工具并合并 exposures（旧→新→MCP），组合 before/after hooks（旧优先，
  QuickJS hook allow）；`onAgentEvent`/`emitExtensionEvent` 双广播；`handlePrompt` 命令检测与
  `handleExtensionCommandPrompt` 分发两者；`get_commands` 合并命令（source/sourceInfo）；
  `extensionCount` 累加；`performReload` 同步替换并重建 hooks，维持 session_shutdown/start 顺序；
  `--no-extensions` 同时禁用。
- **测试**：新增 `tests/test_pi_ext_host.cpp`（ctest `pi_ext`）与
  `tests/rpc_test.py::test_pi_ext_quickjs`（MockHandler 分支 PIEXT_TOOL）；覆盖真实 TS 扩展
  （typebox+node:fs/path）工具 schema/execute/onUpdate/details、命令 + `ctx.ui.select/confirm/
  notify` + `pi.getCommands()`、session_start/自定义事件异步投递、用户 `package.json`
  `pi.extensions` 扩展、trust 门控、禁用、extra path/排除/reserved 冲突；RPC 端到端覆盖
  get_commands 元数据、`/piextcmd` UI 往返与 prompt 回流、扩展工具调用结果。
- **文档**：新增 `docs/pi-extensions.md`（目录/发现/trust、API、ctx/UI、事件、虚拟模块、
  Node 内建子集、实现结构、测试、M2-A 限制）；`docs/plan-quickjs-extensions.md` M2 标记完成
  与明细；`docs/extensions.md`/`docs/extension-events.md` 链接新文档；`ToDo.md` 基线 12/12 +
  M2 完成；`GAPS.md` 扩展运行时/通用 API 行更新。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure`
  **12/12 通过**（新增 `pi_ext`）；`tests/rpc_test.py` 全绿（含 `test_pi_ext_quickjs`）；
  `compare_rpc.py` → `OK: 6 records compared, structures match`。
- **遗留限制**：M2-B（完整事件集与 tool_call/tool_result/provider/context 拦截、完整
  sessionManager/modelRegistry/contextUsage/compact、newSession/fork/navigateTree/switchSession、
  sendMessage/sendUserMessage、provider/virtualModel 注册、resources/storage/packages API、
  wrapper API、嵌套 executeTool、flags/shortcuts、ui.custom）与 M2-C（renderers/markdownTransformer/
  完整 pi-tui/autocomplete/editor factory 等）；Node 内建缺 console/fetch/http/zlib/stream 完整实现/
  异步 child_process/worker_threads/WebAssembly 等（M3）；旧协议仍在 `.pi-cpp/extensions`
  由旧宿主加载直至 M4 归档。

## 2026-12-25 QuickJS 扩展运行时 M3：Node 内建模块补全（M3-A + 兼容表 + 夹具）

- **Node 内建模块（M3-A）**：
  - 新增虚拟模块/全局：`node:console`/`console`、`node:querystring`、`node:string_decoder`、
    `node:perf_hooks`、`node:zlib`、`node:stream`、`node:stream/consumers`、`node:stream/web`、
    `node:stream/promises`、`node:timers/promises`、`node:constants`、`node:module`、
    `node:util/types`、`node:assert/strict`；增强 `node:crypto`（OpenSSL EVP: sha1/sha256/
    sha512/md5 hash、createHmac、pbkdf2Sync/pbkdf2、randomFillSync、randomBytes callback）、
    `node:fs`/`fs/promises`（truncate/symlink/readlink/utimes 等）、`node:url`
    （URL/URLSearchParams 完整基础、href 写回、urlToHttpOptions）、`node:path`（normalize
    保留尾斜杠）、`node:util`（format %d/%i/%f/%j 对齐 Node、TextEncoder/Decoder 等）、
    `node:events`（prependListener/once wrapper/未处理 error 抛/EventEmitter.on 异步迭代）、
    `node:child_process`（POSIX fork/exec 管道捕获分离 stdout/stderr+timeout+stdin input；
    exec/spawn 伪异步事件；fork 抛 ERR_PI_UNSUPPORTED）。
  - 增强全局 `Buffer`（数值读写 8/16/32/double/float/BigInt64、utf16le/base64url/hex/latin1、
    write 不拆多字节字符、copy/fill/indexOf/lastIndexOf/includes/equals/compare/swap/toJSON/
    isEncoding/bytelength 等）、`TextEncoder.encodeInto`、`TextDecoder` stream/BOM 缓冲、
    `Blob`/`Headers`/`Request`/`Response`/`FormData`/`AbortController`/`AbortSignal`/
    `btoa`/`atob`/`fetch`（宿主 `node.fetch` 经 `pi::ai::HttpClient::request` 支持任意方法）。
  - 宿主 ops：`node.zlib.sync`（zlib 可用时编译）、`node.crypto.hash/hmac/pbkdf2`（OpenSSL
    可用时；否则 sha256 回退）、`node.fetch`、改进 `node.child_process.execSync` 与
    `node.os.info`（totalmem/freemem/hostname）、`node.process.info`（ppid）。
  - CMake：`pi-cpp-runtime` 在找到 OpenSSL 时链接 Crypto 并定义 `PI_CPP_HAS_OPENSSL`；
    从 `resources/pi_ext_js/unsupported.js` 配置期生成 `pi_ext_unsupported_js.hpp` 嵌入。
- **不支持表与模块**：新增 `resources/pi_ext_js/unsupported.js`（`ERR_PI_UNSUPPORTED`、
  `IMPLEMENTED_MODULES`、`UNSUPPORTED_MODULES`、`UNSUPPORTED_APIS`、`DIFFERENCES`、
  `unsupportedError`、`assertSupported`）嵌入为虚拟模块 `pi:unsupported`；未支持的内建
  （net/http/https/worker_threads/vm/tls/dgram/dns/cluster/sqlite/test/readline 等 23 个）
  注册为导入即抛 `ERR_PI_UNSUPPORTED`；`process.binding`/`process.dlopen`/`process.exit` 同样抛错。
- **测试**：
  - `tests/test_pi_ext_host.cpp` 新增 M3 扩展命令 `m3`（Buffer/编码/字符串解码/querystring/
    events/URL/crypto/zlib/perf_hooks/stream/Web stream/fs promises/fs 扩展/child_process 分离
    stdout-stderr/assert/types/module/constants/timers-promises/fetch 全局/unsupported 表/
    `node:net` 导入与 `process.dlopen` 的 ERR_PI_UNSUPPORTED 校验）；
  - 新增 pi-rust Node 夹具移植：`tests/fixtures/node-compat/buffer.fixture.js` +
    `buffer.expected.json`、`core.fixture.js` + `core.expected.json`（由 Node 24 生成期望值，
    `pi_ext` 测试自动加载对比；buffer 逐字段匹配 Node；core 断言/路径/util/events/querystring/
    process/module 匹配 Node）；
  - `tests/rpc_test.py::test_pi_ext_quickjs` 增加 MockServer `/pi-fetch` GET 与 `/pi-echo` POST
    分支，端到端验证 `fetch`/Headers/Response.text 与 POST body。
- **文档**：新增 `docs/node-compat.md`（模块矩阵/不支持列表/差异/测试/后续）；
  `docs/pi-extensions.md` 第 4 节替换为 M3-A 说明并链接；`docs/plan-quickjs-extensions.md`
  M3 标记“M3-A 完成 + M3-B 部分”；`ToDo.md` 更新 M3 状态；`GAPS.md` 扩展运行时行更新；
  `resources/pi_ext_js/LICENSES.md`、`tests/fixtures/node-compat/README.md`。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure`
  **12/12 通过**（`pi_ext` 含夹具对比）；`tests/rpc_test.py` 全绿；`compare_rpc.py` 0 diff。
- **遗留（M3-B 剩余，已登记为 ERR_PI_UNSUPPORTED）**：worker_threads、net/http/https、
  WebAssembly、sqlite、async_hooks/diagnostics_channel 等；`fetch` 无流式响应/取消；
  `child_process` async 为伪异步；`zlib` 仅同步基础；`URL`/`util.inspect` 为简化实现；
  OpenSSL/zlib 缺失时对应 crypto/zlib 功能降级或报错。

## 2026-12-25 QuickJS 扩展运行时 M4：旧协议归档 + M2-B 高级 op

- **旧协议归档（`tmp/废弃自研协议/`，不删除，按用户决策）**：
  - 移入 `src/extensions.hpp`、`src/extensions.cpp`、旧 `docs/extensions.md` /
    `docs/extension-events.md`（保存为 `docs/extensions-legacy.md` /
    `docs/extension-events-legacy.md`）、`examples/packages/pi-squeeze` 的
    `extension.json` + `squeeze.py`。
  - 复制 M4 前快照：`tests/old_rpc_test_snapshot.py`、
    `packages_cli_legacy_extensions_cli.cpp`。
  - 新增 `tmp/废弃自研协议/README.md` 说明归档内容与主线替代（QuickJS 扩展）。
  - CMake 移除 `extensions.cpp`；`rpc.cpp` 移除 `ExtensionHost`、双宿主分支、旧
    `extensionCount`/命令/事件/hooks 分支与 `extensions_` 成员，改为仅 `PiExtHost`。
  - `.pi-cpp/extensions` 不再扫描；`PiExtHost` 与 `extensions` CLI 检测到旧目录时输出
    一次性迁移提示；`config.cpp` 项目 trust 诊断标记改为 `.pi/extensions`。
  - `packages_cli.cpp` 的 `extensions` CLI 重写为 pi 入口规则：
    `package.json` 的 `pi.extensions`（文件或含 index 的目录）/ `pi.native` 不支持诊断 /
    目录 `index.{ts,js,mts,cts,mjs,cjs}` / 容器目录文件扫描；`list/info/validate` 输出
    `entryPoints`/`manifestPath`/`extensionDir`/`source`/`scope`/`package`/`valid`/
    `diagnostics`；`validate` 支持缺失 pi.extensions 路径诊断。
  - `examples/packages/pi-squeeze` 迁移为 TS 扩展 `extensions/pi-squeeze/index.ts`：
    通过 `pi.on("tool_result", ...)` 压缩 bash 输出，替换旧 wrapper/after。
- **M2-B 高级 op（已落地部分）**：
  - `PiExtHost`：新增 `HostBridge`（`setHostBridge`）、宿主快照（`updateHostSnapshot`/
    `hostSnapshot`/`host.snapshot`）、`runHook(event)` 同步钩子调用。
  - 上下文/API：`makeCtx` 由快照构建 sessionManager（id/file/name/cwd/dir/leafId/entries/
    branch）、modelRegistry（models 列表 find/get/getAll/getAvailable/resolve）、model/
    scopedModels/thinkingLevel/isIdle/hasPendingMessages/getSystemPrompt/getSystemPromptOptions/
    waitForIdle/getContextUsage/compact/abort/shutdown；`getAllTools`/`getSettings`/
    `getMcpServers`/`getFlag`/`getFlags`/`getModel`/`setModel`/`setThinkingLevel`；
    `registerFlag` 保存默认值、`registerShortcut`/`registerProvider`/`unregisterProvider`/
    `registerVirtualModel`/`unregisterVirtualModel`/`registerMcpServer`/`unregisterMcpServer`
    记录并接桥；`wrapToolDefinition(s)` 导出（pi-agent-core/pi-coding-agent）；
    `prepareArguments` 支持；工具上下文 `ctx.tools` + `ctx.executeTool`（宿主桥
    `tools.execute`，嵌套 ID `<id>/nested`）。
  - 事件钩子：bootstrap `dispatchHook` + C++ `beforeToolCallHook`/`afterToolCallHook` 实现
    `tool_call`（原地修改 input / block/reason/terminate）与 `tool_result`（content/
    details/isError/terminate）；RPC `handlePrompt` 前 `input` 钩子（transform/handled）；
    provider 钩子经 RPC `AgentOptions.streamFn` 包装：`before_provider_request`（payload
    回写 systemPrompt/maxTokens/temperature/reasoningEffort）、`before_provider_headers`
    （headers 修改应用于请求）、`after_provider_response`（近似 status 观察事件）。
  - 宿主桥（RPC `piExtHostBridge`）：`session.new`/`session.fork`/`session.navigateTree`/
    `session.switch`/`session.setName`/`session.appendEntry`、`host.reload`/`host.abort`/
    `host.compact`/`host.sendMessage`/`host.sendUserMessage`、`model.set`/`thinking.set`/
    `tools.execute`、`provider.register`（写入模型注册表）/`unregister`、
    `resources.refresh`；桥接内部调用 handler 时用线程局部输出抑制避免无 id 响应。
  - 快照刷新：RPC 构造/`emitSessionLifecycle`/`reload`/`get_state`/模型/思考级别/
    session 名称/Agent start/end 时更新；构建每会话快照（session entries/branch、models、
    model/thinkingLevel、tools、systemPrompt、settings 等）。
  - 观察事件接入：`resources_discover`（startup/reload）、`user_bash`（RPC bash 请求）。
- **测试迁移与新增**：
  - `tests/rpc_test.py` 所有旧协议用例迁为 QuickJS 扩展（`.pi/extensions/<name>/index.js`）：
    extension host/commands+UI/tool_search deferred/tool_search hidden 排除/trust gating/
    settings extra+excluded/packages CLI 与 RPC 集成/TUI 扩展命令/事件 API/reload 热重载；
    删除旧内联 Python 扩展脚本与 `extension.json` 夹具（归档到 tmp）。
  - `tests/test_pi_ext_host.cpp` 移除 legacy extension.json 夹具。
  - `buildToolSet` 对 `exposure == "hidden"` 的工具不进入模型/搜索列表（修复 tool_search
    hidden 暴露）。
  - 新增 `tests/rpc_test.py::test_pi_ext_advanced`：M2-B 端到端覆盖 `prepareArguments`、
    嵌套 `executeTool`、`tool_call` block/修改 input、`tool_result` 修改、`input` transform、
    `before_provider_request`/`before_provider_headers`/`after_provider_response`、
    `sessinfo`（sessionId/entries/model/thinking/flag/tools/settings/mcp）、
    `sendUserMessage`、`newSession`、`user_bash`、`resources_discover`（startup/reload）；
    MockServer 增加 `ADV_*`/`TRANSFORMEDINPUT`/`EXT_SENT_MSG` 分支并校验 max_tokens=777
    与 `X-Adv-Header: 1`。
- **文档**：重写 `docs/extensions.md`、`docs/extension-events.md`；更新
  `docs/pi-extensions.md`（M2-B 能力/测试/限制）、`docs/plan-quickjs-extensions.md`（M4 完成）、
  `docs/packages.md`、`docs/project-settings.md`、`docs/tool-search.md`、`docs/reload.md`、
  `docs/import-and-history.md`、`examples/packages/README.md`、`ToDo.md`、`GAPS.md`、本条目。
- **验证**：`cmake --build build -j4` 无告警；`ctest --test-dir build --output-on-failure`
  12/12 通过；`tests/rpc_test.py ./build/pi-cpp` 全绿（含 `test_pi_ext_advanced` 与迁移用例）；
  `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15` →
  `OK: 6 records compared, structures match`。
- **遗留限制（M4 后）**：`before_provider_request` 不改 messages/tools；`after_provider_response`
  status 近似、headers 空；virtualModel 只登记未路由；扩展注册 MCP 只记录未连接；flags 不解析
  额外 CLI 参数；shortcuts 未绑定 TUI；`sessionManager.getTree()` 空；`resources_discover` 结果
  未被宿主消费；`user_bash` 仅观察；`context`/`context_with_system`/`session_before_*`/
  `before_agent_start`/`agent_before_settle`/`tool_execution_*` 变换/`ui.custom`/renderers/
  storage/packages API 仍待 M2-B 后续或 M2-C；M3-B Node 剩余模块与 M5 node 后端未做。

## 2026-12-25 M4 收尾：文档一致性同步

- 同步 `ToDo.md`（扩展宿主现状、M3 完成标记、M5 可选）与 `GAPS.md`（扩展工具/wrapper、扩展命令、
  UI、实施信任、扩展事件进度、测试基线 12/12、pi-squeeze 说明、剩余事项）。
- 同步 `docs/project-settings.md`（测试基线 12/12、trust 说明）、`docs/pi-extensions.md`
  （getCommands 描述）以及前述 M4 文档重写（`docs/extensions.md`、`docs/extension-events.md`、
  其他引用文档）。
- 本次仅文档收尾，代码未变；最终验证基线：构建无告警、ctest **12/12** 通过、
  `rpc_test.py` 全绿（含 `test_pi_ext_advanced`）、`compare_rpc.py` 0 diff。

## 2026-12-25 QuickJS 扩展运行时 M5：M2-C 渲染/custom UI + 可选 Node 后端

- **M2-C 渲染与 UI 深度**：
  - `pi_ext_virtual_modules.cpp` bootstrap：新增 mock theme/keybindings、组件行式归一化
    （字符串/数组/`render(width)`/Text）、`renderCustom`（message/entry）、`renderTool`
    （工具定义 renderCall/renderResult + `registerToolRenderer` resolver 链 + renderShell）、
    `transformMarkdown`（messageTypes 过滤）、autocomplete provider 链
    （`__pi_autocomplete_get`/`apply`/`triggers`）、terminal input 链、custom 面板管理器
    （`ctx.ui.custom` Promise/`done`/`handleInput`/`dispose`/onHandle/overlayOptions、
    `__pi_custom_input`/`cancel`）、自定义编辑器（`setEditorComponent`/`__pi_render_editor`/
    `__pi_editor_input`）、working message/visible/indicator/hidden thinking label、
    footer/header、paste/getEditorText/setToolsExpanded；注册方法
    `registerMessageRenderer`/`registerEntryRenderer`/`registerToolRenderer`/
    `registerMarkdownTransformer`/`registerToolResultExpander` 落态；改进了 pi-tui 最小
    `Text`/`Box` 渲染（换行/padding/宽度）。
  - `pi_ext_host.{hpp,cpp}`：Core 新增 `renderer.register` 与 ui 扩展 op 分发；新增公开同步
    回调 `renderCustomMessage`/`renderCustomEntry`/`renderTool`/`transformMarkdown`/
    `autocompleteGet`/`autocompleteApply`/`terminalInput`/`customInput`/`customCancel`/
    `renderEditor`/`editorInput`（通过 JS 全局 helper，兼容 Promise await）。
  - `js_loop.{hpp,cpp}`：新增 `pumpLoopTasksOnCurrentThread()`，`awaitJsValue` 在等待 Promise
    期间泵送排队任务，使 QuickJS 后端的异步 `ctx.ui.custom` 能在命令 await 期间接收
    `custom_ui_input`（否则 JsLoop 线程被 await 占用导致自定义 UI 输入死锁）。
  - `rpc.cpp`：新增 RPC 命令 `render_message`/`render_entry`/`render_tool`/
    `transform_markdown`/`autocomplete_get`/`autocomplete_apply`/`terminal_input`/
    `custom_ui_input`/`custom_ui_cancel`/`render_editor`/`editor_input`；
    `handleExtensionUiRequest` 新增 `ui/custom`（emit `method:"custom"`）、`ui/custom.close`
    （`customClose`）、`ui/terminalInput`、`ui/setWorkingMessage`/`Visible`/`Indicator`、
    `ui/setHiddenThinkingLabel`、`ui/setFooter`/`Header`、`ui/setEditorComponent`、
    `ui/addAutocompleteProvider`、`ui/pasteToEditor`、`ui/getEditorText`、
    `ui/setToolsExpanded`、`ui/editorRender`/`editorEvent`、`ui/overlay`；
    `get_messages` 追加当前分支 `display:true` 的 `custom_message` 条目（role custom）。
  - `tui.cpp`：同步 RPC 请求机制（`tuisync_*` id + 条件变量）；transcript 渲染接入自定义消息
    渲染器、Markdown 变换缓存、工具渲染器（call/result）缓存；新增 custom 模态面板（按键转发/
    Esc 取消/行显示）；terminal input 钩子 consume/transform；working message/indicator、
    hidden thinking label、footer/header 行；自定义编辑器启用时按键转发 `editor_input` 并显示
    `render_editor` 行；处理 `custom`/`customClose`/working/footer/header/terminalInput/
    setEditorComponent/editorEvent/pasteToEditor 等 UI 请求。
- **可选 Node 后端（`--extension-runtime quickjs|node|auto`）**：
  - `config.{hpp,cpp}`：新增 `CliOptions/RuntimeConfig::extensionRuntime`，解析
    `--extension-runtime`（缺参数/无效值报错），读取 settings `extensionRuntime` 与 env
    `PI_EXTENSION_RUNTIME`（env 无效值警告并忽略；优先级 CLI > env > settings；默认 quickjs）。
  - 新增 `src/runtime/src/pi_ext/node_backend.{hpp,cpp}`（CMake 加入 `pi-cpp-runtime`）：
    查找 node（`PI_NODE_EXECUTABLE` 或 PATH），在 `agentDir/cache/pi-ext-js/node-extensions/`
    写入 `main.cjs`/`worker.cjs` 与实例 config JSON；POSIX fork/exec + stdin/stdout JSONL 协议，
    Node `worker_threads` 执行扩展，`module.registerHooks` 映射 pi SDK 虚拟模块与别名（Node 内建
    与 `node:*` 走真实 Node 模块），worker 中用同一 bootstrap JS 后恢复 Node 原生全局
    （process/Buffer/fetch/console/timers/URL 等）；MessageChannel + SharedArrayBuffer/Atomics
    实现 worker 内同步 `piHost.call`；支持 call_tool/call_command/dispatch_hook/dispatch_event/
    call_global；reader 线程分发 hostCall 到 `Core::dispatchSync`；启动失败/不可用返回错误；
    stop 发 shutdown/回收/必要时 SIGKILL；Windows 构建返回不支持并回退 QuickJS。
  - `PiExtHost`：构造参数新增 `extensionRuntime`；`entriesWantNode` 检测 package.json
    `pi.runtime=="node"` 或扩展包内 `.node` addon（auto 模式）；node 后端启动/回退警告；
    Core 增加 `NodeBackend* node`；executeTool/executeCommand/dispatchHook/emitEvent/公开渲染
    回调均支持 Node 分支；析构停止 Node 后端；新增 `usingNodeBackend()`。
  - `rpc.cpp`：PiExtHost 传入 `cfg.extensionRuntime`；`tools.execute` 对 Node 后端的嵌套扩展
    工具返回明确错误（避免同步桥死锁）；帮助文案加入 `--extension-runtime`；
    `ecosystem_cli.cpp` completion 脚本加入该选项。
- **测试**：新增 `tests/rpc_test.py::test_pi_ext_m2c`，覆盖 render_message/entry/tool(renderShell)/
  transform_markdown/autocomplete get+apply/terminal_input consume+transform/custom UI 模态
  （初始/更新/关闭/overlay/返回值）/working 事件/appendEntry 持久化/扩展工具执行，并分别以
  默认 QuickJS、`--extension-runtime node`、`--extension-runtime auto`（扩展 package.json
  `pi.runtime == "node"`）运行验证运行时探针（quickjs vs node）与节点回退无警告。MockServer 新增
  `M2C_TOOL` 分支。
- **文档**：更新 `docs/plan-quickjs-extensions.md`（M5/M2-C 完成明细与剩余可选项）、
  `docs/pi-extensions.md`（运行时选择、M2-C API、限制）、`docs/extensions.md`、
  `docs/node-compat.md`（Node 后端章节）、`docs/tui.md`（渲染/custom UI）、
  `docs/project-settings.md`（extensionRuntime 设置）、`ToDo.md`、`GAPS.md` 与本条目。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12 通过（含完整 rpc）；
  `tests/rpc_test.py` 全绿（含新增 M2C QuickJS/Node/auto 用例）；
  `compare_rpc.py` 6 records 0 diff。
- **遗留/未做**：QuickJS bytecode 预编译/prefetch（可选未做）；大规模真实 npm 扩展生态抽样
  未做（仅夹具）；Node 后端 Windows 未实现；Node 嵌套扩展工具明确报错；M2-C 仍为行式组件与
  mock theme/无真悬浮 overlay/无完整 pi-tui 主题组件/editor 行式接管。

## 2026-12-25 M5 后续：TUI shim + 生态抽样 + bytecode + M2-B/M3-B 余项

- **TUI 深度功能明确不做（用户确认）**：真悬浮 overlay/坐标焦点、完整 pi-tui 主题与组件库、
  富自定义编辑器完整交互列入 Goal「明确永不做」；保留行式 UI，并补低成本导出兼容 shim。
- **pi-tui / pi-coding-agent / pi-ai 导出兼容 shim**：
  - `kPiTui` 重写为较完整的最小实现：Text/Box/Spacer/Container/HStack/VStack/TruncatedText/
    Input/Editor/CustomEditor/SelectList/SettingsList/Markdown/Loader/CancellableLoader/Image/
    MouseRegion/ScrollView/TUI/ProcessTerminal/StdinBuffer/Marked；Key（escape/ctrl/ctrlShift/
    shift/alt 修饰符 helper + Proxy 兜底）、parseKey/decodePrintableKey/isKeyRelease/matchesKey/
    fuzzyFilter/fuzzyMatch；颜色/样式 no-op（styleText/parseColor/foregroundAnsi 等）；
    KeybindingsManager/getKeybindings/setKeybindings/TUI_KEYBINDINGS/getSelectPageIndex；
    capabilities（getCapabilities/setCapabilities 等）；visibleWidth（含 CJK 宽度）/truncateToWidth/
    wrapTextWithAnsi/stripTerminalSequences/sliceByColumn 等；image/terminal stubs。
  - `kPiAi` 补 calculateCost/collapseSystemMessages/getCurrentSystemPrompt/getCurrentTools/
    createAssistantMessageEventStream/registerApiProvider；`kPiCodingAgent` 补
    createReadTool/Bash/Edit/Write/Find/Grep/Ls/PowerShell + createCodingTools/createReadOnlyTools、
    CONFIG_DIR_NAME/getBinDir/getDocsPath/...、getMarkdownTheme/getSettingsListTheme、
    DEFAULT_MAX_BYTES/LINES、formatSize、parseFrontmatter、truncateHead/Tail/Line、convertToLlm、
    serializeConversation、createEventBus、isToolCallEventType/is*ToolResult、BorderedLoader、
    DynamicBorder、KeybindingsManager；pi.events 事件总线（on/off/once/emit）。
  - `kNodeFs` 补 createReadStream/constants；新增最小 `node:readline`（Interface/createInterface）；
    `node:*` 模块 unsupported 列表同步更新。
  - 新增 `scripts/smoke_pi_examples.py`：把 `tmp/pi-1.11.0/packages/coding-agent/examples/extensions/*.ts`
    （70 个）复制到临时项目加载并校验无 load failure。结果：QuickJS 70/70、Node 后端 70/70
    （Node 后端修复 hostCall 参数含函数时 DataCloneError：新增 sanitizeHostValue）；
    `test_pi_ext_host.cpp` 增加 shim 扩展 smoke（覆盖上述导出、行为、http.createServer 抛
    ERR_PI_UNSUPPORTED、async_hooks/diagnostics_channel/tty/v8/vm/http 客户端导出）。
- **ts-strip 修复（examples 抽样暴露）**：
  - 支持 `for await (...)`；
  - 类型参数候选 `<...>` 支持对象类型内部 `;`/嵌套 `{}`/`()`/`[]`（修复 `ctx.ui.custom<T>(
    ...)` 等泛型调用）；
  - 支持 `abstract class`（移除 abstract）；
  - 模板表达式 `${...}` 递归类型剥离（修复 `${ctx.model!.id}` 等非空断言/TS 语法在模板内
    导致 QuickJS 语法错误）；保留字节长度与换行。
- **QuickJS bytecode 缓存/precompile**：`JsModuleSystem::compileEsmModule` 对 ESM/虚拟源码/
  CJS facade 生成 QuickJS bytecode（`JS_WriteObject ... JS_WRITE_OBJ_BYTECODE`）缓存到
  `<cache_dir>/bytecode/<sha256>.qjs`，下次加载用 `JS_ReadObject` 复用（异常自动回退重编译）；
  新增 `bytecodeCacheHits()/bytecodeCacheWrites()`；`test_pi_ext_host` 校验首次生成 `.qjs` 且
  第二次 host 加载仍可用。
- **M2-B 余项**：
  - `session.tree` 快照填充（复用会话树构建逻辑 `buildSessionTreeJson`）；
  - `before_provider_request` 支持替换 `messages`/`tools`（Json<->ChatMessage/ToolDefinition
    转换），支持 `reasoningEffort: null` 清除；
  - 接入 `context` 与 `context_with_system` 钩子（可替换 messages）；
  - 接入 `before_agent_start`（user prompt 事件，结果 `systemPrompt` 作为本轮 provider system
    prompt 覆盖；one-shot 与 RPC prompt 均调用）；
  - 接入 `agent_before_settle` 钩子（outcome completed/aborted）。
  - 新增 `tests/rpc_test.py::test_pi_ext_m2b_extra` 端到端验证 system prompt 覆盖、messages/tools
    替换、context/context_with_system、session.tree/getEntries 快照、agent_before_settle 落盘。
- **M3-B QuickJS Node 模块扩补**：
  - 新增 `node:async_hooks`（AsyncLocalStorage/AsyncResource/createHook 等）、
    `node:diagnostics_channel`（Channel/TracingChannel/subscribe/publish）、`node:tty`、
    `node:v8`（JSON 兼容 serialize/deserialize 等）、`node:vm`（vm 基础 API）、`node:http`/
    `node:https` 客户端（request/get/ClientRequest/IncomingMessage/Agent，经宿主 fetch 桥缓冲
    响应；createServer/listen 抛 ERR_PI_UNSUPPORTED）。
  - 更新 `resources/pi_ext_js/unsupported.js` 与 `docs/node-compat.md`：已实现模块表、剩余不支持
    模块（cluster/dgram/dns/domain/http2/inspector/net/punycode/repl/sqlite/test/tls/trace_events/
    wasi/worker_threads）。
- **文档**：更新 `Goal.md`（TUI 深度明确不做）、`docs/plan-quickjs-extensions.md`、
  `docs/pi-extensions.md`、`docs/node-compat.md`、`docs/tui.md`、`docs/extensions.md`、`ToDo.md`、
  `GAPS.md` 与本条目。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12 通过；
  `tests/rpc_test.py ./build/pi-cpp` 全绿（含 m2c/m2b_extra）；`compare_rpc.py` 0 diff；
  `python3 scripts/smoke_pi_examples.py --runtime quickjs` 与 `--runtime node` 均 70/70 loaded，
  0 load failures。
- **仍遗留**：Node 后端 Windows 原生实现（无 Windows 工具链/实机验证）；QuickJS `worker_threads`/
  `net`/http(s) 服务器/`WebAssembly`/`sqlite`/`tls`/`dns`/`punycode`；virtualModel 实际路由；
  扩展注册 MCP 实际连接；`session_before_*` 取消钩子；真实 npm registry 扩展大规模抽样；
  Node 嵌套扩展工具限制。

## 2026-12-25 批次 3：真实 npm 抽样 + QuickJS 网络/worker 模块 + M2-B 余项

- **真实 npm 扩展抽样**：新增 `scripts/smoke_pi_npm.py`（`keywords:pi-package` 搜索/固定名单、
  registry tarball 解包、隔离 `npm install --ignore-scripts`、按 pi 入口加载、依赖上限/缓存/超时、
  JSON 输出、安全说明）；`pi_ext_host.cpp` 增强 `pi.extensions` 目录入口与包根 `extensions/`
  一层扫描。QuickJS 抽样（12 包）：2 loaded（pi-sleep-agent、cc-safety-net）、7 load_failed、
  1 install_failed、1 no_extension、1 skipped_heavy；Node 后端（12 包）：5 loaded（billion-context、
  pi-sleep-agent、context-mode、ponytail、cc-safety-net）、5 load_failed、1 no_extension、
  1 skipped_heavy。QuickJS 已补 `SHELL_COMMAND_ENV_VAR`/`getShellConfig`/`getPowerShellConfig`/
  `cacheShellConfig`、fs fd 同步 API/`opendirSync`、buffer constants、`child_process.execFile`、
  `node:dns` lookups、URL 全局与 `node:url` 导出、`util.format` 修正、NodeNext `.js`→`.ts`
  解析、`import.meta.url`，以及 `Buffer(arrayBuffer,offset,length)`。
- **QuickJS 网络/并发模块（M3-B 续）**：实现 `node:net`（Socket/Server/connect/isIP/BlockList，
  宿主 POSIX 非阻塞 socket + 轮询）、`node:http`/`node:https` 服务端（ServerResponse、
  Content-Length、HTTPS OpenSSL）、`node:worker_threads`（独立 JsLoop/QuickJS 线程、workerData、
  parentPort、消息通道、worker 内受限宿主 op）、`node:tls` 服务端、`node:domain`/
  `node:trace_events`/`node:inspector` 最小实现；同步 `unsupported.js` 与 `docs/node-compat.md`；
  `tests/rpc_test.py::test_pi_ext_net_worker` 验证 HTTP POST 回显/header、HTTPS 自签、TCP 回显、
  net 自连、worker 消息往返；`pi_ext` shim 断言同步更新。
- **M2-B 余项**：virtualModel 路由（模型目录 api=`pi-virtual`、`piStreamFn` 调用 `route()`、
  解析物理模型/thinkingLevel/state、`pi.virtual-model-state` 持久化）；扩展 MCP 加载期接入
  `McpHost` 与运行时 `mcp.register`/`mcp.unregister`；`session_before_switch`/`fork`/`tree`/
  `compact` 取消、自定义 compact summary/details/usage 与 `session_compact` 事件；
  `src/runtime/src/mcp.{hpp,cpp}` 增加 externalServers/addServer/removeServer；
  `tests/rpc_test.py::test_pi_ext_m2b_remaining` 端到端验证虚拟模型路由/状态、MCP 工具、
  全部 session_before 取消与自定义摘要。
- **文档**：更新 `docs/node-compat.md`、`docs/extension-events.md`、`docs/pi-extensions.md`、
  `docs/extensions.md`、`docs/mcp.md`、`docs/plan-quickjs-extensions.md`、`ToDo.md`、`GAPS.md`
  与本条目。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12 通过；
  `tests/rpc_test.py ./build/pi-cpp` 全绿（含 net/worker 与 m2b_remaining）；`compare_rpc.py`
  `OK: 6 records compared, structures match`；examples smoke QuickJS 70/70、Node 70/70。
- **仍遗留**：npm 抽样暴露的 QuickJS 兼容缺口（`node:crypto.createSign`、CJS 命名导出、
  `createRequire`、TS parameter properties/runtime namespace）、`dgram`/`http2`/`sqlite`/`test`/
  `punycode`/`repl`/`wasi`/WebAssembly、HTTP chunked/keep-alive、`tls.connect`、Windows socket、
  worker 完整语义、`session_before_tree` branch summary、custom compact `firstKeptEntryId`、
  MCP remove resource 清理与运行时 reserved 冲突、Node 后端 Windows 与更大规模 npm 抽样。

## 2026-12-25 批次 3 P1：npm 抽样兼容修复

- **TS 转译（ts-strip）**：
  - `namespace` 仅在后续为标识符/字符串时判为 TS runtime namespace 声明，修复模板表达式
    `${namespace}`、`const namespace = ...` 等合法标识符被误报。
  - 支持 constructor 参数属性代码生成：剥离 `public/private/protected/readonly/override` 与
    类型注解后在构造体 `{` 后插入 `this.<name>=<name>;`（输出长度不再保持，文档已注明例外）。
  - `tests/test_ts_strip.cpp` 更新参数属性/namespace 标识符用例。
- **JS 模块系统（js_module）**：
  - CJS facade 静态收集 `exports.x`/`exports["x"]`/`Object.defineProperty(exports,...)` 命名导出，
    生成 ESM 命名 re-export（修复 yaml 等 CJS 包 `parse` 等 named import）。
  - package.json exports 通配模式支持条件对象与递归字符串替换（修复
    `@modelcontextprotocol/sdk` 的 `"./*": { "import": ... }` 解析）。
  - 新增 `__pi_js_module.requireFrom` 同步 require 入口，`node:module.createRequire` 真正可用
    （支持相对路径/CJS/JSON/虚拟内置模块；`resolve` 为基础实现）。
  - `tests/test_js_module.cpp` 增加 CJS 命名导入测试。
- **QuickJS Node 模块与 shim 补全**：
  - `node:crypto`：Sign/Verify/createSign/createVerify/sign/verify、AES-CBC/GCM
    createCipheriv/createDecipheriv、randomInt/randomFill、KeyObject/X509Certificate 占位、
    getHashes/getCiphers 等；宿主 `pi_ext_host.cpp` 新增 OpenSSL `node.crypto.sign`/`verify`/
    `cipher` ops（PEM 签名验签、AES-CBC/GCM 加解密）。
  - `node:fs`/`fs/promises`：fchmod/chown/link/linkSync/createWriteStream、回调式
    readFile/writeFile/readdir/mkdir/rm/stat/lstat/realpath/open/close/rename/chmod/truncate/
    mkdtemp/exists/access/symlink/readlink/utimes/link 等与命名导出；宿主新增 `node.fs.linkSync`。
  - `node:buffer`：isUtf8/isAscii/transcode/Blob/File/kMaxLength 等；`node:events`：on/
    setMaxListeners/getMaxListeners/addAbortListener/listenerCount/getEventListeners；
    `node:process`：cwd/chdir/nextTick/hrtime/env/argv/platform/arch/version/pid/stdout/stderr/
    on/once 等命名导出；TypeBox 补 Unsafe/Not 等；bootstrap 最小 `Intl`（NumberFormat/Collator/
    DateTimeFormat/PluralRules 等）；pi-coding-agent shim 补 `buildSessionContext`。
- **定向 npm 复测**：`@juicesharp/rpiv-ask-user-question`（参数属性）、
  `@dietrichgebert/ponytail`（createRequire）、`context-mode`（Intl）加载成功；
  `pi-web-access` 越过 createSign/fs 导出问题，`pi-claude-bridge` 越过 TS/模块解析问题（仍有
  Node 内建导出缺失）；`pi-subagents`/`pi-mcp-adapter` 仍待后续修复。
- **文档**：更新 `docs/pi-extensions.md`、`docs/node-compat.md`、`docs/plan-quickjs-extensions.md`、
  `ToDo.md`、`GAPS.md` 与本条目。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12 通过；
  `tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py` `OK: 6 records compared, structures match`；
  examples smoke QuickJS/Node 均 70/70；Quick crypto 冒烟（RSA-SHA256 sign/verify、createRequire）
  通过。
- **仍遗留**：pi-web-access/pi-claude-bridge 剩余缺失导出或依赖问题、pi-subagents/pi-mcp-adapter
  加载失败、node:dgram/http2/punycode/repl/sqlite/test/wasi/WebAssembly、HTTP chunked/keep-alive、
  tls.connect、Windows socket、worker 完整语义、session_before_tree branch summary、custom
  compact firstKeptEntryId、MCP remove resource 清理、Node 后端 Windows、更大规模 npm 抽样。

- **扩展运行时策略调整：默认 auto（QuickJS 优先、加载失败回退系统 Node），QuickJS 兼容层冻结为最小常用子集（2026-12-25）**：
  - 用户确认：自包含 QuickJS 优先，不追求 100% Node 环境；QuickJS 跑不了的扩展换用户系统 Node。
  - `config.{hpp,cpp}`：默认 `extensionRuntime` 改为 `auto`；`--extension-runtime` 帮助文案同步。
  - `pi_ext_host.{hpp,cpp}`：`PiExtHost` 默认运行时改为 `auto`；`loadAll` 返回加载错误列表且不立即
    打印，构造逻辑改为：
    - `auto` 先做 package `pi.runtime == "node"` / `.node` addon 预检，命中直接尝试系统 Node；
      未命中先用 QuickJS；QuickJS 有加载失败时用全新 Core/NodeBackend 整组重试系统 Node；
      Node 回退成功输出 `QuickJS extension load failed; using system Node fallback.`；Node 缺失或
      回退失败则保留 QuickJS 已加载结果与原始诊断，并输出 `system Node fallback failed: ...`；
    - `quickjs` 为严格 QuickJS，不回退；`node` 为严格 Node，失败输出错误并直接返回，不悄悄回退；
    - QuickJS 失败回退仅覆盖加载/初始化阶段；回退会重新加载整组扩展。
  - `node_backend.cpp`：POSIX 启动 Node 前忽略 SIGPIPE，修复 `node` 不存在/`exec` 失败时
    写管道终止宿主进程的问题（启动失败可正常回退或报错）。
  - 测试：新增 `tests/rpc_test.py::test_pi_ext_runtime_fallback`（QuickJS 导入 `node:http2`
    失败 → 默认 auto 回退系统 Node 成功并注册命令；`quickjs` 严格模式不出现命令；缺失 Node 时
    auto 保留诊断且不崩溃）；`test_pi_ext_m2c` 改为显式 `quickjs` 验证 QuickJS，并验证默认 auto
    对 `pi.runtime=="node"` 扩展走 Node。
  - 文档：更新 `docs/pi-extensions.md`、`docs/node-compat.md`、`docs/extensions.md`、
    `docs/project-settings.md`、`docs/plan-quickjs-extensions.md`、`ToDo.md`、`GAPS.md` 与本条目；
    明确 QuickJS 不再扩张完整 Node API，复杂扩展由系统 Node 兜底。
  - 验证：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py`
    `OK: 6 records compared, structures match`；examples smoke QuickJS/Node 均 70/70。

- **TUI 交互式 `/login` 完成（TUI 留尾批次 1，2026-12-25）**：
  - `src/runtime/src/auth_cli.{hpp,cpp}`：抽出回调驱动 `AuthLoginUi` / `runAuthLoginInteractive`
    （promptText/oauthPrompt/notify/info/isCancelled），CLI `auth login` 改为默认终端 UI 实现，
    行为/错误输出保持不变；新增 `authLoginProviders`（models.json providers + 内置 OAuth + 特殊
    providers 排序去重）与 `openAuthBrowser`；核心覆盖 Bedrock/Vertex/llama.cpp/Cloudflare/
    通用 API key/OAuth（含 device code 与 manual code）流程。
  - `src/runtime/src/tui.cpp`：本地 `/login [provider] [--api-key] [--no-browser]`（无 provider
    打开选择器）；后台线程执行登录，`AuthLoginUi` 回调通过共享 `LoginPrompt` + condition_variable
    把 select/text/secret prompt、AuthUrl/DeviceCode/Progress/Info 通知接入 TUI 本地模态与日志、
    Esc/Ctrl-C 取消、`PI_CPP_OAUTH_NO_BROWSER=1` 禁止自动开浏览器；成功写 `auth.json` 后向 RPC
    子进程发送 `reload` 与 `get_state` 刷新；退出时取消并 join worker。
  - 测试：`tests/rpc_test.py::test_tui_bridge` 新增 `/login` provider 选择器、`/login openai-codex`
    OAuth `device_code` 流程（校验凭据 refresh-device）、`/login mock --api-key` 秘密输入
    （校验 auth.json mock key）覆盖。
  - 文档：更新 `docs/tui.md`、`docs/auth.md`、`docs/slash-commands.md`、`ToDo.md`、`GAPS.md`。
  - 验证：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py` 0 diff。
  - 仍遗留 TUI 留尾：分支摘要 UI、终端图片/分类结果展示、`/share`/`/bug` 斜杠入口、`/trust`
    交互授权、设置编辑菜单、Ctrl+R 前缀过滤。

- **TUI 分支摘要 UI + RPC branch summary 接线完成（TUI 留尾批次 1 第 2 项，2026-12-25）**：
  - `src/session/src/session.cpp` + `session.hpp`：`appendBranchSummary` 新增可选 `fromHook`，
    支持扩展摘要标记。
  - `src/runtime/src/rpc.cpp`：`switch_leaf` 按上游解析目标 leaf（user/custom message 移到
    parent 并返回 `editorText`），使用 `prepareBranchSummary` 计算公共祖先与 entries，填充完整
    `session_before_tree` preparation（entriesToSummarize/oldLeafId/commonAncestorId/
    userWantsSummary/customInstructions/replaceInstructions/label），支持 hook cancel、覆盖参数、
    返回扩展 summary/details/usage；默认使用当前模型生成 `buildBranchSummaryPrompt` 摘要
    （token budget = contextWindow - `branchSummary.reserveTokens`），写入 `branch_summary` 并
    发出 `session_tree` 事件；`get_tree` 返回 `branchSummarySkipPrompt`。
  - `src/runtime/src/tui.cpp`：`/tree` 默认选中当前 leaf；选择导航目标后弹出「Summarize branch?」
    （No summary / Summarize / Summarize with custom prompt，本地模态输入自定义指令），支持
    `branchSummary.skipPrompt`；响应 cancelled/aborted/summaryEntry/editorText 处理，应用
    `editorText` 到输入框，提示 `Switched branch.` / `Navigated with branch summary.`。
  - 测试：新增 `tests/rpc_test.py::test_branch_summary`（LLM 摘要 prompt/额外 focus、branch_summary
    parent/fromId/上下文投影、扩展 session_before_tree 自定义 summary 跳过 LLM、no-op），扩展
    `test_tui_bridge`（树选择摘要选择器 no summary + custom prompt 路径），更新 `test_pi_ext_m2b_remaining`
    tree_ok 期望为 upstream 目标解析。
  - 文档：更新 `docs/compaction.md`、`docs/extension-events.md`、`docs/tui.md`、
    `docs/project-settings.md`、`ToDo.md`、`GAPS.md`。
  - 验证：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py` 0 diff。
  - 限制：分支摘要 LLM 调用在 RPC 主循环同步执行，期间不能即时 abort（与手动 `/compact` 相同）；
    tree label 编辑/重命名 UI 未做。

- **TUI 图片/分类器展示完成（TUI 留尾批次 1 第 3 项，2026-12-25）**：
  - `src/ai/include/pi/ai/image.hpp` + `src/ai/src/image.cpp`：新增公开 `RasterImage`、
    `decodeImageRgba`（PNG/JPEG/WebP/GIF/BMP，JPEG EXIF orientation，空 mime 自动探测）与
    `resizeImageRgba`（复用内部 Lanczos3 重采样），用于显示端解码/缩略图。
  - `src/runtime/src/config.{hpp,cpp}`：新增解析 `terminal.showImages`（默认 true）与
    `terminal.imageWidthCells`（默认 60，>=1）。
  - `src/runtime/src/rpc.cpp`：新增 `get_ui_settings` 命令返回 `{showImages,imageWidthCells}`。
  - `src/runtime/src/tui.cpp`：启动请求 `get_ui_settings`；修复 `tool_execution_end` 结构化
    result 解析为 content 文本/图片块；`generate_images`/消息图片块经 base64→RGBA→Lanczos3
    缩略图后以 truecolor Unicode 半块字符 `▀` 渲染（受 `showImages`/`imageWidthCells` 控制，
    缓存 32 项，失败回退 `[image: mime WxH]` 占位）；`classify` 工具结果按 questions 格式化
    展示 choice/probabilities/confidence、score/confidence、bool probability。
  - 测试：`tests/test_core.cpp` 增 `terminal.{showImages,imageWidthCells}` 解析断言；
    `tests/rpc_test.py::test_media_rpc_and_tools` 增 `get_ui_settings` 默认值断言；
    `test_tui_bridge` 增 `TUI_MEDIA` 分支（2x2 有效 PNG 缩略图 `▀`、caption、classifier
    格式化答案输出）。
  - 文档：更新 `docs/tui.md`、`docs/media-tools.md`、`docs/project-settings.md`、
    `docs/image-processing.md`、`ToDo.md`、`GAPS.md`。
  - 验证：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py` 0 diff。
  - 限制：使用 Unicode 半块 + truecolor，非 Kitty/iTerm2 原生图像协议；缩略图缓存 32 项；
    不做 EXIF 旋转以外的图像处理/动画。

- **TUI `/share` 与 `/bug` 斜杠入口完成（TUI 留尾批次 1 第 4 项，2026-12-25）**：
  - `src/runtime/src/ecosystem_cli.{hpp,cpp}`：抽出 `ShareSessionResult`/`shareSessionStore`
    与 `BugReportResult`/`buildBugReport`，CLI `pi-cpp share`/`bug` 改为复用，输出/错误保持兼容。
  - `src/runtime/src/rpc.cpp`：新增 `share_session` 命令（当前活动会话 → 自包含 HTML，可选 `--gist`；
    streaming 时拒绝），返回 `{path,url?,sessionId}`。
  - `src/runtime/src/tui.cpp`：内建斜杠列表与本地处理新增 `/share [--gist] [--output <file>]`
    （经 RPC `share_session`，显示 `Session HTML exported:` / `Share URL:`）与
    `/bug [message] [--json] [--output <file>]`（本地调用 `buildBugReport`，未指定输出时写 cwd
    `pi-cpp-bug-report-<ms>.md|.json`，显示 `Bug report written to:` / 错误）。
  - 测试：`tests/rpc_test.py::test_tui_bridge` 新增 `/share --output`（校验 HTML 含 TUIHELLO）与
    `/bug ... --json --output`（校验 schemaVersion/hint/无 test-key）；`test_ecosystem_cli` 继续覆盖
    CLI share/bug 保持通过。
  - 文档：更新 `docs/tui.md`、`docs/slash-commands.md`、`docs/ecosystem-cli.md`、`ToDo.md`、
    `GAPS.md`。
  - 验证：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py` 0 diff。
  - 限制：TUI `/share` 仅当前活动会话，`--gist` 依赖外部 `gh`，无 Radius 上传；`/bug` 本地脱敏
    不上传且不支持 transcript 选择；参数按空白分词，不支持带空格路径引号解析。

- **TUI `/trust` 交互授权完成（TUI 留尾批次 1 第 5 项，2026-12-25）**：
  - `src/runtime/include/pi/runtime/trust.hpp` + `src/runtime/src/trust.cpp`：新增
    `ProjectTrustEntry`/`ProjectTrustUpdate`/`ProjectTrustOption`、`projectTrustParentPath`、
    `projectTrustOptions`（Trust / Trust parent folder / Do not trust，可选 session-only）、
    `ProjectTrustStore::getEntry`（返回最近决策及来源路径）与 `setMany`（单锁原子多路径更新，
    `null` 删除条目）；原 `get`/`set` 复用实现。
  - `src/runtime/src/rpc.cpp`：新增 `get_trust_status`（cwd、当前 session trust、是否需要信任的
    项目资源、savedDecision、options）与 `set_project_trust`（校验并原子写入 `trust.json`）。
  - `src/runtime/src/tui.cpp`：内建斜杠与本地处理新增 `/trust`：打开 `Project Trust` 选择器
    （已保存项 `saved` 标注，notice 显示 cwd/当前会话/saved decision），选择后经 RPC 保存并提示
    `Saved trust decision: trusted|untrusted. Restart pi-cpp for this to take effect.`。
  - 测试：`tests/rpc_test.py::test_tui_bridge` 新增 `/trust` 保存 trusted→untrusted，校验选择器、
    notice 与 `trust.json` 值（含 saved 状态初始化）。
  - 文档：更新 `docs/tui.md`、`docs/project-settings.md`、`docs/slash-commands.md`、`ToDo.md`、
    `GAPS.md`。
  - 验证：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；`compare_rpc.py` 0 diff。
  - 限制：与上游一致，保存后需重启/重新加载生效，`/trust` 不自动重载当前会话；启动期自动 trust
    询问与 session-only 选项未实现。

- **临时收尾（TUI 留尾批次 1 暂停点，2026-12-25）**：
  - 本轮完成并验证 5 项：TUI `/login` 交互登录、tree 分支摘要 UI、图片/分类器展示、
    `/share`+`/bug` 斜杠入口、`/trust` 交互授权；代码无未完成改动。
  - 文档同步：`docs/tui.md`、`docs/auth.md`、`docs/slash-commands.md`、`docs/compaction.md`、
    `docs/extension-events.md`、`docs/project-settings.md`、`docs/media-tools.md`、
    `docs/image-processing.md`、`docs/ecosystem-cli.md`、`docs/import-and-history.md`、
    `ToDo.md`（当前暂停点与恢复顺序）、`GAPS.md`、`Done.md`。
  - 验证基线：构建无告警；`ctest` 12/12；`tests/rpc_test.py ./build/pi-cpp` 全绿；
    `compare_rpc.py` `OK: 6 records compared, structures match`。
  - 恢复后待办：TUI 设置编辑菜单、Ctrl+R 前缀过滤、启动期 trust 自动询问；集成缺口
    （Azure openai-completions/Entra 等）、MCP 高级项、QuickJS 冻结边界维护、跨平台/真实账号验收。

## 2026-12-26 Node API 第一批：原版 punycode/minimatch 接入

- **原版 JS vendor**：在 `third_party/node-js/` 放入用户提供的原始包运行文件与许可证：
  `punycode@2.3.1`（MIT，`punycode.js`）、`minimatch@11.0.27`（BlueOak-1.0.0，commonjs
  `index.min.js`/`escape.js`/`unescape.js`/`assert-valid-pattern.js`）及依赖
  `brace-expansion@5.1.6`（MIT）、`balanced-match@4.0.4`（MIT）、
  `@isaacs/nonrecursive-glob-match@1.1.13`（BlueOak-1.0.0，实际版本 1.1.13）。
- **构建嵌入**：`CMakeLists.txt` 在 configure 时读取上述 JS 生成
  `${CMAKE_BINARY_DIR}/pi_ext_node_vendor_js.hpp`（使用原始文件内容，运行时零外部路径依赖）；
  `VirtualModules` 新增 `Kind::Cjs`/`addCjsSource`，`JsModuleSystem` 支持虚拟 CommonJS
  模块（相对 require、裸依赖别名、ESM default/named 导入 facade）。
- **接入 API**：
  - `node:punycode`（原版 `punycode.js` 行为，`version`/`ucs2`/`decode`/`encode`/`toASCII`/`toUnicode`；
    同时支持 `punycode` 别名与 import/require）；
  - `node:url` 新增 `domainToASCII`/`domainToUnicode`（基于原版 punycode）；
  - `node:path` 新增 `matchesGlob`（使用原版 minimatch，按 `process.platform`）。
- **测试**：`tests/test_js_module.cpp` 增加虚拟 CJS require/相对/嵌套/ESM 导入断言；
  `tests/test_pi_ext_host.cpp` M3 扩展增加 punycode/url domain/path.matchesGlob 断言；
  `resources/pi_ext_js/unsupported.js`、`docs/node-compat.md` 同步。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` **12/12 通过**。
- **下一步**：按既定路线继续 `fs`（glob/cp/watch/watchFile/realpathSync.native/Stats）、
  `util`（完整 parseArgs/styleText/MIME/debuglog）、`path.win32`、`child_process.execFile`
  行为改进等第一批剩余项，再补 `path.matchesGlob`/`fs.glob` 差分测试。

## 2026-12-26 Node API 第二批：fs 补全 + path.win32

- **`node:fs` / `fs/promises`**：
  - 新增 `glob`/`globSync`/`promises.glob`（遍历目录 + 原版 minimatch，支持 `cwd`/`dot`/`withFileTypes`）；
  - 新增 `cp`/`cpSync`/`promises.cp`（目录递归复制、`force`/`errorOnExist`/`filter`、符号链接处理）；
  - 新增 `watch`/`watchFile`/`unwatchFile`（JS 定时轮询实现，支持 `interval`、change 事件与 close）；
  - 新增 `openAsBlob`、`realpathSync.native`/`realpath.native`；
  - 扩展 `Stats`（atime/mtime/ctime/birthtime、mode/uid/gid/nlink/ino/dev/rdev/blksize/blocks 等）；
  - host `statSync` 返回真实时间/权限/大小字段（POSIX），`readdirSync` 补齐 `isSymbolicLink`；修复 `fs` 的 `realpathSync.native` 别名与 promises 导出。
- **`node:path`**：
  - 新增独立 `path.win32` 实现（基于 Node/pi-rust 参考移植：盘符、UNC、反斜杠、`parse/format/resolve/relative/join/dirname/basename/extname/toNamespacedPath/matchesGlob`）；
  - `path.matchesGlob` 按平台设置 `platform`/`windowsPathsNoEscape`，`path.posix` 强制 posix；
  - 保留 `toNamespacedPath` POSIX 直通。
- **测试**：`tests/test_pi_ext_host.cpp` M3 增加 glob/cp/openAsBlob/Stats/realpath.native/promises、path.win32 全部核心断言；`docs/node-compat.md`、`ToDo.md` 同步。
- **验证**：构建无告警；`ctest` 12/12；`tests/rpc_test.py` 全绿；官方 examples QuickJS smoke 70/70（上一批同套验证，本批继续跑）。
- **下一步**：`util`（完整 parseArgs/styleText/MIME/debuglog）、`child_process.execFile` 行为改进，其余第一批继续。

## 2026-12-26 Node API 第三批：util + child_process

- **`node:util`**：
  - 完整接入 `parseArgs`（strict/allowPositionals/tokens/allowNegative/options.short/multiple/default 与 Node 错误码，参考 pi-rust Node 移植版）；
  - 新增 `MIMEType`/`MIMEParams`（WHATWG MIME 解析/参数/encode/`params` API）；
  - 实现 `styleText(format, text, options)`（ANSI 样式表、数组格式、validateStream/NO_COLOR、非法格式错误码）；
  - 实现 `debuglog(section, callback)`（NODE_DEBUG 启用与 `.enabled`）；保留 `stripVTControlCharacters`/`inherits`/`isDeepStrictEqual`。
- **`node:child_process`**：
  - host `node.child_process.execSync` 支持 `file`+`args` 直接 `execvp`（不经 shell）与 `env` 注入；
  - JS 重写 `execFileSync`/`spawnSync`/`execFile`/`exec`/`spawn`：`options.shell`、cwd/timeout/input/env、encoding（execSync 默认 utf8，spawnSync/execFileSync 默认 buffer）、maxBuffer（ENOBUFS）、伪异步事件/Readable 输出、错误对象 status/stdout/stderr；`fork` 仍抛 `ERR_PI_UNSUPPORTED`。
- **测试**：`tests/test_pi_ext_host.cpp` M3 增加 parseArgs 成功/错误/negation、MIMEType、styleText、debuglog、stripVT、execFileSync 直接参数与 env、execFile 异步回调、maxBuffer ENOBUFS 断言。
- **验证**：构建无告警；`ctest` 12/12；`tests/rpc_test.py` 全绿；examples QuickJS smoke 70/70。
- **下一步**：`stream` 扩展、`zlib` 异步/流包装、`readline/promises`、`crypto.hkdf`/基础 `webcrypto.subtle`、`module.createRequire().resolve` 真实解析。

## 2026-12-26 Node API 第四批：stream + zlib + readline/promises

- **`node:stream`**：实现 `duplexPair`、`addAbortSignal`/`addAbortSignalNoValidate`、`compose`、`Readable/Writable/Duplex.fromWeb`/`toWeb`、`Transform` 的 flush 支持；保留 pipeline/finished/consumers/web；背压/对象模式/复杂异常场景仍为简化实现。
- **`node:zlib`**：新增回调 API（gzip/gunzip/deflate/inflate/deflateRaw/inflateRaw/unzip）、流构造器（createGzip/createGunzip/createDeflate/createInflate/createDeflateRaw/createInflateRaw/createUnzip，基于 Transform flush）、`crc32`；保留同步 API 与 constants；brotli/zstd 未实现。
- **`node:readline` + `node:readline/promises`**：增强 Interface（options/位置参数、异步迭代、line/question/close/pause/resume/prompt/getPrompt/getCursorPos），新增 `cursorTo`/`moveCursor`/`clearLine`/`clearScreenDown`/`emitKeypressEvents`；新增 `node:readline/promises`（Promise question、Readline ANSI 队列、createInterface）；内置模块表与 unsupported 表同步。
- **测试**：`tests/test_pi_ext_host.cpp` M3 增加 zlib 回调/流往返/crc32、stream duplexPair/addAbortSignal/fromWeb/asyncIterator、readline line/question/ANSI、readline/promises question/Readline、keypress 断言。
- **验证**：构建无告警；`ctest` 12/12；`tests/rpc_test.py` 全绿；examples QuickJS smoke 70/70。
- **下一步**：`crypto.hkdf`/基础 `webcrypto.subtle`、`module.createRequire().resolve` 真实路径解析（极小 C++），以及 `node:console.Console`/`perf_hooks` histogram 等第一类余项。

## 2026-12-26 Node API 第五批：crypto.hkdf/webcrypto + module.resolve

- **`node:crypto`**：
  - 实现 `hkdfSync(digest, ikm, salt, info, keylen)`（RFC 5869，返回 ArrayBuffer）与 `hkdf` 回调版；
  - 实现基础 `webcrypto`/`CryptoKey`：`getRandomValues`、`randomUUID`、`subtle.digest`（SHA-1/256/384/512）、HMAC import/export/generate/sign/verify、AES-GCM/CBC import/export/generate/encrypt/decrypt、PBKDF2/HKDF deriveBits/deriveKey；提供 `globalThis.crypto`；RSA/EC 密钥仍不支持；导出 CryptoKey。
- **`node:module`**：`JsModuleSystem` 新增 `resolveFrom` C++ 导出（复用 `resolveSpecifierForRequire`），`createRequire().resolve` 现可解析相对/包文件真实路径，内置模块原样返回。
- **测试**：M3 增加 hkdf 已知向量 `fe8f9615d2374c0d17f77d1aeaf408c2`、webcrypto digest/HMAC/AES-GCM/getRandomValues、createRequire.resolve 相对文件与内置模块断言。
- **验证**：构建无告警；`ctest` 12/12；`tests/rpc_test.py` 全绿；docs 同步。
- **下一步**：`node:console.Console`、`perf_hooks.createHistogram`、最小 `node:test`/`node:repl`，以及第二批按真实 npm 抽样失败补项（module.registerHooks/额外加密算法/dgram 等）。

## 2026-12-26 Node API 第六批：console/perf_hooks/node:test

- **`node:console`**：新增 `Console` 类（自定义 stdout/stderr、format/inspect 输出、time/timeLog/timeEnd、count/countReset、group/groupEnd、assert 等），导出完整常用方法。
- **`node:perf_hooks`**：新增 `Histogram`/`RecordableHistogram`/`IntervalHistogram`、`createHistogram`、`monitorEventLoopDelay`（enable/disable/recordDelta/add/percentile/toJSON），保留 performance/PerformanceObserver。
- **`node:test`**：新增最小测试 API：`test`/`it`/`describe`/`suite`、before/after/beforeEach/afterEach、`mock`（fn/method/reset/restoreAll/timers）、`run()` 异步事件流与 `.completed`；移除 unsupported 表项，加入 builtinModules；无完整子进程隔离/快照/报告器。
- **测试**：M3 增加 Console 输出、Histogram 统计/toJSON/percentile、monitorEventLoopDelay enable/disable、mock.fn、node:test test/diagnostic/run 断言。
- **验证**：构建无告警；ctest 12/12；rpc_test 全绿；docs 同步。
- **下一步**：第二批按真实 npm 抽样失败补 module.registerHooks、额外 crypto 算法/密钥、dgram/tty 等；随后重新跑 4 个 npm 包抽样验证。

## 2026-12-26 真实 npm 定向回归 + 兼容修复

- **抽样复测**：网络恢复后用本地 tarball + `npm install --ignore-scripts --omit=optional` 定向验证：
  - `pi-web-access@0.49.0` QuickJS loaded（4 commands，无 stderr）
  - `pi-subagents@0.91.0` QuickJS loaded（19 commands，无 stderr；补 SessionManager/session 身份后）
  - `pi-mcp-adapter@7.0.1` QuickJS loaded（3 commands；init 仍有一个无害配置警告）
  - `pi-claude-bridge@0.13.4` QuickJS loaded（无 extension 错误）
- **ts-strip 修复**：`>>>` 作为多级泛型闭合、`new WeakMap<...>()` 泛型候选含箭头类型、多行箭头返回类型把 `)` 移到 `=>` 前、对象字面量泛型方法、类 `#private` 字段、换行前非空 `!`、属性访问后的 `as`；补 `tests/test_ts_strip.cpp` 回归断言。
- **Node/JS 运行时修复**：host 错误映射 `.code`/`errno`/`syscall`；`import.meta.dirname`/`filename`；CJS `require` 虚拟内置模块默认函数返回（`node:events` → EventEmitter 构造函数，修复 undici 等 CJS 依赖）；`fs` 支持 `file://` URL 路径；bootstrap 全局 Event/CustomEvent/EventTarget/Web Streams；openAsBlob/URL 相关测试补齐。
- **pi SDK shim 修复**：补 `keyText`/`keyHint`/`rawKeyHint`/`getLanguageFromPath`/`highlightCode`/`SessionManager`/`AgentSession`/`SettingsManager`/`copyToClipboard`；pi-ai 补 `getCurrentSystemMessage`/`getSystemMessageText`/`ToolCallArgumentsStream`/`toToolDeclaration`/`declarationsEqual`/`isRetryableAssistantError`/`registerSessionResourceCleanup`/`cleanupSessionResources`；pi-ai/compat 补 `getModels` 等；pi-tui 补 `fuzzyFilter`；session context `getSessionFile` 返回 null 语义。
- **测试/文档**：ctest 12/12、rpc_test 全绿；`docs/pi-extensions.md`、`docs/node-compat.md`、`ToDo.md` 同步。
- **剩余**：pi-mcp-adapter 的 `--mcp-project-servers` 警告属包自身配置提示；若要继续深挖可检查其完整 MCP init 运行链路。

## 2026-12-26 MCP 完整链路 + npm 大样本与 ts-strip/SDK shim 修复

- **pi-mcp-adapter 运行链路**：
  - 修复 `registerFlag` 无 default 时 host 写入 false/null、`getFlag` 未归一到 undefined（消除
    `Ignoring --mcp-project-servers` / 参数误判）；
  - `child_process.spawn` 从“同步执行后发事件”改为 POSIX 真实交互式子进程：Core 增加
    ChildProcessState/childProcesses/closeAllChildren，host op 支持 spawn/poll/write/closeStdin/kill/dispose
    （fork+execvp、stdin/stdout/stderr 管道、非阻塞、env/cwd/shell、waitpid、base64 传输、析构清理）；
    JS 侧 EventEmitter child、Readable stdout/stderr、stdin write/end(close) 异步 spawn 事件、
    轮询 data/exit/close、kill/pid/exitCode/signalCode；
  - `setTimeout` 返回带 unref/ref/hasRef/refresh 的 handle，clearTimeout 兼容对象，修复
    StdioClientTransport.close() 调用 `.unref()` 报错；
  - 验证：HTTP MCP mock 与 stdio MCP mock 均完成 initialize/notifications/tools/resources/prompts；
    stdio 写入 metadata cache（1 tool demo_echo），mock model 驱动 `mcp` proxy tool 执行 tools/call
    返回 `echo:mcp-hi` 后最终回复 `mcp done`，无 stderr；`/mcp-adapter tools` 显示 demo_echo。
- **ts-strip**：
  - 修复 `as const satisfies T` 链式类型剥离（保留表达式结束 token 供后续 as/satisfies 判断）；
  - 模板表达式扫描支持正则字面量含引号（如 `/'/g`）与嵌套模板 + 反斜杠，Lexer 与 raw 预处理同步；
  - 新增回归断言：`as const satisfies` 链、模板表达式内正则引号与嵌套模板。
- **npm 大样本（28 候选 → 26 sampling）**：
  - QuickJS loaded 11/26：context-mode、@dietrichgebert/ponytail、cc-safety-net、
    @juicesharp/rpiv-ask-user-question、pi-deltabox、@juicesharp/rpiv-todo、
    @howaboua/pi-cache-hit-predictor、pi-memory、pi-context-view、pi-rtk-optimizer、pi-optchat；
    no_extension 1（glimpseui）；skipped_heavy 1（openwiki deps=27）；install_failed 13 为网络受限
    npm install 15s 超时（非加载失败）；metadata 2 超时；另 4 个定向包 pi-web-access/pi-subagents/
    pi-mcp-adapter/pi-claude-bridge 复测全部 loaded（累计 30 包 loaded 15）；
  - 修复新增 load_failed：pi-context-view（contentText/getDeclaredTools/renderSystemMessageUpdate/
    getCurrentSystemMessage(messages)/Theme/buildSessionProjection/estimateTokens/shouldCompact）、
    pi-rtk-optimizer（模板表达式 lexer + 全局 structuredClone）、pi-optchat（formatDimensionNote/
    resizeImage/parseArgs/parseSessionEntries/createAgentSession/DefaultResourceLoader/createMcpExtension/
    getSelectListTheme/消息与工具组件/TuiAltScreen/TuiMainScreen + 最小 @earendil-works/pi-durable shim）；
  - `scripts/smoke_pi_npm.py`：socket.getaddrinfo 优先 IPv4、metadata 并发（6）、http_get attempts 2、
    fetch_manifest timeout 20s。
- **测试/文档**：`tests/test_pi_ext_host.cpp` 增加 flag default undefined、setTimeout unref、spawn
  交互式管道、structuredClone/Theme/pi-ai/pi-coding-agent/pi-durable shim 断言；`tests/test_ts_strip.cpp`
  增加 ts-strip 回归；`docs/node-compat.md`、`docs/pi-extensions.md`、`ToDo.md`、`GAPS.md` 同步。
- **验证**：构建无告警；`ctest --output-on-failure` 12/12；`tests/rpc_test.py` 全绿；`compare_rpc.py`
  6 records match；examples QuickJS 70/70 loaded；4 个定向 npm 包复测无 stderr。
- **说明**：pi-durable 与图像 resize/convert 目前为加载级 shim，完整持久化/图片缩放运行时未实现；
  13 个 install_failed 需网络恢复后重跑。

## 2026-12-26 P0：npm 重试收口、运行级 smoke 与 shim/模块解析补全

- **npm 13 个 install_failed 重跑**：`smoke_pi_npm.py` 注入
  `NODE_OPTIONS=--dns-result-order=ipv4first --no-network-family-autoselection` 修复 Node/npm 连接超时，
  增加 `--runtime-smoke`（加载后追加 get_state/get_messages 校验，本地合成包 selftest 通过）。
  结果 12/13 QuickJS 干净加载：pi-intercom@0.19.0（5 commands）、pi-background-tasks@2.8.1、
  @tintinweb/pi-subagents@0.27.0（1）、pi-mcp-extension@1.16.21、pi-schedule-prompt@0.5.1（1）、
  @howaboua/pi-better-skills-tool@0.0.20、pi-lens@4.9.0（9）、@piewf/pi-ext-roles@0.2.1、
  @langchain/langsmith-pi-extension@0.3.0（1）、pi-extensible-workflows@6.4.0、@plannotator/pi-extension@0.29.56（6）、
  @gotgenes/pi-permission-system@58.1.0（4）；仅 @onkernel/browser-loop@0.12.1 依赖原生 sharp `.node`，
  QuickJS 明确拒绝（需系统 Node/原生后端）。累计抽样 30 包：27 loaded / 1 load_failed(native addon) /
  1 no_extension / 1 skipped_heavy。
- **运行级 smoke**：新增 `scripts/smoke_pi_mcp_runtime.py`（内建 stdio MCP mock + OpenAI SSE mock model），
  实测验证 mcp proxy tool 返回 `echo:mcp-hi`、最终回复 `mcp done`、MCP initialize/tools.call 日志与无 stderr；
  `smoke_pi_npm.py --runtime-smoke` 追加状态/消息响应校验。
- **SDK shim/运行时修复**：pi-ai/compat `anthropicMessagesApi`；modelRegistry provider 查询/注册 API 与共享
  状态；pi-coding-agent ProjectTrustStore/DefaultPackageManager/loadSkills/loadSkillsFromDir/
  createCodemodeExtension/createToolSearchExtension/getSelectListTheme/getSettingsListTheme/parseSkillBlock/
  sessionEntryToContextMessages/truncateToVisualLines/消息组件；pi-agent-core AgentHarness/AgentHarnessTool/
  AgentTool/InMemorySessionRepo；pi-ai createProvider/envApiKeyAuth/isContextOverflow 与 providers/all、
  api/* 子路径；TypeBox 顶层命名导出与 CJS `module.exports = { ... }` 命名导出探测；模块解析补
  package self-reference、`#imports`、`import.meta.resolve`、ERR_MODULE_NOT_FOUND 错误码、`.node`/`.so`
  快速拒绝；node:os uptime/loadavg/networkInterfaces/machine/availableParallelism；node:child_process
  ChildProcess；perf_hooks constants；fs.promises.open/FileHandle、readSync 切片 host op；
  buildSessionProjection/convertToLlm 对齐 leaf/compaction/context_edit/摘要；resizeImage/convertToPng
  经 host sdk.resizeImage/sdk.convertToPng 接入 pi::ai 图像后端；ts-strip 修复 postfix `!` 后 expect_operand。
- **测试/验证**：`tests/test_pi_ext_host.cpp` 增加 SDK 图像/投影/convertToLlm 断言；`tests/test_ts_strip.cpp`
  增加 non-null before if 回归；构建无告警，ctest 12/12，rpc_test 全绿，compare_rpc 6 records match，
  examples QuickJS 70/70，MCP 运行级 smoke 通过。

## 2026-12-26 插件扩展缺陷修复：pi-agent-core 运行语义补全

- `@earendil-works/pi-agent-core` 虚拟模块由空类占位改为可运行实现：
  - `Agent`：初始 system/tools 声明、state（systemPrompt/model/thinkingLevel/tools/messages/
    isStreaming/streamingMessage/pendingToolCalls/errorMessage）、subscribe 事件、steering/followUp
    队列与模式、prompt/continue/abort/waitForIdle/reset、错误/aborted 失败消息路径、convertToLlm/
    transformContext、prepareRequest/prepareNextTurn/finishTurn、before/afterToolCall 钩子、
    参数校验/prepareArguments、顺序与并行工具执行、tool_execution_* 与 toolResult message 事件、
    `agent_end` 等待订阅者结算。
  - 低层导出：`runAgentLoop`/`runAgentLoopContinue`/`agentLoop`/`agentLoopContinue`/`runToolCall`/
    `streamProxy`/`DEFAULT_AGENT_IDENTITY`/`setDefaultStreamFn`/`getDefaultStreamFn`/
    `wrapToolDefinition(s)`。
  - 兼容旧包 API：`AgentHarness`（on 钩子、subscribe、tool_call/tool_result 事件桥接、模型/工具切换、
    toolContext 末参注入、followUp/steer 与 queue_update）、`InMemorySessionRepo`（create/get/set/
    delete/list、内存 session entries/appendEntry/appendMessage）。
- `@earendil-works/pi-ai` 的 `createAssistantMessageEventStream` 修复：`done`/`error` 事件按最终
  message 结算 `result()` 并关闭迭代器，支持多个消费等待者。
- 测试：`tests/test_pi_ext_host.cpp` 新增 `agent_core`（Agent 工具调用循环、事件顺序、
  message_update text_delta、tools 参数校验、最终消息）与 `agent_harness`（hooks/toolContext/session）
  断言；移除未使用的 `kPiAiSubpaths` 消除警告。
- 验证命令与结果：
  - `cmake --build build -j4`：成功，无告警
  - `ctest --test-dir build --output-on-failure`：12/12 通过
  - `python3 tests/rpc_test.py ./build/pi-cpp`：`rpc tests passed`
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：6 records match
  - `python3 scripts/smoke_pi_examples.py --runtime quickjs`：70/70 loaded（event_errors=4 仍待
    后续定位）
- 遗留风险/后续：`pi-coding-agent` 的 `createAgentSession`/`AgentSession`/`ModelRuntime`/
  `DefaultResourceLoader` 仍未接入真实模型流式后端；`@earendil-works/pi-durable` 仍为加载级 shim；
  `streamProxy` 仅基于非流式 fetch 文本重建 SSE；`AgentHarness` 为旧版兼容层而非 full durable harness。

## 2026-12-26 插件扩展缺陷修复：pi-coding-agent SDK 运行链路

- 宿主桥新增 `sdk.streamSimple`（`src/runtime/src/rpc.cpp` + `pi_ext_host.cpp` 白名单）：
  按 provider/model 解析宿主 registry 配置，翻译 extension context 的 messages/tools/
  systemPrompt 与 options（maxTokens/temperature/reasoning/sessionId/headers/apiKey），调用
  `pi::ai::StreamClient` 并返回 `assistantMessageToJson`；失败返回 error assistant message。
- `pi-coding-agent` shim：
  - `createReadTool`/`createBashTool`/`createEditTool`/`createWriteTool`/`createFindTool`/
    `createGrepTool`/`createLsTool`/`createPowerShellTool` 及 `*Definition` 全部改为宿主桥接
    可执行工具（元数据来自 `tools.listAll`，执行经 `tools.execute`），替代原 not implemented 占位；
  - `ModelRuntime` 基于宿主模型快照/`sdk.streamSimple`：getModels/getModel/getProviders/getProvider/
    getAvailable/refresh/registerProvider/unregisterProvider/getAuth/checkAuth/stream/streamSimple/
    complete/completeSimple/static create；
  - `SessionManager` 实现内存/JSONL 持久化、create/open/inMemory/forkFrom/continueFrom/list/listAll、
    分支/树/entries、message/custom/custom_message/model_change/thinking_level_change/compaction/
    branch_summary/label/session_info/context_edit 追加、buildSessionContext/Projection；
  - `AgentSession` 包装 `pi-agent-core` Agent（prompt/steer/followUp/clearQueue/abort/waitForIdle/
    setModel/setThinkingLevel/tools/session/subscribe/bindExtensions/compact/reload/dispose，事件透传、
    message_end 写回 sessionManager）；
  - `createAgentSession` 组装 cwd/sessionManager/settings/resourceLoader/modelRuntime/tools/customTools；
    `DefaultResourceLoader`/`SettingsManager` 补常用访问器。
- 测试：`tests/test_pi_ext_host.cpp` 新增 `sdk_session`（16 项断言：AgentSession 事件与 prompt、
  createAgentSession、SessionManager JSONL reopen、ModelRuntime fake host bridge、host-backed
  createReadTool）；`tests/rpc_test.py::test_pi_ext_quickjs` 新增 `/sesscmd`，通过真实 MockServer
  返回 `pong` 并断言 `SESS:pong:true`。
- 验证命令与结果：
  - `cmake --build build -j4`：成功，无告警
  - `ctest --test-dir build --output-on-failure`：12/12 通过
  - `python3 tests/rpc_test.py ./build/pi-cpp`：`rpc tests passed`
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：6 records match
  - `python3 scripts/smoke_pi_examples.py --runtime quickjs`：70/70 loaded（event_errors=4）
- 遗留风险/后续：`sdk.streamSimple` 为同步阻塞调用且结果缓冲后合成事件（非真实流式、无请求级
  abort）；AgentSession 的 compaction/reload/extension bindings 与内建工具 cwd 仍为轻量近似；
  pi-durable 仍加载级 shim；Node 后端无扩展名 TS 解析与 examples event_errors=4 待修。

## 2026-12-26 差距审计：pi-agent 与 pi-coding-agent SDK（无代码改动，文档对齐）

- **完成项**：对照 `tmp/pi-1.11.0/packages/agent/src/index.ts` 与
  `packages/coding-agent/src/index.ts`，系统梳理 pi-cpp 的 QuickJS 扩展 SDK 与两处原版的差距，
  分层为 A（pi-agent）/B1（已有运行语义）/B2（空实现占位）/B3（纯类型）/B4（明确不做），并据此
  重排 `ToDo.md` 计划优先级（P0 补 B2 防静默空转 → P1 扩展运行时/解析面 → P2 pi-agent 精度 →
  P3 审计验收 → P4 TUI → P5 MCP → P6 发布跨平台）。
- **结论**：pi-agent 值导出已基本 parity（≈90%+，剩余 `streamProxy` 真流式、provider 流钩子与
  `transport`/`identity`/`maxRetryDelayMs`/`toolExecution` 等字段、`runToolCall` 逐 case 精度）；
  pi-coding-agent SDK 的扩展运行必需面已覆盖，但 `createMcpExtension`/`createCodemodeExtension`/
  `createToolSearchExtension`/`loadSkills`/compaction 系列/`createExtensionRuntime`/`ModelRegistry`/
  `AgentSessionRuntime` 等 B2 项仍为空实现或占位，需按 P0/P1 补最小可运行语义；B3 type-only 由
  ts-strip 剥离、B4 TUI 深度/modes/session-export 明确不做。
- **文档更新**：
  - `Goal.md`：在范围第 2 节补「扩展 SDK parity 边界」（pi-agent 值导出运行语义 parity、
    pi-coding-agent 以扩展运行必需面为 parity、空实现不得静默空转）。
  - `ToDo.md`：「已知限制」追加差距审计小节；「下面的计划」按新优先级重排为 P0–P6 + 明确不做。
  - `GAPS.md`：追加「2026-12-26 差距审计」章节（A/B1–B4 表格与清单）。
  - `Done.md`：本条。
- **验证**：`git` 未初始化故以文本 diff 人工核对；`python3` 脚本断言替换锚点全部命中、无告警。
- **遗留风险**：B2 项在当前 npm 抽样中多为「加载通过但功能空转」状态，运行级触发时可能静默失效，
  是下一批（P0）的重点；审计基于源码导出表，未逐包验证每个导出的运行时行为。

## 2026-12-26 P0：pi-coding-agent SDK 空实现/占位补全与真流式

- **完成项**：
  - 宿主桥（`src/runtime/src/rpc.cpp` + `pi_ext_host.cpp`）：新增 `sdk.streamStart`/`sdk.streamPoll`/
    `sdk.streamAbort`/`sdk.streamDispose`；后台线程 `pi::ai::StreamClient` 增量事件入队，JS 侧
    `pi-ai` 轮询回放 `start`/`text_*`/`thinking_*`/`toolcall_*`/`done|error`，`signal` abort 经
    `sdk.streamAbort` 置取消标志并触发请求级 `CancelException`/`HttpOptions::isCancelled`；
    `prepareHostSdkStream` 抽出共用请求构造；`sdk.streamSimple` 保留为回退。
  - `pi-ai`/`pi-ai/compat`：新增 `stream`/`streamSimple`/`complete`/`completeSimple`（宿主流式桥接），
    `/compat` 导出 `normalizeContext`/`retryAssistantCall`/system prompt 辅助。
  - `pi-coding-agent`：
    - skills：`loadSkills`/`loadSkillsFromDir`/`formatSkillsForPrompt`/`parseSkillBlock` 真实实现；
      `parseFrontmatter` 支持标量/布尔/列表/引号/多行数组；
    - compaction 全套纯函数与 LLM 摘要（`prepareCompaction`/`compact`/`generateSummary(WithUsage)`/
      `generateBranchSummary`/`collectEntriesForBranchSummary`/`prepareBranchEntries`/`findCutPoint`/
      `findTurnStartIndex`/`calculateContextTokens`/`getLastAssistantUsage`/`serializeConversation` 等）；
    - 扩展：`createToolSearchExtension` 真实搜索并激活 deferred/codemode 工具；`createCodemodeExtension`
      注册工具并明确抛不支持；`createMcpExtension`/`loadMcpConfig` 合并 `mcp.json`、注册 server、注册
      `/mcp` 命令；
    - `ProjectTrustStore` 持久化 `trust.json` 并向上查找；`DefaultPackageManager.resolve` 明确抛不支持；
    - `AgentSession`：`compact` 写回 compaction entry 并重建 messages/事件，`bindExtensions`/构造应用
      `extensionFactories`（嵌套 ExtensionAPI），`before_agent_start` 可改 systemPrompt，`reload`
      重发 session_start；`SessionManager.getEntry` 别名。
- **测试**：
  - `tests/test_pi_ext_host.cpp`：新增 `p0` 39 项断言（skills/compaction/trust/tool_search/codemode/
    mcp 配置/extensionFactories/AgentSession.compact）。
  - `tests/rpc_test.py::test_pi_ext_quickjs`：新增 `/streamcmd`（分块流式断言 `STREAM:part1part2`）与
    `/abortcmd`（断言 `ABORT:1:aborted`）。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功、无告警；
  - `ctest --test-dir build --output-on-failure`：**12/12 通过**；
  - `python3 tests/rpc_test.py ./build/pi-cpp`：`rpc tests passed`；
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    `OK: 6 records compared, structures match`；
  - `python3 scripts/smoke_pi_examples.py --runtime quickjs`：`examples=70 loaded=70
    load_failures=0 commands=51 event_errors=4`。
- **遗留风险**：`createMcpExtension` 仅最小化配置注册（无资源工具/完整 MCP 管理器），`codemode`
  脚本执行明确不支持，`DefaultPackageManager.resolve` 明确不支持；StreamClient 后台线程与 RPC
  `config_` 读取依赖“扩展命令执行时主线程等待 JS”的现状，若未来并发调用需改为主线程同步准备；
  compaction 纯函数为对齐原版主路径的最小实现（复杂 projected/恢复省略路径未逐行复刻）；
  `pi-durable` 仍为加载级 shim；`event_errors=4` 待 P3 定位。

## 2026-12-26 插件扩展缺陷修复：pi-coding-agent P1 扩展运行时/解析面

- `pi-coding-agent` shim 新增/补全：
  - `createExtensionRuntime` 与 `ExtensionRunner`（bindCore/bindCommandContext、UI 上下文、
    flags/shortcuts/commands 解析、context/tool context/command context、invalidate/error listener、
    emit 与 emitBoundary/emitInput/emitContext/emitToolCall/emitToolResult/emitBefore* 等）；
  - `discoverAndLoadExtensions`（`.pi/.pi-cpp/extensions`、agentDir/extensions、显式路径、
    package.json `pi.extensions`、index.ts/index.js）、`loadExtensions`/`loadExtensionsCached`/
    `loadExtensionFromFactory`（动态 `import()` 加载 + 扩展 API 注册）与 `wrapRegisteredTool(s)`；
  - `ModelRegistry`（包装 `ModelRuntime` 的兼容层）、`clearApiKeyCache`、
    `CredentialSynchronizationError`、`resolveCliModel`/`resolveModelScopeWithDiagnostics`/
    `resolveModelReference`/`resolveModelScopeFromModels`/`findExactModelReferenceMatch`；
  - `AgentSessionRuntime`/`createAgentSessionRuntime`/`createAgentSessionServices`/
    `createAgentSessionFromServices`/`SessionImportFileNotFoundError`；`AgentSession` 增加
    `refreshContext`/`createReplacedSessionContext`/`getContextUsage`；`SessionManager` 增加
    `isPersisted`/`getCustomSessionDir`/`newSession`/`createBranchedSession`；
  - `DefaultResourceLoader` 对齐上游返回结构（`LoadExtensionsResult`、`{skills,prompts,themes}`、
    `{agentsFiles}`、prompt source）并实现 overrides、project trust 过滤、AGENTS/SYSTEM 与技能/
    提示/主题扫描；
  - `generateDiffString`/`generateUnifiedPatch` 与 `detectSupportedImageMimeType`/
    `detectSupportedImageMimeTypeFromFile`。
- 测试：`tests/test_pi_ext_host.cpp` 新增 43 项 `p1` 断言（动态加载/discovery/runner/wrap tool/
  ModelRegistry/resolvers/AgentSessionRuntime/diff/mime）。
- 验证命令与结果：
  - `cmake --build build -j4`：成功无告警
  - `ctest --test-dir build --output-on-failure`：12/12 通过
  - `python3 tests/rpc_test.py ./build/pi-cpp`：通过
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：6 records match
  - `python3 scripts/smoke_pi_examples.py --runtime quickjs`：70/70 loaded（event_errors=4）
- 遗留：动态 import 无 jiti 缓存/包管理解析；Runner/AgentSessionRuntime 的 UI/MCP/projectTrust/session
  services 仍有轻量近似；下一步 P2 pi-agent `streamProxy` 真流式与 provider 钩子精度。

## 2026-12-26 P2：pi-agent 精度对齐（真流式 streamProxy + 流式 fetch + provider 选项）

- 真流式基础：
  - `HttpClient::requestStream`（http.hpp/cpp）与响应头即时回调；
  - 宿主 op `node.fetchStart`/`node.fetchPoll`/`node.fetchAbort`/`node.fetchDispose`
    （pi_ext_host.cpp，后台线程增量 chunk 队列，支持 abort/dispose）；
  - bootstrap `fetch` 改用流式句柄并返回 `Response.body` ReadableStream（支持 text/json/
    arrayBuffer/bodyUsed/AbortError，保留旧 `node.fetch` 回退）；worker 允许列表同步放行。
- `streamProxy` 重写：流式读取代理 SSE，处理全部 proxy 事件与 tool-call 增量/终态 metadata、
  providerThinkingLevel、未终止 EOF 错误、代理错误消息、AbortSignal 与选项转发。
- `Agent`/pi-ai 精度：最终 `thinkingLevel`、同步 `prepareArguments`、`argumentsError`、tool result
  `isError`/`durationMs`、`onProviderStreamEvent` 回调、pi-ai transcript system/tools 重放函数对齐。
- 测试：
  - `tests/test_pi_ext_host.cpp` M3 新增 `p2_agent` 与 `p2_proxy` 断言；
  - `tests/rpc_test.py::test_pi_ext_quickjs` 新增 `/proxycmd` 与 MockServer `/api/stream` 分块 SSE
    端到端断言。
- 验证命令与结果：
  - `cmake --build build -j4`：成功无告警
  - `ctest --test-dir build --output-on-failure`：12/12 通过
  - `python3 tests/rpc_test.py ./build/pi-cpp`：`rpc tests passed`
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：6 records match
  - `python3 scripts/smoke_pi_examples.py --runtime quickjs`：70/70 loaded（event_errors=4）
- 遗留：`onPayload` 实际负载改写与 `onResponse` 真实 HTTP 状态/头透传仍需 C++ 适配器配合；
  `transport`/`samplingParams`/`cacheRetention`/`disableContinuation` 等选项宿主 StreamClient
  尚未全部消费；下一步 P3 静态导出审计、重点包运行级 smoke 与 Node 后端无扩展名 TS 解析。

## 2026-12-26 P3：扩展审计脚本、运行级 smoke 与 Node 后端 TS 解析

- **审计脚本**：新增 `scripts/audit_pi_ext_exports.py`（解析虚拟模块源码导出表、re-export 递归/
  alias、静态/动态 import、require 解构，忽略 `.d.ts`/node_modules；`--json` 可选）；`/tmp/optpkgs`
  8 个真实包 1161 文件 0 缺失。
- **Node 后端 TS 解析**：
  - `src/runtime/src/pi_ext/node_backend.cpp` worker `registerHooks.resolve` 支持无扩展名本地
    相对/绝对/file: specifier → `.ts/.tsx/.mts/.cts/.js/.mjs/.cjs/.json` 与目录 `index.*`；
  - `load` hook 对所有 `.ts/.mts/.cts` 用 Node `stripTypeScriptTypes(mode:"transform")` 转换
    （含 `node_modules` 与参数属性等 transform 语法），失败回退宿主 `ts.strip`（`pi_ext_host.cpp`
    新增 op，调用 `pi::ts_strip::strip`）；`@onkernel/browser-loop` 已越过
    `Cannot find module .../selection`，当前仅剩未安装 optional 平台依赖 `sharp` 的原生导入。
- **扩展 API/运行级修复**：
  - bootstrap ExtensionAPI 新增 `exec`（宿主 `node.child_process.execSync`，支持 cwd/env/
    timeout/input）、`registerPendingNamespace`、`getPendingNamespaces`；
  - `ctx.ui` 新增 `theme`/`getAllThemes`/`getTheme`/`setTheme`（不支持主题时返回
    `{success:false,error}`）；
  - `node:stream` `Readable` 新增 `setEncoding` 并转换输出字符串（修复 pi-lens `/lens-tools`
    的 `stdout.setEncoding is not a function`）；
  - `@earendil-works/pi-durable` shim 扩充 Entry/错误类/策略常量/定时器/format helpers，并将
    `Harness`/`configure`/`createRegistry`/`registryReader`/`ConversationTranscript` 等真实入口改为
    明确抛 `ERR_PI_UNSUPPORTED`。
- **运行级 smoke**：`scripts/smoke_pi_npm.py` 改为交互式 RPC 捕获，`--runtime-smoke` 验证
  get_commands/get_state/get_messages + 可用模型/思考级别/MCP 状态/entries/tree/session_stats/
  ui_settings，并按白名单执行只读斜杠命令（context/mcp/lens-health/lens-perf/lens-tools/
  permission-system:rules:settings/agents）；输出 `runtime_checks`/`safe_commands`/
  `safe_command_errors`，失败即 `runtime_failed`。实测 pi-context-view、pi-mcp-extension 通过。
- **examples smoke**：`scripts/smoke_pi_examples.py` 输出 event_error 行；修复后
  `examples=70 loaded=70 load_failures=0 commands=51 runtime=quickjs event_errors=0`。
- **测试**：`tests/test_pi_ext_host.cpp` m3 新增 `regression_apis`（pi.exec/ui.setTheme/
  Readable.setEncoding）断言；pi-durable ROOT_CONVERSATION_ID 断言对齐数值 1。
- **文档**：`docs/auth.md`（MCP OAuth 已实现）、`docs/pi-extensions.md`、`docs/node-compat.md`、
  `ToDo.md`、`GAPS.md`、`Done.md`。
- **验证命令与结果**：
  - `cmake --build build -j4`：成功无告警；
  - `ctest --test-dir build --output-on-failure`：12/12 通过；
  - `python3 tests/rpc_test.py ./build/pi-cpp`：`rpc tests passed`；
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`：
    6 records match；
  - `python3 scripts/smoke_pi_examples.py --runtime quickjs`：70/70，event_errors=0；
  - `python3 scripts/audit_pi_ext_exports.py /tmp/optpkgs`：1161 files，0 missing；
  - `python3 scripts/smoke_pi_npm.py --runtime quickjs --packages pi-context-view,pi-mcp-extension
    --runtime-smoke ...`：2/2 loaded，runtime_ok=true。
- **遗留**：pi-lens/pi-web-access/pi-subagents/pi-intercom npm 网络重跑；Node 后端 sharp 可选依赖；
  P2 onPayload/onResponse 宿主透传；P4–P6。

## 2026-12-26 P2 收口：onPayload/onResponse 真实桥接与 provider 选项消费

- `StreamClient::RequestHooks`（beforeSend/onHeaders）与 `StreamRequest` 新字段
  `samplingParams`/`cacheRetention`/`metadata`/`timeoutMs`/`disableContinuation`；
  `StreamClient` 应用请求超时。
- `rpc.cpp` 宿主桥：`sdk.streamStart` worker 在发送前发出 `payload` 事件并 wait
  `sdk.streamContinue` 改写 HTTP body；响应头回调发出 `response` 事件（status + headers）；
  `sdk.streamContinue`/`streamAbort`/`streamDispose` 条件变量唤醒；`prepareHostSdkStream`
  解析并合并 sampling/cache/metadata/disableContinuation/timeoutMs/thinkingBudgets；
  `pi_ext_host.cpp` 放行 `sdk.streamContinue`。
- `pi-ai` `streamSimple` 异步 poll 支持 onPayload/onResponse 回调并桥接改写/状态头；
  `pi-ai/api/simple-options` 补齐真实 clampMaxTokensToContext/resolveSamplingParams/
  buildBaseOptions/thinking budgets 实现。
- 适配器：openai-completions/openai-responses/codex 合并 samplingParams；cacheRetention none
  禁用缓存亲和；Anthropic metadata.user_id。
- 测试：`tests/rpc_test.py` `/hookcmd` 端到端校验 payload 改写、samplingParams 与 response
  状态/头（`HOOK:1:0.42:200:no-cache:hooked`）。
- 验证：构建无告警；ctest 12/12；compare_rpc 6 records match；examples QuickJS 70/70
  event_errors=0；导出审计 1161 文件 0 missing。
- 遗留：WebSocket transport 仍走 SSE；identity 未改写 HTTP UA；runToolCall 边缘精度。

## 2026-12-26 P2 剩余 + P4 TUI 留尾 + npm 运行级抽样

- WebSocket transport（Codex）：新增 `src/ai/include/pi/ai/websocket.hpp` + `src/ai/src/websocket.cpp`
  （libcurl `CONNECT_ONLY=2L` + `curl_ws_send/recv`、poll/select、取消/idle、ping/pong/close、代理）；
  `StreamRequest.transport/websocketConnectTimeoutMs`；`StreamClient` 实现 `openai-codex-responses`
  WS 路径、连接缓存与续写、connection limit / previous_response_not_found 重试、SSE 回退与 session
  缓存；配置 `websocketConnectTimeoutMs`（默认 15000）与 host/main RPC 透传。
- identity：新增 `src/ai/include/pi/ai/identity.hpp` + `src/ai/src/identity.cpp`，所有 HTTP 适配器接入
  User-Agent/attribution；host 解析 options.identity；主 RPC 默认 coding-agent identity；pi-ai 身份导出；
  `simple-options` 真实实现；pi-agent-core `DEFAULT_AGENT_IDENTITY` 修正并 merge。
- runToolCall/validation：pi-ai 新增 `validateToolArguments`/`validateToolCall`（schema 校验/coercion/
  structuredClone/错误格式）；pi-agent-core 接入并修复 tools 缺省、missingToolError 空串、onUpdate
  Promise 等待、tool result 细节、afterToolCall nullish 合并/structuredContent 删除。
- 测试：`tests/mock_http_test.py` RFC6455 mock + `testOpenAiCodexWebSocket`；`tests/test_ai_client.cpp`
  `testIdentityBuildRequest`；`tests/test_pi_ext_host.cpp` 25 项 `run_tool_call`；`tests/rpc_test.py`
  `/hookcmd` identity、`/settings` 编辑持久化、Ctrl+R 前缀过滤、启动期自动 trust 选择器。
- TUI：`/settings` 可编辑菜单 + RPC `update_settings` 持久化并即时应用；Ctrl+R 前缀过滤；启动期
  trust 自动询问（保留 child stderr 通知）。
- npm 运行级 smoke：`smoke_pi_npm.py --runtime-smoke` 自动取消 interactive UI；网络恢复后
  runtime_ok=true：pi-lens、pi-web-access、pi-subagents、pi-intercom、@plannotator/pi-extension、
  pi-mcp-extension、@gotgenes/pi-permission-system、@tintinweb/pi-subagents、pi-schedule-prompt、
  pi-optchat、pi-context-view。
- 文档同步：docs/pi-extensions.md、docs/tui.md、docs/project-settings.md、ToDo.md、GAPS.md、Done.md。
- 验证：构建无告警；ctest 12/12；rpc_test passed；compare_rpc 6 records match；examples quickjs
  70/70 event_errors=0；audit 1161 files 0 missing；mock_http_test 通过。

## 2026-12-26 P5：TUI 低优先收口 + Azure Entra + MCP P5

- TUI：
  - 新增 Kitty/iTerm2 原生图片协议探测与渲染（`PI_TUI_IMAGE_PROTOCOL` 可覆盖），ftxui Screen
    raw escape slot 输出原位图序列；无法使用时保持 Unicode 半块回退。
  - 支持 bracketed paste（CSI 200~/201~，嵌入换行不提交）与鼠标滚轮/PageUp/PageDown transcript
    滚动；TUI PTY 测试覆盖 paste、滚轮/翻页与 Kitty/iTerm2 标记。
- Azure：新增 Entra/Managed Identity 凭据链（AD token/client credentials/IDENTITY_ENDPOINT/
  MSI_ENDPOINT/IMDS），`ResolvedCredential.authScheme` 传播；Azure Responses 在 `entra` 时发送
  `Authorization: Bearer` 且不带 `api-key`，completions 保持 Bearer；RPC `test_azure_entra` 通过。
- MCP：
  - 动态 `notifications/tools/list_changed` 刷新与 status 更新、stdio/HTTP 断线自动重连重握手；
  - MCP prompts 工具（`list_mcp_prompts`/`get_mcp_prompt`）；
  - 服务端 sampling/createMessage（经当前模型执行）与 elicitation/create（handler/decline）；
  - `lazy: true` 延迟连接 + `mcp-cache.json` 工具缓存 + `list_mcp_servers`/`list_mcp_tools`/
    `call_mcp_tool`；
  - JsonlProcess 忽略 SIGPIPE 并通过 sawExit 触发 reconnect；
  - RPC `test_mcp_p5` 覆盖 prompts/sampling/elicitation/list_changed/崩溃重连/lazy。
- 验证：构建无告警；ctest 12/12；rpc_test 通过；compare_rpc 6 records match；examples QuickJS
  70/70 event_errors=0；audit 1161 文件 0 missing；mock_http_test 通过。
- 仍余：MCP CIMD、session 内 step-up scope 浏览器流程、图片/分类 extensions codemode 高层入口。

## 2026-12-26 文档收尾与状态同步

- 刷新 `GAPS.md` 顶部当前定位、能力矩阵、剩余差距（P0–P2）、明确不做项、后续计划与测试现状，
  清掉已完成项（TUI 留尾、QuickJS/pi SDK 运行链路、WebSocket transport、identity UA、
  Azure Entra、MCP P5、npm 运行级 smoke）在矩阵中的过期表述；历史进度记录保留在下方。
- 同步模块文档：
  - `docs/auth.md`：Codex Responses WebSocket（缓存/续写/重试/回退/限制）、统一 identity
    User-Agent/attribution、Azure Entra/Managed Identity、移除过期“仅 SSE/UA 固定 pi-cpp/
    samplingParams 未实现”描述；
  - `docs/mcp.md`：顶部能力与已知限制对齐 lazy/cache、动态 tools/list_changed、自动重连、
    prompts/sampling/elicitation、TUI 统一 `/trust`、结构化 `mcp list --json` 限制；
  - `docs/tui.md`：修正启动期 trust/prompt-history 段落，`/settings` 编辑、Ctrl+R 前缀、
    Kitty/iTerm2/半块/粘贴/鼠标/PageUp/PageDown 与实际一致；
  - `docs/project-settings.md`：`transport` 已用于 Codex Responses WebSocket、补充
    `websocketConnectTimeoutMs` 与未实现项收敛；
  - `docs/compaction.md`、`docs/retry.md`：modelOverrides/branch summary/overflow recovery 已完成
    状态修正，保留未做的 summarization retry 细粒度事件与 provider 级重试；
  - `docs/tool-search.md`、`docs/tool-validation.md`、`docs/slash-commands.md`：deferred/codemode
    由 tool_search 加载、MCP lazy/list_changed、`/settings` 可编辑与 `/model` TUI 选择器；
  - `docs/media-tools.md`、`docs/reload.md`、`docs/node-compat.md`、`docs/extension-events.md`、
    `docs/packages.md`：原生图像协议、transport 重载、Node 内建表格去重（http/https 合并、
    console/perf_hooks 去重）、extension 事件剩余项、生态命令状态；
  - `ToDo.md`：顶部新增“最新状态（2026-12-26 收尾）”快照，更新 MCP/TUI/trust/QuickJS/Node
    限制与 pi-coding-agent SDK 状态，常用验证命令补 mock_http/audit/runtime-smoke。
- 仅文档改动，无代码/构建变更；当前代码基线仍为构建无告警、ctest 12/12、rpc_test 全过、
  compare_rpc 6 records match、examples 70/70 event_errors=0、audit 1161 文件 0 missing。

## 2026-12-26 P0-1 / P0-2：模型目录、账户模型、provider 重试与真实 E2E 脚本

- **P0-1 完整内置模型目录**：
  - 新增 `scripts/generate_builtin_catalog.py` 与 `src/runtime/src/builtin_catalog_data.inc`
    （pi-ai 1.11.0 数据：44 provider / 1964 模型，含 chat/image/classifier、compat、compat 嵌套、
    thinkingLevelMap、inputLimits、cost tiers 等；生成时间 2026-12-21T22:00:08.926Z）。
  - 新增 `builtin_catalog.hpp/.cpp` 懒加载目录并转为 `ProviderConfig`；ProviderConfig 增加
    `builtin`/`available` 标记；启动时注册全部内置 provider，只有凭据就绪或 models.json 显式配置
    才进入可用列表；`availableModels` 过滤未配置 builtin，扩展宿主模型快照与媒体工具同样按可用性
    过滤（避免未配置目录里的 image/classifier 模型注册 generate_images/classify）。
  - 默认模型选择优先 `defaultModelPerProvider`（上游默认模型），再回退首个可用模型；保留 azure
    gpt-5/gpt-5-mini 与 cloudflare GLM-5.3 legacy 兼容条目；azure 内置 provider 默认 bearer 认证；
    移除 openai-codex/google-ai-ultra 的错误 env key 映射，github-copilot 增加
    COPILOT_GITHUB_TOKEN env。
- **models.json 叠加与 overrides**：
  - 重写 `ModelRegistry::applyModelsJsonProvider`：provider baseUrl/api/compat/headers/auth 叠加、
    compat 深度合并、自定义模型按 type/id 替换/追加与默认字段继承、完整
    `modelOverrides`/`imageModelOverrides`/`classifierModelOverrides`（name/input/inputLimits/cost/
    headers/reasoning/thinkingLevelMap/promptCache/contextWindow/maxTokens/samplingParams/
    samplingParamsByThinkingLevel/compat/output）深度合并。
- **models-store 与网络目录刷新**：
  - `loadModelsStore` 改为按 provider 合并：内置 provider 仅在 lastModified 新于生成时间时叠加；
    OpenRouter 个性化存储非空时直接替换；自定义 provider 保留。
  - 新增 `model_refresh.hpp/.cpp` 与 `pi-cpp update models` 内置刷新：对已配置内置 provider 请求
    pi.dev `/api/models/providers/<id>?types=chat,image,classifier`，支持 Last-Modified/ETag/
    If-None-Match/304、404/501 空缓存、瞬时失败保留旧条目与校验器、原子写 `models-store.json`；
    OpenRouter 额外 `GET /models/user` 过滤并更新 contextWindow/maxTokens/cost（含 tier 覆盖）；
    `PI_CATALOG_BASE_URL`/`PI_MODEL_CATALOG_BASE_URL` 可覆盖目录服务基址，自定义
    `PI_MODELS_UPDATE_COMMAND`/settings `modelsUpdateCommand` 仍优先。
  - GitHub Copilot 凭据 `availableModelIds`/`availableClassifierModelIds` 过滤内置目录，目录外账户
    模型保留 legacy 合成条目。
- **P0-2 provider 级重试/Retry-After**：
  - `StreamRequest` 新增 `maxRetries`/`maxRetryDelayMs`；`StreamClient` 对未输出内容前的 HTTP/
    传输失败按 pi-ai `retryProviderRequest` 语义重试（408/409/429/>=500/无状态、`x-should-retry`、
    `Retry-After-Ms`/`Retry-After` 秒或 HTTP-date、指数退避+jitter、超过上限立即失败并带
    `Server requested Ns retry delay (max: Ms)`、可中止等待、失败响应仍触发 onResponse）；
  - `retry.provider.maxRetries/maxRetryDelayMs/timeoutMs` 接入 agent stream、摘要调用与宿主 SDK
    stream options。
- **P0-2 真实 provider E2E 脚本**：新增 `scripts/real_provider_e2e.py`，按环境变量自动选择或跳过
  provider，支持 `PI_E2E_PROVIDERS`、`PI_E2E_MODEL_<PROVIDER>`、`--json-out`、`--dry-run`，真实 key
  缺失时安全返回 0。
- **测试**：
  - `tests/test_core.cpp::testModelCatalogAndOverrides`：内嵌目录完整性/默认模型/未配置 provider
    不可用/模型 overrides（provider baseUrl、compat、thinkingLevelMap、headers、partial cost）/
    models-store 新版本叠加。
  - `tests/mock_http_test.py` + `tests/test_ai_client.cpp::testProviderRetry`：429 Retry-After-Ms
    重试成功、Retry-After: 0、x-should-retry:false 不重试、超上限快速失败错误文本。
  - 新增 `tests/models_refresh_test.py`：mock pi.dev catalog/ETag 304/OpenRouter `/models/user`
    个性化/未配置 provider 不请求/`--list-models` 合并结果。
  - `tests/rpc_test.py` 更新 update models 用例传 `--agent-dir/--cwd` 保持隔离。
- **验证**：构建无告警；`ctest` 12/12；`rpc_test.py` 全过；`compare_rpc.py` 6 records match；
  `mock_http_test.py` 通过；`models_refresh_test.py` 通过；examples 70/70 event_errors=0；
  audit 1161 files 0 missing；`real_provider_e2e.py --dry-run` 安全跳过。
- **文档**：更新 `GAPS.md`、`ToDo.md`、`docs/auth.md`、`docs/retry.md`、`docs/ecosystem-cli.md`、
  `docs/install.md`。

## 2026-12-26 P0-3/P0-4 扩展事件、压缩、重试与校验收口

- 扩展事件语义：
  - Agent 新增 `MessageEndHook`，在消息进入状态/事件/session 前同步转换；RPC 接入
    `message_end` 钩子（同 role 校验、替换后状态/事件/session 一致）。
  - `turn_end` boundary：JS `dispatchHook` 实现 entries/continue/context 循环，宿主提供
    `session.boundaryContext`（临时 SessionStore 应用草稿并投影）；草稿支持
    `custom`/`custom_message`/`context_edit`/`compaction`；`commitBoundaryDrafts` 持久化并发出
    `entry_appended`；`continue:true` 且上下文可继续时由 `runAgentPromptWithRetry` 自动 `continueRun`；
    `agent_before_settle` 同样走 boundary 并在 settle 前执行。
  - 新增同步钩子：`user_bash`（`{result}` 结果替换；`operations` 明确报错）、`resources_discover`
    （startup/reload 消费 skillPaths/promptPaths/themePaths 并重新加载资源）；新增
    `provider_stream_event`（归一化流事件 JSON）、`ui_prompt_start/end`（select/confirm/input/editor
    阻塞提示前后）。
- 压缩/重试：
  - `CompactionSummaryOutput` 支持 `firstKeptEntryId`/`tokensBefore` 覆盖，`compactSessionWithSummarizer`
    使用自定义切点/计数；`session_before_compact` 解析并生效；新增 `session_compact_failed`
    （cancel/abort/error/fromExtension）。
  - 手动 RPC `compact` 改为后台线程执行（`compactThread_`/原子 `compacting_`），`abort`/shutdown
    可取消并 join；摘要 LLM 调用复用 `settings.retry` 并发出 `summarization_retry_scheduled`/
    `summarization_retry_attempt_start(source=compaction, reason)`/`summarization_retry_finished`。
- Tool/Schema：
  - `DeferredToolRegistry::resetLoaded()`；`tool_search` 激活写入 session custom
    `pi.tool-search-loaded`，启动/重载/`--session` 恢复时重放、加载并清理未加载 deferred 工具。
  - `tool_schema.cpp` 增加 `propertyNames`、`dependentRequired`、`dependentSchemas`、旧 `dependencies`、
    `contains`/`minContains`/`maxContains`（错误路径与现有风格一致）。
- 测试：
  - `tests/rpc_test.py` 新增 `test_p0_extension_semantics`（message_end 替换/turn_end 继续/
    provider_stream_event/user_bash 替换/resources_discover 消费 UI prompt/compact 自定义字段/
    session_compact_failed）、`test_p0_summarization_retry`、`test_p0_manual_compact_abort`、
    tool_search 持久化重开验收；扩展 MockServer `/compactfail`、`/compactslow`、`/compactretry`
    路由与 `P03_*`/`BOUNDARY_NOTE`/`TOOLSEARCHPERSIST` 响应。
  - `tests/test_core.cpp` 扩充 schema 关键字断言；全部现有测试保持通过。
- 文档：`GAPS.md`、`ToDo.md`、`docs/compaction.md`、`docs/retry.md`、`docs/tool-search.md`、
  `docs/tool-validation.md`、`docs/extension-events.md`、`docs/pi-extensions.md` 同步；真实 key
  实机验收与 provider compat/MCP/TUI 后续项保留在 GAPS 优先级列表。

## 2026-12-26 P0-5 第一批：Provider compat 边缘

- Anthropic OAuth Claude Code 工具名 casing（出站 tools/history + 响应 tool_use 回写、`claudeCodeToolNames` compat 关闭、strict constrainedSampling）。
- Codex Responses SSE 请求体 zstd 压缩（可选 libzstd；WebSocket 不变；测试 mock 解压校验）。
- Google Interactions `tool_choice` 透传与 minimal->low thinking 钳制。
- Mistral `supportsStrictMode` strict 工具与 `tool_choice` 支持。
- OpenAI Completions `tool_choice`、`constrainedSampling` strict、`prompt_cache_key`；ToolDefinition/StreamRequest/RPC 透传字段。
- 新增 `tests/test_ai_client.cpp::testProviderCompatMatrix`；`mock_http_test.py` zstd 请求解码；ctest 12/12。

## 2026-12-26 P0-5 第二批：剩余 OAuth flows（OpenRouter/Kimi/Meta/xAI/Radius）

- **OpenRouter**（`openrouter`）：PKCE S256 + loopback `/oauth/callback/<uuid>` 回调与手动粘贴
  URL/code 竞争；POST `/api/v1/auth/keys` 用 code+verifier 换永久 key；credential
  `expires=9007199254740991`、`refresh` 原样返回、`applyAuth` 使用 access。
- **Kimi Code**（`kimi-coding`）：device authorization + RFC 8628 轮询（pending/slow_down/
  expired_token/access_denied/5xx），trusted verification URL 校验；refresh 对 429/5xx/传输错误
  做 3 次指数退避重试、401/403/invalid_grant 立即失败；applyAuth 写 Bearer header。
- **Meta**（`meta`）：device flow 获取 identity token；POST muse-code key 端点换 API key（24h、
  refresh 字段保存 identity token、access 保存 API key）；refresh 重新 mint；401/403 提示
  `/login meta`；缺少 api_key 有 action_url 提示 Complete setup at ...。
- **xAI**（`xai`）：device code flow；强制 verification URI 为 https；缺少 expires_in 默认 3600s，
  expires 提前 5 分钟；refresh 响应省略 refresh_token 时沿用旧值。
- **Radius Gateway**（`radius`）：gateway discovery `/v1/oauth`；browser PKCE（默认 1456 端口，占用
  回退随机端口、支持粘贴 redirect URL）或 device-code；凭据记录 gateway origin + scope，
  refresh/applyAuth 校验 origin 不一致报错 `This Radius sign-in is from X, not Y. Sign in to Radius again.`；
  支持 models.json 配置 baseUrl 与 `PI_CPP_OAUTH_RADIUS_GATEWAY` 覆盖。
- **基础设施**：`OAuthLoginInteraction.providerBaseUrl`、`OAuthFlow.refreshWithBaseUrl`/
  `applyAuthWithBaseUrl`、`ResolveOptions.configuredBaseUrl`；`auth.cpp` 支持仅提供 context
  callback 的 flow；`auth_cli.cpp`/`config.cpp` 传入 provider baseUrl。
- **测试**：`tests/rpc_test.py::test_extra_oauth_flows` 覆盖 OpenRouter 手动/回调/刷新透传、
  Kimi device + 500 重试刷新、Meta device/mint/refresh/401/action_url、xAI untrusted/device/refresh
  保留 refresh_token、Radius browser/device/refresh/gateway mismatch；MockServer 新增对应 mock 端点
  与请求校验。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12；`mock_http_test.py` 通过；
  `compare_rpc.py` 6 records match；新增测试专项与完整 rpc 测试通过。
- **遗留**：5 个 flow 仅 mock 端点验收，真实账号未实机验证；Radius 动态 gatewayConfig/模型目录
  刷新与 product 配置仅保留环境变量入口；OAuthFlow 旧 `refresh`/`applyAuth` 与 context 版本并存。



## 2026-12-26 P0-5 第三批：OpenAI grammar/cache_control 全矩阵、Google server-side tools、错误分类边缘

- **共享 constrained sampling 模块**：新增 `src/ai/include/pi/ai/constrained_sampling.hpp` 与
  `src/ai/src/constrained_sampling.cpp`，实现 strict JSON schema 转换/校验、json_schema
  strict prefer/require 解析、grammar constrainedSampling（Lark/regex + inputProperty 推断）、
  GrammarToolInputBuffer 流式 JSON 参数增量、UTF-8 64 码点 prompt cache key 截断。
- **OpenAI Completions**：grammar custom tools 请求/流式/历史回放；strict schema 转换与 fallback；
  Anthropic cache_control 标记（system/最后工具/最后对话消息，long ttl=1h，none 省略）；
  prompt_cache_key/retention、supportsStore/supportsUsageInStreaming、session affinity
  openai/openai-nosession/openrouter 矩阵；reasoning effort 默认检测矩阵；Azure 路径省略 cache 字段。
- **OpenAI Responses / Codex / Azure Responses**：grammar custom_tool_call 请求/流式/回放
  （custom_tool_call_output）；strict schema；prompt_cache_key/prompt_cache_retention/
  prompt_cache_options（ttl 30m / mode explicit）；session affinity 矩阵；为三类 adapter 增加
  createDecoderForRequest 传入 grammar inputProperty 映射。
- **Google GenAI / Vertex**：Gemini 3+/compat supportsStrictMode 的 VALIDATED
  functionCallingConfig、strict schema 与 parametersJsonSchema const->enum 递归改写；
  流式服务端 executableCode/codeExecutionResult 转可见文本。
- **Google Interactions**：服务端工具步骤（google_search/code_execution/url_context/server_tool）
  转文本输出；错误分类区分 final（429 allowance/not-on-plan）与非 final（per-minute），新增
  `ProtocolAdapter::shouldSkipHttpRetry` 并在 stream_client 重试循环短路。
- **错误分类边缘**：socket 错误码边界排除下划线（`ERR_EPIPE_ID` 不误判）；overflow
  `request_too_large` 改为手工边界匹配避免 std::regex lookbehind 失效。
- **测试**：`tests/test_ai_client.cpp::testP05Matrix` 覆盖 Completions/Responses grammar、
  strict、cache_control、prompt cache、replay、Google VALIDATED/const/server-side parts、
  Interactions server steps/429 final、retry/overflow 边界。
- **文档**：同步 `docs/auth.md`、`GAPS.md`、`ToDo.md`。


## 2026-12-27 P0-7：MCP 收尾（CIMD / step-up / 外部登录重连 / removeServer 清理 / 结构化 list）

- **CIMD**：`mcp_oauth.cpp` 实现 `auto`/`dcr`/`cimd` 客户端选择；pi 的 Client ID Metadata
  Documents（`https://pi.dev/oauth/client.json`；无 RFC 9207 `iss` 时使用
  `https://pi.dev/oauth/<callbackId>/client.json` 与 `/callback/<callbackId>` 重定向路径）；
  server-specific 文档/回调路径对授权请求与完成校验一致；CIMD 不保存 `clientInformation`，
  refresh 用元数据文档 URL 作为 `client_id`；显式 `cimd` 在服务器未声明支持时返回上游一致错误；
  `McpHost` 配置校验收紧 CIMD `callbackUrl` 必须为 localhost/127.0.0.1 的 `/callback`。
- **Step-up scope**：处理 401 与 403 `insufficient_scope` challenge；保留旧 tokens/pending state
  并把 challenge 写入 `mcp-auth.json` 的 `lastChallenge`；`mcp login` 读取 challenge，跳过
  refresh，合并已授予 scope 与 challenge scope（去重），token 响应缺省 scope 时记录请求 scope，
  成功后清除 challenge；活动 `McpHost::Connection` 标记 `authFailed`/`challenge`，`get_mcp_status`
  暴露 `needs-auth`/`authRequired`/`challenge`。
- **外部登录重连**：`McpHost::reconnectSignedIn()` 比较失败/活动连接的 tokens 快照，外部
  `pi-cpp mcp login` 更新凭证后自动重连活动连接或启动失败的 server；RPC 每轮 prompt 前
  `syncMcpTools()` 重连并同步新增/移除的 MCP 工具到 Agent（使用 `mcpToolNames_` 避免误删
  reserved extension 工具）。
- **removeServer / reserved**：连接改为 `shared_ptr` 持有；`removeServer` 清理规范化 server 前缀
  工具、连接、状态、lazy/failed/cache、namespace；`syncMetaTools()` 按当前可用 server 动态增删
  resource/prompt/lazy meta 工具且不改动 reserved 名；runtime bridge 注册/注销后同步 Agent 工具表。
- **CLI `mcp list`**：主动连接所有启用 server（含 lazy），`--json` 输出
  `{servers:[{name,scope,source,override?,enabled,exposure,transport,state,tools,toolExposure?,
  resources?,error?,authProvider?,lazy?,url?,status}], errors:[], note?}`；任一启用 server 未连接时
  退出码 1；文本输出展示 state/tools/resources/override/error 与 oauth 状态。
- **测试**：`tests/rpc_test.py::test_mcp_p0_7` 覆盖 CIMD server-specific/iss/refresh/不支持错误、
  session step-up + 外部 login + 同 session 自动重连、启动 needs-auth 外部登录重连、
  removeServer resource 清理与 reserved 冲突；更新 `mcp list` 既有用例与 MockServer 端点/模型路由。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12；`tests/rpc_test.py`
  全绿；`compare_rpc.py` 6 records match；`mock_http_test.py` 通过；`models_refresh_test.py` 通过；
  `smoke_pi_examples.py --runtime quickjs` 70/70 event_errors=0。
- **文档**：同步 `docs/mcp.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **遗留**：MCP step-up 通过外部/后续 `pi mcp login` 触发（不在工具调用内自动弹浏览器，与上游
  connection 边界一致）；真实 OAuth/MCP 服务未实机验收；MCPApps UI 与 codemode exposure 不做。


## 2026-12-27 RPC prompt 斜杠命令 `/share` / `/bug` / `/trust`

- **实现**：`src/runtime/src/rpc.cpp::handleBuiltinSlashPrompt` 新增三个内建命令，响应均为
  `command:"prompt"`、`data.disposition:"handled"`：
  - `/share [--gist] [--output <file>|-o <file>]`：抽取 `shareCurrentSession` 与 RPC
    `share_session` 共用（无会话/运行中/导出失败检查一致），返回 `path`、可选 `url`、`sessionId`；
    参数错误返回 `Usage: /share [--gist] [--output <file>]`。
  - `/bug [message] [--json] [--output <file>|-o <file>]`：调用 `buildBugReport`（config cwd/agentDir），
    默认输出 cwd `pi-cpp-bug-report-<ms>.md|.json`，不上传；返回 `path`/`format`/`bytes`；参数错误
    返回 Usage。
  - `/trust`：抽取 `buildTrustStatusJson` 与 RPC `get_trust_status` 共用；返回 `cwd`/`projectTrusted`/
    `hasTrustRequiringProjectResources`/`savedDecision`/`options` 只读状态；非空参数报 Usage；持久化
    写入仍由 `set_project_trust` 或 TUI 选择器完成。
  - `/help` 命令列表与 message 补入 `share`/`bug`/`trust`。
- **测试**：`tests/rpc_test.py::test_builtin_slash_commands` 覆盖 `/share` 输出 HTML 内容/path/
  sessionId/错误参数、`/bug` JSON 报告 schemaVersion/hint/path/format/bytes/脱敏/错误参数、
  `/trust` 状态字段/错误参数、`/help` 新命令列表。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12；`rpc_test.py` 全绿；
  `compare_rpc.py` 6 records match；`mock_http_test.py` 通过；`models_refresh_test.py` 通过；
  `smoke_pi_examples.py --runtime quickjs` 70/70 event_errors=0。
- **文档**：同步 `docs/slash-commands.md`、`docs/ecosystem-cli.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **限制**：RPC `/trust` 只读返回状态/options，不提供交互选择；`/share --gist` 仍依赖已登录的
  `gh` CLI；`/bug` 仅本地脱敏报告，不上传；TUI `/share` 仍走 `share_session`、`/bug` 本地执行。


## 2026-12-27 分发/跨平台：Windows/macOS CI 与测试可移植性

- **CI workflow**：新增 `.github/workflows/ci.yml`：
  - Linux ubuntu-latest：GCC + Ninja + Release，安装 curl/OpenSSL/zlib/zstd/PNG/JPEG/WebP/
    pcre2/lzma/uring/jemalloc 后运行完整 `ctest`。
  - macOS macos-latest：Apple Clang + Ninja + Release，Homebrew curl/openssl@3/zstd 后运行完整 `ctest`。
  - Windows windows-latest：MSVC Visual Studio 2022 x64 + vcpkg `curl:x64-windows` + Release，
    运行 `ctest -L portable` 及 `pi-cpp --version`/`--help` 冒烟。
- **CMake**：MSVC 下增加 `NOMINMAX`、`WIN32_LEAN_AND_MEAN`、`_CRT_SECURE_NO_WARNINGS` 编译定义；
  为 sse/js_module/js_loop/ts_strip/js_runtime/agent/session/core/ai_mock_sse 添加
  `portable` CTest 标签（Windows CI 选跑）。
- **测试可移植**：新增 `tests/test_compat.hpp`（MSVC 使用 `_putenv_s`），`test_sse`、`test_core`、
  `test_tools`、`test_ai_client` 统一使用 `testSetEnv`/`testUnsetEnv`；`test_core` 的 `!command`
  凭据用例改为 `!echo cmd-key`，兼容 `/bin/sh` 与 `cmd.exe`。
- **源码可移植**：`src/runtime/src/mcp_cli.cpp` 将 Windows 交互输入等待的 `Sleep(20)` 替换为
  `std::this_thread::sleep_for` 并补 `<chrono>/<thread>`；`src/runtime/src/mcp.cpp` 显式包含
  `<cstdio>` 支持 MSVC `_popen`。
- **文档**：新增 `docs/ci.md`（CI 矩阵、CTest 标签、测试可移植性说明、已知限制），同步
  `docs/install.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **验证**：Linux 构建无告警；`cmake --build build -j4`；`ctest --test-dir build --output-on-failure`
  12/12；`ctest -L portable` 9/9；`rpc_test.py` 全绿；`compare_rpc.py` 6 records match；
  `mock_http_test.py`、`models_refresh_test.py` 通过。
- **遗留**：本机无 Windows/macOS 工具链，GitHub Actions 远端尚未实际运行；Windows POSIX 集成测试
  （tools/pi_ext/rpc）仍只在 Linux/macOS CI 覆盖；Windows Node 后端仍未实现；预编译发布与远程
  packages 仍待做。


## 2026-12-27 Provider 剩余边缘：Cloudflare/Bedrock cache/strict、Anthropic/Bedrock strict-tool fallback 诊断

- **共享 strict 诊断模块**：新增 `src/ai/include/pi/ai/strict_tool_rejections.hpp` /
  `src/ai/src/strict_tool_rejections.cpp`：`strictToolRejectionReason`（limits / schema_unsupported）、
  `markStrictToolsRejected` / `haveStrictToolsBeenRejected`（线程安全，最多 10000 session FIFO）、
  `makeStrictToolFallbackDiagnostic`、`appendAssistantMessageDiagnostic`；`constrained_sampling` 的
  `makeStrictJsonSchema`/`resolveJsonSchemaStrictSampling` 增加 provider 自定义关键字回调并新增
  `prefersJsonSchemaStrictSampling`。
- **诊断持久化**：`AssistantMessage` 新增 `Json diagnostics`；`assistantMessageToJson` 序列化非空
  array；`session` 解析 `diagnostics`；agent RPC/事件/session JSONL 自动携带。
- **Anthropic Messages**：
  - `cacheRetention` 解析（request > `PI_CACHE_RETENTION` long/none > short）；`cache_control`
    类型 ephemeral，long + compat.supportsLongCacheRetention 加 ttl 1h；none 完全省略。
  - system（OAuth identity+prompt 或非 OAuth system array；改为上游数组形状）、最后工具
    （compat.supportsCacheControlOnTools 控制）、最后 user 消息末块 cache_control；session affinity
    随 none 省略。
  - strict tools 使用 Anthropic 专属关键字过滤（minimum/maximum/.../minItems 0/1/format 白名单），
    input_schema 根字段过滤/strict 合并；prefer 回退、require 报错。
  - HTTP 400 匹配 strict 拒绝消息时自动把 preferred strict 关闭后重发一次并追加
    `anthropic_strict_tools_fallback`（error.message + details.reason），标记 session；
    `schema_enforcement_failed` 追加同类型诊断（reason schema_enforcement_failed）并更新错误文本为
    `Claude's output did not match a strict schema (schema_enforcement_failed); the request can be sent again`。
- **Bedrock**：
  - cachePoint：resolve retention（request > provider.env/环境 PI_CACHE_RETENTION > short，none 禁用、
    long ttl ONE_HOUR），`AWS_BEDROCK_FORCE_CACHE` 支持 provider.env。
  - strict tools：`compat.supportsStrictMode` + constrainedSampling -> toolSpec.strict/严格 schema；
    `toolChoice` 映射 auto/any/required/toolName/none；prefer 回退/require 报错。
  - 400 strict 拒绝自动非 strict 重试 + `bedrock_strict_tools_fallback` 诊断 + session 记忆。
  - HTTP 错误 `bedrock_response_failure` 诊断（status、以 Exception 结尾的 errorCode、requestId，
    均限 200 字符）。
- **StreamClient**：HTTP 错误在流前处理 strict 降级重试（独立于 maxRetries）、重建请求并再次调用
  beforeSend、诊断跨重试保留并附加到新 decoder；正常结束针对 schema_enforcement_failed 追加诊断；
  Bedrock HTTP 错误附加 `httpErrorDiagnostic`。
- **Cloudflare**：Gateway Anthropic 路由复用 Anthropic cache/strict/affinity；测试覆盖 Gateway
  Anthropic cache_control/strict、Workers OpenAI Completions strict + no long retention、Gateway
  OpenAI Responses strict + no prompt_cache_retention。
- **测试**：`tests/test_ai_client.cpp::testProviderRemainingEdges` 覆盖上述全部路径；
  `testBedrockErrorAndMissingCredentials` 校验 `bedrock_response_failure` 诊断；
  `tests/mock_http_test.py` 更新 Anthropic system 数组断言并新增 `/anthropic-strict`、
  `/anthropic-schema`、`/bedrock-strict` 路由。
- **文档**：同步 `docs/auth.md`（新增 Provider 剩余边缘补全章节）、`GAPS.md`、`ToDo.md`、`Done.md`。
- **验证**：构建无告警；`ctest --test-dir build --output-on-failure` 12/12；`rpc_test.py` 全绿；
  `compare_rpc.py` 6 records match；`mock_http_test.py`、`models_refresh_test.py` 通过。
- **遗留**：OpenAI thinkingFormat 全量、Google/Azure 其他 compat 与错误边界、Cloudflare 其他边缘；
  真实 provider 账号与 Windows/macOS 远端 CI 首次运行仍待实机验收。


## 2026-12-27 决策变更：package 复用原版 pi-agent + 差距审计文档

- **决策**：用户确认停止自研 `pi-package.json` 资源包格式与自研远程市场；pi-cpp 直接复用原版
  pi-agent 插件扩展 package 包（settings `packages` 数组 + npm/git/本地目录 source +
  `package.json` `pi.extensions` 发现）。QuickJS 扩展加载器已支持 `pi.extensions` 发现，
  `smoke_pi_npm.py` 已能抽样加载真实 pi-agent 扩展包。
- **待办**：settings `packages` 数组解析、npm/git/本地目录安装与 `pi packages install/remove/
  update/list` CLI、config `packages` 字段接入、`DefaultPackageManager` shim 最小运行语义。
- **文档**：新增 `docs/gap-analysis.md`（pi-cpp vs 原版 pi-agent 逐域差距与补足计划）；
  `Goal.md` §2/§3/§7、`docs/packages.md`（复用方案 + 废弃格式归档）、`GAPS.md`、`ToDo.md` 同步。


## 2026-12-27 P1 行为边缘与原版 packages 复用

- **P1 行为边缘**：完成 OpenAI Completions `thinkingFormat` 全量、Google/Google Interactions/Azure/
  Cloudflare 剩余 compat 与错误分类边界；摘要/summarization 请求强制 `cacheRetention=none` +
  独立 fresh sessionId；确认上游没有 branchSummary 模型覆盖设置（固定当前 active model）并同步
  `docs/compaction.md`。
- **原版 packages 复用**：新增 `src/runtime/src/packages_manager.hpp/.cpp`，接入
  `RuntimeConfig.packages`、`src/runtime/src/config.cpp`、`src/runtime/src/packages_cli.cpp`、
  `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`；支持 settings `packages`（string/对象 filter、
  user/project 作用域与 trust）、npm/git/本地目录安装、`packages install/remove/uninstall/update/list`
  CLI、资源发现（extensions/skills/prompts/themes）、npm `--ignore-scripts`、`PI_OFFLINE` 与
  `DefaultPackageManager` 最小可运行 shim；保留旧 `pi-package.json` CLI 兼容。
- **测试**：新增 `tests/rpc_test.py::test_agent_packages_manager`；更新
  `tests/test_pi_ext_host.cpp` 的 DefaultPackageManager.resolve 断言；构建无告警、
  `ctest` 12/12（rpc 约 111s）。
- **文档**：同步 `docs/packages.md`、`docs/compaction.md`、`docs/project-settings.md`、
  `docs/gap-analysis.md`、`ToDo.md`。
- **遗留**：真实 npm registry/git 远端安装未实机；真实账号仅 DeepSeek 已实机通过，其他 provider
  仅逻辑复刻不实测；真实 OAuth/MCP、远端 CI、预编译发布待后续。


## 2026-12-27 阶段收尾

- 工作区文档收口：`docs/packages.md` 清理为「复用原版 pi-agent packages」主线 + 旧
  `pi-package.json` 归档摘要；`docs/gap-analysis.md` 为下一次会话差距/计划入口；
  `ToDo.md` 记录收尾基线与下次继续起点。
- 验证基线沿用本轮最后一次完整检查：构建无告警；`ctest` 12/12；`rpc_test.py` 全绿；
  `compare_rpc.py` 6 records match；`mock_http_test.py` 与 `models_refresh_test.py` 通过；
  `smoke_pi_examples.py --runtime quickjs` 70/70 event_errors=0。

## 2026-12-27 — 真实 packages 验收、扩展 agent_settled 与 compare_rpc 采样修复

- **完成项**：
  - 真实网络 packages 验收（隔离临时 agent dir）：npm registry 安装 `npm:pi-squeeze`、
    `npm:billion-context-pi`、`npm:pi-caveman`，隔离 RPC 加载 3 个真实扩展零 stderr 且命令注册
    正常；`pi-caveman` 1.0.11→1.0.12 更新、remove 通过；GitHub git 源
    `git:github.com/sorinirimies/pi-squeeze` clone/list/update/load/remove 通过。
  - 修复 `src/runtime/src/rpc.cpp` `emitAgentSettled`：同步向扩展派发 `agent_settled` 事件
    （payload `{type, aborted}`），并在 `tests/rpc_test.py::test_pi_ext_quickjs` 增加事件断言。
  - 修复 `scripts/compare_rpc.py`：后台线程读 stdout + 等待 prompt 对应 `agent_settled`，
    真实 HOME 下 `--timeout 25` 输出 `OK: 6 records compared, structures match`。
  - 更新 `docs/gap-analysis.md`、`ToDo.md`、`Done.md`（相关文档同步）。
- **验证**：
  - `cmake --build build -j4`：成功、无告警。
  - `ctest --test-dir build --output-on-failure`：**12/12 通过**（rpc 118.65s）。
  - `python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 25`：
    6 records 结构一致。
- **遗留风险**：
  - 真实 npm/git 远端安装为手动验收，尚未纳入离线自动化回归。
  - 其他 provider 尚无 key，按用户要求只复刻逻辑不实测；DeepSeek 已实机通过。
  - 发布仅保留 CMake；deb/rpm 待上传 GitHub 后用 Debian 12 CI 容器打包。

## 2026-12-27 — 第三方库迁移至 CMake FetchContent

- **完成项**：
  - 新增 `cmake/simdjson.cmake`（simdjson v5.5.0，SHA256 锁定）、`cmake/asio.cmake`
    （asio-1-39-0）、`cmake/ftxui.cmake`（FTXUI v7.0.3）；`CMakeLists.txt` 改用脚本引入，
    移除 `third_party/{simdjson,asio,ftxui}`（约 39MB）。
  - 保留 FTXUI 本地补丁：5 个修改文件放入 `cmake/patches/ftxui/` overlay，配置时复制覆盖
    拉取源码（含 Kitty/iTerm2 raw escape slots、bracketed paste、Enter/Ctrl+J/Shift+Enter）。
  - FetchContent 兼容旧 CMake：`DOWNLOAD_EXTRACT_TIMESTAMP` 仅 CMake >= 3.24 传入，
    `CMP0169` 以 `cmake_policy(PUSH)` + OLD 包裹旧式 `FetchContent_Populate`，仍保持
    `cmake_minimum_required(VERSION 3.15)` 与 C++17。
  - 文档更新：`docs/install.md`、`docs/ci.md`、`docs/tui.md`、`GAPS.md`（首次配置需访问
    `codeload.github.com`；缓存复用可用 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`）。
- **验证**：
  - 删除 `third_party/{simdjson,asio,ftxui}` 后全新 `cmake -S . -B build-fetch` + 构建成功，
    0 warning；`ctest` **12/12 通过**（含 TUI rpc 用例）；现有 `build/` 重配重建后
    `ctest` 再次 **12/12 通过**。
  - 已验证 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` 复用 `build/_deps` 离线配置成功。

## 2026-12-27 — quickjs 迁移至 CMake FetchContent（上游原版）

- **完成项**：
  - 新增 `cmake/quickjs.cmake`：通过 FetchContent 从 `codeload.github.com` 拉取上游
    quickjs-ng `v0.16.2` tarball（URL + SHA256 锁定），沿用 CMake 3.15 兼容写法
    （`DOWNLOAD_EXTRACT_TIMESTAMP` 条件传入、`CMP0169` 兼容策略）；`CMakeLists.txt` 改为
    `include(cmake/quickjs.cmake)`，删除 `third_party/quickjs`（约 5MB，`third_party/`
    总量降至约 2.3MB）。
  - 移除 pi-rust 本地 QuickJS 补丁依赖：`src/runtime/src/js/js_module.cpp` 中 ESM `require()`
    不再调用非上游的 `JS_RequireModule`，改为 `compileEsmModule` + `JS_ResolveModule` +
    `JS_EvalFunction` 同步链接/求值并读取 `JS_GetModuleNamespace`（含顶层 await 报错）；
    `importModule` 改为驱动 `runPendingJobs()` 排空微任务，避免上游 `JS_LoadModule` 依赖
    promise job 时 `runUntilIdle` 误跑 worker_threads interval 造成卡死。
  - 文档同步：`docs/install.md`、`docs/ci.md`、`docs/pi-extensions.md`、
    `docs/plan-quickjs-extensions.md`、`GAPS.md`、`resources/pi_ext_js/LICENSES.md`、`ToDo.md`。
- **验证**：
  - 删除 `third_party/quickjs` 后现有 `build/` 重新配置并构建成功，0 warning。
  - `ctest --test-dir build --output-on-failure`：**12/12 通过**（rpc 109.53s）。
  - `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` 复用 `_deps` 缓存离线配置通过。

## 2026-12-27 — CI 收敛为 Linux/Windows 双端并端到端全绿

- **完成项**：
  - 修复 Debian 12 libcurl 7.88 无 WebSocket 支持：`src/ai/src/websocket.cpp` 新增
    `pi::ai::webSocketSupported()`（检查 `curl_version_info` 的 `ws` 协议），连接失败时
    Codex 适配器自动回退 SSE；`tests/test_ai_client.cpp` 增加无 WS 环境下的 SSE fallback 断言，
    `tests/mock_http_test.py` 支持 `/codex-ws/v1/codex/responses` SSE 路由。
  - 修复 Windows MSVC 链接：`src/runtime/src/pi_ext/pi_ext_host.cpp` 用
    `GetEnvironmentStringsA`/`FreeEnvironmentStringsA` 替代 `_environ`（`__p__environ` 未解析）；
    `tests/test_pi_ext_host.cpp` 按平台生成期望值；
    `tests/test_session.cpp` 规范化 Windows 路径分隔符；`tests/test_ai_client.cpp` 登录缓存测试
    同步设置 `USERPROFILE`。
  - 修复 macOS CI 问题（平台字符串、Homebrew 图像库/zstd 路径、libcurl 依赖）后，
    按用户 m02758 要求从 `.github/workflows/ci.yml` 移除 macOS job，CI 聚焦 Linux/Windows 双端
    （Debian 12 打包 job 保留）；同步 `docs/ci.md`、`docs/install.md`、`GAPS.md`、`ToDo.md`。
  - 增强 CI 失败注解：构建失败时从 configure/build/test/package 日志提取断言与报错写入
    check-run annotations，并上传日志 artifacts。
- **验证**：
  - GitHub Actions run `52071170876`（commit `5164434`）：Linux full ctest success；
    package-debian12（ctest + DEB/RPM + 安装/元数据检查）success；Windows portable ctest +
    CLI smoke success；release（非 tag）skipped；macOS 已取消/移除。
  - 本地 `ctest -R 'ai_mock_sse|pi_ext'`、session/ai 相关定向测试通过；YAML 解析通过。

## 2026-12-27 — GitHub Actions 跨平台修复、Debian 12 deb/rpm 打包与发布流水线

- **完成项**：
  - 修复 `src/runtime/src/pi_ext/pi_ext_host.cpp` macOS 编译问题（补 `<vector>`、拆分
    Linux/Darwin 内存统计分支、修 `host_statistics64` 返回值比较、避免 `clearenv`）；
    `.github/workflows/ci.yml` Windows job 去掉硬编码 Visual Studio 2022 生成器，改用
    CMake 默认生成器 + `-A x64`（commit `cccff44`）。
  - `CMakeLists.txt` 接入 CPack DEB/RPM/TGZ 与 `PI_CPP_PACKAGE_VERSION`（默认 `0.1.0`），
    安装 `share/doc/pi-cpp/licenses/` 下唯一命名的全部第三方许可文件。
  - `.github/workflows/ci.yml` 增加 FetchContent 缓存、测试日志 artifact、`package-debian12`
    job（完整 ctest + deb/rpm 打包 + DEB 安装冒烟 + RPM 元数据检查）以及 tag `vX.Y.Z`
    触发的 `release` job（`gh release` 发布到 GitHub Release）。
  - 新增 `.github/workflows/real-provider.yml` 手动真实厂商 E2E workflow（`workflow_dispatch`）。
  - 文档更新：`docs/ci.md`、`docs/install.md`、`ToDo.md`。
- **验证**：
  - 本地重新配置构建 0 warning；`cpack -G DEB` 生成 `pi-cpp_0.1.0_amd64.deb`（约 23MB），
    `dpkg-deb -c` 确认 16 个第三方许可文件无覆盖；两份 workflow YAML 解析通过。
  - GitHub Actions 远端运行结果见仓库 Actions（修复 run `cccff44` 与后续打包 run）。
- **遗留风险**：
  - RPM 在 Debian 12 容器生成，其他 RPM 发行版的 glibc/依赖兼容性需实机确认；

## 2026-12-27 — 扩展 SDK：CLI flags、shortcuts TUI、activeTools、tree label

- **完成项**：
  - `src/runtime/src/config.hpp/.cpp`：`CliOptions.extensionFlags` 记录未知扩展参数，支持
    `--name=value`、`--name value`、裸 `--name`，不再把 flag 值误当 prompt；
    `PiExtHost::applyFlagValues` 在扩展加载后按注册表校验/覆盖默认值，reload 保留。
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`：`ctx.setLabel`/`pi.setLabel` 接入
    `session.setLabel`；新增 `__pi_call_shortcut` 调用注册的 shortcut handler。
  - `src/runtime/src/rpc.cpp`：`toolCatalog_` + `applyActiveToolNames` 真实同步 Agent 工具；
    snapshot 增加 `activeToolNames`/`allTools`；`tools.listActive`/`listAll`/`setActive` 生效；
    新增 `session.setLabel`、`get_shortcuts`、`invoke_shortcut`、`set_label` 桥接/RPC。
  - `src/runtime/src/tui.cpp`：拉取并匹配扩展快捷键；tree 选择器 `r` 进入 label 编辑、Enter
    提交、Esc 取消，成功后刷新 tree。
  - 测试新增 `test_pi_ext_flags_shortcuts_active_labels`（rpc_test.py）。
- **验证**：
  - `cmake --build build -j2` 成功；`ctest --test-dir build --output-on-failure` 12/12 通过
    （rpc 119.22s，总 123.71s）。
- **遗留风险**：
  - 扩展快捷键目前 TUI 只处理 `ctrl+<letter>` 与 Enter/Tab/Escape/Backspace 等可映射按键；
    `user_bash` custom operations、extension storage/packages API 仍待后续。
  - 真实厂商 E2E 需要用户在仓库 Secrets 中配置对应 API key 后才能手动运行，未配置厂商自动 skip。

## 2026-12-27 — 扩展 SDK：user_bash custom operations

- **完成项**：
  - `src/tools/include/pi/tools/tools.hpp` / `src/tools/src/bash_command.cpp`：抽出
    `finalizeBashCommandResult`，复用 tail truncation 与 full-output 临时文件逻辑。
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`：bootstrap `user_bash` 结果校验对齐上游
    `{operations}|{result}` 互斥与字段校验；`operations` 存入 JS Map 并返回句柄；新增
    `__pi_run_user_bash_operations` 执行 `operations.exec`，支持 `onData` 流式转发、25ms
    轮询取消并通过 `AbortSignal` 通知扩展；局部 ExtensionRunner 同步校验。
  - `src/runtime/src/pi_ext/pi_ext_host.cpp/.hpp`：新增严格 `runUserBashHook`（不吞异常，fail-closed）与
    `executeUserBashOperations`（execId 状态、`bash.onData`/`bash.isCancelled` 内部宿主操作）。
  - `src/runtime/src/pi_ext/node_backend.cpp/.hpp`：新增 `callGlobalStrict`/`dispatchHookStrict`，
    Node 后端同样传播扩展错误与无效结果。
  - `src/runtime/src/rpc.cpp`：`handleBash` 支持 `operationsHandle` 执行、流式 update、取消、
    CR 清理、最终 truncation/full-output 落盘，保留 `{result}` 替换与旧版不支持报错；
    扩展 handler/exec 异常或无效结果返回 RPC error，不回落本机 bash。
  - `tests/rpc_test.py`：扩展 p03 用例覆盖 custom operations 流式输出/exitCode、abort 取消、
    handler 抛错 fail-closed、exec 抛错 fail-closed、无效结果 fail-closed。
  - 文档同步：`GAPS.md`、`docs/gap-analysis.md`、`docs/pi-extensions.md`、`ToDo.md`。
- **验证**：
  - `cmake --build build -j2` 成功。
  - 定向 `test_p0_extension_semantics` 通过。
- **遗留风险**：
  - `operations.exec` 的 `timeout`/`env` 选项尚未透传（当前传 `onData` 与 `signal`）；
    大输出截断复用 `finalizeBashCommandResult`；extension storage/packages API 仍待后续。

## 2026-12-27 — 扩展 SDK：缺失 helpers 与 appendUsage

- **完成项**：
  - `src/session/include/pi/session/session.hpp` / `src/session/src/session.cpp`：新增
    `SessionStore::appendUsage(kind, provider, model, usage, note)`，写入顶层 `usage` entry。
  - `src/runtime/src/rpc.cpp` / `pi_ext_host.cpp`：新增 `session.appendUsage` 宿主桥并加入扩展
    host 转发列表；`get_session_stats` 现有逻辑自动统计该 entry。
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`：补充导出
    `CURRENT_SESSION_VERSION`、`VIRTUAL_MODEL_STATE_ENTRY`、`migrateSessionEntries`、
    `getLatestCompactionEntry`、`buildContextEntries`、`createSyntheticSourceInfo`、
    `readStoredCredential`、`hasTrustRequiringProjectResources`、`createLocalBashOperations`；
    direct ExtensionAPI/local AgentSession 增加 `appendUsage`，SessionManager 增加 appendUsage。
  - 测试：`tests/test_pi_ext_host.cpp` 扩展 shim 行为覆盖上述 helpers；
    `tests/rpc_test.py::test_pi_ext_flags_shortcuts_active_labels` 覆盖 `pi.appendUsage` 持久化统计。
  - 文档同步：`GAPS.md`、`docs/gap-analysis.md`、`docs/pi-extensions.md`、`ToDo.md`。
- **验证**：
  - `cmake --build build -j2` 成功；`ctest --test-dir build -R '^pi_ext$' --output-on-failure` 通过。
  - 定向 `test_pi_ext_flags_shortcuts_active_labels` 通过。
  - `ctest --test-dir build --output-on-failure`：**12/12 通过**（rpc 119.16s，总 123.66s）；
    `git diff --check` 通过。
- **遗留风险**：
  - `createLocalBashOperations` 为简化实现（不包含上游 killProcessTree/shell 配置缓存细节）；
    extension storage/packages API、完整 `createMcpExtension` 管理器与 codemode 仍待后续。

## 2026-12-27 — 扩展 SDK 余项：packages/storage、MCP 资源管理器、pi-durable、codemode

- **extension storage/packages API**：`SettingsManager` 增加 packages 读写与项目 trust gating；
  `DefaultPackageManager` 支持 `resolve(onMissing)`、本地/已安装包解析、缺失包 skip/error 回调、
  `checkForAvailableUpdates` 更新检查；settings 中 packages 配置保持持久化。
- **pi-durable 真实持久化**：新增 `createFileStorage`/`durableStorageAdapter`，实现
  `configure`/`Harness`/`createRegistry`/`registryReader`/`ConversationTranscript` 分页/
  `deliverSignal`/`readSignal` 等文件持久化与任务原语，替代加载级抛错占位；
  `storage/sqlite` 子路径仍为占位。
- **MCP 资源工具/完整管理器**：bootstrap `createMcpExtension` 接入 `list_mcp_resources`/
  `list_mcp_resource_templates`/`read_mcp_resource` 三个资源工具；实现 `/mcp` 查看状态、
  reconnect、enable/disable、exposure 切换与配置回写，并补齐宿主 `mcp.manager`/
  `mcp.reconnect`/`mcp.resources.list`/`mcp.resources.read`/`mcp.update` 桥接。
- **codemode 扩展执行**：`createCodemodeExtension` 不再抛不支持，改为在扩展 JS 域执行脚本，
  注入 `tools`/`text`/`image`/`exit`/`console`/`store`/`load`/`api`/`searchTools`/
  `describeTool`/`describeNamespace`/`models`；嵌套工具调用经 `ctx.executeTool` 并透传宿主桥。
- **测试/验证**：`tests/test_pi_ext_host.cpp` 新增 durable/packages/MCP/codemode 夹具与 14 项断言；
  `cmake --build build -j2` 成功、`./build/pi-cpp-test-pi-ext` 通过、`ctest` 12/12 全通过。

## 2026-12-28 — 扩展 SDK/宿主层补齐：SQLite、工具元数据/pipeline、codemode 隔离 worker

- **SQLite 存储**：新增 `cmake/sqlite.cmake` 拉取固定版本 SQLite 3.50.4 amalgamation（SHA256 锁定），
  构建内部静态库 `pi_sqlite3`（`SQLITE_THREADSAFE=1`、`SQLITE_OMIT_LOAD_EXTENSION=1`、
  `SQLITE_DQS=0`、`SQLITE_DEFAULT_FOREIGN_KEYS=1`），新增 `resources/sqlite3-NOTICE.txt`。
  新增 `src/runtime/src/pi_ext/pi_ext_sqlite.{hpp,cpp}`：`SqliteBridge` 提供
  `sqlite.open/close/exec/run/query`（参数绑定、BLOB、事务、changes/lastInsertRowid、句柄校验、
  mutex 串行化）；宿主 `Core` 持有一个桥实例并处理所有 `sqlite.*` host op。
- **pi-durable / node:sqlite**：bootstrap 实现 `node:sqlite`（`DatabaseSync`/`StatementSync`，
  `run/get/all/iterate/exec/close`）并经宿主 SQLite 静态库桥接；`@earendil-works/pi-durable/storage/sqlite`
  实现 schema v3 迁移（durable_schema/metadata/ids/conversations/entries/kv/tasks/submissions/
  record_ids/documents/document_revisions）、`SqliteStorage`（KV/metadata/document/revision/close 与
  durableStorageAdapter load/save）；`storage/sqlite/node` 提供 `openNodeSqliteStorage`；另补
  `storage/memory`、`storage/jsonl`、`storage/jsonl/node` 及 `@mariozechner/*` 别名。
  Node 后端 resolve hook 对 `node:sqlite`/`sqlite` 强制走虚拟 shim，保证两种运行时语义一致。
- **工具元数据与 executeTool 管线**：`Tool` 基类/`ToolRecord`/`ExtTool`/bootstrap direct+local API
  透传 `promptSnippet`/`promptGuidelines`/`outputSchema`/`namespace`/`exposure`/`defaultActive`/
  `reachesTools`，RPC `buildPiExtSnapshot` 输出到 allTools/tools；`tools.execute` 改为先执行
  JSON schema 参数校验（含 required/type/anyOf 等），依次调用 `beforeToolCall`（block/args 覆盖）与
  `afterToolCall`（content/details/isError/terminate 覆盖），保留旧有错误结果结构；嵌套扩展工具
  仍在 Node 后端返回明确错误以防同步桥死锁。
- **codemode 隔离执行**：新增 `src/runtime/src/pi_ext/pi_ext_codemode_worker.{hpp,cpp}`（嵌入
  `__pi_run_codemode_job`），`createCodemodeExtension` 在宿主环境委托 `piHost.call` 的
  `codemode.start/poll/dispose`；`PiExtHost` 为每次执行创建独立 `JsLoop`/`JsRuntime` worker 线程，
  设置 `JsRuntime::setMemoryLimit`（`memoryLimitMb`，默认 256，16..2048）与硬超时
  （`timeoutMs`，默认 30000，100..600000，轮询超时 `requestInterrupt`）；worker 通过
  `codemode.tool` 桥调用主扩展环 `tools.execute`，保留 `tools/text/image/exit/console/store/load/api/
  searchTools/describeTool/describeNamespace/models` 注入；非宿主环境保留原扩展 JS 域 fallback。
- **测试/验证**：`tests/test_pi_ext_host.cpp` 增加 SQLite、memory/jsonl、prefix 校验、损坏检测等
  断言（p0_extra 30 项）；`tests/rpc_test.py::test_pi_ext_advanced` 增加工具元数据字段、
  `tools.execute` 校验/阻断/参数改写/after 覆盖断言，以及 codemode worker 工具桥、硬超时、
  内存限制断言；`ctest --test-dir build --output-on-failure` 12/12 通过（rpc ~118.9s）。
- **遗留限制**：`pi-durable` 上游完整 Storage/IndexedDB/store/复杂调度仍为简化实现；
  Node 后端嵌套扩展工具 `ctx.executeTool` 仍返回明确错误；MCPApps UI/MCP codemode exposure 保持明确不做。

## 2026-12-28 — pi-durable 完整 Storage/IndexedDB/store 与复杂任务调度

- **完整 Storage 核心**：新增内部虚拟模块 `@earendil-works/pi-durable/internal/core`，统一实现
  `Storage` 记录接口：`mintId`/`commit`（原子 batch、refused 校验）、conversations/entries
  （fork cutoff/head marker）、tasks/submissions、documents（create/copy/change/retire、
  base+delta revision、materialize、at/current 查询、scan 与 cursor 分页）、`publishing`/`close`；
  memory/jsonl/sqlite 均绑定该核心，并新增通用 KV `read/write` 回退适配。
- **IndexedDB / Store 适配**：新增 `@earendil-works/pi-durable/storage/indexeddb`
  （`IndexedDbStorage.open/delete`、version 1 对象仓库与索引定义、真实 indexedDB 与内存 fallback）
  及 `@earendil-works/pi-durable/storage/store`（`StoreStorage.open(store, owner)`、owner 命名空间
  key、store get/put/read/write/set 适配与 fallback），并注册 `@mariozechner/*` 别名。
- **任务调度与信号**：`defineTask` 校验并返回 definition 包装；`createRegistry` 支持
  install/uninstall/register/snapshot/subscribe；新增 `defineSignal`/`SubmissionSettled` 与
  规范化 `deliverSignal`/`readSignal`；`Harness` 支持 `createTask/startTask/submitTask/runTask`、
  phases/checkpoint 驱动、memo/readSignal、sleepUntil/sleeping、waiting + join policy
  （allSettled/any/failFast）、abort/abortTask、重试/重启、任务图观察、waitForTask/waitForIdle、
  resume/root/conversation/createConversation 与 close 清理。
- **测试**：`tests/test_pi_ext_host.cpp` `p0_extra` 扩至 40 项，覆盖 IndexedDB/Store 持久化、
  完整 Storage commit/entry/document/refused、quick task、信号唤醒、abort、waiting 依赖及
  任务图/registry/defineSignal/SubmissionSettled；`./build/pi-cpp-test-pi-ext` 通过。

## 2026-12-29 — Node 后端嵌套 ctx.executeTool 异步桥

- **worker 异步宿主协议**：`node_backend.cpp` 的 worker 增加 `piHost.callAsync`，通过
  `hostCallAsync`/`hostResultAsync` 帧和 `asyncHostPending` Promise 表与主进程交互；主脚本转发两类帧，
  C++ reader 在线程池中执行宿主回调后回写 `hostResultAsync`，不再阻塞 worker 的唯一事件循环。
- **extension API 接入**：bootstrap 各模块提供 `callHostAsync`（有 `piHost.callAsync` 时优先异步，否则
  回退同步 Promise）；`ctx.executeTool`、tool context 与 wrapper `toolCtx.executeTool` 均改走异步桥；
  `rpc.cpp` 移除 Node 后端嵌套扩展工具拒绝分支，`tools.execute` 可正常回调 Node 扩展工具。
- **测试/验证**：`tests/rpc_test.py::test_pi_ext_m2c` 新增 `/m2cnested` 命令，断言
  `ctx.executeTool("m2c_tool", {x:"nested"})` 在 QuickJS、Node、auto 与默认 runtime 配置下均返回
  `ok:nested` 并持久化条目；定向测试通过，随后全量 ctest 12/12 通过。

## 2026-12-29 — 复杂 package 依赖解析增强（DefaultPackageManager）

- **scope / 来源语义**：支持 `temporary`（`resolveExtensionSources(..., {temporary:true})`，固定缓存目录）、
  `builtin:<name>` 资源、离线模式（`PI_OFFLINE` 跳过安装/更新，保留已安装资源）、项目 `autoload:false`
  向用户级同 identity 包回退基础资源、本地文件/dir 路径与相对 settings 解析。
- **npm 更新**：版本比较、范围匹配（caret/tilde/>=/pinned）、latest 检查；按 user/project 分组批量
  安装（单次 npm install）、stale registry 提示、progress 事件；pinned 包跳过更新。
- **git 更新与依赖修复**：fresh clone/checkout + 依赖安装、已有仓库 fetch/ref/upstream 更新、
  缺失依赖检测与 marker 清理/修复、离线跳过、临时 git 刷新。
- **错误/兼容**：`update(source)` identity 匹配与 `Did you mean ...?` 建议、缺失包 install 失败收集到
  `installFailures`、`onMissing` skip/error/install 保留；`resolve`/`checkForAvailableUpdates`
  跳过 autoload delta 与离线未安装项。
- **测试**：`tests/test_pi_ext_host.cpp` `p0_extra` 从 45 扩至 52 项，新增 builtin、temporary、
  autoload delta、offline、update no-match 建议、npm 批量更新（单次 install + 1.0.0→2.0.0 事件）、
  git 缺失依赖检测断言；`./build/pi-cpp-test-pi-ext` 通过。

## 2026-12-30 — runToolCall / pi-durable 调度器 / package 锁定边缘收尾

- **runToolCall 边缘**：新增 tests/test_pi_ext_host.cpp `run_tool_call_edges` 用例，覆盖 pre-abort（不触发
  before hook）、before/after hook 抛错、onUpdate Promise 拒绝、prepareArguments 改写参数、
  missingToolError 抛错透传；`p2` 断言全通过。
- **pi-durable 调度器与存储边缘**：严格区分 `terminal` 与 `completing`，父任务级联 finalize；
  `resume()` 强制重启上限并产出 `faulted`（abort handler 重启上限）；abort 缺失定义区分
  `abandonOnRestart` 与 `orphaned/missing_task`；`abortTask` 级联中止 owned 子任务；
  `_sleepReady` 对过期 sleep 写入 signal `expired` memo；`readSignal` 校验版本/迁移并要求抛错；
  `Harness.report()` 记录报告并支持回调；新增文档 delta/rollback/refused 与调度器边界断言，
  `p0_extra` 扩至 65 项。
- **package manager 边缘**：新增 pinned npm 包更新跳过与临时 git 刷新相关断言；
  `./build/pi-cpp-test-pi-ext` 通过。
- **验证**：`cmake --build build -j2`、`./build/pi-cpp-test-pi-ext`、`ctest --test-dir build --output-on-failure`
  （12/12）执行；test_pi_ext_host 继续通过。

## 2026-12-30 — 第2部分 Provider / 工具 / 协议边缘补齐

- **JSON Schema 边缘**：`tool_schema.hpp/cpp` 增加 `externalSchemas` 预加载映射，支持外部 URI/#fragment `$ref` 解析、`unevaluatedProperties`/`unevaluatedItems`（含 `prefixItems` 评估）并在 `constrained_sampling.cpp` 同步不支持键列表；`tests/test_core.cpp` 增加外部引用与 unevaluated* 断言。
- **模型能力扩展入口**：`config.cpp` 快照补充 `type` 与 `allModels`；`rpc.cpp` 增加 `models.classify`/`models.generateImages` 桥接；扩展 `modelRegistry` 与 codemode worker 提供 `getModelsOfType`/`getAvailableOfType`/`getModelOfType`/`classify`/`generateImages`；`tests/rpc_test.py::test_media_rpc_and_tools` 新增扩展 `mediaext` 断言。
- **OpenAI Completions compat**：补齐 `supportsFinishReason`（缺 finish_reason 时按 stop/toolUse 回落）、`requiresToolResultName`、`requiresToolsWithToolHistory`（无工具时保留 `tools: []`）、`zaiToolStream`、`vllmPriority`、`requiresThinkingAsText`、`requiresAssistantAfterToolResult`、`requiresNonNullAssistantContent`、`supportsMidConvoSystemMessages`（合并到首条 system）；`tests/test_ai_client.cpp` 增加重放/系统消息/finish 容错断言。
- **工具 details 审计**：逐字段核对 read/edit/bash/grep/find/ls details，与上游一致；read 的 `imageUnsupportedByModel` 因工具执行无当前模型上下文暂未支持。
- **验证**：`cmake --build build -j2`；定向测试 `ai_mock_sse`/`core`/`pi_ext` 3/3 通过；`ctest --test-dir build --output-on-failure` 全量 12/12 通过（rpc 122.99s）。

## 2026-12-30 — 核心 codemode 工具与 MCP codemode exposure

- **核心 codemode 工具**：`rpc.cpp` 内置 `CoreCodemodeTool`（默认不激活，可由 `--tools`/settings 选择或
  MCP codemode exposure 自动激活）；通过 `PiExtHost` 启动独立 worker 线程/QuickJS 运行时执行脚本，
  支持 toolCalls 记录、store 持久化到 session custom entry、超时/内存上限、工具/模型/搜索 API 注入、
  失败/日志/耗时输出与图片结果；`composeSystemSections` 增加 `<codemode>` 与 `<mcp_servers>` 提示词段；
  `config` 增加 `codemode.mode`/`inlineBudget`/`timeoutMs`/`memoryLimitMb` 设置与快照。
- **MCP codemode exposure**：MCP server 默认 exposure 从 `direct` 改为 `codemode`，存在 codemode
  暴露工具时自动激活核心 `codemode` 工具；`tool_search` 仅用于 `deferred` 暴露；`mcp` CLI/配置/文档同步。
- **测试**：`tests/rpc_test.py` 新增 `test_core_codemode_and_mcp_exposure`，覆盖核心 codemode 工具调用、
  MCP 工具不直接暴露且自动激活 codemode、`<codemode>`/`<mcp_servers>` 提示词、store 跨轮持久化；旧 MCP
  用例显式设置 `exposure: direct` 保持兼容。

## 2026-12-31 — 扩展 SDK 简单余项、设置/重载/会话 cwd 与 JSON Schema 动态引用

- **工具执行上下文**：`ToolExecutionContext` 增加 cwd/model；read 输出 `imageUnsupportedByModel`，修正 read
  图片成功/失败 structuredContent；read/write/edit/bash/grep/find/ls 按 context cwd 执行；write/edit/bash/ls
  补 promptSnippet/指南，search 修复自身 cwd shadow；Agent 传递当前模型/会话 cwd，RPC 宿主工具桥透传 cwd/model。
- **设置与重载**：Settings 新增 `themes`/排除、`keybindings.json` 加载与诊断、`builtin:` 扩展开关；
  `/settings` 输出 themes/keybindings/builtinExtensions 与诊断；`/reload` 同步 packages、builtin toggles、
  themes、keybindings 与工具/源码资源；切换会话后内建工具使用会话 cwd。
- **SDK shim**：补齐 pi-ai models/providers/*/utils 子路径、pi-durable 全子路径、pi-codemode、pi-mcp、
  `isModelType` 及 `@mariozechner/*` 别名映射，p0_extra 扩至 79 项。
- **OpenAI Completions compat**：`supportsMidConvoToolAdditions` 显式边界：接受 compat 字段但不生成 transcript
  内嵌 tools，顶层 tools 列表保持权威；新增 test_ai_client 断言。
- **JSON Schema**：支持 `$dynamicRef`/`$dynamicAnchor`、动态作用域栈、外部动态锚点与 `$ref` 兄弟
  `unevaluatedProperties`/`unevaluatedItems` 评估传播；`constrained_sampling` 严格模式将动态引用列为不支持键；
  `tests/test_core.cpp` 增加动态锚点/动态引用/外部动态锚点及 strict tree 用例。
- **测试**：新增 `tests/rpc_test.py::test_settings_themes_keybindings_builtins_and_session_cwd` 与 MockServer
  `CFG_TOOL_PROBE`/`CWD_TOOL_PROBE` 分支；`tests/test_tools.cpp::testToolExecutionContext` 覆盖 cwd、模型能力与
  read structuredContent；`cmake --build build -j2`、`ctest --test-dir build --output-on-failure` 12/12 通过
  （rpc 126.65s），`git diff --check` 通过。

## 2026-12-31 — RPC SDK 兼容、全量 RPC conformance fixtures 与扩展 UI 细节

- **RpcClient / rpc-entry**：`src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp` 新增 `RpcClient` 虚拟模块与
  `@earendil-works/pi-coding-agent/rpc-entry`（含 `@mariozechner/*` 别名），实现全部核心命令方法、事件监听、
  请求超时、进程退出/错误诊断、`promptAndWait`/`waitForIdle`/`collectEvents`，以及 LF 分帧、CRLF 清理、
  UTF-8 分片与 U+2028 安全的 JSONL 行读取（`RPC_ENTRY = true`）。
- **扩展 UI 细节**：修复 `select/confirm/input` 的 pre-aborted signal 短路、`input` timeout 透传，
  默认 `notify` 省略 `notifyType`、`setStatus/setWidget` 清除字段省略、`pasteToEditor` 委托
  `set_editor_text`、`getEditorComponent` 返回 undefined、`setTheme` 返回失败对象；TUI 保留原有扩展 UI 事件。
- **Conformance fixtures**：新增 `scripts/rpc_conformance.py`（录制/回放/归一化、`--filter`、33 命令覆盖检查）与
  `tests/fixtures/rpc/{01_state_models,02_prompt_queue_io,03_extension_ui}.json` 及扩展夹具
  `rpc_client_fixture.js`/`rpc_ui_fixture.js`；CMake 新增 `rpc_conformance` 测试；新增
  `tests/rpc_test.py::test_rpc_client_compat` 与 `test_extension_ui_details`。
- **文档**：`GAPS.md`、`ToDo.md`、`docs/gap-analysis.md` 更新；新增 `docs/rpc-conformance.md`。
- **验证**：`cmake --build build -j2 --target pi-cpp` 成功；`ctest --test-dir build --output-on-failure`
  13/13 通过（rpc 113.84s，rpc_conformance 1.55s）；已还原 tracked pyc。

## 2026-12-31 — 设置兼容、RPC conformance 扩面、Schema resolver、provider 边缘、pi-durable 适配与 SDK 快速补齐

- **设置兼容**：`config.cpp` 补齐 `bash.path` 旧键映射；`settingsSummary` / `update_settings` 覆盖
  codemode timeout/memory、compaction/branchSummary、retry、images/terminal、shell、http/websocket、themes 与
  keybindings；TUI `/settings` 菜单与 patch 分支同步扩展；新增
  `tests/rpc_test.py::test_settings_extended_update_and_bash_path`。
- **RPC conformance**：`scripts/rpc_conformance.py` 支持 `ui_responses` 取消映射、prompt error 立即 settle 与
  过滤前全量覆盖率检查；新增 `04_errors_and_edges.json`、`05_extension_ui_cancel_and_full.json` 与
  `rpc_ui_full_fixture.js`，5 组 fixtures 覆盖全部 33 命令、错误路径与扩展 UI 取消/全量。
- **JSON Schema**：`tool_schema.hpp/cpp` 增加 `ExternalSchemaResolver` 外部文档回调与缓存、外部 `$ref` 解析；
  `tests/test_core.cpp` 增加按需抓取共享缓存与外部引用验证；`constrained_sampling` 将 `$dynamicRef`/
  `$dynamicAnchor` 列入不支持键。
- **Provider 错误/重试与摘要边缘**：`tests/mock_http_test.py` 增加 HTTP-date `Retry-After`、
  `x-should-retry: true`、409 重试端点；`tests/test_ai_client.cpp` 增加 Azure/Google 错误分类、HTTP-date、
  `x-should-retry` 与状态码边界断言；修正文档中 branchSummary 模型覆盖与 `cacheRetention=none` 的过时描述
  （摘要复用当前模型与 compaction overrides，且已禁用缓存）。
- **文档/CI 清理**：同步 `GAPS.md`、`ToDo.md`、`docs/gap-analysis.md`、`docs/ci.md`、`docs/tui.md`、
  `docs/project-settings.md`、`docs/rpc-conformance.md` 与 `docs/pi-extensions.md`；ci 测试计数更新为 13 项并
  覆盖 `rpc_conformance`。
- **pi-durable 简单子路径与适配层**：`pi_ext_virtual_modules.cpp` 补齐 `env`/`env/node`（`NodeExecutionEnv`）、
  `images/fit`（`fitImage`/`fitImages` 与 note/diagnostics）、`storage/sqlite/cloudflare`（
  `DurableObjectSqliteDatabase`/`openDurableObjectSqliteStorage`，含同步 SqliteStorage 适配）、`testing`
  （`createExpectAssertions`/`commitWrites`/conformance 基础注册）；`tests/test_pi_ext_host.cpp` p0_extra 扩至
  85 项并全部通过。
- **SDK 近似项快速补齐**：`AgentSession` 补齐 `bindExtensions` 状态/绑定对象、`reload`（`session_shutdown`/
  `session_start`、settings/resource reload、事件处理重挂载）与系统提示重建；新增 `CombinedAutocompleteProvider`、
  `@earendil-works/pi-schema`/`formats`、`@earendil-works/pi-telemetry`/`render`、
  `@earendil-works/pi-mcp/config-schema`/`oauth`/`testing` 与 `LATEST_PROTOCOL_VERSION`；p0_extra 扩至 90 项。
- **验证**：`cmake --build build -j2` 成功；`ctest --test-dir build --output-on-failure` 13/13 通过
  （rpc 127.44s，rpc_conformance 1.97s）；`git diff --check` 通过；已还原 tracked pyc。

## 2026-12-31 — 阶段1-3：SDK 导出补齐、HTTP Schema resolver、keybindings 运行时

- **阶段1 SDK 导出**：`pi_ext_virtual_modules.cpp` 补齐 pi-codemode 全导出、pi-durable
  `MemoryStorage`/`UsageDoc`/`addUsage`/`recordUsage`/`createSession`、pi-ai `EventStream`/`InMemory*Store`/
  `ModelsError`/`providers/*`/`compat`/utils、pi-images wasm 与 `InteractiveMode`/`physicalDependency` 等；
  `tests/test_pi_ext_host.cpp` 新增导出/行为断言（含主题拒绝）。
- **阶段2 HTTP Schema resolver**：新增 `src/ai/include/pi/ai/schema_resolver.hpp` 与 `src/ai/src/schema_resolver.cpp`，
  支持仅 http/https 的远程 schema 抓取（3s 连接/5s 总超时、1MiB 上限、成功/失败缓存、拒绝 file/data/相对路径），
  通过 Agent `externalSchemaResolver` 与 RPC `tools.execute`/`outputSchema` 校验路径接入；`tests/mock_http_test.py`
  与 `tests/test_agent_http.cpp` 增加解析/超时/缓存/上限/错误边界与 provider 重试边缘测试；
  `scripts/rpc_conformance.py` 支持 `delayed`/`await_settle` 并新增 `06_async_queue_cancel_recovery.json`，6 组 fixtures 全覆盖 33 命令。
- **阶段3 keybindings 运行时**：新增 `src/runtime/src/keybindings.{hpp,cpp}`（动作定义、平台默认、legacy 迁移、
  用户覆盖/禁用、冲突检测、resolved 映射），`config.cpp` 归一化 `keybindings.json`，RPC `get_ui_settings`/
  settings 摘要同步 resolved/conflicts；TUI 主输入、选择器/确认/登录/标签编辑、`/settings` 与 `/reload` 热更新
  全部走 keybindings，支持 thinking 显隐、模型前进/后退、tools expand、copy、session new/tree/fork、followUp、
  interrupt/clear/exit 等动作；`handleCycleModel` 支持 backward。
- **主题运行时明确不做**：按用户 m08786 要求，插件对 `noopTheme` 的修改、`ctx.ui.setTheme`、资源 `themePaths`
  直接抛出 `Theme runtime is not supported in pi-cpp`（扩展失败/崩溃）；`getAllThemes()` 返回 `[]`；同步
  `docs/pi-extensions.md`、`docs/rpc-conformance.md` 与相关测试夹具。
- **测试与验证**：新增 `tests/test_keybindings.cpp`（平台默认/迁移/覆盖/禁用/冲突/resolved）；构建无告警，
  `ctest --test-dir build --output-on-failure` 14/14 通过；`git diff --check` 通过；已还原 tracked pyc。

## 2026-12-29 — 批次 A1/A2/E5：嵌套工具调用、AgentOptions 钩子、C++ SDK 文档

- **范围**：由用户确认只做 `A1` → `A2` → `E5` + 文档同步；`X11`/`P1`/`T5` 等留后续批次。
  深度为「C++ 完整嵌套管道 + shim 转发」；`nestedCalls` 写入会话；`parentToolCallId` 全链路透出；
  `A2` 钩子全部可选 + 双 `prepareNextTurn` 变体；`E5` 覆盖全部五层。
- **`A1` 嵌套工具调用**：新增 `src/agent/include/pi/agent/nested_tool_calls.hpp` 与
  `src/agent/src/nested_tool_calls.cpp`（`NestedCallRecorder` / `NestedToolCallRunner` /
  `NestedCallLimits` / `NestedCallSummary`），并在 `CMakeLists.txt` 的 `pi-cpp-agent` 注册。
  子调用走完整工具管道（参数校验 + `beforeToolCall`/`afterToolCall`，钩子上下文带
  `parentToolCallId`），id 为 `<parent>/<n>`，发射带 `parentToolCallId` 的
  `tool_execution_start/update/end`，按上游 `NESTED_CALL_LIMITS`（256 调用 / 8KiB 单调用 /
  32KiB 总量 / 500 错误字符）截断并标记 `complete=false`，子调用 usage 经 `combineUsage()`
  汇总到父 tool result。`ToolResultMessage.nestedCalls` 序列化进 session（读取端向后兼容旧会话）。
  `parentToolCallId` 全链路透出：C++ 事件 → RPC 事件流 → 扩展 `tool_call`/`tool_result`/
  `tool_execution_*` 事件 → TUI 缩进渲染（`  ↳ Tool: … (from <parent>)`）。
  `rpc.cpp` 的 `tools.execute` 宿主桥改为 `agent_->executeNestedToolCall()`（删除原内联管道 124 行），
  并用 `setNestedToolsProvider()` 保留 catalog/deferred 工具可达性；run 结束清理残留 scope。
- **`A2` `AgentOptions` 钩子下沉**：`pi::agent::AgentOptions` 补 `convertToLlm` /
  `transformContext` / `prepareRequest` / `finishTurn` / `prepareNextTurn` /
  `prepareNextTurnWithContext` / `transport` / `identity` / `maxRetryDelayMs`，全部可选
  （缺省走内置 `toChatMessage()`，不破坏现有调用方）；`prepareNextTurnWithContext` 与
  `prepareNextTurn` 同时设置时前者优先；`runLoop()` 按上游语义编排（`prepareNextTurn` 在
  `turn_end` 之后、下一轮 `turn_start` 之前；`prepareRequest` 在每次会话式请求之前含第一次；
  `finishTurn` 在 assistant + 全部 tool-result 发射之后、`turn_end` 之前，`End` 结束 run、
  `Continue` 保证一次后续请求、error/aborted 仍是硬退出但 `finishTurn` 仍被调用）；
  钩子契约「不得抛异常」，实现捕获并回退默认行为；配套 9 个 setter。
- **`E5` C++ SDK 文档**：新增 `docs/sdk.md`，覆盖全部五层（`pi::ai` / `pi::agent` / `pi::tools` /
  `pi::session` / `pi::runtime`）公开头、依赖方向、线程模型、嵌套调用与循环钩子语义、
  ABI/稳定性约定（静态库交付、公开头即契约、异常边界、UTF-8、无遥测）。
- **范围决定（用户确认，已写入 parity-status §4.3/§4.4/§5 与 Goal.md §3）**：
  `T4` 不做 bug 上传服务（只做 consent / transcript / 摘要 / zip 本地导出，缺失时明确离线回退）；
  `X11` 只补 `enum` + 运行时 `namespace`（decorator/JSX 保持显式诊断）；
  部分完成项保持现状并标注（`S7` `anthropicExtraUsage`、`S5` 树选择器搜索/折叠、
  `S12`/`C1`/`C2` 主题与 fullscreen 视觉 no-op）；`E2`/`E6` 无真实凭据只能 `--dry-run`。
- **验证**：`cmake -S . -B build && cmake --build build -j` 无告警；
  `ctest --test-dir build --output-on-failure` **14/14 通过**（309.7s）；
  `tests/test_agent.cpp` 新增 11 个用例
  （`testNestedToolCallsRecordAndUsage`、`testNestedToolCallErrorsAndLimits`、
  `testNestedRecorderLimits`、`testCombineUsage`、`testNestedHooksSeeParentId`、
  `testConvertToLlmAndTransformContext`、`testHooksMustNotThrow`、
  `testPrepareRequestAndFinishTurnEnd`、`testFinishTurnContinueAddsOneRequest`、
  `testPrepareNextTurnVariants`、`testTransportIdentityAndRetryDelay`）；
  `tests/rpc_test.py::test_nested_tool_calls` 端到端通过；
  `python3 scripts/audit_pi_ext_exports.py --stubs` = 250 模块 / 0 missing /
  30 stubs（functions 16, methods 14, hard 21）。
- **测试环境注记**：无 `/dev/pts` 的容器中直接跑 `ctest` 会得 12/14 ——
  `ai_mock_sse` 因 `HTTP_PROXY` 破坏 WebSocket Upgrade 头（`env -u http_proxy...` 后通过）、
  `rpc` 因 `out of pty devices`；`test_run_limits_and_output_schema` 在子进程继承未关闭 stdin 时
  阻塞于 print 模式的 `readAllStdin()`（`ctest ... < /dev/null` 即通过；该行为在 HEAD 已存在，
  非本轮引入）。用 `unshare --user --map-root-user --mount` 挂载 devpts + 禁用代理 +
  `< /dev/null` 可复现 14/14。
- **遗留风险**：
  - JS shim 的 `pi-agent-core` 循环（`Agent` / `runAgentLoop`）是扩展自建 agent 的兼容面，
    仍保留其既有 JS 实现；宿主路径以 C++ 实现为准，两者钩子语义对齐但不是同一份代码。
  - 扩展侧 `ctx.executeTool` 的 `options.signal` / `options.onUpdate` 无法跨越 JSON 桥
    （函数与 AbortSignal 不可序列化）；嵌套调用的部分结果通过 `tool_execution_update` 事件可观测。
  - `AgentOptions.identity` / `maxRetryDelayMs` 在宿主路径上仍由运行时 `piStreamFn` 与
    `config_.transport` 决定，库级选项主要面向直接使用 C++ SDK 的调用方。
  - `E2`/`E6` 真实 provider 与 MCP/OAuth 实机验收仍未完成（用户暂不提供凭据）。
  - 本轮与此前批次 A/B/E7 的改动**均未提交**（用户要求直接改、不提交）。

## 2026-12-29 — 批次 G：`X11` ts-strip enum/namespace 代码生成 + `E1` 基线可复现

- **范围（用户确认）**：批次顺序 `G → H → I → J`；本轮做批次 G。`X11` 只补 `enum` + 运行时 `namespace`
  （decorator/JSX 保持显式诊断后回退 Node，不做）；`E1` 以「(b) 仓库内提交录制基线」为主、
  「(a) 可选刷新脚本」为辅。本轮改动**未提交**。
- **`X11` 完成内容**（`third_party/ts-strip/ts_strip.cpp` / `ts_strip.hpp`）：
  - `parseEnumDecl()`：按 `tsc` 形状生成 `enum` 运行时对象
    （`var E; (function (E) { E[E["A"] = 0] = "A"; })(E || (E = {}));`）。
    支持数值/字符串/混合成员、字符串成员名、`const enum`（保留运行时对象，同 swc/esbuild/Node）；
    初值常量折叠支持数字字面量（含 `0x`/`0b`/`0o`/分隔符）、一元 `-`/`+`/`~`、括号、
    二元 `+ - * / % << >> & | ^`（按优先级）、引用前序成员。
  - `parseNamespaceDecl()`：生成 `namespace` IIFE 包装
    （`var N; (function (N) { … })(N || (N = {}));`），支持嵌套、点号 `namespace A.B.C`、
    `module Foo {}` 旧写法；顶层同名命名空间合并时不重复声明（与 `tsc` 合并语义一致）。
  - `parseNamespaceExport()` / `parseNamespaceVarExport()` / `parseNamespaceFunctionExport()` /
    `parseNamespaceClassExport()`：命名空间内导出成员按 `tsc` 语义上提
    （`export const/let/var x` → `N.x = …`；`export function/class` → 追加 `N.f = f;`；
    `export enum` → `E = N.E || (N.E = {})`）；`export interface` / `export type` 为纯类型，擦除。
  - `rewriteNamespaceReferences()`：命名空间体内对导出变量的引用改写为 `N.<name>`，
    覆盖三元表达式、数组、对象字面量（简写属性 `{ x }` → `{ x: N.x }`）与嵌套函数体内引用；
    类型位置（已擦除区间）、属性访问（`.`/`?.`/`#`）、对象键、类成员名不会被误改写。
  - `checkNamespaceShadows()`：导出变量被内层作用域遮蔽时报 `shadowed` 诊断（避免生成错误代码）。
  - 明确诊断并失败（交由 Node 后端兜底）：命名空间内 `export {}` / `export default`（TS 本身报错）、
    计算成员名的枚举、无法折叠的枚举初值、命名空间内解构导出、`module "name" {}`。
  - 字节长度/换行不变性在需要代码生成的构造上不成立（与既有「参数属性」codegen 一致）；
    纯类型语料的既有严格断言未放宽。
- **`E1` 完成内容**：仓库内提交上游 pi 1.11.0 录制基线 `tests/fixtures/rpc-baseline/default.json`
  （6 条命令 / 6 个 `pi` 形状）；`scripts/compare_rpc.py` 新增 `--baseline` 模式（只跑 pi-cpp
  与基线做结构形状对拍，**离线可复现**）；新增可选刷新脚本 `scripts/install_pi_baseline.sh`
  （`--record` / `--print-path`，默认装到 `tmp/pi-baseline`）；`CMakeLists.txt` 注册
  `rpc_upstream_parity` ctest（本机无 `pi` 亦可跑）。
- **测试**：
  - `tests/test_ts_strip.cpp`：新增 9 个 `enum`/`namespace` 内联用例（含遮蔽诊断）；
    测试程序支持第二个语料目录 `tests/fixtures/ts-strip-codegen/`（10 个夹具），
    对该目录只做 compact 结构差分（不做长度/换行断言）。
  - `tests/fixtures/ts-strip-codegen/`：10 个 `.ts` + `tsc 5.9` 生成的 `.expected.js`
    （`const enum` 夹具用 `--preserveConstEnums` 生成）。
  - `tests/test_js_module.cpp`：把原先依赖「`enum` 必须报错」的断言改为「decorator 必须报错」
    （`enum`/`namespace` 现已支持），并新增 QuickJS 端到端用例——生成的代码在 QuickJS 中实际执行，
    校验运行时值 `N.f() + Color.Green == 6`、`Color.Red === 0`、`N.x === 1`。
  - 另用 Node 22 对 10 个 codegen 夹具做运行时行为对拍（我们的输出 vs `tsc` 输出），10/10 一致。
  - 全量 `ctest` **15/15 通过**（301.3s；`rpc` 263.5s、`rpc_upstream_parity` 20.5s）。
- **测试环境注记**：无 `/dev/pts` 的容器中直接跑 `ctest` 会得 12/15 ——
  `ai_mock_sse` 因 `HTTP_PROXY` 破坏 WebSocket Upgrade 头（`env -u http_proxy...` 后通过）、
  `rpc` 因 `out of pty devices`；`test_run_limits_and_output_schema` 在子进程继承未关闭 stdin 时
  阻塞于 print 模式的 `readAllStdin()`（`ctest ... < /dev/null` 即通过，该行为在 HEAD 已存在，
  非本轮引入）。用 `unshare --user --map-root-user --mount` + `mkdir -p /dev/pts` +
  `mount -t devpts devpts /dev/pts` + 禁用代理 + `< /dev/null` 可复现 15/15。
- **遗留风险**：
  - 命名空间导出变量的**遮蔽**（内层同名参数/局部变量）当前报诊断而非精确处理；
    实测 pi 生态扩展中 `namespace` 用量为 0（80 个 `.ts` 文件），影响面极小。
  - `const enum` 与 `tsc` 不完全一致：`tsc` 内联并擦除，`pi-cpp` 保留运行时对象
    （与 swc/esbuild/Node `stripTypeScriptTypes` 一致，读取语义等价）。
  - `A6` 的「provider composer」在上游并不存在（只有 `core/billing.ts` 的 `(sub)`/`(payg)` 标签与
    radius credit pool），批次 J 按实际范围做，原描述在 parity-status 中更正。
  - 本轮与此前所有批次的改动**均未提交**（用户要求直接改、不提交）。

## 2026-12-29 — 批次 H：`T5` `/scoped-models` 交互子集 + `T2` 图片粘贴 + `T4` `/bug` 流程

- **范围（用户确认）**：批次顺序 `G → H → I → J`；本轮做批次 H。`T4` **不做上传服务**，
  `/bug` 只做 consent 提示、是否带 transcript、可选 LLM 摘要与 **zip 本地导出**。
  本轮改动**未提交**。
- **`T5` `/scoped-models` 交互子集**（`src/runtime/src/tui.cpp`）：
  - 导出集合改为上游的「`null`（全选）/ 有序列表」双态，顺序即 Ctrl+P 轮询顺序；
    配置里的 scope pattern 按 `provider/id`、`provider/*`、带 thinking 后缀（`provider/id:high`）
    解析为模型键，未匹配的 pattern 保留（不静默丢弃）。
  - 搜索过滤：选择器内直接输入，大小写不敏感子序列匹配（命中 `provider/id` 与模型名）；
    Backspace 删除字符、Ctrl+C 先清空搜索再退出；新查询把光标复位到首行。
  - `app.models.enableAll`（Ctrl+A）、`app.models.clearAll`（Ctrl+X）、`app.models.toggleProvider`（Ctrl+P）、
    `app.models.reorderUp`/`reorderDown`（Alt+↑/↓）、`app.models.save`（Ctrl+S）全部接线；
    有搜索时 `enableAll`/`clearAll` 只作用于筛选结果（与上游一致）。
  - 新增 `alt+↑/↓` 键位识别（xterm 的 `ESC [ 1 ; 3 A/B`）。
  - 与上游的差异：上游 Esc 为「取消且不落盘」，pi-cpp 保留既有行为（关闭即写入 `enabledModels`）；
    Ctrl+S 额外提供显式保存并提示 `Model selection saved to settings`。
- **`T2` 剪贴板/终端图片粘贴**：
  - 新增 `src/runtime/src/clipboard.{hpp,cpp}`：按 Wayland（`wl-paste`）→ X11（`xclip`）→
    macOS（`pngpaste`/`pbpaste`）→ Windows/WSL（PowerShell）顺序读取剪贴板的**文件路径 / 图片 / 文本**；
    子进程用 `reproc` + deadline 执行，避免无响应时挂住 TUI。
  - 图片经 `pi::ai` 图像管线（与 `images.fit` 同一套 `probeImageSize` / `detectImageMimeType` /
    `convertImageToPng`）校验与归一化，写入 `pi-clipboard-<ts>.<ext>` 临时文件并把路径插入编辑器。
  - 终端内联图片：支持 iTerm2 的 `OSC 1337 ; File=…` 载荷（base64 → 临时文件 → 插入路径）；
    为此在 pi-cpp 的 ftxui overlay（`cmake/patches/ftxui/.../terminal_input_parser.cpp`）
    补了 **BEL 终止的 OSC** 解析——否则该序列会吞掉后续按键。
- **`T4` `/bug` 流程**：
  - TUI 侧交互流程：consent（免责声明 + 「仅本地导出、不上传」）→ 是否带会话 transcript →
    （不带 transcript 时）是否由当前模型生成摘要 → 交付方式（只保留「导出为 zip」/「取消」，
    并明确提示上游上传服务在 pi-cpp 不可用）。
  - 新增 RPC 命令 `create_bug_report`（`hint` / `includeTranscript` / `includeSummary` / `outputPath`）：
    复用 `callSummarizationModel()` 生成摘要，按当前会话分支序列化 transcript（JSONL）。
  - 新增 `src/runtime/src/zip_writer.{hpp,cpp}`（存储方式 ZIP、无压缩、自带 CRC-32）与
    `buildBugReportArchive()`：zip 内含 `bug-report.json`（脱敏元数据）、可选 `summary.md`、
    可选 `session.jsonl`。
  - `--json` 参数保留旧的单文件（md/json）报告路径，便于脚本化使用。
- **测试**：
  - `tests/rpc_test.py` 新增 3 个 PTY 用例：
    - `test_tui_scoped_models_actions`：搜索过滤 / 全选 / 清空 / 按 provider 切换 / 重排 / 保存落盘，
      断言 `settings.json` 的 `enabledModels == ["alpha/a2","alpha/a1"]`（含顺序）。
    - `test_tui_clipboard_image_paste`：用假 `xclip` 提供剪贴板图片，断言图片被写入临时文件且字节一致；
      另测 OSC 1337 终端图片粘贴。
    - `test_tui_bug_report_flow`：consent → 不带 transcript → 生成摘要 → 导出 zip，
      断言 zip 内含 `bug-report.json` 与 `summary.md`、不含 `session.jsonl`。
  - 全量 `ctest` **15/15 通过**（333.2s）。
- **已知问题（既有、非本轮引入）**：`rpc_conformance` 的 `06_async_queue_cancel_recovery` 夹具存在时序竞争
  （`clear_queue` 与排队中的 `steer` 的先后），在 HEAD（未含本轮改动）上同样约 1/5 概率失败。
- **遗留风险**：
  - 剪贴板读取依赖平台命令（`wl-paste` / `xclip` / `pngpaste` / PowerShell），缺失时按无内容处理；
    macOS 剪贴板**文件路径**依赖 `osascript`，不可用时回退到图片/文本。
  - `/scoped-models` 的 Esc 语义与上游不同（pi-cpp 关闭即落盘，上游为取消）。
  - `T4` 的 zip 采用**存储方式**（不压缩），体积大于上游，但无额外依赖。
  - 本轮与此前所有批次的改动**均未提交**（用户要求直接改、不提交）。

## 2026-12-30 — 批次 I：`S9` `/share` 目标分支 + `C3` `pi config` + `A4` usage 汇总模型

- **范围（用户确认）**：批次顺序 `G → H → I → J`；本轮做批次 I。`T6`+`S10`（CHANGELOG 数据源与
  版本提示）按用户决定继续暂缓。本轮改动**未提交**。
- **`S9` `sessionShareDestination` 与 `/share` 分支**：
  - 新增设置 `sessionShareDestination`（`auto`/`gist`/`radius`，默认 `auto`）：
    `config.{hpp,cpp}` 解析并校验（非法值回退 `auto` + `pi-cpp: settings:` 行级诊断），
    经 `get_ui_settings`/`update_settings` 暴露，`/settings` 增加可循环切换的行。
  - `/share` 的目标解析：`--gist` 强制 gist；`--output <file>` 为本地导出；否则取设置值。
    `auto` → 先试 Radius → 再退 gist → 无 `gh` 时退本地导出并提示；
    `gist` → 只走 gist（缺 `gh` 报错）；`radius` → 只走 Radius，未登录时提示
    `Radius authentication is not configured. Run '/login radius' first.`（与上游同款文案）。
  - Radius 上传：复用 `resolveProviderCredential("radius")`（含 OAuth 刷新）取令牌，
    `POST <gateway>/v1/artifacts?visibility=organization&title=Pi%20session`，
    `Content-Type: application/x-ndjson`，请求体为会话 JSONL（新增 `SessionStore::toJsonl()`），
    解析响应 `artifact.canonical_url`；网关解析导出为 `resolveRadiusGatewayUrl()`。
  - TUI 的分享结果区分 Radius / GitHub gist / 本地导出，退化为本地导出时明确提示。
- **`C3` `pi config` 资源开关**：新增 `src/runtime/src/config_cli.{hpp,cpp}` 与子命令
  `pi config [-l/--local] [-a/--approve] [-na/--no-approve] [--json]`：
  - 列出所选作用域（user / project）的 extensions/skills/prompts/themes 资源与启用状态
    （settings 中已配置的条目 + 标准目录发现：扩展文件、技能目录（含 `SKILL.md`）、prompt 的 `.md`、
    主题文件）；被 `-path` / `!pattern` 排除的资源显示为未启用。
  - 交互式按编号切换，写入对应 settings 数组的 `+path`/`-path` 模式（保留其他字段）；
    `--json` 输出机器可读列表；非 TTY 时打印列表而不阻塞（管道输入也可驱动切换）。
  - 项目未信任时 `-l` 报 `Project is not trusted. Use --approve to modify local resource config.`。
  - 与上游差异：上游是全屏 TUI（`Tab` 切换作用域），pi-cpp 用**行式交互**实现；
    上游还能按 package 来源切换包内资源，pi-cpp 未实现（只覆盖顶层资源）。
- **`A4` `usage` 汇总模型**：新增 `src/session/{include/pi/session,src}/usage_totals.{hpp,cpp}`：
  `UsageTotals`（input/output/cacheRead/cacheWrite/cost）、`createUsageTotals()`、
  `addUsageToTotals()`、`getUsageCostBreakdown()`（按 `provider/model` 分组，
  工具结果与摘要用量归入 `Tools/summaries` 桶，按 cost 倒序，只保留 cost>0 或 tokens>0 的条目）。
  `get_session_stats` 改为使用该模型（不再内联累加），并新增 `costBreakdown` 字段；
  TUI 的 Session Info 同步展示分模型用量。
- **测试**：
  - `tests/test_session.cpp::testUsageTotals`：累加、按模型分组、`Tools/summaries` 桶、排序。
  - `tests/rpc_test.py::test_session_share_destination`：默认值、非法值被 `update_settings` 拒绝、
    合法值落盘到 `settings.json`、`radius` 未登录报错、`auto` 退化为本地导出且文件存在。
  - `tests/rpc_test.py::test_pi_config_cli`：`--help`、`--json` 列表、交互切换写入 `-path`、
    状态回读、`-l` 作用域、非法选项拒绝。
  - 全量 `ctest` **15/15 通过**（401.1s）。
- **已知问题（既有、非本轮引入）**：`rpc_conformance` 的 `06_async_queue_cancel_recovery` 夹具存在时序竞争，
  在 HEAD（未含本轮改动）上同样偶发失败。
- **遗留风险**：
  - Radius 分享需要有效的 Radius OAuth 凭据，本轮无法实机验收（与 `E2`/`E6` 同因）。
  - `pi config` 的资源发现规则按 pi-cpp 的目录约定实现，与上游的 package 资源解析不是同一套；
    包内资源切换未实现。
- 本轮与此前所有批次的改动**均未提交**（用户要求直接改、不提交）。

## 2026-12-30 下午 — 修复 RPC 响应与初始 steering 轮询的两个边界

- **范围**：补齐上一轮 §4.14.1 遗留的两个边界：(1) 扩展命令 `{prompt}` 与跨线程
  `sendMessage`/`sendUserMessage` 的初始 steering 封存顺序；(2) 移除 5 秒握手超时兜底。
- **实现**：
  - `src/runtime/src/rpc.cpp`：`run()` 改为独立 stdin reader 线程 + 条件变量事件循环
    （posted task 优先，其次 deferred commands，再 stdin 行）；`handlePrompt()` 增加
    `onCommandThread()` 路由，跨线程调用在调用线程做钩子准备并加 `pendingPromptPrepCount_`
    屏障，然后把 run 启动回投命令循环。
  - 扩展命令 `handleExtensionCommandPrompt()` 设置 `extensionBarrierActive_` 屏障；返回
    `{prompt}` 后把 run 启动回投命令循环，由命令循环封存 `takeInitialSteering()` 并走
    `armRunReady()`/`awaitRunReady()`；屏障期间仅即时处理 `extension_ui_response`。
  - 握手改为无超时的条件变量等待 `awaitRunReady()`（替代 `wait_for(5s)`），等待期间泵送
    扩展 UI 响应与其他命令延迟；`resolveRunReady()` 仍在 run 提前结束时兜底。
  - 新增 `startPromptRun()` 统一 run 启动/响应/握手；移除 `postLoopTaskAndWait` 与
    `std::promise/future` 超时逻辑。
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`：`sendMessage`/`sendUserMessage`
    虚拟模块桥接改用 `callHostAsync`/`piHost.callAsync`（QuickJS 无 callAsync 时回退同步），
    避免 Node 同步 hostCall 阻塞导致 run 钩子死锁。
- **测试**：
  - `tests/rpc_test.py::test_extension_prompt_order`：单写 `/extorder` + `steer`，验证扩展
    响应为 handled、`agent_start` 先于 steer 响应/`queue_update`、首个模型请求仅含
    `EXT_ORDER_BASE`、第二个请求含 `EXT_ORDER_STEER`。
  - 针对性运行 `test_prompt_initial_steering_order`、`test_extension_prompt_order`、
    `test_extension_commands_and_ui`、`test_basic_rpc`、`test_pi_ext_advanced`、
    `test_pi_ext_m2c`、`test_streaming_abort_and_queues`、`test_nested_tool_calls` 全部通过；
    `pi-cpp-test-agent` 通过。
  - `ctest --test-dir build --output-on-failure -E rpc_upstream_parity`：**14/14 通过**
    （`rpc` 106.0s、`rpc_conformance` 2.8s 等）；`rpc_upstream_parity` 仍因本机上游 `pi`
    环境问题未纳入（见上一轮记录）。
- **遗留/风险**：扩展 runtime 的跨线程钩子准备仍在调用线程执行（保持 QuickJS 可重入
  语义）；`rpc_upstream_parity` 仍受本机上游 `pi` 环境限制。
- 本轮与此前所有批次的改动**均未提交**（用户要求直接改、不提交）。

## 2026-12-30 — 批次 J：`A3` prompt cache warming + `S6` notices + `A6` billing/Radius

- **范围**：按上游 1.11.0 实际实现完成 `A3`/`S6`/`A6`；`A6` 按 `core/billing.ts` + `core/radius.ts`
  实现 billing 标签与 Radius credit pool（上游不存在 provider composer，未实现不存在的模块）；
  `T6`+`S10` 按用户决定继续暂缓。本轮改动**未提交**。
- **`A3` prompt cache warming**：
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp`：cache-warming 常量与纯同步函数恢复上游精确契约
    （`evaluateCacheWarming`、`getCacheWarmingDelayMs`、`getPromptCacheTtlMs`、
    `isCacheWarmingReplayable`、`getCacheWarmingRequestOptions`；tier/imageOutput 计价；0.05 阈值），
    `tests/test_pi_ext_host.cpp` 精确断言。
  - `src/runtime/src/rpc.cpp`：新增 `CacheWarmer` 工作线程与 `off`/`streaming`/`idle` 调度；TTL 来自
    `promptCache` + `cacheRetention`/`PI_CACHE_RETENTION`；30 分钟 idle / 60 分钟 streaming 安全期限；
    校验 session/model/消息前缀；reload/新会话/settled/mode 变更/shutdown 取消与重调度；warm 请求复用
    provider/model/request 并设置 `maxTokens=1`/`disableContinuation=true`/`maxRetries=0`，直接走
    `StreamClient` 不污染 transcript/tool/agent 事件；成功后追加 `cache_warm` usage 并持久化，发
    `entry_appended` 与 `session_notice`；支持 `cache_warming_decision` 扩展覆写（note `extension override`）；
    新增 RPC `get_cache_warming_status` 供 TUI `/session` 展示状态。
  - `src/agent/include/pi/agent/agent.hpp` / `src/agent/src/agent.cpp`：增加 `sessionId()` /
    `setSessionId()` 并与 session 切换/新会话联动。
- **`S6` notices/settings**：
  - `config.{hpp,cpp}`：新增 `cacheWarming`（全局、非法回退 idle + 诊断）与 `notices` 四键默认 false；
    旧 `showCacheMissNotices` 迁移到四键（显式 `notices.*` 优先）；`get_ui_settings`/`settingsSummary`
    暴露；`update_settings` 校验/持久化并迁移删除旧键；TUI `/settings` 增加 5 行设置项。
  - `src/runtime/src/rpc.cpp`：按设置生成 `session_notice`（cache_warming/cache_miss/compaction_cost/
    branch_summary_cost/reasoning_drop；cache-miss 规则/noise floor/阈值与 token/cost 文案对齐上游
    `cache-stats.ts`；compaction/branch summary 从持久化 usage 生成；reasoning drop 解析已实现）、
    TUI 渲染通知并合并连续同 note 的 cache warming 累计成本。
- **`A6` billing / Radius**：
  - `RpcServer` 保存每会话 credit pool（session/provider/model 校验）；`piStreamFn` 通过
    `StreamClient::RequestHooks::onHeaders` 处理响应头：仅 HTTP 2xx、仅 `api=="pi-messages"` 读取
    `x-radius-credit-pool`（严格 `plan`/`payg`）；非法/缺失/非 `pi-messages` 清除；
    `plan→payg` 通过 `extension_ui_request` notify warning 发出上游同款警告。
  - `billingLabelFor`：Radius `(sub)`/`(payg)`、`kimi-coding` `(sub)`、OAuth+订阅 provider `(sub)`；
    `get_state`/`get_session_stats` 附加可选 `billingLabel`，并发出 `billing_label` 事件；TUI footer 与
    Session Info 显示；`after_provider_response` 改为真实 HTTP status/headers。
- **测试**：
  - `tests/rpc_test.py` 新增 `test_cache_warming_and_notices`、`test_notices_settings_migration`、
    `test_compaction_cost_notice`、`test_billing_labels_and_radius_pool`；
    `tests/test_pi_ext_host.cpp` 新增 cache-warming helper 精确断言。
  - `ctest --test-dir build --output-on-failure -E rpc_upstream_parity`：**14/14 通过**
    （`rpc` 101.45s、`rpc_conformance` 2.52s、`pi_ext` 1.33s、`rpc` 其余用例含新 4 项通过）；
    `pi-cpp-test-pi-ext`/`pi-cpp-test-agent`/`pi-cpp-test-session` 通过；`rpc_conformance` 01 fixture
    因移除 `get_session_stats` 的 cacheWarming 字段保持通过。
- **既有边界/风险**：
  - `reasoning_drops` 通知的 provider diagnostic 生成（Anthropic/OpenAI input transformations）C++ 适配层
    尚未实现，通知代码已就绪但真实请求暂不触发。
  - cache-miss 通知依赖 session entries 历史；`--no-session` 不创建内存 session 条目（既有行为）。
  - Radius 标签/警告仅 mock 测试，真实网关/凭据验收需 `E2`/`E6` 外部条件。
  - `rpc_upstream_parity` 仍受本机 Node/扩展依赖环境限制。
  - 本轮与此前所有批次的改动均未提交（用户要求直接改、不提交）。

## 2026-12-30 — 批次 P3：`grep`/`find` 改用上游 ripgrep/fd

- **范围**：按用户要求将 `grep`/`find` 从 Linux 专用 mtgrep/fnd 原生后端 + 非 Linux 内置回退，改为与上游 pi 一致地调用外部 `ripgrep`（`rg`）与 `fd`（兼容 `fdfind`）；未提交。
- **完成项**：
  - `src/tools/src/search.cpp`：`grep` 查找 `<agentDir>/bin/rg` 或 `PATH` 的 `rg`，调用参数与上游一致
    （`--no-config --json --line-number --color=never --hidden`、`--ignore-case`/`--fixed-strings`/`--glob`/`--context`）；
    流式解析 ripgrep JSON（`text`/base64 `bytes`），达到 limit 后只保留尾随 context 并提前终止子进程；
    复现 100 匹配/500 字符/50KB 截断、`details` 与通知文本。`find` 查找 `fd`/`fdfind`，调用参数与上游一致
    （`--hidden`、无 `.git` 祖先时 `--no-require-git`、`--glob --max-results limit+1`、路径模式 `--full-path`/
    相对模式拼接转义根路径/全小写 pattern `--ignore-case`）；复现 fd 相对路径输出、1000 条/50KB 截断与通知。
    移除内置 C++ grep/find 实现与 mtgrep/fnd 运行时查找。
  - `CMakeLists.txt`：移除 mtgrep/fnd 的构建、`PI_CPP_HAVE_NATIVE_SEARCH`、pcre2/lzma/liburing/jemalloc 查找、
    测试依赖与许可证安装；保留 `third_party/mtgrep`、`third_party/fnd` 历史源码。
  - 测试：`tests/test_tools.cpp` 的 real-backend 测试对齐本机 rg/fd 上游语义（正 glob 覆盖 `.gitignore`、fixture 调整）；
    `testNativeSearchBackends` 改为通过 `<agentDir>/bin/rg`、`fd` 伪工具验证查找优先级、JSON 解析与 limit。
  - 文档/CI：重写 `docs/search-backends.md`；更新 `docs/install.md`、`docs/sdk.md`、`docs/ci.md`、
    `docs/parity-status-2026-12-29.md`（P3 标记完成）；`.github/workflows/ci.yml` 与 `real-provider.yml`
    安装 `ripgrep`/`fd-find` 并移除原生搜索依赖。
- **验证命令与结果**：
  - `cmake --build build -j$(nproc)`：成功。
  - `./build/pi-cpp-test-tools`：`tools tests passed`。
  - `ctest --test-dir build --output-on-failure -R 'tools|core' -j2`：**2/2 通过**（0.49s）。
- **遗留风险/边界**：
  - 运行时依赖外部 `rg`/`fd`，当前未实现上游的缺失自动下载（`PI_OFFLINE` 下载器）；找不到工具时直接报上游一致的
    “not available and could not be downloaded”错误。
  - Windows 路径模式以 fd 全量列举 + 工具层 glob 近似，未在 Windows 实机验证；CI 的 portable 测试不含 `tools`。

## 2026-12-30 — 内置 fd / ripgrep 随项目分发

- **范围**：按用户要求把 `tmp/` 中按 OS/CPU 架构准备的 `fd` 10.5.2 与 `ripgrep` 16.0.0 预编译可执行文件
  按 C++ 项目 vendored 方式集成到 `third_party/`，供测试与 deb/rpm/安装包分发使用；运行时优先内置工具，
  不依赖系统安装或联网下载；未提交。
- **文件与布局**：
  - `third_party/fd/bin/{linux-x86_64,linux-aarch64,windows-x86_64,windows-aarch64}/fd(.exe)` 与
    `third_party/ripgrep/bin/{linux-x86_64,linux-aarch64,windows-x86_64,windows-aarch64}/rg(.exe)`。
  - 同时保存各自上游 `README.md`、许可证（fd: Apache-2.0/MIT；ripgrep: COPYING/MIT/UNLICENSE）及 `VERSION`。
- **CMake/打包**：
  - `CMakeLists.txt` 按 `CMAKE_SYSTEM_NAME`/`CMAKE_SYSTEM_PROCESSOR` 选择平台二进制，构建时复制到
    `${CMAKE_BINARY_DIR}/libexec/pi-cpp/bin/`，并让 `pi-cpp`、`pi-cpp-test-tools`、`pi-cpp-test-core`
    依赖 `pi-cpp-bundled-tools`。
  - 安装到 `${CMAKE_INSTALL_LIBEXECDIR}/pi-cpp/bin/`，许可证/版本文件安装到 `${PI_CPP_LICENSE_DIR}`；
    CPack DEB/RPM 自动包含；RPM license 字段补充 Apache-2.0/Unlicense。`scripts/install.sh --uninstall`
    同步清理 `libexec/pi-cpp` 与 licenses 目录。
- **运行时**：
  - `src/tools/src/search.cpp` 查找顺序改为：`PI_CPP_TOOLS_DIR` 显式覆盖 → 可执行文件相对
    `libexec/pi-cpp/bin`（构建树 `<exeDir>/libexec/...` 与安装树 `<exeDir>/../libexec/...`）→
    `<agentDir>/bin` → `PATH`；找不到时保留上游错误文案，不自动下载。
- **测试/CI/文档**：
  - `tests/test_tools.cpp::testGrepFindLs` 隔离 `PATH`/`<agentDir>` 验证使用内置工具；
    `testNativeSearchBackends` 改用 `PI_CPP_TOOLS_DIR` 注入伪工具。
  - `.github/workflows/ci.yml`、`real-provider.yml` 移除系统 `ripgrep`/`fd-find` 安装；DEB 冒烟检查
    `/usr/libexec/pi-cpp/bin/{fd,rg}`。
  - 更新 `docs/search-backends.md`、`docs/install.md`、`docs/ci.md`、`docs/sdk.md` 与 parity-status。
- **验证**：
  - `ctest --test-dir build -R '^(tools|rpc_upstream_parity)$' --output-on-failure`：2/2 通过；
    `ctest --test-dir build --output-on-failure -j$(nproc)`：**15/15 通过**。
  - `cmake --install build --prefix /tmp/pi-cpp-install-test`：安装 `/tmp/pi-cpp-install-test/libexec/pi-cpp/bin/{fd,rg}` 与许可证文件；
    将测试二进制按 `bin/` + `libexec/pi-cpp/bin/` 布局复制后运行 `tools` 测试通过（验证安装布局查找）。
  - 本地 `cpack -G DEB` 生成包检查：`/usr/libexec/pi-cpp/bin/{fd,rg}` 与 fd/ripgrep 许可证/版本文件均已打包，DEB `Depends` 不含 ripgrep/fd。
- **边界**：macOS 未提供预编译二进制，回退 `<agentDir>/bin`/`PATH`；Windows 内置二进制已纳入构建树与安装包，但 Windows
  CI 仍不运行 POSIX `tools` 集成测试。

## 2026-12-31 — 阶段 0：macOS arm64 内置工具与 CentOS Stream 9 RPM 验证

- **macOS arm64**：将 `tmp/` 中的 fd 10.5.2 / ripgrep 16.0.0 纳入 `third_party/{fd,ripgrep}/bin/macos-aarch64/`，
  附版本与许可证；CMake 映射 `Darwin`/`arm64` 到该目录并随构建/安装分发；`docs/install.md`、`docs/ci.md` 同步。
- **Windows 内置工具检查**：`third_party/{fd,ripgrep}/bin/windows-{x86_64,aarch64}/` 的 `fd.exe`/`rg.exe`
  均为对应架构 PE32+ 文件；CMake 的 `Windows` + `x86_64/amd64/aarch64/arm64` 平台映射覆盖上述路径。
  Windows 实机未在本轮运行（CI 的 Windows portable 测试不包含 POSIX `tools` 集成测试）。
- **跨发行版构建修复**：`src/ai/src/websocket.cpp` 仅在 `LIBCURL_VERSION_NUM >= 0x075600` 时包含
  `curl/websockets.h`，低版本 libcurl（CentOS Stream 9 的 7.76）使用既有 no-WebSocket stub；宿主机构建成功。
- **CentOS Stream 9 RPM 验证**（podman `quay.io/centos/centos:stream9-minimal`）：
  - 安装编译/测试/打包依赖后容器内 CMake 配置、构建成功；`cpack -G RPM` 生成 `pi-cpp-0.1.0-1.x86_64.rpm`。
  - 全新容器安装 RPM 后 `/usr/bin/pi-cpp --version` 正常，`/usr/libexec/pi-cpp/bin/{fd,rg}` 可运行并输出
    `fd 10.5.2` / `ripgrep 16.0.0`；通过 mock SSE 调用安装态 `grep`/`find` 验证内置工具解析成功。
  - 容器内 `ctest --test-dir /work/build --output-on-failure -j4`：**15/15 通过**。`rpc` 需安装 `node` 供
    fixture 使用；`rpc_upstream_parity` 需 mock agent 配置（无默认模型时为环境问题）；`rpc` 首次运行因 root
    可写 `/nonexistent.jsonl` 产生测试间污染，删除后通过。
- **宿主机验证**：`cmake --build build -j4` 成功；`ctest --test-dir build --output-on-failure -j$(nproc)`
  **15/15 通过**。
- **文档**：`docs/install.md`、`docs/ci.md` 更新 RPM 跨发行版验证与 macOS arm64 说明。未提交。

## 2026-12-31 — 阶段 1：E4 发布物 / E3 终端自动矩阵 / E2·E6 dry-run

- **E4 发布物**：
  - `CMakeLists.txt`：Linux CPack 生成器 `DEB;RPM;TGZ`，Windows `ZIP`，其余平台 `TGZ`。
  - `.github/workflows/ci.yml`：Windows job 生成并校验便携 ZIP（`pi-cpp.exe`、`fd.exe`、`rg.exe`）；
    Debian 12 job 生成 deb/rpm/通用 `tar.gz` 并解压校验 `bin/pi-cpp` 与 `libexec/pi-cpp/bin/{fd,rg}`；
    package artifact 区分包与日志；`release` job 汇总 Linux 包与 Windows ZIP 发布。
- **E3 终端自动矩阵与清单**：
  - `tests/rpc_test.py::test_tui_bridge` 增加 9 组协议断言：强制 Kitty/iTerm2/半块 + auto 探测
    `KITTY_WINDOW_ID`/`TERM=xterm-ghostty`/`WEZTERM_EXECUTABLE`/`TERM_PROGRAM=iTerm.app|WezTerm`/
    `LC_TERMINAL=iTerm2`，半块模式禁止原生转义序列。
  - 新增 `docs/terminal-acceptance.md`，记录自动化覆盖边界与 Linux/macOS/Windows 人工验收清单。
- **E2/E6 dry-run**：
  - `scripts/real_provider_e2e.py --dry-run` 在凭据检查前输出全部选中 provider 的 `would-run` 计划
    （模型、鉴权方式、凭据 env 配置状态、缺失必需 env），summary 增 `dryRun`/`wouldRun`。
  - `scripts/smoke_pi_mcp_runtime.py` 新增 `--dry-run`，无需 package-dir/真实凭据输出计划 JSON；
    非 dry-run 缺 package-dir 仍退出 2。
  - `.github/workflows/real-provider.yml` 增加 `dry_run` 输入；`tests/rpc_test.py::test_script_dry_runs`
    覆盖两脚本 dry-run、缺 creds 计划与缺参错误。
- **文档**：更新 `docs/parity-status-2026-12-29.md`（§4.7/§4.16/§5/§6）、`docs/gap-analysis.md`、
  `GAPS.md`、`docs/ci.md`、`docs/install.md`、`docs/tui.md`、`docs/auth.md`、`docs/pi-extensions.md`、
  `ToDo.md`，新增 `docs/terminal-acceptance.md`。
- **验证**：
  - `cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo` + `cmake --build build -j$(nproc)` 成功。
  - `ctest --test-dir build --output-on-failure -j$(nproc)`：**15/15 通过**（`rpc` 138.74s、
    `rpc_upstream_parity` 20.41s）。
  - 本地 `cpack -G TGZ` 生成 `pi-cpp-0.1.0-Linux.tar.gz`，解压检查 `bin/pi-cpp`、
    `libexec/pi-cpp/bin/{fd,rg}` 可执行并输出版本；已验证后删除临时 tar。
  - `real_provider_e2e.py --dry-run` 与 `smoke_pi_mcp_runtime.py --dry-run` 手动输出计划 JSON 正常。
- **边界/遗留**：Windows ZIP 仅完成 CMake/CI 配置，需 Windows CI 首次实际运行；真实终端/macOS/Windows
  实机验收与真实 provider/MCP/OAuth 凭据验收待外部条件；YAML 未做机器解析（环境无 PyYAML/Ruby/actionlint）。
  未提交。

## 2026-12-31 — 阶段 2：P1 / P2 / X7 / X8 可行子集

- **P1（pi-messages 调试/改写钩子）**：
  - `src/ai/include/pi/ai/adapter.hpp`：`StreamRequest` 增加 `bool debug` 与
    `std::function<std::optional<Json>(const Json&, const Model&)> onPayload`。
  - `src/ai/src/pi_messages.cpp`：`debug=true` 时请求 URL 追加 `?debug=1`。
  - `src/ai/src/stream_client.cpp`：发送前调用请求级 `onPayload`，返回值（非 `nullopt`）替换 payload。
  - `tests/test_ai_client.cpp` / `tests/mock_http_test.py`：验证 query 与改写后的 payload/options。
- **P2（工具结果细节对齐）**：
  - `ToolResult::error` 统一带 `details={}`；bash `wall_time_seconds` 按上游 0.1s 舍入。
  - `AfterToolCallResult` 增加 `structuredContent`/`usage`，`pi_ext_host.cpp` 解析并应用扩展钩子返回值；
    内容被改写且未返回 `structuredContent` 时清除旧值。
  - `tests/test_tools.cpp` / `tests/test_pi_ext_host.cpp` 增加逐工具 details/structuredContent 与钩子断言。
- **X7**：`pi-durable` `NodeExecutionEnv.watch()` 采用 200ms 轮询 + 快照 diff，派发
  `paths/created/deleted/updated`；`tests/test_pi_ext_host.cpp` 覆盖；Cloudflare 沙箱部分保持不做。
- **X8（QuickJS Node 内建可行子集）**：
  - `crypto`：`scryptSync`/`scrypt`、`generateKeyPairSync`/`generateKeyPair`、`createECDH`、
    `createDiffieHellman`（显式 prime/位数；`diffieHellman(serialized)` 未做）、KeyObject PEM/DER 导出与签名验证。
  - `tls`：`tls.connect`/`TLSSocket.connect` 与 TLS server（OpenSSL 非阻塞握手，支持 ca/cert/key/
    rejectUnauthorized/servername）；修复 `inet_pton` 空指针导致 segfault、以及 TLS server 双 socket 轮询丢数据问题。
  - `child_process.fork`（系统 node 执行 JS 模块，无 IPC，`send` 不支持）；
    `worker_threads.moveMessagePortToContext` 基础兼容（返回原 port）。
  - `tests/test_pi_ext_host.cpp` M3 用例覆盖 scrypt/keygen/sign/ECDH/DH/fork/tls/moveMessagePortToContext。
- **文档**：同步 `docs/parity-status-2026-12-29.md`、`docs/node-compat.md`、`docs/pi-extensions.md`、
  `docs/gap-analysis.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **验证**：
  - `cmake --build build -j$(nproc)` 成功。
  - `ctest --test-dir build --output-on-failure -j$(nproc)`：**15/15 通过**（`rpc` 152.02s、
    `rpc_upstream_parity` 20.44s、`pi_ext` 2.71s）。
- **遗留/边界**：完整 `worker_threads` IPC/worker 语义、`diffieHellman(serialized)`、Cloudflare 沙箱、
  TLS 完整 ALPN/session 语义未做，继续由系统 Node 兜底/明确不做；下一阶段计划见 ToDo 与 parity-status §6。


## 2026-12-31 — 阶段 3A：验收执行手册与本地复验（E2 / E3 / E4 / E6）

- **验收手册**：新增 `docs/acceptance-runbook.md`，包含：
  - E2 13 个 provider 的鉴权方式/凭据 env/默认模型/必需 env 矩阵、dry-run 与真实运行命令、报告字段、
    CI 手动触发与记录模板；
  - E6 `smoke_pi_mcp_runtime.py` dry-run / 真实 MCP/OAuth 冒烟步骤与检查项；
  - E3 Linux PTY 自动化入口 + 真实终端（Kitty/iTerm2/xterm/macOS/Windows Terminal）验收步骤与记录项；
  - E4 Linux TGZ/DEB/RPM 与 Windows ZIP 验证步骤；状态总览与验收记录表。
- **E2 脚本增强**：`scripts/real_provider_e2e.py` 增加 `--agent-dir`（或 `PI_CODING_AGENT_DIR`）作为 OAuth
  `auth.json` 来源目录；dry-run 增加 `authStoreAvailable`；无效 `--agent-dir` 返回 2。
  `tests/rpc_test.py::test_script_dry_runs` 增加 `--agent-dir` 成功/失败断言。
- **文档同步**：`docs/auth.md`、`docs/ci.md`、`docs/terminal-acceptance.md`、`docs/gap-analysis.md`、
  `docs/parity-status-2026-12-29.md`（顶部、E2/E3/E4/E6 行、§4.17、§6）、`GAPS.md`、`ToDo.md`。
- **本地验证**：
  - 构建 `cmake --build build -j$(nproc)` 成功；
  - E2 无凭据 dry-run：13/13 provider `would-run`，`skipped=0`、`failed=0`；`--agent-dir` 指向含
    `auth.json` 目录时 `authStoreAvailable=true`、`credentialConfigured=null`；缺失目录返回 2；
  - E6 dry-run：`ok=true`、4 步计划；缺 `--package-dir` 非 dry-run 返回 2；
  - E4：`cpack -G TGZ` / `cpack -G DEB` 生成 `pi-cpp-0.1.0-Linux.tar.gz` / `pi-cpp_0.1.0_amd64.deb`；
    解包后 `pi-cpp --version`、`fd 10.5.2`、`rg 16.0.0` 均可执行；
  - `.github/workflows/*.yml` 经 PyYAML 解析通过；
  - `ctest --test-dir build --output-on-failure -j$(nproc)`：**15/15 通过**（`rpc` 138.64s、
    `rpc_upstream_parity` 20.43s）；
  - 本地无 rpmbuild / Windows runner，RPM 沿用阶段 0 CentOS Stream 9 podman 结果，Windows ZIP 待 CI 实跑。
- **遗留/外部条件**：E2 真实 provider 账号（非 DeepSeek）、E6 真实 MCP/OAuth、E3 真实终端/macOS/Windows
  人工验收、E4 Windows CI 首次实跑；本轮改动未提交。

## 2026-12-31 — 阶段 3B：T6/S10 + X8 剩余 + 本地真实终端验收

- **T6/S10（CHANGELOG / What's New / 扩展更新提示）**：
  - 新增根 `CHANGELOG.md` 与 `cmake/generate_changelog_header.cmake`，构建时生成并嵌入 `pi_changelog.hpp`；
    CMake 建立依赖并把 `CHANGELOG.md` 随安装包分发；
  - `/changelog` 改为读取内置数据，按 `## [x.y.z]` 解析倒序；
  - 启动时按 `lastChangelogVersion` 与当前版本比较，自动显示「What's New」摘要并持久化版本；
    支持 `collapseChangelog` 折叠与 `extensionChangelogVersions` 扩展更新提示；设置往返/校验覆盖。
- **X8 剩余三项**：
  - `node:tls` 客户端/服务端 `alpnProtocols` 经 host OpenSSL 协商，`TLSSocket.alpnProtocol` 握手后暴露；
  - `node:crypto.diffieHellman(serialized KeyObject)` 支持 KeyObject/Buffer/string（PEM/DER），
    在 host 用 OpenSSL `EVP_PKEY_derive` 派生；
  - `node:worker_threads` 支持 `MessagePort` 通过 `workerData`/`transferList` 转移、host-backed
    `MessageChannel` 端口对、`receiveMessageOnPort`/`postMessage` 端口编码与 worker parent port 轮询；
  - `tests/test_pi_ext_host.cpp` 断言 ALPN/EC DH；`tests/rpc_test.py::test_pi_ext_net_worker`
    断言转移端口双向通信。
- **真实终端验收与键盘协议修复（Linux Debian 12/X11）**：
  - 修复 FTXUI 未启用终端增强键盘协议导致真实 Kitty/xterm 的 `Shift+Enter` 无法换行：
    `cmake/patches/ftxui/src/ftxui/component/app.cpp` 启动时按终端发送 Kitty keyboard protocol
    `CSI >1u`（退出 `CSI <u`）或 xterm modifyOtherKeys level 1 `CSI >4;1m`（退出 `CSI >4;0m`）；
    `terminal_input_parser.cpp` 通用解析 `CSI codepoint[;modifier]u`（Ctrl+字母、Shift+Enter、
    Shift+Tab、大写字母、UTF-8 等）。
  - 本地真实 Kitty 0.26.5 与 XTerm 379 各 **31/31** 通过（启动/缩放重绘/流式取消/选择器/扩展模态/
    Ctrl+J/Shift+Enter/Ctrl+T/G/V/媒体图片协议与半块回退/OSC 52/`/share`/键盘协议/退出）；
    结果与清单记录于 `docs/terminal-acceptance.md`；macOS 与 Windows Terminal 按用户要求明确暂缓。
  - Kitty 0.26.5 在 `/copy` 触发 OSC 52 后退出 SIGSEGV，经最小复现确认是 Kitty 外部缺陷
    （pi-cpp 退出码 0，xterm 退出 rc=0）。
  - `tests/rpc_test.py` 增加 xterm 协议启用序列与 CSI-u `Ctrl+J` 回归，修正 `/settings` 的
    `Collapse changelog` 可见行断言。
- **文档同步**：`docs/parity-status-2026-12-29.md`、`docs/terminal-acceptance.md`、`docs/tui.md`、
  `docs/acceptance-runbook.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **验证**：
  - `cmake --build build -j$(nproc)` 成功；
  - `ctest --test-dir build --output-on-failure -j$(nproc)`：**15/15 通过**（`rpc` 154.65s、
    `rpc_upstream_parity` 20.50s）；
  - `cpack -G TGZ` / `-G DEB` 生成并解包验证：`pi-cpp --version`、`fd 10.5.2`、`rg 16.0.0` 可执行，
    包内含 `CHANGELOG.md`。
- **遗留/边界**：fork 真 IPC、共享内存/完整 transferable、Cloudflare 沙箱保持不做/Node 兜底；
  真实 provider/MCP 凭据与 Windows runner ZIP 仍需外部条件；macOS/Windows Terminal 按用户要求暂缓；
  本轮改动未提交。

## 2026-12-31 — 阶段 3B+ 收尾：稳定性、配置资源、Node 兼容、TUI Markdown/增强

- **测试稳定性**：`tests/fixtures/rpc/06_async_queue_cancel_recovery.json` 与 `rpc_test.py` 对应夹具避免固定等待时序竞争；连续 3 次单夹具及全套 rpc_conformance 通过。
- **配置/审计**：`pi config` 增加 package 内资源来源与开关（`packages_manager` list/set + `config_cli` 输出/切换）；`emitResourcesDiscover` 收集 `themePaths`；定向 `test_pi_config_cli` 通过。
- **TUI**：接入 `tmp/md4c-0.5.3` 源码到 `third_party/md4c/` 并由 CMake 编译/嵌入，Markdown 解析覆盖标题/段落/强调/代码/引用/列表/任务列表/表格/链接；TUI `get_ui_settings` 增加 `sessionDir`；`/settings`、`/tree`、扩展 `select` 增加搜索；`/tree` 增加左右键折叠/展开；`/share`、`/bug` 使用 shell-like 参数解析；相关文档同步。
- **QuickJS Node 兼容**：`webcrypto.subtle` 增加 RSA-PSS/RSASSA-PKCS1-v1_5/ECDSA/ECDH 非对称密钥生成/导入导出/签名验签/deriveBits；`X509Certificate` 增加 OpenSSL 真实解析与 host 校验（`node.crypto.x509`）；`node:http` 服务端增加 chunked 请求体解码与 HTTP/1.1 keep-alive；补 `tests/rpc_test.py` 断言（含 openssl 自签证书与 keep-alive/chunked 请求）。
- **Windows 边界**：文档明确 Windows 下 Node 扩展后端不可用、QuickJS socket/server/spawn 不完整，建议复杂扩展使用 WSL/Git Bash；Windows CI 实跑按用户要求待提交后验证。
- **验证**：`cmake --build build` 成功；定向 `test_pi_ext_quickjs`、`test_pi_ext_net_worker`、`test_pi_config_cli` 通过；全量 `ctest --test-dir build --output-on-failure -j$(nproc)` **15/15 通过**（`rpc` 151.87s）；`audit_pi_ext_exports.py --stubs` 17 项均为明确边界。
- **遗留/边界**：真实 provider/MCP 凭据验收、marketplace、远程自更新/Homebrew/npm 分发、fork 真 IPC、worker SharedArrayBuffer/完整 transferable、Windows 原生扩展运行时仍保持延后/明确不做；本轮改动未提交。

## 2026-12-31 — 最终收口：GitHub Actions 全绿 + mock-remote-mcp OAuth 验收

- **GitHub Actions 全部通过**：推送后 `linux`（全量 `ctest` 15/15）、`windows`（MSVC portable + 便携 ZIP 校验）、`package-debian12`（全量 `ctest` 15/15 + deb/rpm/tar 打包与冒烟）全部成功；`release` 按 `v*` tag 触发。
- **Windows 编译/告警修复**：
  - `config_cli.cpp` 补 `#include <cstdio>` 支持 `_fileno(stdin)`；修复日志中的变量遮蔽、类型收窄、未使用变量、返回类型、隐藏虚函数等 MSVC 警告；
  - `pi_ext_host.cpp` 文件顶部定义 `OPENSSL_SUPPRESS_DEPRECATED` 抑制 OpenSSL 3 deprecated 告警；`formatIpAddress` 替代 Windows 缺失的 `inet_ntop`；
  - `cmake/ftxui.cmake` 对 FTXUI targets 加 `/wd4005`；`cmake/simdjson.cmake` include 改为 `SYSTEM`；`image.cpp` 局部抑制 C4324/C4611。
- **Debian CI 修复**：
  - `.github/workflows/ci.yml` Debian 依赖加入 `nodejs`（`pi_ext` fork 与 `RpcClient` `.mjs` 依赖系统 Node）；
  - `tests/rpc_test.py` MockHandler 对 `EXT_ORDER_BASE` 延迟首轮响应，消除 `test_extension_prompt_order` 在慢 runner 上 steer 入队时序竞态；
  - `scripts/compare_rpc.py --baseline` 使用隔离临时 agent profile（mock provider/model/settings），并处理 abort 场景，避免 CI 无默认模型造成 parity 形状差异/等待超时。
- **本地 `mock-remote-mcp` OAuth 验收（8/8）**：
  - 本地 `mock-remote-mcp`（HTTP `127.0.0.1:18080/mcp`、HTTPS `127.0.0.1:18081/mcp`，`auto-approve=false`、`stateful=true`、自签 TLS）验证：401 诊断、DCR+PKCE 登录与 tools/resources/prompts、静态 Bearer、过期 token refresh+retry、403 step-up 二次登录与 `write_note`、`fail_tool`/分页/JSON 协商、`revoke_all` 后重登恢复、全程无真实账号；
  - 发现并修复 `src/runtime/src/mcp.cpp`：收到 `403` + JSON-RPC error body 时原先提前返回 RPC error，跳过 `WWW-Authenticate` challenge，导致 `lastChallenge` 未写入；现改为先处理 401/403 OAuth challenge 再返回错误；`tests/rpc_test.py` step-up 夹具改用真实 `403 + JSON-RPC body` 回归；
  - 验收报告：`tmp/mcp-accept/acceptance-report.md`。mock 服务端实现无缺陷；`ACCEPTANCE.md` 示例参数顺序已反馈（`pi-cpp mcp list --json --agent-dir <dir>`、`mcp login ... --no-browser --agent-dir <dir>`）。
- **验证**：本地 `cmake --build build` 成功；`ctest --test-dir build --output-on-failure -j$(nproc)` **15/15 通过**（`rpc` 157.56s）；Debian 12 容器（含 nodejs）`pi_ext`、`rpc`（159.14s）通过；`git diff --check` 通过；GitHub Actions CI 全绿由用户确认。
- **文档同步**：`docs/parity-status-2026-12-29.md`（顶部、E4/E6 行、§4.21、§6）、`docs/gap-analysis.md`、`docs/acceptance-runbook.md`、`docs/ci.md`、`GAPS.md`、`ToDo.md`、`Done.md`。
- **仍延后/边界**：真实外部 provider/MCP/OAuth 账号验收；Windows 原生扩展运行时边界；macOS/Windows Terminal 实机验收暂缓；marketplace 与远程自更新/Homebrew/npm 分发按用户要求暂不做；fork 真 IPC、worker SharedArrayBuffer/完整 transferable 等保持 Node 兜底/不做。

## 2027-01-01 — chord 占位诊断 + durable/telemetry 范围定案

- 按用户确认实施扩展兼容终态：`@earendil-works/chord`（含旧别名 `@mariozechner/chord`）全部公开子路径注册为 QuickJS 占位虚拟模块，导入抛 `ERR_PI_UNSUPPORTED`（带 `api`/`packageName`/`hint` 与 `--extension-runtime node` 提示）；`pi:unsupported` 增加 `UNSUPPORTED_PACKAGES`；`pi-durable`/`pi-telemetry` 保持现有 shim。
- 测试：`tests/test_pi_ext_host.cpp` 新增 chord 根/子路径/旧别名诊断断言；`cmake --build build-san --target pi-cpp-test-pi-ext` 成功；`ctest --test-dir build-san -R '^pi_ext$' --output-on-failure -j1` 1/1 通过（6.28s）。
- 文档同步：`ToDo.md`、`README.md`、`docs/node-compat.md`、`docs/parity-status-2026-12-29.md`、`CHANGELOG.md`、`Done.md`。
- GitHub Actions CI 全绿由用户确认。

## 2027-01-02 — 扩展运行时架构评估与路线定案（不实施 Node+vm 改造）

- 用户复核“全部扩展迁移 Node + 每插件 `vm` 上下文 + 预编译内置 JS 扩展 + 删除 QuickJS”的评估报告与计划后，确认**不实施**该方向，维持现有 QuickJS 自包含 + 系统 Node `auto`/显式兜底策略；核心 C++ 宿主与 chord/durable/telemetry 边界保持 2027-01-01 定案。
- 评估文档仅保存在被 `.gitignore` 忽略的 `tmp/extension-runtime-node-vm-assessment.md` 与 `tmp/extension-runtime-node-vm-plan.md`，标记为“未采纳/不实施”，不构成施工计划。
- 本日无源码、构建配置或测试改动；后续交接步骤见 `ToDo.md` 顶部（真实凭据 E2/E6 验收 → 按真实扩展需求做长尾最小兼容 → 暂缓项需用户确认 → 可选跨平台/稳定性加固）。
- 文档同步：`ToDo.md`、`GAPS.md`、`README.md`、`CHANGELOG.md`、`docs/pi-extensions.md`、`docs/node-compat.md`、`docs/parity-status-2026-12-29.md`。
