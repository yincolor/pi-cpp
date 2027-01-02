# pi-cpp 完整性对比（pi 1.11.0 / pi-rust 0.13.9）

> 对比更新：2026-12-27  
> 基准：`tmp/pi-1.11.0`（原版 TypeScript `pi`，下称 **pi 1.11**）、`tmp/pi-rust-0.13.9`（下称 **pi-rust**）。  
> 本文记录 pi-cpp 当前**已完成能力、剩余差距、有意不做项与后续计划**；完成证据见 `Done.md`，当前任务见 `ToDo.md`，模块细节见 `docs/`。下方 2026-12-25 起的进度记录为历史追加，最新状态以本页顶部矩阵为准。
>
> **2027-01-02 路线与交接**：用户复核 Node + 每插件 vm + 内置预编译 JS 扩展方案后决定不实施，维持 QuickJS 自包含 + 系统 Node `auto`/显式兜底；`tmp/extension-runtime-node-vm-*.md` 为未采纳评估，不是施工计划。当前无未闭环 P1 代码差距，交接顺序见 §五/`ToDo.md` 顶部。
>
> **2026-12-31 最终进展（CI 全绿 + OAuth 验收）**：GitHub Actions Linux/Windows/Debian 12 CI 全部通过；修复 Windows MSVC 编译/告警与 Debian Node/RPC 测试时序问题；本地 `mock-remote-mcp` OAuth 验收 8/8 通过并修复 403 challenge 优先级 bug；QuickJS webcrypto/X509、HTTP chunked/keep-alive、TUI md4c Markdown/搜索/树折叠、package 资源配置已完成。远程自更新/Homebrew/npm 分发按用户要求暂不做，macOS/Windows Terminal 实机验收暂缓。
>
> **2026-12-31 进展（阶段3B）**：完成 `T6`/`S10`（内置嵌入 `CHANGELOG.md`、`/changelog` 数据源、
> 升级后首次启动「What's New」与 `lastChangelogVersion`/`collapseChangelog`、扩展更新提示）；完成
> `X8` 剩余三项（TLS ALPN、`diffieHellman(serialized)`、worker `MessagePort` 转移）；本地 Kitty 0.26.5
> 与 xterm 379 真实终端各 31/31 验收已记录（修复真实终端键盘协议/Shift+Enter），macOS/Windows Terminal
> 按用户要求暂缓。
>
> **2026-12-31 进展（阶段3A）**：新增 [acceptance-runbook.md](docs/acceptance-runbook.md)（E2 凭据矩阵/
> 命令、E6 MCP 冒烟步骤、E3 终端验收、E4 发布物验证与记录模板）；`real_provider_e2e.py` 增加
> `--agent-dir` 与 dry-run `authStoreAvailable`；本地复验 13 provider dry-run、E6 dry-run、
> TGZ/DEB 解包可执行与 15/15 ctest；真实凭据、真实终端仍待外部条件（Windows runner 已在最终 CI 通过）。
>
> **2026-12-31 进展（阶段2）**：完成 P1（pi-messages `debug=1`/请求级 `onPayload`）、P2（工具
> `details`/`structuredContent` 对齐及扩展 `afterToolCall` 透传、机器化断言）、X7（`NodeExecutionEnv.watch`
> 轮询实现）、X8 可行子集（`crypto.scrypt`/密钥生成/ECDH/DH、`tls.connect`、非 IPC `fork`、
> `moveMessagePortToContext` 基础兼容）；文档同步。阶段1 的 E4 发布物、E3 自动矩阵、E2/E6 dry-run 亦已完成。
> `ctest` **15/15** 通过。GitHub Actions CI 已全绿；真实外部 provider/MCP/OAuth 凭据与 macOS/Windows Terminal 实机验收仍待外部条件。
> 详细逐项状态以 `docs/parity-status-2026-12-29.md` 为准。

## 图例

| 标记 | 含义 |
| --- | --- |
| ✅ | 主路径已实现，并有 mock/单元/集成测试 |
| 🟡 | 部分实现：核心可用，但边界行为、兼容矩阵或实机验收不足 |
| ❌ | 未实现 |
| 🚫 | 明确不做 / 当前约定延后 |
| 🧪 | 逻辑/mock 验证通过，但真实账号或实机验收尚未进行 |

## 一、当前总体定位

pi-cpp 已推进到**核心自动化/协议矩阵/TUI 交互/插件扩展与 MCP 主体完整、剩余真实账号验收、跨平台与少量生态收尾的精简 C++17 实现**：

- Agent 循环：流式事件、并行工具、steering/follow-up、abort、真实自动重试/退避、LLM 压缩摘要与
  overflow recovery、真实 tool schema 校验与工具筛选、`runToolCall` 参数/钩子边缘精度。
- 协议/认证矩阵：OAuth 基础设施与 10 个登录 flow（OpenAI ChatGPT、OpenAI Codex、Anthropic、
  GitHub Copilot、Google AI Ultra、OpenRouter、Kimi Code、Meta、xAI、Radius Gateway）；OpenAI Completions/Responses、Codex Responses（**含 WebSocket
  transport**）、Anthropic Messages、Google GenAI/Vertex/Interactions、Bedrock ConverseStream、
  Azure Responses/Completions + Entra ID/Managed Identity、Mistral Conversations、Cloudflare、
  llama.cpp 动态目录、图像生成与 5 类分类器；统一 `identity` User-Agent/attribution；
  `samplingParams`/`cacheRetention`/`metadata`/`timeoutMs` 已消费；Anthropic OAuth Claude Code 工具名映射/回写、Google Interactions `tool_choice`/thinking 级别钳制/服务端工具步骤/429 final 分类、Mistral `supportsStrictMode`/`tool_choice`、OpenAI Completions/Responses grammar custom tools + strict schema + cache_control/prompt cache/session affinity 矩阵、Google Gemini 3 VALIDATED 工具模式与 const->enum 已补；provider 错误分类边界（socket 下划线、request_too_large lookbehind）已收紧；补充 Azure/Google/Cloudflare 错误分类与 Retry-After HTTP-date、x-should-retry、409 等 provider 重试边界测试。
- Session/CLI/设置：session v3 树、fork/clone/import、`--continue/-r/--fork/@path`、RPC 33 命令 +
  `update_settings`/MCP/扩展附加命令、`/reload` 热重载、项目 settings 覆盖、trust store 与启动期
  自动 trust 询问、worktree context 回退、sessions/stats/doctor/completion/多格式导出。
- TUI：行式对话/工具/状态、Markdown、多行输入/括号粘贴、鼠标滚轮/PageUp/PageDown、选择器、
  扩展 UI/行式自定义面板/编辑器、`/settings` 可编辑菜单、Ctrl+R 前缀过滤、`/login` 登录、
  tree/branch summary、Kitty/iTerm2/Unicode 半块图片、`/share`/`/bug`/`/trust`。
- 插件扩展：内嵌 QuickJS + 自研 ts-strip，默认 `auto`（QuickJS 优先、加载失败回退系统 Node）；
  pi-agent-core/pi-coding-agent/pi-ai/pi-tui/pi-durable 兼容 shim 具备主要运行语义；真实 npm 抽样
  30 包 27 loaded（1 native addon 拒绝、1 no_extension、1 skipped_heavy）；静态导出审计 0 missing；
  examples 70/70 且 event_errors=0。
- MCP：stdio/Streamable HTTP、OAuth（DCR/预注册/refresh/401）、resources/templates/read、
  prompts/get、sampling/createMessage、elicitation/create、动态 tools/list_changed、自动重连、
  lazy 延迟连接 + `mcp-cache.json`、`list_mcp_servers/tools`、`call_mcp_tool`、`/mcp`。
- 模型目录/重试：已内嵌 pi-ai 1.11.0 完整 44 provider / 1964 模型目录，支持 `modelOverrides`/
  `imageModelOverrides`/`classifierModelOverrides`、provider baseUrl/compat/headers 叠加、
  `models-store.json` ETag/Last-Modified 刷新、`pi-cpp update models` 网络刷新、GitHub Copilot/
  OpenRouter 账户模型个性化，以及 provider 级重试与 Retry-After/Retry-After-Ms 解析。
- 扩展事件/压缩/重试/校验（P0-3/P0-4）已补齐：`message_end` 替换、`turn_end` boundary 草稿与
  continuation、`provider_stream_event`、`user_bash` result 替换与 custom `operations` 执行
  （流式 `onData`、取消、fail-closed）、`ui_prompt_start/end`、`resources_discover` 资源消费（skills/prompts 路径）、`session_compact`
  自定义 `firstKeptEntryId`/`tokensBefore`、`session_compact_failed`、摘要 retry 细粒度事件、
  手动 compact 后台线程与 abort、tool_search 加载状态持久化（`pi.tool-search-loaded`）、
  JSON Schema `dependentRequired`/`dependentSchemas`/`contains`/`propertyNames` 等。
- 仍缺：**真实账号/provider/MCP/OAuth 实机验收**（`real_provider_e2e.py`/`smoke_pi_mcp_runtime.py` 已支持
  `--dry-run`，待真实 key/账号执行）、部分 provider compat/错误分类、扩展 SDK 边缘（真实 npm/git 远端临时刷新与
  marketplace 实机验收）、macOS/Windows Terminal 实机验收（按用户要求暂缓；Linux Kitty/xterm 已完成；GitHub Actions Windows portable + 便携 ZIP 已配置，macOS CI 已按需求移除）、
  自研 packages 远程能力；MCP CIMD/step-up/外部登录重连/removeServer 清理/结构化 `mcp list --json` 与 RPC
  `/share`/`/bug`/`/trust` 已补齐；发布物（Linux deb/rpm/tar、Windows ZIP）与公共 SDK 文档已完成。

## 二、能力矩阵（当前状态）

### 1. AI Provider、协议与认证

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| 协议适配器 | 完整矩阵 | 对齐上游 + 扩展 | 🧪 OpenAI Completions/Responses、Codex Responses（SSE + WebSocket）、Anthropic Messages、Google GenAI/Vertex/Interactions、Bedrock ConverseStream、Azure Responses/Completions、Mistral Conversations、Cloudflare、llama.cpp 动态目录、图像生成 3 种 API、分类器 5 种 API |
| Provider 内置目录 | 45 个 provider 目录 + 网络模型目录 | 完整生成目录 + 账户模型列表 | 🧪 内嵌 44 provider / 1964 模型（pi-ai 1.11.0 数据，含 chat/image/classifier）；`models-store.json` 按 lastModified/ETag 覆盖并缓存；`pi-cpp update models` 从 pi.dev 刷新已配置 provider；GitHub Copilot 按 `availableModelIds` 过滤、OpenRouter 按 `/models/user` 个性化（均含 mock 测试）；llama.cpp 动态目录；仍保留少量 legacy 模型兼容条目；live pi.dev/真实账户未验收 |
| 流式解码 / 传输 | 全协议全部事件与兼容字段 + Codex WebSocket | 对齐上游 | 🧪 主流文本/thinking/toolcall/usage/cost/stop reason/错误；Codex Responses WebSocket（`sse`/`websocket`/`websocket-cached`/`auto`、连接缓存/续写/限额与 previous_response 重试/流前 SSE 回退）；Codex SSE 请求体支持 zstd 压缩（可选 libzstd，缺失时回退明文） |
| Reasoning / thinking | 完整 compat 矩阵、adaptive/budget/xhigh/ultra 等 | 对齐 + 额外模式 | 🟡 thinkingLevelMap、thinkingBudgets（含自定义覆盖）、Bedrock Claude adaptive、Google thinking、Azure/Mistral/Cloudflare 局部 compat；缺部分 provider 特化与 ultra/persistent 等 pi-rust 扩展 |
| Prompt caching / strict tools / sampling 参数 | 完整 | 对齐 | 🟡 已消费 `samplingParams`/`cacheRetention`（none 禁用缓存/亲和）/`metadata.user_id`；OpenAI Completions/Responses 已补齐 grammar custom tools、strict schema 转换/fallback、Anthropic cache_control、prompt_cache_key/retention/options 与 session affinity 矩阵；Google GenAI/Vertex 已补齐 VALIDATED 工具模式/strict/const->enum；Anthropic 已补齐 prompt caching（system/最后工具/最后消息，long ttl=1h，supportsCacheControlOnTools）、Anthropic 专属 strict 关键字检查与 strict-tool 降级诊断/session 记忆；Bedrock 已补齐 cachePoint（request/env/force-cache、none/long）、strict tools/toolChoice、400 strict 降级诊断与 `bedrock_response_failure` 诊断；Cloudflare Gateway Anthropic/Workers Completions/Gateway Responses cache/strict 矩阵已覆盖；OpenAI Completions 补齐 `supportsFinishReason`、`requiresToolResultName`、`requiresToolsWithToolHistory`、`zaiToolStream`、`vllmPriority`、`requiresThinkingAsText`、`requiresAssistantAfterToolResult`、`requiresNonNullAssistantContent`、`supportsMidConvoSystemMessages` 纳入 compat 字段（`supportsMidConvoToolAdditions` 按显式边界解析，不生成 transcript 内嵌工具声明，顶层 tools 仍为权威）；仍余 Microsoft/Cloudflare 其他 compat 与真实账号验收 |
| OAuth/订阅登录 | ChatGPT/Codex、Anthropic、Google、Copilot、OpenRouter、Kimi、Meta、xAI、Radius 完整 + 刷新 + 真实账号 | 对齐 + 更多 | 🧪 OAuth 框架 + 10 flows：`openai`、`openai-codex`、`anthropic`、`github-copilot`、`google-ai-ultra`、`openrouter`、`kimi-coding`、`meta`、`xai`、`radius`；PKCE/回调/粘贴 URL/设备码、DPoP ES256、refresh（含 Kimi 重试、Meta 重新 mint、xAI 不轮换 refresh_token、Radius gateway origin 校验）、`auth.json`；真实账号未验收 |
| API Key / 配置值 | env、`auth.json`、`models.json`、`!command`、`pi auth` | 对齐 | ✅ `auth.json` 兼容、`${VAR}`、`!command`（请求时无缓存/startup 缓存）、headers 覆盖、`pi auth` login/logout/check/print-api-key/print-bearer-token |
| 云凭据链 | Azure/Vertex ADC/Bedrock 完整链 | 主要对齐 | 🧪 Bedrock 完整链（profile/role/source_profile/credential_process/web identity/ECS/IMDSv2/SSO/credential_source）；Vertex ADC（authorized_user/service_account RS256/GCE metadata）；Azure API key + Entra ID/Managed Identity（AD_TOKEN/AC_TOKEN/client credentials/IDENTITY_ENDPOINT/MSI/IMDS，authScheme=entra 时 Bearer 且不加 api-key） |
| 统一 identity/HTTP UA | pi-ai ClientIdentity/attribution | 对齐 | ✅ `identity.hpp/cpp`：detailed/short/custom UA、OpenRouter/NVIDIA/OpenCode attribution、opencode session 头、Bedrock UA；所有 HTTP 适配器统一接入；RPC 默认 coding-agent identity；pi-ai/pi-agent-core shim 导出对齐 |
| 模型目录/设置 | 完整 `models-store` 刷新、`modelOverrides`、`enabledModels`、`disabledProviders`、thinking 设置等 | 对齐 + 账户列表 | ✅ `disabledProviders`、`enabledModels`/`--models`、`defaultThinkingLevel`、`modelThinkingLevels`、pattern thinking、`thinkingBudgets`、`compaction.modelOverrides`、取消按可用 provider 过滤、完整 `modelOverrides`/`imageModelOverrides`/`classifierModelOverrides` 深度合并、`models-store.json` 刷新/ETag/304/404 缓存与 `update models --json`；live 网络与真实账户刷新待实机 |
| 图像生成 / 分类器 | 完整接入工具/扩展/模型链 | 对齐 | 🧪 C++ API 与 RPC `generate_images`/`classify`、Agent 工具；TUI 支持 Kitty/iTerm2/Unicode 半块缩略图与 classifier 摘要；扩展/codemode 提供 `getModelsOfType`/`getAvailableOfType`/`getModelOfType`/`classify`/`generateImages` 高层入口 |
| 真实服务验收 | — | 有每日 parity 流程 | 🧪 已建 `scripts/real_provider_e2e.py`（按环境变量自动选择/跳过，支持 `--json-out`/`--dry-run`）；真实 key/账号验收待用户执行；当前以 mock HTTP/OAuth/模型目录 mock 测试为主 |

### 2. Agent 核心、会话与压缩

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| 双循环、并行工具、队列、取消 | ✅ | ✅ | ✅ 阻塞双循环、parallel/sequential、steering/follow-up、abort、agent_settled |
| 工具 hooks / runToolCall | ✅ | ✅ | ✅ before/after tool hooks、validateToolArguments/validateToolCall（pi-schema 风格 coercion/错误）、prepareArguments、argumentsError、onUpdate Promise 收集、afterToolCall structuredContent/terminate、missingToolError 边缘对齐 |
| 自动重试/退避 | ✅ | ✅ | ✅ Agent 重试 loop、`auto_retry_start/end`、`willRetry`、abort_retry、context_edit 省略失败尝试；provider 级 HTTP 重试（408/409/429/5xx/transport、`x-should-retry`、`Retry-After`/`Retry-After-Ms`/HTTP date、超 `maxRetryDelayMs` 快速失败、可中止退避）；压缩摘要复用 retry 配置并发出 `summarization_retry_scheduled/attempt_start/finished` |
| 上下文压缩 | LLM 摘要 + branch summary + 阈值/overflow + 自定义指令 | 对齐 | 🧪 LLM 摘要/更新/split-turn/文件跟踪/usage/auto/manual/overflow/modelOverrides/branch summary（RPC+TUI）已完成；extension custom compact `firstKeptEntryId`/`tokensBefore`、`session_compact_failed`、`session_before_compact cancel`、手动 compact 后台线程可 abort 已补齐；摘要调用强制 per-request cacheRetention=none 与独立 fresh sessionId；上游无 branchSummary 模型覆盖设置，branch summary 使用当前 active model（docs/compaction.md 已澄清） |
| Session v3 树/分支 | 完整 | 字节级对齐 | ✅ v3 读写、v1/v2 迁移、树/分支/上下文投影、fork/clone、stats、真实 pi session；label 编辑等非生成类型有限 |
| Session 文件格式边界 | 完整迁移/兼容 | 对齐 | 🧪 LF JSONL、CRLF 容忍、U+2028/2029、未知字段保留、真实 pi session；未跑全量上游兼容测试集 |
| Prompt history | 进程内 + TUI 搜索 | 跨 session 持久化 + Ctrl+R | ✅ `prompt-history.jsonl` 持久化/去重/1000 条裁剪；TUI Up/Down + Ctrl+R 历史选择器 + 前缀过滤 |
| Session import/导出 | `/import`、HTML/JSONL、share | 完整 + Markdown | 🟡 `--export` HTML/Markdown/JSONL、RPC `export_html`、`pi-cpp import <session.jsonl>`、prompt history 持久化；RPC prompt 已支持 `/share`/`/bug`/`/trust` 分发（复用 `share_session`/`buildBugReport`/`get_trust_status` 语义）；缺 `import -` stdin 导入、冲突合并策略、历史查询 RPC |

### 3. 工具系统

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| 默认工具 | read/bash/edit/write（+ 可选） | 对齐 | ✅ 默认 4 个；grep/find/ls 按设置/CLI 启用 |
| `bash` | reproc/流式/超时/取消/截断 | 对齐 + 平台 | ✅ 主路径完成，shellPath/commandPrefix + structuredContent；Windows 需 WSL/Git Bash |
| `read` / `write` / `edit` | 图片处理、fuzzy、diff/details | 对齐 | ✅ 图像 resize/EXIF/BMP/GIF 转换（可选 libpng/libjpeg/libwebp）；edit fuzzy/CRLF/BOM/Unicode、diff/patch；Unicode 路径候选 |
| `grep` / `find` | 外部/内置完整语义 | `ignore` 对齐 | 🟡 集成 vendored `mtgrep`/`fnd`（Linux 构建，JSON/glob/.git/截断；依赖系统 pcre2/lzma/zlib/liburing/jemalloc；无原生时回退内部实现；AGPL-3.0 约束） |
| `ls` | 排序/dotfiles/截断 | 对齐 | ✅ |
| `powershell` | ✅ | ✅ | 🚫 按用户决定暂不做 |
| `codemode` | JS 工具编排 | ✅ | ✅ 核心内置 `codemode` 工具（独立 worker 线程/QuickJS 运行时，硬超时、内存上限、工具/模型/搜索/存储 API、`codemode-store` 持久化，`--tools`/settings 可选、MCP codemode exposure 自动激活）；扩展 shim `createCodemodeExtension` 复用同一 worker |
| `tool_search` / deferred | ✅ | ✅ | ✅ BM25 工具搜索、按次加载、MCP/扩展 exposure；MCP lazy 延迟连接、动态 list_changed 刷新与缓存已实现；加载结果持久化到 session custom entry（`pi.tool-search-loaded`）并在启动/重载恢复；MCP 默认 codemode exposure（可配置覆盖） |
| JSON Schema 校验 | 完整 | 对齐 | 🟡 常用子集 + pi 风格 coercion + 格式化错误；支持 if/then/else、not、default、format、patternProperties、propertyNames、dependentRequired/dependentSchemas/dependencies、contains/minContains/maxContains、prefixItems、预加载外部 schema 的 URI/#fragment `$ref`、`unevaluatedProperties`/`unevaluatedItems`；支持 `$dynamicRef`/`$dynamicAnchor`（动态作用域栈、外部动态锚点）；支持 `ExternalSchemaResolver` 回调按需解析外部文档并缓存；内置 HTTP(S) resolver（3s 连接/5s 总超时、1MiB 上限、成功/失败均缓存、仅 http/https、拒绝 file/data/相对路径）已接入 Agent/RPC 工具有效性校验；不预抓取未引用远程文档 |
| CLI/settings 工具过滤 | ✅ | ✅ | ✅ `--tools/-t`、`--exclude-tools/-xt`、`--no-tools/-nt`、`--no-builtin-tools/-nbt`、`defaultTools`、modifier 语法 |
| 工具结果 details/structuredContent | 完整 | 对齐 | ✅ 已逐字段核对 read/edit/bash/grep/find/ls details 与上游一致；read 已按当前模型 input 输出 `imageUnsupportedByModel` 并修正图片成功/失败 structuredContent；bash structuredContent、MCP/扩展结构化结果基础；工具执行上下文支持 cwd/model，内建工具跟随当前会话/上下文 cwd |

### 4. 上下文、设置与项目信任

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| Context files | AGENTS/CLAUDE 全局+祖先链+worktree | 对齐 | ✅ 全局/祖先链、AGENTS override 优先、worktree shadow、`<project_instructions>`；上下文文件不受 trust 门控（上游一致） |
| SYSTEM.md / APPEND_SYSTEM.md | 完整分层 | 对齐 | ✅ 显式 CLI > `.pi-cpp` > `.pi` > 配置目录 > agent 目录；项目文件受 trust 控制 |
| Skills / Prompt templates | 完整 frontmatter/参数/发现/排除 | 对齐 | ✅ 主要能力、资源 `+path/-path/!glob` 排除、`/skill:` 与模板展开；项目资源受 trust 门控；部分上游元数据/扩展资源发现细节 |
| 项目 `.pi/settings.json` | 完整合并 | 对齐 | ✅ 用户/项目解析、trust gating、sessionDir 预读、嵌套对象合并、defaultTools/thinkingBudgets/compaction/retry/enabledModels/disabledProviders/transport/websocketConnectTimeoutMs 等 |
| 项目 trust | trust store + `--approve/-na` + defaultProjectTrust + TUI 提示 | 对齐 | ✅ trust store、`--approve/-na`、defaultProjectTrust、统一资源门控与 stderr 诊断；TUI `/trust` 选择器与启动期自动 trust 询问（未信任+敏感资源+无保存决定时自动弹选择器；已有决定仅提示） |
| Settings 覆盖 | ~50 键 | 对齐 + 额外 | 🟡 核心键、`transport`（Codex WebSocket 已实现，其他适配器仍 SSE）、`websocketConnectTimeoutMs`、资源数组、thinking/config、compaction/branchSummary；已补 packages 数组、builtin 扩展开关（`+/-builtin:`）、themes 路径/排除、`keybindings.json` 加载/legacy 迁移/诊断与 TUI keybindings 运行时（平台默认、动作匹配、冲突诊断、设置菜单与 `/reload` 热更新）、`bash.path` 旧键映射、codemode/retry/compaction/branchSummary/http/images 摘要与 `update_settings` 持久化；`/settings` 编辑菜单同步扩展；主题子系统明确不做，插件修改主题运行时直接抛错；仍缺部分完整设置分类 |
| `/reload` | 完整 reload | 对齐 + 扩展命令 | 🧪 settings/system/context/skills/prompts/extensions/MCP/auth/registry 重载、active 工具语义、RPC/reload prompt、`session_shutdown`/`session_start(reason=reload)` 事件；reload 同步 packages、builtin toggles、themes、keybindings（含诊断）与 settings 资源；TUI keybindings 运行时已接入热重载；主题子系统明确不做（插件改主题抛错） |

### 5. 扩展系统与 MCP

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| 扩展运行时 | JS/TS 扩展（Node/jiti） | QuickJS + Node | ✅ 内嵌 quickjs-ng + 自研 ts-strip + ESM/CJS/虚拟模块/Node 内建；QuickJS 宿主支持发现/trust/工具/命令/事件/UI/typebox/pi 虚拟模块；默认 `auto`（QuickJS 优先、加载失败整组回退系统 Node）；QuickJS/Node 严格模式；Node 后端支持无扩展名 TS 解析与 transform strip；静态导出审计 1161 文件 0 missing；真实 npm 抽样 30 包 27 loaded；examples 70/70 event_errors=0 |
| 扩展工具/wrapper | 完整 | 对齐 | ✅ QuickJS `registerTool`、exposure direct/deferred/codemode/hidden、`prepareArguments`、`wrapToolDefinition(s)`、嵌套 `ctx.executeTool`、`tool_call`/`tool_result` 钩子 |
| 扩展命令 | ✅ | ✅ | ✅ `registerCommand`、`ctx.ui`、命令返回 string/`{prompt}`/`{error}`、prompt/handled/error、get_commands/sourceInfo |
| 扩展 UI 协议 | 完整 ExtensionUIContext | 对齐 + 扩展 | 🟡 9 方法 + custom 行式面板、terminalInput、working indicator、footer/header、editor component/editorRender/editorEvent、autocomplete、paste/editor text/setToolsExpanded、theme/getAllThemes/getTheme/setTheme；RPC 下 pre-abort 信号短路、input timeout、默认 `notifyType` 省略、`setStatus`/`setWidget` 清除字段省略、`pasteToEditor` 委托 `set_editor_text` 等协议细节已对齐；TUI keybindings 运行时已补齐（SDK KeybindingsManager + TUI 输入/模态/设置/热重载）；主题运行时明确不做，插件修改主题直接抛错；仍无真悬浮/坐标焦点/鼠标/富组件（明确不做） |
| 扩展通用 API / SDK shim | 极大 | 对齐 | 🟡 pi-agent-core `Agent` 运行语义完整（队列/工具/hooks/streamProxy 真流式/onPayload/onResponse/provider 选项）；pi-coding-agent `AgentSession`/`createAgentSession`/`ModelRuntime`/`SessionManager`/ExtensionRunner/ModelRegistry/AgentSessionRuntime/compaction/skills/tool_search/trust 等可运行并通过宿主 `sdk.streamStart/Continue` 走真实流式后端；`onPayload` 改写请求体、`onResponse` 真实 HTTP 状态/头、sampling/cache/metadata/timeout 已透传；扩展事件已补 `message_end` 替换、`turn_end` boundary 草稿/continue、`provider_stream_event`、`user_bash` result 替换与 custom `operations` 执行、`ui_prompt_start/end`、`resources_discover` 消费；扩展 flags CLI、shortcuts TUI、activeTools 真实联动与 tree label rename 已补齐；`pi-durable` 已补 `configure`/`Harness`/`createFileStorage`/`createRegistry`/`registryReader`/`ConversationTranscript`/signal 与 `storage/memory`/`storage/jsonl`/`storage/sqlite`（SQLite 3.50.4 静态库 + `node:sqlite` DatabaseSync/StatementSync shim，schema v3 迁移）及 `.node` 入口；packages/settings API（Get/SetPackages、trust gating、resolve onMissing、update 检查）已补；`createMcpExtension` 已补资源 3 工具、`/mcp` 状态/重连/启停/exposure 管理与配置回写；工具元数据（promptSnippet/promptGuidelines/outputSchema/namespace/exposure/defaultActive/reachesTools）已透传，`tools.execute` 走参数校验与 before/after hooks；codemode 扩展执行改为独立 worker 线程/QuickJS 运行时（内存上限、硬超时、取消与宿主工具桥），MCP remove resource 清理/运行时 reserved 冲突已在 P0-7 补齐；SDK 子路径模块与 @mariozechner 别名及 `isModelType`/pi-ai utils/durable 全子路径/pi-codemode/pi-mcp 导出已补齐；阶段1 补 pi-codemode 全导出、pi-durable `MemoryStorage`/`UsageDoc`/`addUsage`/`recordUsage`/`createSession`、pi-ai `EventStream`/`InMemory*Store`/`ModelsError`/`providers/*`/`compat` 与 pi-images wasm、`InteractiveMode`/`physicalDependency`；`pi-durable` `env`/`env/node`、`images/fit`、`storage/sqlite/cloudflare`、`testing` 适配与 `pi-schema`/`pi-telemetry`/`pi-mcp` 扩展导出、`CombinedAutocompleteProvider` 已补齐；内建工具执行按 session/上下文 cwd 传递；`AgentSession` reload/extension bindings（`session_shutdown`/`session_start` 事件、settings/resource reload、事件重挂载）已补齐；type-only 导出仍由 ts-strip 剥离 |
| 实施安全/信任 | 项目扩展受 trust 限制、明确提示 | 对齐 | 🟡 项目 `.pi/extensions` 与项目 packages 按 trust 门控并输出诊断；旧 `.pi-cpp/extensions` 不再扫描；无沙箱，扩展按用户权限运行 |
| MCP stdio | ✅ | ✅ | ✅ 分页 tools/list、tools/call、env/cwd/timeout、JSONL 复用、自动重连/重新握手 |
| MCP Streamable HTTP | ✅ | ✅ | ✅ JSON/SSE、session/protocol header、headers/`!command`、provider auth Bearer、流内 ping/roots、重试、旧式 SSE 拒绝、自动重连 |
| MCP OAuth | 完整（discovery/DCR/CIMD/refresh） | 完整 + cache | 🧪 `mcp-auth.json`、RFC 9728/8414 discovery、DCR/预注册/CIMD 客户端（pi.dev 文档、server-specific 回调/文档、iss 场景、refresh）、PKCE 回调/粘贴、refresh/401 retry、`insufficient_scope` challenge 持久化与 step-up scope 合并（`pi mcp login`）、外部重新登录后下一轮自动重连（含启动 needs-auth）；真实 OAuth server 未实机 |
| MCP 配置/信任/生命周期 | 用户 + 项目 trusted、lazy/cache/重连、`/mcp` | 对齐 + cache | 🟡 项目 `.pi/mcp.json` + trust + `pi mcp` CLI + `get_mcp_status` + `/mcp`；lazy:true 延迟连接 + `mcp-cache.json` + `list_mcp_servers`/`list_mcp_tools`/`call_mcp_tool` + 动态 tools/list_changed 刷新 + 自动重连；`mcp list --json` 连接并输出 state/tools/resources/error/source/override 结构化报告；removeServer/runtime unregister 清理工具、缓存、状态与 meta 工具并避开 reserved 名；默认 codemode exposure（可配置覆盖） |
| MCP resources/prompts/sampling | 完整 | 对齐 | 🟡 resources 3 工具、prompts/list/get 工具、sampling/createMessage 经当前模型执行、elicitation/create 默认 decline/可扩展；prompts/list_changed 标记刷新；meta 工具按可用 server 动态增删；已支持 MCP codemode exposure；仍缺 MCPApps UI 渲染 |

### 6. CLI、RPC、生态与 TUI

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| 运行模式 | interactive/print/json/rpc（ACP 外部） | + ACP | ✅ text/print/json/rpc + FTXUI 交互 TUI（桥接 RPC 子进程）；🚫 ACP |
| RPC 命令 | 33 命令 + 扩展 UI | 33 + 额外内置命令 | ✅ 文档 33 命令 + 扩展 UI + `reload`/`update_settings`/`share_session`/`set_project_trust` 等；`scripts/rpc_conformance.py` + 6 组 fixtures 覆盖全部 33 命令、错误路径、扩展 UI 全量/取消与异步队列/取消恢复（支持 ui_responses 取消映射、delayed/await_settle 与 prompt error 立即 settle）并纳入 ctest；`@earendil-works/pi-coding-agent/rpc-entry` 与 `RpcClient` SDK 兼容（事件监听、请求超时、退出错误、JSONL LF/U+2028 行读取）已补齐；真实 provider/高级字段未全面验证 |
| CLI 会话 | `-c/-r/--fork/--session/--session-id/--session-dir` | 对齐 | ✅ 含 pty `--resume` 选择器、跨项目提示/`--fork`、`@path` 文本/图片附件；TUI `/resume`、`/session`、`/tree` |
| 内建斜杠命令 | 完整集合 | 完整 + 额外 | 🟡 RPC prompt 分发 `/help /reload /compact /model /thinking /name /new /status /export /mcp /settings /copy /login /logout /share /bug /trust`；TUI 本地 `/model`/`/thinking`/`/session`/`/resume`/`/tree`/`/settings`（可编辑）/`/mcp`/`/copy`/`/export`/`/fork`/`/clone`/`/logout`/`/login`/`/share`/`/bug`/`/trust`/Ctrl+R（支持前缀过滤）；RPC `/trust` 只读状态（持久化写入仍走 `set_project_trust`/TUI 选择器） |
| 生态 CLI | auth/mcp/packages 等 | 额外 sessions/stats/doctor/completion/extensions/usage/import/run limits/output-schema | 🟢 sessions/stats/doctor/completion/--export/auth/mcp/packages/extensions/import/run limits/output-schema、本地 `usage`/`share`/`bug`/`update`；缺线上订阅额度、Radius 上传、远程自更新；已完成 deb/rpm/tar 与 Windows ZIP 发布包；提供 `scripts/install.sh` + CMake install |
| Packages | npm/git/本地完整包管理 | 完整 + 市场 | 🟡 直接复用原版 pi-agent 扩展 package（settings `packages` + npm/git/本地目录 + `pi.extensions`）；解析/安装/更新/onMissing/临时刷新/离线/autoload delta/pinned 跳过已补齐；仍无 marketplace 与真实远端全量验收 |
| Prompt history | 进程内 + TUI | 持久化 + Ctrl+R | ✅ `prompt-history.jsonl` 持久化/去重/1000 条裁剪；TUI Up/Down + Ctrl+R 历史选择器 + 前缀过滤 |
| Themes | ✅ | ✅ | 🚫 明确不做运行时子系统，默认主题；插件/扩展修改主题运行时（noopTheme 变更、ctx.ui.setTheme、resource themePaths）直接抛错崩溃 |
| TUI | 完整 | 对齐 + 扩展 | 🟡 流式对话/工具/状态、Markdown、多行输入、选择器、扩展 UI/行式 custom 面板/编辑器、stderr 捕获、`/settings` 可编辑菜单、`/mcp`/`/copy`/`/export`/`/fork`/`/clone`、`/login` 交互登录、tree leaf 切换与 branch summary UI、Ctrl+R 历史选择器+前缀过滤、Kitty/iTerm2/半块图片与分类器展示、`/share` HTML/gist、`/bug` 本地报告、`/trust` 交互授权与启动期自动 trust 询问、括号粘贴/鼠标滚轮/PageUp/PageDown、keybindings 运行时（默认+平台覆盖、legacy 迁移、动作匹配、冲突诊断、设置菜单与热重载）；缺真悬浮/坐标焦点/完整主题组件库/富编辑器（明确不做）与粘贴图片/终端实机验收 |
| 会话/扩展事件 UI | 完整 | 对齐 | 🟡 扩展 UI confirm/select/input/editor/notify/setStatus/setWidget/setEditorText/custom/terminalInput/working/header/footer/editor/autocomplete 已接入；keybindings 完整运行时已补，主题子系统明确不做（插件修改抛错）；缺真 overlay |

### 7. 工程化与平台

| 能力 | pi 1.11 | pi-rust | pi-cpp 当前 |
| --- | --- | --- | --- |
| 构建/依赖 | Node/npm | Cargo + 大量 crate | ✅ C++17/CMake + FetchContent simdjson/asio/ftxui/quickjs-ng/sqlite3 3.50.4（`cmake/`，SHA256 锁定；quickjs-ng 为上游原版，SQLite 为 public domain amalgamation）+ vendored reproc/ts-strip/node-js + 内置 fd/ripgrep 二进制（可选 OpenSSL/PNG/JPEG/WebP）；无 JS 依赖 |
| 测试 | 大型 vitest + 真实 fixtures | 大规模测试 + 每日 parity | 🟡 ctest **15/15**（含 sse/js_module/js_loop/ts_strip/keybindings/pi_ext/js_runtime/core/agent/tools/session/ai_mock_sse/rpc/rpc_conformance/rpc_upstream_parity）；`portable` 标签覆盖 11 项；`compare_rpc.py --baseline` 离线 0 diff；新增 E3 终端协议 9 组、E2/E6 dry-run 脚本测试；`.github/workflows/ci.yml`（Linux 全量 + Debian 12 打包/tar + Windows MSVC portable/ZIP）；真实 provider/MCP 凭据 wire fixture 待补 |
| 跨平台 | Linux/macOS/Windows/Termux 完整 | 完整 | 🟡 代码按跨平台编写；GitHub Actions Linux/Windows/Debian 12 CI 已通过（Windows MSVC portable 11 项、Linux 全量 15 项）；macOS 构建已按需求移出 CI、实机未验收；Windows 无 PowerShell/Node 子进程（用 WSL/Git Bash）；内置 fd/rg 覆盖 Linux/Windows/macOS arm64 |
| 分发/安装/更新 | npm/安装脚本/Nix/更新 | 安装脚本/Homebrew/更新 | 🟡 CMake install + `scripts/install.sh` + `pi-cpp update`（配置命令/本地 packages）；阶段1 已完成 Linux deb/rpm/tar.gz 与 Windows ZIP 发布包；无 Homebrew/npm 配方/内置远程自更新 |
| 公共 SDK/ABI | TypeScript SDK | 扩展 SDK + C ABI | 🟡 C++ 静态库分层可复用，无稳定公共 SDK/ABI 文档 |
| 真实 key/账号验收 | — | 持续 parity | ❌ 等待用户执行；当前以 mock/logic 验证为主 |

## 三、主要剩余差距（优先级）

### P0：可作为日常完整替代的关键收口
- **真实 provider/账号验收**：OpenAI/Anthropic/Google/Copilot/Azure/Vertex/Bedrock/Cloudflare/llama.cpp
  的真实 key、OAuth 与 wire 行为仍以 mock 验证为主；运行 `scripts/real_provider_e2e.py` 执行真实
  key 验收，模型目录 live pi.dev 刷新与账户列表待实机验证。
- **扩展 SDK/宿主剩余运行面**：`runToolCall` 边缘语义（并行/错误/校验特例）。
  DefaultPackageManager 复杂 package 依赖解析已增强（temporary/builtin/offline/autoload delta、npm/git 批量更新与缺失依赖修复、update 匹配建议）；
  Node 后端嵌套扩展工具 `ctx.executeTool` 已改用宿主异步桥（`hostCallAsync`/`hostResultAsync`）支持；
  `pi-durable` 已补齐完整 Storage/IndexedDB/store 适配与复杂任务调度
  （defineTask/defineSignal、phases/checkpoint、waiting/join policy、sleeping/signal、abort、重试/重启、任务图）。
  本批已补齐 extension storage/packages API、`pi-durable` 文件/SQLite 持久化（configure/Harness/storage/registry/transcript/signal、`storage/sqlite`、`storage/memory`、`storage/jsonl` 及 `node:sqlite` shim）、
  `createMcpExtension` 资源工具与管理器（状态/重连/启停/exposure/配置回写）、
  工具元数据透传、`tools.execute` 完整校验与 hooks、codemode 扩展独立 worker 隔离/内存上限/硬超时执行（工具/模型注入与嵌套调用）；此前扩展 flags CLI、shortcuts TUI、
  `setActiveTools` 真实联动、tree label rename、`user_bash` custom operations、SDK helpers 与 `appendUsage` 均已落地。
- **MCP 剩余**：MCPApps UI 渲染（明确不做）、真实 OAuth/MCP 服务实机验收；核心 codemode 工具与
  MCP 默认 codemode exposure 已补齐；CIMD、step-up scope 合并、外部重新登录自动重连、`removeServer` 清理、reserved 冲突与
  `mcp list --json` 结构化字段已在 P0-7 补齐。
- **Node 后端/扩展运行边界**：Windows 后端与 socket/server 能力、worker 完整 IPC/worker 语义、
  HTTP chunked/keep-alive；`tls.connect`/常用 crypto/非 IPC fork/X7 watch 已在阶段2补齐；
  `@onkernel/browser-loop` 的 `sharp` 原生平台依赖。
- **文档/验收**：E3 终端协议自动矩阵（9 组）与 [terminal-acceptance.md](docs/terminal-acceptance.md) 已完成；真实终端 PTY（Kitty/iTerm2/macOS/Windows）与真实 npm 运行时抽样仍需实机扩面。

### P1：核心行为与兼容性边缘
- 协议/provider 细节：高级 compat 字段、prompt caching/grammar/sampling 全矩阵的剩余边缘
  （OpenAI thinkingFormat 全量、Google/Azure 其他细节、Cloudflare/Bedrock 其他边缘）、
  provider 错误分类剩余边缘（Azure/Google 错误边界）；Cloudflare/Bedrock cache/strict 与
  Anthropic/Bedrock strict-tool fallback/response-failure 诊断已在后续批次补齐。
- 压缩/分支：branchSummary 模型覆盖、摘要调用强制 disable prompt cache、provider 级重试更多边界。
- 扩展事件剩余：packages 复杂依赖解析/临时刷新/离线/autoload delta/pinned 跳过已补齐；marketplace 与真实远端 npm/git 实机验收仍待完成。
- 模型/设置边缘：`packages` 设置数组、`builtin:` 扩展名、`themes`/`keybindings.json` 与 `/reload` 同步已补；keybindings 运行时已补；主题子系统明确不做（插件修改主题运行时抛错）；仅剩 TUI settings 完整分类；`bash.path` 旧键、扩展 codemode/retry/compaction 摘要与 `/settings` 编辑菜单已补。
- TUI：粘贴图片、终端实机验收、扩展 select 搜索框/长列表交互。

### P2：工程化与生态
- 复用原版 pi-agent packages：settings `packages` 解析、npm/git/本地目录安装与 `pi packages` CLI、`DefaultPackageManager` 语义已完善（仍无 marketplace/内置远程更新）。
- Windows 实机验证（GitHub Actions MSVC portable CI 已通过；macOS CI 已按需求移除）、AGPL 合规说明与可选后端构建说明。
- 阶段1 已完成 deb/rpm/tar.gz 与 Windows ZIP 发布包及 release CI；真实网络模型目录刷新、线上订阅额度/Radius 上传仍待做。
- 稳定 C++ AgentSession SDK / 公共头文件 / ABI 文档、扩大 parity fixtures/性能稳定性测试。

## 四、明确不做 / 当前约定延后

- ✅ **JS/TS 扩展运行时**：内嵌 QuickJS 直接兼容 pi-agent 扩展，并支持默认 `auto` 回退系统 Node
  （方案：`docs/plan-quickjs-extensions.md`；实现/限制见 `docs/pi-extensions.md`）。
- 🚫 **Themes**：永久不做运行时子系统；TUI 使用默认主题；插件/扩展修改主题运行时（noopTheme 变更、`ctx.ui.setTheme`、resource `themePaths`）直接抛错崩溃。
- 🚫 **ACP 模式**：永久不做；保留 interactive/print/text/json/rpc。
- 🚫 **native 扩展协议**（pi-rust native-protocol.md）：不做（`pi.native` 仅输出不支持诊断）。
- 🚫 **PowerShell 工具**：按用户决定暂不做；Windows 用户使用 WSL 或 Git Bash。
- ✅ **核心 codemode JS 工具**：已内置 `codemode` 工具与独立 worker 运行时，支持工具/模型/搜索/存储与 MCP codemode exposure；不再列为不做项。
- ✅ **原版 pi-agent 扩展 package 包**：直接复用（settings `packages` + npm/git/本地目录 + `pi.extensions`）；自研 `pi-package.json` 已废弃（2026-12-27）。
- ✅ **MCP 默认 exposure**：已改为 codemode（可配置 `direct`/`deferred`/`hidden` 覆盖）；MCPApps UI 仍明确不做。
- ✅ **RPC 模式 SDK 兼容**：`@earendil-works/pi-coding-agent/rpc-entry` 与 `RpcClient` 已补齐，全量 RPC conformance fixtures 已接入 ctest；不再列为明确不做。
- ✅ **Linux/Windows CI**：GitHub Actions Linux 全量 + Debian 12 打包 + Windows MSVC portable 已远端通过；macOS CI 已按需求移除，Windows 实机人工验收仍待。

## 五、后续计划（建议顺序，2027-01-02 更新）

> 2027-01-02 用户确认：不实施“全部扩展迁移 Node + 每插件 `vm` + 预编译内置 JS 扩展 + 删除 QuickJS”改造，维持 QuickJS 自包含 + Node 兜底策略。当前无未闭环 P1 代码差距。

1. **真实外部验收（P1，待用户提供凭据/服务）**：按 `docs/acceptance-runbook.md` 完成 `E2` 真实 provider E2E（至少一个非 DeepSeek provider）与 `E6` 真实 MCP/OAuth；脚本先 `--dry-run`，结果记入 `Done.md`/`docs/parity-status-2026-12-29.md`。
2. **扩展长尾兼容（P2，按真实需求触发）**：针对实际失败的扩展做定向 smoke/audit 和最小修复；复杂扩展提示切 `--extension-runtime node`；不扩写 QuickJS 到 100% Node API，不原生化 chord/durable/telemetry。
3. **暂缓项（需用户确认）**：模型目录按需加载（需处理 `ModelRegistry` 指针稳定性）；marketplace/远程自更新/Homebrew/npm 分发；macOS CI/安装包；Windows 原生 Node 扩展后端。
4. **可选工程加固**：macOS/Windows Terminal 实机验收、更大规模 parity fixtures、长时间稳定性/性能；Linux/Windows/Debian CI 与打包已通过。
5. **交接规则**：每次改动更新唯一状态源 `docs/parity-status-2026-12-29.md`，追加 `Done.md`；文档与验证命令保持一致。

## 六、测试与验收现状

- 构建：`cmake -S . -B build && cmake --build build -j4`（Linux 无告警）。
- 测试：本地 `ctest` 注册 **23 项**（CI 注册 21 项）；GitHub Actions CI 全绿（2027-01-02 用户确认）。
  本容器无 PTY/SSL 证书环境时按需排除受限用例并在 CI 复跑；最新逐项状态见 `docs/parity-status-2026-12-29.md`。
- RPC 结构对比：`scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp` 默认 mock 场景
  **6 records structures match（0 diff）**。
- 协议/网络 mock：`tests/mock_http_test.py`（含 RFC6455 WebSocket Codex、OAuth、MCP HTTP/stdio、
  Azure Entra、Bedrock STS 等路由）。
- 扩展验收：`python3 scripts/smoke_pi_examples.py --runtime quickjs` → 70/70、event_errors=0；
  `python3 scripts/audit_pi_ext_exports.py /tmp/optpkgs` → 1161 文件 0 missing；
  `scripts/smoke_pi_npm.py --runtime-smoke` 覆盖 pi-lens/pi-web-access/pi-subagents/pi-intercom/
  pi-mcp-extension/pi-context-view 等运行级 smoke。
- TUI 覆盖：`tests/rpc_test.py::test_tui_bridge` 通过 PTY 覆盖启动/流式/选择器/Markdown/多行/
  bracketed paste/鼠标滚轮/PageUp/PageDown/Kitty+iTerm2 转义/扩展 UI/登录/分支摘要/图片分类器/
  分享/bug/trust/设置编辑/Ctrl+R 前缀/会话恢复；未覆盖真实 provider/账号、Windows/macOS 实机、
  完整上游 parity fixtures、高并发/长期稳定性/性能。

---

## 2026-12-30 进度更新（批次 J：`A3` cache warming + `S6` notices + `A6` billing/Radius）

> 现行状态来源见 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)；
> 本节只是本文件矩阵的增量同步。

- **`A3` prompt cache warming（已完成）**：扩展 shim 的 `evaluateCacheWarming`/`getCacheWarmingDelayMs`/
  `getPromptCacheTtlMs`/`isCacheWarmingReplayable`/`getCacheWarmingRequestOptions` 及常量恢复上游精确实现；
  C++ 主机新增 `off`/`streaming`/`idle` 调度、TTL/安全期限/上下文校验、warm 请求（`maxTokens=1`/
  `disableContinuation`/`maxRetries=0`）、`cache_warm` usage 持久化、扩展 `cache_warming_decision` 覆写；
  新增 RPC `get_cache_warming_status` 供 TUI `/session` 展示。矩阵中「prompt cache warming 未实现 /
  shim 恒假」一条**就此收口**。
- **`S6` notices/settings（已完成）**：`notices` 四键默认/校验/暴露、全局 `cacheWarming` 设置、
  旧 `showCacheMissNotices` 迁移（显式 `notices.*` 优先、落盘删除旧键）、TUI `/settings` 行与
  `session_notice` 展示（cache warming 连续合并累计成本、cache-miss/compaction-cost/branch-summary-cost/
  reasoning-drop 通知）。矩阵中「notices/showCacheMissNotices 未实现」一条**就此收口**。
- **`A6` billing / Radius（已完成，按上游实际范围）**：`core/billing.ts` + `core/radius.ts` 语义——
  仅 2xx、仅 `api=="pi-messages"` 读取 `x-radius-credit-pool`、严格 `plan`/`payg`、`plan→payg` 警告、
  标签 `(sub)`/`(payg)` 与 `kimi-coding`/OAuth 订阅判断、TUI footer/状态展示；上游不存在 provider composer，
  不做。矩阵中「缺 radius billing（credit pool 标签）」一条**就此收口**。
- **验证**：`ctest --test-dir build --output-on-failure -E rpc_upstream_parity` **14/14 通过**
  （`rpc` 101.45s、`rpc_conformance` 2.52s）；新增 `test_cache_warming_and_notices`、
  `test_notices_settings_migration`、`test_compaction_cost_notice`、`test_billing_labels_and_radius_pool`；
  `pi-cpp-test-pi-ext`/`pi-cpp-test-agent`/`pi-cpp-test-session` 通过。`rpc_upstream_parity` 仍因本机
  上游 `pi` 环境问题未通过。Reasoning-drop 通知的 provider diagnostic 生成仍是既有边界；
  `--no-session` 下 cache-miss 历史不落内存条目（既有行为）。
- **下一批**：`T6`+`S10` 继续暂缓；`E3`/`E4`（终端实机/发布物）、`E2`/`E6`（需真实凭据）。

---

## 2026-12-30 进度更新（批次 I：`S9` `/share` 目标分支 + `C3` `pi config` + `A4` usage 汇总模型）

> 现行状态来源见 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)；
> 本节只是本文件矩阵的增量同步。

- **`S9` `sessionShareDestination` 与 `/share` 分支（已完成）**：新增设置（`auto`/`gist`/`radius`），
  `/share` 按该设置分支，Radius 上传走 `POST <gateway>/v1/artifacts`。
  矩阵中「`sessionShareDestination` 未实现、`/share` 无自动/radius 分支」一条**就此收口**。
- **`C3` `pi config` 资源开关（已完成）**：新增 `pi config [-l/--local] [-a/--approve] [-na/--no-approve]
  [--json]`，列出并切换 extensions/skills/prompts/themes 资源。矩阵中「无 `pi config` 子命令」一条**就此收口**
  （上游的全屏 TUI 在 pi-cpp 用行式交互实现，包内资源切换未做）。
- **`A4` `usage` 汇总模型（已完成）**：新增独立的 usage totals 模型与按模型分组的成本分解，
  `get_session_stats` 不再内联累加。矩阵中「缺 `usage` 汇总模型」一条**就此收口**。
- **验证**：全量 `ctest` **15/15 通过**（401.1s）；新增 `testUsageTotals`、
  `test_session_share_destination`、`test_pi_config_cli`。
- **下一批（批次 J）**：`A3`+`S6`（prompt cache warming）、`A6`（按上游实际范围）。

---

## 2026-12-29 进度更新（批次 H：`T5` `/scoped-models` 交互子集 + `T2` 图片粘贴 + `T4` `/bug` 流程）

> 现行状态来源见 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)；
> 本节只是本文件矩阵的增量同步。

- **`T5` `/scoped-models` 交互子集（已完成）**：导出集合改为「全选（null）/ 有序列表」双态（顺序即
  Ctrl+P 轮询顺序）；补齐搜索过滤、`app.models.enableAll`/`clearAll`/`toggleProvider`/
  `reorderUp`/`reorderDown`/`save`；scope pattern 支持 `provider/id`、`provider/*` 与 thinking 后缀；
  新增 `alt+↑/↓` 键位识别。矩阵中「`/scoped-models` 选择器只实现 Enter 切换」一条**就此收口**。
- **`T2` 剪贴板/终端图片粘贴（已完成）**：`app.clipboard.pasteImage`（Ctrl+V）按「文件路径 → 图片 → 文本」
  读取系统剪贴板（Wayland/X11/macOS/Windows），图片经 `images.fit` 同一条图像管线校验后落盘为临时文件；
  另支持终端内联图片（iTerm2 OSC 1337）。矩阵中「图片粘贴未实现」一条**就此收口**。
- **`T4` `/bug` 流程（已完成）**：consent → 是否带 transcript → 可选 LLM 摘要 → **本地 zip 导出**；
  **上传服务按范围决定不做**，交付方式只保留「导出为 zip」并给出明确离线提示；
  `--json` 保留旧的单文件报告路径。矩阵中「`/bug` 无提示/无 zip/无上传」一条**就此收口**。
- **验证**：全量 `ctest` **15/15 通过**（333.2s）；`tests/rpc_test.py` 新增 3 个 PTY 用例
  （`/scoped-models` 交互、剪贴板与终端图片粘贴、`/bug` zip 导出）。
- **已知 flaky（既有）**：`rpc_conformance` 的 `06_async_queue_cancel_recovery` 夹具存在时序竞争，
  在 HEAD 上同样约 1/5 概率失败，非本轮引入。
- **下一批（批次 I）**：`S9`、`C3`、`A4`（`T6`+`S10` 暂缓）。

---

## 2026-12-29 进度更新（批次 G：`X11` enum/namespace 代码生成 + `E1` 基线可复现）

> 现行状态来源见 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)；
> 本节只是本文件矩阵的增量同步。批次顺序由用户确认为 **G → H → I → J**，本轮完成批次 G。

- **`X11` ts-strip `enum` / 运行时 `namespace`（已完成）**：
  - `enum` 按 `tsc` 形状生成运行时对象（`var E; (function (E) { E[E["A"] = 0] = "A"; })(E || (E = {}));`），
    支持数值/字符串/混合成员、字符串成员名、`const enum`（保留运行时对象，同 swc/esbuild/Node）、
    初值常量折叠（含一元/二元运算与引用前序成员）。
  - 运行时 `namespace` 生成 IIFE 包装，支持嵌套、点号 `namespace A.B.C`、`module Foo {}`；
    导出成员按 `tsc` 语义上提为 `N.x`（`export const/let/var`）、`N.f = f;`（`export function/class`）、
    `E = N.E || (N.E = {})`（`export enum`）；`export interface` / `export type` 为纯类型，擦除。
  - 命名空间体内对导出变量的引用重写为 `N.<name>`（含对象简写属性 `{ x }` → `{ x: N.x }`）；
    类型位置、属性访问、对象键、类成员名不误改写。
  - 矩阵中「ts-strip 不支持 `enum` / 运行时 `namespace`」一条**就此收口**；
    decorator 与 JSX 仍为显式诊断后回退 Node（范围决定：不做）。
  - 遗留：导出变量被内层作用域遮蔽时报诊断而非精确处理（实测 pi 生态扩展 `namespace` 用量为 0）。
- **`E1` `compare_rpc.py` 基线可复现（已完成）**：仓库内提交上游 pi 1.11.0 录制基线
  `tests/fixtures/rpc-baseline/default.json`；`compare_rpc.py --baseline` 离线对拍；
  `scripts/install_pi_baseline.sh` 为可选刷新脚本；新增 `rpc_upstream_parity` ctest。
  矩阵中「基线不可复现 / 无录制 fixtures」一条**就此收口**。
- **验证**：全量 `ctest` **15/15 通过**（301.3s）；`tests/test_ts_strip.cpp` 新增 9 个用例 +
  10 个 codegen 夹具（与 `tsc 5.9` 输出 compact 差分）；`tests/test_js_module.cpp` 新增 QuickJS
  端到端用例（`enum`+`namespace` 生成代码实际执行并校验运行时值）；Node 22 行为对拍 10/10 一致。
- **测试环境注记**：无 `/dev/pts` 的容器中直接跑 `ctest` 会得 12/15（`ai_mock_sse` 需禁用代理、
  `rpc` 需 devpts、`test_run_limits_and_output_schema` 需 `< /dev/null`）；
  用 `unshare --user --map-root-user --mount` + `mkdir -p /dev/pts` + 挂载 devpts + 禁用代理 +
  `< /dev/null` 可复现 15/15。
- **下一批（批次 H）**：`T5`（`/scoped-models` 交互子集）、`T2`（剪贴板/终端图片粘贴）、
  `T4`（`/bug` consent + transcript + 摘要 + **本地 zip 导出**，**不做上传服务**）。

---

## 2026-12-29 进度更新（批次 A1/A2/E5：嵌套工具调用、AgentOptions 钩子、C++ SDK 文档）

> 现行状态来源见 [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)；
> 本节只是本文件矩阵的增量同步。

- **`A1` 嵌套工具调用（已完成）**：C++ agent 层新增 `NestedCallRecorder` / `NestedToolCallRunner`
  （`src/agent/{include/pi/agent,src}/nested_tool_calls.{hpp,cpp}`）。子调用走完整工具管道
  （参数校验 + before/after 钩子，钩子上下文带 `parentToolCallId`），id 为 `<parent>/<n>`，
  发射带 `parentToolCallId` 的 `tool_execution_start/update/end`，按上游 `NESTED_CALL_LIMITS`
  截断并标记 `complete=false`，子调用 usage 经 `combineUsage()` 汇总到父 tool result。
  `ToolResultMessage.nestedCalls` 序列化进 session（读取端向后兼容旧会话）。
  `parentToolCallId` 全链路透出（C++ 事件 → RPC 事件流 → 扩展事件 → TUI 缩进渲染）。
  `rpc.cpp` 的 `tools.execute` 宿主桥改为 `Agent::executeNestedToolCall()`。
  此前矩阵中「嵌套工具调用 `parentToolCallId`」与「扩展 SDK 宿主剩余运行面」的
  `ctx.executeTool` 语义缺口就此收口。
- **`A2` `AgentOptions` 钩子下沉（已完成）**：C++ 库补 `convertToLlm` / `transformContext` /
  `prepareRequest` / `finishTurn` / `prepareNextTurn` / `prepareNextTurnWithContext` /
  `transport` / `identity` / `maxRetryDelayMs`，全部可选（缺省走内置 `toChatMessage()`，
  不破坏现有调用方），双 `prepareNextTurn` 变体齐备且 with-context 优先；循环按上游语义编排；
  钩子契约「不得抛异常」，实现捕获并回退默认行为。此前矩阵中「仅 JS shim 有」的状态已消除。
- **`E5` C++ SDK 文档（已完成）**：新增 [`docs/sdk.md`](docs/sdk.md)，覆盖全部五层公开头、
  依赖方向、线程模型、嵌套调用与循环钩子语义、ABI/稳定性约定。矩阵中「稳定 C++ AgentSession SDK /
  公共头文件 / ABI 文档」的文档部分就此收口（ABI 跨版本稳定性仍按文档约定不做承诺）。
- **范围决定（用户确认）**：
  - `T4` **不做 bug 上传服务**，`/bug` 只做 consent / transcript / 摘要 / **zip 本地导出**。
  - `X11` **只补 `enum` + 运行时 `namespace`**；decorator 与 JSX 保持显式诊断。
  - 部分完成项保持现状并标注：`S7`（`anthropicExtraUsage`）、`S5`（树选择器搜索/折叠）、
    `S12`/`C1`/`C2`（主题与 fullscreen 视觉 no-op）。
  - `E2`/`E6` 无真实凭据，只能 `--dry-run`。
- **验证**：全量 `ctest` **14/14 通过**（309.7s）；`tests/test_agent.cpp` 新增 11 个用例；
  `tests/rpc_test.py::test_nested_tool_calls` 端到端通过；`audit_pi_ext_exports.py`
  仍为 250 模块 / 0 missing / 30 stubs。
- **测试环境注记**：无 `/dev/pts` 的容器中直接跑 `ctest` 会得 12/14（`ai_mock_sse` 需禁用代理、
  `rpc` 需 devpts、`test_run_limits_and_output_schema` 需 `< /dev/null`）；
  用 `unshare --user --map-root-user --mount` + 禁用代理 + `< /dev/null` 可复现 14/14。

---

## 2026-12-25 进度更新（本文件前期矩阵的部分缺口已补齐）

以下能力在前期矩阵编写后已完成，后续新会话请同时参考 `ToDo.md` / `Done.md` 与 `docs/`：

- **Native packages**：`pi-package.json`、本地目录/归档（`.zip`/`.tar`/`.tar.gz`/`.tgz`）、
  user/project 双作用域、冲突 user 优先并诊断、trust 门控、`pi packages` 与
  `pi extensions` CLI、config/reload/doctor/completion 集成；`docs/packages.md`。
- **三增强插件包夹具**：`examples/packages/{billion-context,pi-caveman,pi-squeeze}`；
  session 压缩与全局提示注入仍内置，`pi-squeeze` 通过包内 QuickJS extension 的
  `tool_result` 钩子实现。
- **Session import 与 prompt history 持久化**：`pi-cpp import`、`prompt-history.jsonl`
  （目录锁/原子写、去重、1000 条裁剪、启动合并）；`docs/import-and-history.md`。
- **Run limits / output-schema**：`--max-turns`、`--max-cost`、`--output-schema`（one-shot 校验+重试）；
  `docs/run-limits.md`。
- **内建斜杠命令**：RPC prompt 分发 `/help /reload /compact /model /thinking /name /new /status`；
  `docs/slash-commands.md`。
- **扩展事件 API（QuickJS，M4 更新）**：`pi.on` 订阅；观察型（session_start/shutdown、
  AgentEvent、model_changed、thinking_level_changed、resources_discover、user_bash、
  after_provider_response、自定义事件）与同步拦截（input、tool_call、tool_result、
  before_provider_request、before_provider_headers）；`docs/extension-events.md`。
- **TUI Phase 5 最小可用**：`src/runtime/src/tui.{hpp,cpp}` 通过子进程桥接 `--mode rpc`，
  流式消息/工具/状态、slash 建议与复用、输入历史、扩展 UI 模态、Esc/Ctrl-C abort/退出；
  FTXUI 由 FetchContent 引入（`cmake/ftxui.cmake` + `cmake/patches/ftxui` overlay）并链接；`test_tui_bridge`；`docs/tui.md`。
- **TUI 完善批次**：本地选择器（`/model`、`/thinking`、`/session` 信息面板、`/resume` 会话列表 + `--resume`、`/tree` 只读树）、Markdown 基础渲染（标题/列表/引用/围栏代码/行内粗体与代码）、多行输入（Enter 发送、Ctrl+J/Shift+Enter 换行）、扩展 UI select 分页滚动、子进程 stderr 管道捕获与 `stderr:` 通知、对话区按时间顺序滚动；`test_tui_bridge` 覆盖；`docs/tui.md`。
- **统一项目 trust 门控**：项目 `.pi/extensions`、`.pi`/`.pi-cpp` `skills`/`prompts`、
  祖先 `.agents/skills`（排除 `~/.agents/skills`）及 native packages 均仅在受信任时加载；未信任时
  跳过并在 stderr 输出 `pi-cpp: trust: ...` 诊断；`extensions` CLI 同步门控；上下文文件按上游
  pi 1.11 行为不门控；`test_project_trust_gating` 覆盖；`docs/project-settings.md` / `docs/extensions.md`。
- **图像/分类器接入 RPC 与工具**：新增 `media_tools.{hpp,cpp}`；RPC `generate_images`/`classify`
  （模型选择、context/顶层字段、错误与超时/元数据校验）与 Agent 工具 `generate_images`/`classify`
  （仅在配置了 image/classifier 模型且 provider 未禁用时注册，保留名称防扩展冲突）；
  `test_media_rpc_and_tools` 覆盖；`docs/media-tools.md`。
- **TUI/斜杠/生态/工具细节批次**：TUI 新增 `/settings`、`/mcp`、`/copy`（OSC52）、`/export`、
  `/fork`、`/clone`、`/logout`、`/login` 指引、tree leaf 切换（RPC `switch_leaf`）、Ctrl+R
  历史选择器；RPC 新增 `/export`（html/md/jsonl）、`/mcp`、`/settings`、`/copy`、`/logout`、
  `/login` 指引与 `get_mcp_status`、`switch_leaf`；`pi mcp list --json`；
  `pi-cpp usage/share/bug/update` 命令、CMake install + `scripts/install.sh`；
  JSON Schema 校验新增 `if/then/else`、`not`、`default`、`format`、`patternProperties`，
  `bash` 增加上游字段对齐的 `structuredContent`；`docs/install.md`、`docs/tui.md`、
  `docs/slash-commands.md`、`docs/ecosystem-cli.md`、`docs/tool-validation.md`、`docs/mcp.md`。
- **TUI 留尾批次 1（2026-12-25 完成）**：`/login` 完整交互（provider 选择/OAuth/API key/后台线程/
  成功 reload）、tree 分支摘要 UI（RPC `switch_leaf` 接 branch summary + 自定义 prompt）、
  图片/分类器展示（`terminal.showImages`/`imageWidthCells`，半块缩略图 + classify 格式化）、
  `/share`/`/bug` 斜杠入口（`share_session` / `buildBugReport`）、`/trust` 交互授权
  （`get_trust_status`/`set_project_trust` + `ProjectTrustStore::getEntry/setMany`）；详见
  `Done.md` 与 `docs/tui.md`。
- 仍待完善/未做：**TUI 剩余**：设置编辑菜单、Ctrl+R 前缀过滤、启动期 trust 自动询问、
  Kitty/iTerm2 原生图片协议、鼠标/粘贴优化；图片/分类的扩展/codemode 高层入口；部分 provider
  高级 compat/Azure `openai-completions`/Entra；QuickJS 冻结扩张后的剩余边界（Node 后端
  Windows、dgram/http2/WebAssembly 等默认由系统 Node 兜底、worker 完整语义、受限网络下未完成的 npm 依赖安装）；
  MCP CIMD/list_changed/step-up/prompts/sampling；线上订阅额度/Radius 上传/远程 packages/
  预编译发布；Windows/macOS 实机与真实账号验收。

---

## 2026-12-26 进度更新（Node API 补全 / npm 抽样 / MCP 链路）

- **Node API 多批补全**：完成 punycode/minimatch（原版 vendored）、fs 补全 + path.win32、util +
  child_process（真实交互式 POSIX spawn）、stream/zlib/readline/promises、crypto.hkdf + 基础
  webcrypto.subtle + module.createRequire().resolve、console.Console/perf_hooks histogram/最小 node:test；
  bootstrap 补 Event/EventTarget/Web Streams/structuredClone；详见 `docs/node-compat.md`。
- **真实扩展与 MCP**：pi-mcp-adapter 完整链路（HTTP/stdio mock 握手、metadata cache、mock model 驱动
  `mcp` proxy tool `tools/call` 返回 `echo:mcp-hi`）；4 个定向包 pi-web-access/pi-subagents/
  pi-mcp-adapter/pi-claude-bridge 复测 loaded 且无 stderr；pi-context-view/pi-rtk-optimizer/pi-optchat
  修复后 loaded；ts-strip 与 pi-ai/pi-coding-agent/pi-tui shim 同步补齐；新增最小 pi-durable shim。
- **npm 大样本**：28 候选（metadata 超时 2，sampling 26）：QuickJS loaded 11、no_extension 1、
  skipped_heavy 1、install_failed 13（npm install 15s 超时，受限网络/未缓存依赖）；累计 30 包 loaded 15。
- **当前仍缺**：pi-durable 与图像 resize/convert 的真实运行时语义；13 个网络受限包复测；已加载包运行级
  smoke；TUI 留尾（设置编辑菜单、Ctrl+R 前缀过滤、启动期 trust 询问）；Azure/Entra 与 provider 高级 compat；
  MCP CIMD/list_changed/step-up/prompts/sampling；发布/跨平台/真实账号验收。计划见 `ToDo.md`。

## 2026-12-26 P0 进展

- 修复 `npm`/Node 在不可达 IPv6 路由下的连接超时：`smoke_pi_npm.py` 为子进程注入
  `NODE_OPTIONS=--dns-result-order=ipv4first --no-network-family-autoselection`；13 个重试包中
  `pi-intercom@0.19.0` 已 loaded（5 commands、runtime smoke ok），`pi-background-tasks@2.8.1` 依赖安装成功；
- pi-background-tasks 的 anthropic-attribution 扩展修复：`@earendil-works/pi-ai/compat` 补
  `anthropicMessagesApi()`；ExtensionContext `modelRegistry` 补 provider 查询/注册/注销 API 与共享状态
  （保留 JS 函数回调，避免跨桥 JSON 丢失），fixture 上 get_commands/get_state/get_messages 均成功且无 stderr；
- 新增可重复 MCP 运行级 smoke：`scripts/smoke_pi_mcp_runtime.py`（stdio MCP mock + mock model，验证
  `echo:mcp-hi` / `mcp done` / 无 stderr，实测通过）；`smoke_pi_npm.py --runtime-smoke` 追加状态/消息校验；
- `buildSessionProjection`/`convertToLlm` 对齐 compaction/leaf/context_edit/摘要消息；
  `resizeImage`/`convertToPng` 接入 `pi::ai::processImage`/`convertImageToPng`（host ops sdk.resizeImage/
  sdk.convertToPng）；pi-durable 保持加载级 shim；
- 其余重试包仍受 npm registry 下载速度限制（安装超时，非加载失败）。

## 2026-12-26 P0 完成

- **13 个超时包重跑**：12 个在 QuickJS 加载成功并完成 `--runtime-smoke` 校验，仅 `@onkernel/browser-loop`
  因原生 sharp `.node` addon 被明确拒绝；累计 npm 抽样 30 包：27 loaded / 1 load_failed(native addon) /
  1 no_extension / 1 skipped_heavy。
- **运行级 smoke**：`scripts/smoke_pi_mcp_runtime.py`（stdio MCP mock + OpenAI SSE mock model，`echo:mcp-hi`
  与 `mcp done` 通过）；`smoke_pi_npm.py --runtime-smoke` 验证 get_state/get_messages。
- **模块/API 修复**：package self-reference、`#imports`、`import.meta.resolve`、ERR_MODULE_NOT_FOUND、
  CJS `module.exports = { ... }` 导出探测、`.node` 快速拒绝、TypeBox 顶层命名导出、fs.promises.open/
  readSync 切片、os/perf_hooks/child_process 补项、pi-ai/pi-coding-agent/pi-agent-core shim 与子路径、
  `buildSessionProjection`/`convertToLlm` 对齐 compaction/context_edit/leaf；resizeImage/convertToPng
  接入 media 后端。

## 2026-12-26 插件扩展缺陷修复：pi-agent-core

- `@earendil-works/pi-agent-core` 虚拟模块从空类占位升级为可运行实现：`Agent` 状态机与事件循环
  （system prompt/工具声明、消息队列、subscribe、prompt/continue/abort/waitForIdle/reset、
  steering/followUp、convertToLlm/transformContext、prepareRequest/prepareNextTurn/finishTurn、
  before/afterToolCall、顺序/并行工具执行、toolCall/toolResult 消息、错误/aborted 语义）；低层
  `runAgentLoop`/`runAgentLoopContinue`/`agentLoop`/`agentLoopContinue`/`runToolCall`/`streamProxy`；
  `AgentHarness`（on 钩子、模型/工具切换、toolContext、followUp/steer、事件订阅）与
  `InMemorySessionRepo`（内存 session/entries）；`wrapToolDefinition(s)` 保留。
- `pi-ai` 的 `createAssistantMessageEventStream` 补 `done/error` result 结算与迭代器关闭语义。
- 测试：`tests/test_pi_ext_host.cpp` 新增 `agent_core`（Agent 事件/工具循环、message_update、最终
  消息）与 `agent_harness`（tool_call/tool_result hooks、toolContext、session）断言。
- 验证：构建无告警；ctest 12/12；rpc_test 通过；compare_rpc 6 records match；examples QuickJS 70/70。
- 仍待补（下一步）：`pi-coding-agent` 的 `createAgentSession`/`AgentSession`/`ModelRuntime`/
  `DefaultResourceLoader` 真实模型流式后端桥接与工具工厂运行语义；`pi-durable` 持久化/任务调度；
  以及 Node 后端无扩展名 TS 解析、examples event_errors=4 等 P0 项。

## 2026-12-26 插件扩展缺陷修复：pi-coding-agent SDK 运行链路

- 宿主桥新增 `sdk.streamSimple`（rpc.cpp）：从 `params.model` 解析 provider/id，在宿主
  `ModelRegistry` 中查 provider/model，解析 context.messages/tools/systemPrompt 与
  options.maxTokens/temperature/reasoning/sessionId/headers/apiKey，调用 `pi::ai::StreamClient`
  同步完成请求并用 `assistantMessageToJson` 返回；错误返回 error assistant message；在
  `pi_ext_host.cpp` 的 dispatch 白名单放行，QuickJS/Node 扩展均可调用。
- `pi-coding-agent` shim 补全：
  - `createReadTool`/`createBashTool`/`createEditTool`/`createWriteTool`/`createFindTool`/
    `createGrepTool`/`createLsTool`/`createPowerShellTool` 及 `*Definition` 改为宿主桥接
    （元数据去 `tools.listAll`，执行走 `tools.execute`）；
  - `ModelRuntime`：宿主模型目录快照、`getModels`/`getModel`/`getProviders`/`getProvider`
    （带 stream/streamSimple/complete 方法）/`getAvailable`/`refresh`/`registerProvider`/
    `unregisterProvider`/`getAuth`/`checkAuth`/`stream`/`streamSimple`/`complete`/`completeSimple`/
    `static create`；流事件由 host assistant message 合成 start/text/thinking/toolcall/done/error；
  - `SessionManager`：内存及 JSONL 文件持久化，create/open/inMemory/forkFrom/continueFrom/list/
    listAll，entries/branch/tree、appendMessage/appendCustom/appendCustomMessage/appendModelChange/
    appendThinkingLevelChange/appendCompaction/appendBranchSummary/appendLabel/appendSessionInfo/
    appendContextEdit、buildSessionContext/buildSessionProjection/getLeafId/findEntry/getParentId/
    getSessionName/setSessionName/flush；
  - `AgentSession`：包装 `pi-agent-core` 的 `Agent`，提供 state/messages/model/thinkingLevel/
    systemPrompt/sessionFile/sessionId/sessionName/cwd/subscribe/prompt/steer/followUp/clearQueue/
    abort/waitForIdle/setModel/setThinkingLevel/getAllTools/getActiveToolNames/setActiveToolsByName/
    getToolDefinition/getSessionStats/bindExtensions/reload/compact/dispose，message_end 自动
    append 到 SessionManager，事件透传给订阅者；
  - `createAgentSession`：组装 cwd/agentDir/sessionManager/settingsManager/modelRuntime/resourceLoader/
    model/tools/customTools/excludeTools/noTools/thinkingLevel，返回 session/model/extensionsResult/
    modelFallbackMessage；
  - `DefaultResourceLoader`：保存 options/settingsManager，reload/getExtensions/getSkills/getPrompts/
    getThemes/getSystemPrompt/getAppendSystemPrompt/getAgentsFiles/getExtensionFactories；
  - `SettingsManager`：inMemory/create、默认 provider/model/thinking/tools/modelThinkingLevels/
    enabledModels/sessionDir/projectTrusted、extensions/skills/prompts/themes、applyOverrides/
    get/set/drainErrors/flush。
- 测试：
  - `tests/test_pi_ext_host.cpp` 新增 `sdk_session`（AgentSession 事件/prompt/自定义工具、
    createAgentSession、SessionManager JSONL 持久化与 reopen、ModelRuntime 经 fake host bridge
    返回 `bridge-reply`、createReadTool 经 `tools.execute` 返回 `host-tool`）；
  - `tests/rpc_test.py::test_pi_ext_quickjs` 新增 `/sesscmd`：扩展内 `createAgentSession` 发起
    真实模型请求经 MockServer 返回 `pong`，断言 `SESS:pong:true`。
- 验证：构建无告警；ctest 12/12；rpc_test 通过；compare_rpc 6 records match；examples QuickJS
  70/70（event_errors=4 仍在）。
- 仍待补：真流式（非缓冲重放）与请求级取消；AgentSession 的 compaction/extension bindings/
  session resume 细节；内建工具桥接固定使用主会话 cwd；pi-durable 仍加载级 shim；Node 后端
  无扩展名 TS 解析与 examples event_errors=4。

## 2026-12-26 差距审计：pi-agent 与 pi-coding-agent SDK

> 结论先行：**pi-agent（pi-agent-core）值导出已基本 parity（≈90%+，剩余为精度/真流式）**；
> **pi-coding-agent SDK 的「扩展运行必需面」已覆盖，但存在一批 B2 空实现/占位与若干近似语义**。
> 完整清单与优先级见 `ToDo.md`「差距审计」与「下面的计划」。

### A. pi-agent（`tmp/pi-1.11.0/packages/agent`）

| 原版导出 | pi-cpp 状态 | 剩余差距 |
| --- | --- | --- |
| `Agent` | ✅ 运行语义（状态机/事件循环/双队列/工具循环） | `onPayload`/`onResponse`/`onProviderStreamEvent`、`transport`/`identity`/`maxRetryDelayMs`/`sessionId`/`toolExecution`/`getApiKey` 未逐项对齐 |
| `agentLoop`/`agentLoopContinue`/`runAgentLoop`/`runAgentLoopContinue` | ✅ | 边界事件细节近似 |
| `runToolCall` | 🟡 近似 | 参数校验/并行/错误语义未逐 case 对齐 |
| `streamProxy` | 🟡 缓冲式 | 非真流式（基于非流式 fetch 重建 SSE） |
| `setDefaultStreamFn`/`getDefaultStreamFn`/`DEFAULT_AGENT_IDENTITY` | ✅ | — |
| `types.ts` 纯类型 | 🚫 剥离 | ts-strip 剥离，非运行时目标 |

### B. pi-coding-agent SDK（`tmp/pi-1.11.0/packages/coding-agent/src/index.ts`，约 150+ 导出）

- **B1 已具备运行语义**：工具工厂（8 + `*Definition` + `createCodingTools`/`createReadOnlyTools`）、
  `ModelRuntime`/`SessionManager`/`AgentSession`/`createAgentSession`/`SettingsManager`/
  `DefaultResourceLoader`、`buildSessionContext`/`buildSessionProjection`/`convertToLlm`/
  `estimateTokens`/`shouldCompact`/`truncate*`/`parseArgs`/`parseSessionEntries`/`parseFrontmatter`/
  `stripFrontmatter`/`formatReadLineRange`/`formatSize`/`withFileMutationQueue`、`is*ToolResult`×8/
  `isToolCallEventType`、`resizeImage`/`convertToPng`/`formatDimensionNote`、`Theme`（简化）/
  `createEventBus`/`ProjectTrustStore`（内存）。近似点：缓冲重放、`compact/reload/bindExtensions`/
  session resume 近似、`DefaultPackageManager.resolve` 空、`ProjectTrustStore` 不持久化。
- **B2 空实现/占位（静默空转，P0）**：`createMcpExtension`/`createCodemodeExtension`/
  `createToolSearchExtension`；`loadSkills`/`loadSkillsFromDir`/`formatSkillsForPrompt`；compaction 系列
  （`compact`/`generateSummary`/`generateSummaryWithUsage`/`generateBranchSummary`/
  `calculateContextTokens`/`findCutPoint`/`findTurnStartIndex`/`collectEntriesForBranchSummary`/
  `prepareBranchEntries`/`DEFAULT_COMPACTION_SETTINGS`/`getLastAssistantUsage`）；
  `createExtensionRuntime`/`ExtensionRunner`/`discoverAndLoadExtensions`/`wrapRegisteredTool(s)`；
  `ModelRegistry`/`resolveCliModel`/`resolveModelScopeWithDiagnostics`；
  `AgentSessionRuntime`/`createAgentSessionRuntime`/`createAgentSessionServices`/
  `createAgentSessionFromServices`；`generateDiffString`/`generateUnifiedPatch`/
  `detectSupportedImageMimeTypeFromFile`。
- **B3 纯类型导出**（`AgentSessionEvent`/`Extension`/`ExtensionAPI`/各 Hook/Event/ToolInput/ToolOptions/
  Result 等 60+）：ts-strip 剥离，非实质差距。
- **B4 明确不做**：modes（`RpcClient`/`InteractiveMode`/`runPrintMode`/`runRpcMode`/`main`/
  `JsonAgentSessionEvent`）、TUI 深度组件库/主题（`LoginDialogComponent`/`FooterComponent`/
  `SessionSelectorComponent`/`TreeSelectorComponent`/`renderDiff`/`initTheme`/完整 `Theme` 等）、
  session-export/export-html、clipboard。

## 2026-12-26 P0：pi-coding-agent SDK 空实现/占位补全

- **真流式与取消（宿主桥）**：`rpc.cpp` 新增 `sdk.streamStart`/`sdk.streamPoll`/`sdk.streamAbort`/
  `sdk.streamDispose`，后台线程运行 `pi::ai::StreamClient` 并把增量 `StreamEvent` 映射为
  `start`/`text_start|delta|end`/`thinking_*`/`toolcall_*` 事件队列；`sdk.streamAbort` 置取消标志，
  通过 `HttpOptions::isCancelled` 与 sink 抛 `CancelException` 中止请求；`pi_ext_host` 白名单放行。
  `pi-ai` 新增 `stream`/`streamSimple`/`complete`/`completeSimple`（增量轮询 + signal abort；
  `sdk.streamSimple` 作为回退），`pi-ai/compat` 复用并导出 `completeSimple`/`normalizeContext`。
  `pi-coding-agent` 的 `hostMessageStream` 改为复用 `pi-ai` 流实现。
- **skills**：实现 `loadSkillsFromDir`/`loadSkills`（agentDir/skills、cwd/.pi/skills、.pi-cpp/skills、
  祖先 .agents/skills、显式 skillPaths、SKILL.md 优先、递归/根 .md、frontmatter 校验、重名 collision、
  diagnostics）、`formatSkillsForPrompt`（XML 索引、排除 disable-model-invocation）、`parseSkillBlock`
  （不合格式返回 null）；`parseFrontmatter` 支持 bool/number/list/quoted/多行数组。
- **compaction 系列**：实现 `DEFAULT_COMPACTION_SETTINGS`、`calculateContextTokens`、
  `getLastAssistantUsage`、`estimateContextTokens`、`estimateProjectedContextTokens`、
  `estimateTokens`（对齐 assistant thinking/toolCall、bashExecution 等）、`findTurnStartIndex`、
  `findCutPoint`、`createFileOps`/`extractFileOpsFromMessage`/`computeFileLists`/
  `formatFileOperations`、`serializeConversation`、`getSummarizationFailure`、
  `completeSummarization`、`generateSummary(WithUsage)`、`prepareCompaction`、`compact`、
  `collectEntriesForBranchSummary`、`prepareBranchEntries`、`generateBranchSummary`。
- **内置扩展工厂**：`createToolSearchExtension` 注册并实现 `tool_search`（按 exposure=deferred/
  codemode 搜索未激活工具、调用 `pi.setActiveTools`、返回 `Loaded N tool(s)`）；`createCodemodeExtension`
  注册 `codemode` 工具并在独立 worker 线程/QuickJS 运行时执行（硬超时、内存上限、工具/模型/搜索/store API）；
  核心同样内置 `codemode` 工具；`createMcpExtension`/`loadMcpConfig` 读取/合并 global/project `mcp.json`、
  调用 `pi.registerMcpServer`、注册 `/mcp` 命令并支持资源工具/重连/启停/exposure 管理。
- **trust/packages**：`ProjectTrustStore` 读写 `<agentDir>/trust.json`、规范化路径、向上查找祖先、
  支持 true/false/null；`DefaultPackageManager` 支持 settings/packages 读写、trust gating、resolve onMissing、
  临时/离线/autoload delta、install/update/检查更新与 Git 依赖修复。
- **AgentSession**：`compact` 用 `prepareCompaction`+`compact` 生成摘要并写回 `appendCompaction`、
  重建 agent messages 与事件；`bindExtensions`/构造时应用 `extensionFactories` 与
  `DefaultResourceLoader.getExtensionFactories()`，提供嵌套 `ExtensionAPI`（registerTool/on/
  registerCommand/getAllTools/getActiveTools/setActiveTools/getSettings/appendEntry/
  registerMcpServer/getPendingNamespaces 等），`prompt` 触发 `before_agent_start` 可改 systemPrompt，
  `reload` 重新加载资源并发出 `session_start(reload)`；`SessionManager.getEntry` 别名补齐。
- **测试**：`tests/test_pi_ext_host.cpp` 新增 `p0` 断言（39 项：skills/frontmatter/skill block/
  compaction 准备+生成+分支摘要/trust 持久化/DefaultPackageManager 抛错/tool_search 搜索激活/
  codemode 抛错/loadMcpConfig+createMcpExtension 注册/extensionFactories 应用与 session_start/
  AgentSession compact 写回与消息重建）；`tests/rpc_test.py::test_pi_ext_quickjs` 新增 `/streamcmd`
  （MockServer 分两段返回 `part1`/`part2`，断言两个 `text_delta` 合并为 `STREAM:part1part2`）与
  `/abortcmd`（收到首个 delta 调 `session.abort()`，断言 `ABORT:1:aborted`）。
- **验证**：构建无告警；`ctest` 12/12；`rpc_test.py` 通过；`compare_rpc.py` 6 records match；
  examples QuickJS 70/70（`event_errors=4` 仍待 P3 定位）。
- **仍待（P1+）**：`createExtensionRuntime`/`ExtensionRunner`/`discoverAndLoadExtensions`/
  `wrapRegisteredTool(s)`；`ModelRegistry`/`resolveCliModel`/`resolveModelScopeWithDiagnostics`；
  `AgentSessionRuntime` 系列；`generateDiffString`/`generateUnifiedPatch`/
  `detectSupportedImageMimeTypeFromFile`；`createMcpExtension` 资源工具与完整管理器；`codemode`
  脚本执行；`pi-durable` 持久化/任务调度；`streamProxy` 真流式与 pi-agent 字段精度。

## 2026-12-26 插件扩展缺陷修复：pi-coding-agent P1 扩展运行时/解析面

- `createExtensionRuntime`（含 `flagValues`/pending provider/virtual model 队列/`McpServerRegistry`/
  invalidate/trackEventBusSubscription）与 `ExtensionRunner`（bindCore/bindCommandContext/
  setUIContext/getUIContext/hasUI/getFlags/commands/getShortcuts/invalidate/onError/emitError/
  createContext/createToolContext/createCommandContext/emit/emitBoundary/emit* 系列）。
- 加载面：`discoverAndLoadExtensions`（扫描 `.pi/.pi-cpp/extensions`、agentDir/extensions、显式路径、
  package.json `pi.extensions`、index.ts/index.js）、`loadExtensions`/`loadExtensionsCached`/
  `loadExtensionFromFactory`，经动态 `import()` 加载并初始化扩展 API（tools/commands/flags/handlers/
  shortcuts/renderers/MCP server/providers/events）；`wrapRegisteredTool(s)`。
- `ModelRegistry`（包装 `ModelRuntime`）与 `resolveCliModel`/`resolveModelScopeWithDiagnostics`/
  `resolveModelReference`/`resolveModelScopeFromModels`/`findExactModelReferenceMatch`/
  `clearApiKeyCache`/`CredentialSynchronizationError`。
- `AgentSessionRuntime`/`createAgentSessionRuntime`/`createAgentSessionServices`/
  `createAgentSessionFromServices`：会话 new/switch/fork/importFromJsonl/dispose/teardown、
  diagnostics 去重、session_start/session_before_* 事件、modelRuntime 退役清理；
  `AgentSession` 增加 refreshContext/createReplacedSessionContext/getContextUsage；
  `SessionManager` 增加 isPersisted/getCustomSessionDir/newSession/createBranchedSession。
- `DefaultResourceLoader` 对齐上游返回结构（`LoadExtensionsResult`、`{skills,prompts,themes}`、
  `{agentsFiles}`、system/append prompt sources），支持 overrides、project trust 过滤本地扩展、
  AGENTS/SYSTEM/APPEND_SYSTEM 与 prompts/themes 扫描。
- tools 辅助：`generateDiffString`（带行号上下文与 firstChangedLine）、`generateUnifiedPatch`
  （LCS 行 diff 与 hunk 头）、`detectSupportedImageMimeType`/`detectSupportedImageMimeTypeFromFile`
  （JPEG/PNG 静态校验/GIF/WebP/BMP 签名嗅探）。
- 测试：`tests/test_pi_ext_host.cpp` 增加 43 项 `p1` 断言（扩展动态加载/discovery/runner 绑定与
  before_agent_start/session_before_switch/命令/flag/wrap tool，ModelRegistry/resolvers，
  AgentSessionRuntime new/switch/fork/dispose，diff/patch/mime）。全部测试通过。
- 仍待补（P2/P3）：pi-agent `streamProxy` 真流式与 provider 钩子精度；Runner 的 UI/overlay 与
  MCP resource/prompts 工具；`codemode` 执行；`pi-durable` 真实持久化；Node 后端无扩展名 TS 解析
  与 Windows；examples event_errors=4。

## 2026-12-26 P2：pi-agent 精度对齐（真流式 streamProxy + provider 选项）

- 宿主 HTTP 流式扩展：
  - `src/ai/include/pi/ai/http.hpp` + `src/ai/src/http.cpp` 新增 `HttpHeadersCallback` 与
    `HttpClient::requestStream(method, request, onData, onHeaders, options)`，`headerCallback`
    解析状态行并在响应头块结束时即时回调状态/headers。
  - `src/runtime/src/pi_ext/pi_ext_host.cpp` 新增后台流式 fetch 句柄与宿主 op：
    `node.fetchStart`/`node.fetchPoll`/`node.fetchAbort`/`node.fetchDispose`（独立线程 +
    `HttpClient::requestStream`，分块 base64 队列、状态/headers 就绪标志、取消/释放）；
    worker 允许列表同步放行；保留 `node.fetch` 兼容。
  - bootstrap `fetch` 默认走流式 op 并异步等待响应头，返回带 `ReadableStream` 的 `Response`；
    `Response` 支持 `body`/`getReader()` 消费、`text/json/arrayBuffer` 流式读取、`bodyUsed`
    与 AbortError；若宿主/测试桩未实现流式 op 则回退旧 `node.fetch` 缓冲路径。
- `streamProxy` 重写为真流式（`kPiAgentCore`）：流式读取 `response.body`、增量按行解析
  `start`/`text_start|delta|end`/`thinking_start|delta|end`/`toolcall_start|delta|end`/`done`/
  `error`，保留 `toolcall_end` 才到达的 metadata（namespace 等），支持 toolcall 参数增量解析、
  `providerThinkingLevel`、代理 POST 选项序列化、代理错误 JSON 消息、响应未终止 EOF 报告
  `Connection closed by proxy server before the response completed`、AbortSignal 取消、
  `response.body` 缺失时回退 `response.text()`。
- `Agent`/pi-ai 精度：
  - 最终 assistant 记录 `thinkingLevel = config.reasoning ?? "off"`；`prepareArguments` 同步调用；
    `argumentsError` 校验报错；tool result 始终带 `isError`/可选 `durationMs`。
  - `pi-ai` `getCurrentSystemPrompt`/`getCurrentSystemMessage`/`getCurrentTools`/
    `collapseSystemMessages` 对齐 system sections/toolsAdded/toolsRemoved 重放语义。
  - `pi-ai` `streamSimple` 在读取宿主流事件时调用 `options.onProviderStreamEvent`。
- 测试：
  - `tests/test_pi_ext_host.cpp` M3 `p2`：`Agent` 选项捕获、`prepareRequest`/`finishTurn`/
    `afterToolCall`/`prepareArguments`/terminate/durationMs 断言；`streamProxy` 桩 fetch 断言
    toolcall namespace/无换行终态/提前 EOF。
  - `tests/rpc_test.py::test_pi_ext_quickjs` 增 `/proxycmd` 与 MockServer `/api/stream` 分块 SSE，
    端到端验证 `streamProxy` 输出 `PROXY:start,text_start,text_delta,text_delta,text_end,done:stop:helloworld`。
- 验证：构建无告警；ctest 12/12；rpc_test 通过；compare_rpc 6 records match；examples QuickJS
  70/70（event_errors=4）。
- 仍待补：`onPayload` 改写真实请求体、`onResponse` 真实 HTTP 状态/头透传到 JS；宿主
  `StreamClient` 对 `transport`/`samplingParams`/`cacheRetention`/`disableContinuation` 等选项
  的消费；`streamProxy` 代理错误响应若服务端保持连接无 body 结束符的健壮性；P3 审计脚本/
  重点包运行级 smoke/Node 后端无扩展名 TS 解析。

## 2026-12-26 P3：插件扩展审计、运行级 smoke 与 Node 后端 TS 解析

- **静态导出审计**：新增 `scripts/audit_pi_ext_exports.py`，解析 `pi_ext_virtual_modules.cpp` 中
  虚拟模块源码（raw string/普通字符串/re-export/alias），扫描文件/目录的静态 import、re-export、
  `require` 解构与动态 import，忽略 `.d.ts`/node_modules；对 `/tmp/optpkgs` 1161 文件（8 个已安装包）
  比对 65 个虚拟模块，0 缺失。示例：`python3 scripts/audit_pi_ext_exports.py /tmp/optpkgs`。
- **Node 后端无扩展名 TS 解析**：`node_backend.cpp` worker 的 `registerHooks.resolve` 增加本地
  相对/绝对/file: specifier 的 `.ts/.tsx/.mts/.cts/.js/.mjs/.cjs/.json` 与目录 `index.*` 探测；
  `load` hook 对所有 `.ts/.mts/.cts` 使用 Node `stripTypeScriptTypes(mode:"transform")` 转换
  （包括 `node_modules` 下及参数属性/枚举等 transform 语法），失败回退宿主新增 op `ts.strip`
  （`pi_ext_host.cpp` 调用 `pi::ts_strip::strip`）。`@onkernel/browser-loop` 不再报
  `Cannot find module .../selection`，已可解析 `selection.ts`/`browser-runtime.ts`；当前失败点仅剩
  该包未安装 optional 平台依赖 `sharp` 的原生导入（需安装可选依赖/系统 Node 原生能力）。
- **运行级 smoke 扩展**：`scripts/smoke_pi_npm.py --runtime-smoke` 改为交互式 RPC 捕获：除
  `get_commands`/`get_state`/`get_messages` 外验证 `get_available_models`/
  `get_available_thinking_levels`/`get_mcp_status`/`get_entries`/`get_tree`/`get_session_stats`/
  `get_ui_settings`，并按安全白名单执行只读斜杠命令（`context`/`mcp`/`lens-health`/`lens-perf`/
  `lens-tools`/`permission-system:rules`/`permission-system:settings`/`agents`，最多 2 个，带超时与
  abort），结果写入 `runtime_checks`/`safe_commands`/`safe_command_errors`；任一检查/安全命令失败
  即 `runtime_failed`。已实测 pi-context-view、pi-mcp-extension 通过。
- **运行级 smoke 发现的扩展缺陷修复**：
  - bootstrap ExtensionAPI 补 `exec(command,args,options)`（经宿主 `node.child_process.execSync`，
    支持 cwd/env/timeout/input，返回 `{code,stdout,stderr,killed}`），并补 `registerPendingNamespace`/
    `getPendingNamespaces`；
  - `ctx.ui` 补 `theme`/`getAllThemes`/`getTheme`/`setTheme`（主题不支持时返回
    `{success:false,error}` 不抛错），修复 examples 中 `github-issue-autocomplete`（`pi.exec`）、
    `mac-system-theme`（`ui.setTheme`）、`auto-commit-on-exit`（`pi.exec`）4 个 event_errors；
  - `node:stream` `Readable` 补 `setEncoding` 并在 push/read 时按 encoding 输出字符串，修复
    `pi-lens` `/lens-tools`（`child.stdout.setEncoding("utf-8")`）报 “not a function”。
- **examples smoke**：`python3 scripts/smoke_pi_examples.py --runtime quickjs` 现为
  `examples=70 loaded=70 load_failures=0 commands=51 runtime=quickjs event_errors=0`；脚本会把
  event_error 行输出到 stderr 便于定位。
- **pi-durable shim**：补 `defineEntry`/Entry 常量（`pi.user`/`pi.assistant`/`pi.system`/
  `pi.tool-result`/`pi.reset`/`pi.compaction`）、`ROOT_CONVERSATION_ID = 1`、错误类
  （ReadAfterWrite/StorageRequestError/SessionFailed/ReadOnlySession/ConversationBusy/
  ConversationIdle）、`defineDocFamily`/`hookTask`/`wrapSection`/`wrapTool`、策略常量/telemetry schema、
  `nativeTimer`/`hostTimers`/`formatSize`/`formatLimit`；真实持久化入口 `Harness`/`configure`/
  `createRegistry`/`registryReader`/`ConversationTranscript`/`deliverSignal`/`readSignal` 明确抛
  `ERR_PI_UNSUPPORTED`，避免静默空转。
- **测试**：`tests/test_pi_ext_host.cpp` m3 新增 `regression_apis` 断言（`pi.exec` 返回
  `pi-exec-ok`、`ctx.ui.setTheme`/`getAllThemes`、`Readable.setEncoding` 输出 `string:hé`）；修正
  pi-durable `ROOT_CONVERSATION_ID` 断言为数值 1（对齐上游）。
- **文档**：`docs/auth.md` 的 MCP OAuth 过期“尚未实现”描述更正；`docs/pi-extensions.md`、
  `docs/node-compat.md`、`ToDo.md` 同步 pi-durable/exec/ui/Node TS 解析/运行级 smoke 现状。
- **验证**：构建无告警；ctest 12/12；rpc_test 通过；compare_rpc 6 records match；examples QuickJS
  70/70 event_errors=0；`smoke_pi_npm.py --runtime-smoke`（pi-context-view、pi-mcp-extension）2/2 loaded
  且运行级检查通过。
- **仍待**：网络恢复后对 pi-web-access/pi-subagents/pi-intercom/pi-lens 完整运行级抽样；`pi-lens`
  本地 `/lens-tools` 已修复但需 npm 流程验证；Node 后端 `sharp` 可选依赖安装策略；P2 遗留的
  `onPayload`/`onResponse` C++ 透传与 provider 流选项消费；P4–P6（TUI 留尾、MCP/provider 增强、
  跨平台/发布/CI）。

## 2026-12-26 P2 收口：onPayload/onResponse 真实桥接与 provider 选项消费

- `StreamClient::RequestHooks`（`src/ai/include/pi/ai/stream_client.hpp`/`stream_client.cpp`）：
  `beforeSend` 在 HTTP 发送前可改写 `PreparedRequest`；`onHeaders` 在响应头到达时回调并支持异常
  中止；`StreamRequest` 新增 `samplingParams`/`cacheRetention`/`metadata`/`timeoutMs`/
  `disableContinuation`，`StreamClient` 应用 timeout。
- 宿主桥（`src/runtime/src/rpc.cpp`）：
  - `HostSdkStreamState` 增加 condition_variable 与 hook 等待状态；worker 通过 `beforeSend`
    发出 `payload` 事件并阻塞等待 `sdk.streamContinue`，用 JS 返回的替换对象重写 HTTP body；
    通过 `onHeaders` 发出 `response` 事件（status + 小写 header map）并等待 JS `onResponse`；
  - 新增 `sdk.streamContinue` op，`sdk.streamAbort`/`streamDispose` 唤醒等待；
  - `prepareHostSdkStream` 解析 options 的 `cacheRetention`/`metadata`/`disableContinuation`/
    `timeoutMs`/`thinkingBudgets`，合并 `model.samplingParams`/`samplingParamsByThinkingLevel` 与
    options `samplingParams`（后者覆盖前者）；`pi_ext_host.cpp` 白名单放行 `sdk.streamContinue`。
- JS（`pi-ai` `streamSimple`）：请求带 `hooks` 布尔；异步 poll 处理 `payload`/`response` 事件，
  await onPayload/onResponse 后调用 `sdk.streamContinue`（返回 undefined/null 保留原负载、异常
  转为流错误）；`pi-ai/api/simple-options` 由占位替换为真实 `clampMaxTokensToContext`/
  `resolveSamplingParams`/`buildBaseOptions`/`clampReasoning`/`thinkingBudgetForLevel`/
  `clampThinkingBudgetToAnswerRoom`/`adjustMaxTokensForThinking`/DEFAULT_THINKING_BUDGETS。
- 适配器消费：OpenAI completions/responses/codex 在请求体构造末尾合并 `samplingParams` 覆盖命名
  字段；`cacheRetention=="none"` 与 `PI_CACHE_RETENTION=none` 一样禁用 session 亲和/缓存；
  Anthropic 同样处理 cacheRetention none 并写入 `metadata.user_id`。
- 测试：`tests/rpc_test.py` `/hookcmd`（MockServer 校验 `top_p=0.42`、`max_tokens=777`，扩展写回
  `HOOK:1:0.42:200:no-cache:hooked`）；ctest（含 rpc）12/12；compare_rpc 6 records match；examples
  70/70 event_errors=0；导出审计 1161 文件 0 missing。
- 仍余：WebSocket transport（`sdk.streamStub` 仍 SSE）、`identity` 改写 HTTP UA、`runToolCall`
  边缘精度；network-limited npm 运行级抽样重跑；P4 TUI 留尾。

## 2026-12-26 P2 剩余：WebSocket transport / identity / runToolCall 精度

- WebSocket transport：新增 `src/ai/include/pi/ai/websocket.hpp` + `src/ai/src/websocket.cpp`
  （libcurl WebSocket API，`CONNECT_ONLY=2L` + `curl_ws_send/recv`、poll/select 取消/idle timeout、
  ping/pong/close、连接超时/代理）；`StreamRequest` 新增 `transport`/`websocketConnectTimeoutMs`；
  `StreamClient` 对 `openai-codex-responses` 且 `transport != "sse"` 实现 WS（`response.create` 帧、
  连接缓存 5min idle/45min max age、`previous_response_id`+增量 input 续写、连接限额重试、
  `previous_response_not_found` 全量重试、流前失败回退 SSE 并缓存 session）；配置新增
  `websocketConnectTimeoutMs`（默认 15000）；host/主 RPC 透传 transport；mock_http_test 新增 RFC6455
  WS mock 与 `testOpenAiCodexWebSocket`。
- identity：新增 `src/ai/{include/pi/ai/identity.hpp,src/identity.cpp}`；所有 HTTP 适配器接入
  User-Agent/attribution（detailed `pi/1.11.0 (<platform>; pi-cpp; <arch>)`、short、custom、version、
  client token、OpenRouter/NVIDIA/OpenCode attribution + opencode session header）；host 解析
  options.identity；主 RPC 默认 coding-agent identity；pi-ai 新增身份导出与 `simple-options` 真实实现；
  pi-agent-core `DEFAULT_AGENT_IDENTITY` 修正并 merge；单测 `testIdentityBuildRequest` + rpc `/hookcmd`。
- runToolCall/validation：pi-ai 新增 `validateToolArguments`/`validateToolCall`（schema 校验/coercion/
  structuredClone/pi-schema 风格错误文本）；pi-agent-core 接入；修复 tools 缺省回退、missingToolError
  空字符串、onUpdate Promise 等待、tool result 细节、afterToolCall nullish 合并/structuredContent 删除；
  `test_pi_ext_host.cpp` 新增 25 项 `run_tool_call` 断言。
- 验证：构建无告警；mock_http_test/pi_ext/rpc_test 通过；详见 Done。

## 2026-12-26 P4 TUI 留尾与 npm 运行级抽样

- TUI `/settings` 改为编辑菜单：Model/Thinking 打开选择器；Auto-compact、Auto-retry、Steering mode、
  Follow-up mode、Transport、Show images、Image width 经 RPC `update_settings` 持久化到
  `<agent-dir>/settings.json` 并即时应用；其余为只读信息行；响应后保留选中索引并刷新值。
- RPC 新增 `update_settings` 与 settingsSummary 新字段；settings 文件原子合并写入。
- Ctrl+R 历史选择器支持输入前缀过滤（标题 `Prompt History [prefix]`，无匹配提示）。
- 启动期 trust 自动询问：TUI 初始请求 get_trust_status；未信任 + 有 trust 敏感资源 + 无已保存决定时
  自动打开 Project Trust 选择器；已有决定只显示提示；保留启动 notice（如 child stderr）。
- npm 运行级 smoke：`smoke_pi_npm.py --runtime-smoke` 自动取消 interactive UI（select/input/confirm/
  editor -> extension_ui_response cancelled；custom -> custom_ui_cancel）；网络恢复后 runtime_ok=true：
  pi-lens、pi-web-access、pi-subagents、pi-intercom、@plannotator/pi-extension、pi-mcp-extension、
  @gotgenes/pi-permission-system、@tintinweb/pi-subagents、pi-schedule-prompt、pi-optchat、pi-context-view。
- 测试：`tests/rpc_test.py::test_tui_bridge` 更新 /settings 编辑持久化、Ctrl+R 前缀过滤、启动期自动
  trust 断言。

## 2026-12-26 P5：TUI 低优先收口 + Azure Entra + MCP P5

- TUI 低优先项：
  - Kitty/iTerm2 原生图片协议：`tui.cpp` 自动探测（`KITTY_WINDOW_ID`/`TERM` kitty/ghostty/
    WezTerm → Kitty；`TERM_PROGRAM=iTerm.app`/`LC_TERMINAL=iTerm2`/WezTerm/ghostty → iTerm2；
    其他回退半块），支持 `PI_TUI_IMAGE_PROTOCOL=auto|halfblock|kitty|iterm2`；Kitty 发送
    `f=32` RGBA 分块 + `a=T` + `C=1`，iTerm2 发送 `OSC 1337 File=inline=1`；ftxui Screen 新增
    raw escape slot（U+E000+slot placeholder 替换为原始序列）以绕过格宽限制。
  - Bracketed paste：ftxui `app.cpp` 启用/退出禁用 `?2004`，`terminal_input_parser.cpp`
    新增 CSI 200~ ... CSI 201~ 收集并作为单个 `Event::Character` 投递（保留换行不提交）。
  - 鼠标滚轮（WheelUp/Down 3 行）与 PageUp/PageDown（8 行）滚动 transcript（selector 内滚轮移动
    选项），`transcriptHeight` + `focusPosition` 滚动，输入/发送时自动回到底部。
- Azure Entra：`auth.cpp` 新增 `fillAzureCredential`（AD token env、client credentials、
  App Service IDENTITY_ENDPOINT、MSI_ENDPOINT、AZURE_OPENAI_IMDS_ENDPOINT）；`ResolvedCredential`
  新增 `authScheme` 并传播到 provider；Responses 适配器对 `authScheme=="entra"` 发送
  `Authorization: Bearer` 并移除 `api-key`；`config.cpp` 内置 Azure 触发条件扩展。
- MCP P5：
  - `notifications/tools/list_changed` / `prompts/list_changed` 置脏，`McpHost::refreshDirty`
    重新枚举/注册工具并更新 status；stdio/HTTP 请求异常（进程退出、HTTP session 失效）自动
    `reconnect()` 重新 start/initialize 并重试一次。
  - Prompts：`hasPrompts_` 能力探测、`prompts/list`/`prompts/get`；新增
    `list_mcp_prompts`/`get_mcp_prompt` 工具。
  - Sampling/elicitation：服务端请求 `sampling/createMessage` 经 `McpHost::setSamplingHandler`
    （Rpc 使用当前/首个 chat 模型执行）返回 assistant content；`elicitation/create` 支持 handler，
    默认返回 `{"action":"decline"}`。
  - Lazy lifecycle/cache：`lazy: true` 服务启动时不连接，提供 `list_mcp_servers`、
    `list_mcp_tools`、`call_mcp_tool` 按需连接；连接后把工具元数据写入 `mcp-cache.json`，
    下次启动 status 展示缓存工具名。
  - stdio 管道 SIGPIPE：`JsonlProcess::start` 首次忽略 SIGPIPE，`writeLine` 检测 `sawExit_`
    抛错以触发重连，避免 pi-cpp 被 SIGPIPE 终止。
- 测试：`tests/rpc_test.py` 新增 `test_azure_entra`（AD token + completions Bearer 校验）、
  `test_mcp_p5`（prompts/sampling/elicitation/list_changed 刷新/进程崩溃自动重连/lazy 延迟连接与
  缓存文件）、TUI bridged paste/mouse/PageUp/PageDown 与 Kitty/iTerm2 原生图像 escape 断言。
- 验证：构建无告警；ctest 12/12；rpc_test 通过；compare_rpc 6 records match；examples 70/70
  event_errors=0；audit 1161 文件 0 missing。

## 2026-12-31 阶段 3B+ 收口更新

- 已完成：`rpc_conformance` flaky 夹具加固；`pi config` package 资源开关与来源展示；`emitResourcesDiscover` themePaths；QuickJS `webcrypto.subtle` 非对称（RSA-PSS/RSASSA/ECDSA/ECDH）、`X509Certificate` 真实解析校验、`node:http` chunked/keep-alive；TUI md4c Markdown、搜索、树折叠、sessionDir、`/share`/`/bug` 引号解析；E6 本地 `pi-mcp-adapter` Node 后端冒烟记录。
- 仍延后/边界：真实 provider/OAuth/MCP 外部账号验收（本地 `mock-remote-mcp` OAuth 8/8 已通过）；Windows Node 扩展后端与 QuickJS Windows socket/spawn（文档已明确边界；Windows CI 已实际通过）；marketplace 与远程临时刷新；远程自更新/Homebrew/npm 分发（按用户要求本轮不做）；fork 真 IPC、worker SharedArrayBuffer/完整 transferable 等长尾；macOS/Windows Terminal 实机验收按用户要求暂缓。
