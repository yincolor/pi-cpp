# 架构

本文描述 pi-cpp 当前代码的模块划分、职责、依赖关系与关键调用链。实现以 `src/` 与
`CMakeLists.txt` 为准；插件 API 细节见 [`plugins.md`](plugins.md) 与 [`plugin-api.md`](plugin-api.md)，
C++ 嵌入接口见 [`sdk.md`](sdk.md)。

## 1. 总览

pi-cpp 是单个可执行文件 `pi-cpp`：对外提供 RPC（`--mode rpc`，主入口）、print/text、JSON 与交互式
TUI 四种运行方式，同时通过 CMake 导出 `ai`/`agent`/`tools`/`session` 四个静态库供 C++ 项目嵌入。
进程内部是**静态分层的 C++ 库**加一个**内嵌 QuickJS 的插件宿主**：

```text
pi-cpp 可执行文件（src/runtime/src/main.cpp → pi::runtime::runCli）
  ├─ CLI 子命令：auth / mcp / sessions / stats / doctor / completion / packages / plugins /
  │              config / import / share / bug / usage / update
  ├─ 运行模式：interactive TUI（子进程桥接 RPC）/ text / json / rpc
  └─ 运行时装配（runtime）：配置、信任、RPC 服务、MCP、插件宿主、packages、codemode、诊断
        │
        ├─ pi-cpp-session ── pi-cpp-agent ── pi-cpp-ai
        ├─ pi-cpp-tools   ── pi-cpp-agent ── pi-cpp-ai
        └─ pi-cpp-js      ── pi-cpp-ai, quickjs-ng, ts-strip
```

所有 C++ 状态由 RPC 服务端持有；TUI 只是 `pi-cpp --mode rpc` 子进程的客户端，通过 JSONL 协议收发
命令与事件。插件运行在同一进程内的独立 `JsLoop` 线程上，通过显式宿主桥访问 C++ 能力。

## 2. 模块与职责

### 2.1 构建目标

| 目标 | 源目录 | 命名空间 | 依赖（CMake） | 职责 |
| --- | --- | --- | --- | --- |
| `pi-cpp-ai` | `src/ai` | `pi::ai` | 系统 curl/OpenSSL/zlib/zstd/libpng/libjpeg（可选 webp）；vendored simdjson、Asio、reproc | 模型与 Provider 协议、流式客户端、HTTP/SSE/WebSocket、模型目录与注册表、身份、OAuth/凭据、重试/溢出、工具 Schema、图像/分类、JSON |
| `pi-cpp-agent` | `src/agent` | `pi::agent` | `PUBLIC pi-cpp-ai` | Agent 双循环、消息/事件模型、工具编排与并行、取消、嵌套工具调用、压缩/摘要所需钩子 |
| `pi-cpp-tools` | `src/tools` | `pi::tools` | `PUBLIC pi-cpp-agent`（间接 ai）、reproc | 内置工具 `read`/`write`/`edit`/`bash`/`grep`/`find`/`ls`、截断与路径处理 |
| `pi-cpp-session` | `src/session` | `pi::session` | `PUBLIC pi-cpp-agent` | Session v3 存储与树/投影、压缩与分支摘要、导入导出、用量汇总、skills 与 prompt 模板、prompt history |
| `pi-cpp-js` | `src/runtime/src/js` | `pi::runtime::js` | `PUBLIC pi-cpp-ai`、quickjs-ng、`pi-ts-strip` | QuickJS RAII 封装、模块系统（ESM/CJS/JSON/虚拟模块/node_modules 解析）、TS 类型剥离与缓存、`JsLoop` 事件循环、Promise 结算桥、执行期限 |
| `pi-cpp-runtime` | `src/runtime` | `pi::runtime` | `PUBLIC pi-cpp-session`、`pi-cpp-tools`、`pi-cpp-js`、`pi-cpp-ai`；`PRIVATE pi_sqlite3`、FTXUI、zlib、OpenSSL | 应用层：CLI/配置/信任、RPC 服务与装配、TUI、插件宿主、MCP、packages、认证流程、codemode、诊断与更新 |
| `pi-cpp` | `src/runtime/src/main.cpp` | — | `PRIVATE pi-cpp-runtime` | 进程入口，仅调用 `pi::runtime::runCli` |

依赖方向严格单向：

```text
runtime ──> session ──> agent ──> ai
   │           │
   ├──────────> tools ──> agent
   ├──────────> js    ──> ai（以及 quickjs-ng、ts-strip）
   └──────────> ai
```

下层不得包含上层头文件，也不得反向依赖 `runtime`。`pi-cpp-js` 位于 `src/runtime/src/js` 但不依赖
`runtime` 业务代码，仅链接 `pi-cpp-ai`；它不随 C++ SDK 安装导出（见 [`sdk.md`](sdk.md)）。

### 2.2 `pi-cpp-ai`（`src/ai`）

- 类型与配置：`types.hpp`（`ContentBlock`、`AssistantMessage`、`StreamRequest`、`StreamEvent`、
  `Usage`/`Cost`、`ProviderConfig`、`Model`）、`config_value.hpp`、`json.hpp`、`http.hpp`。
- 流式客户端：`stream_client.hpp`（`StreamClient`，同步消费 SSE/WebSocket 并向 sink 投递事件，
  `RequestHooks` 支持请求前/响应头钩子与取消）、`sse.hpp`、`websocket.hpp`。
- Provider 适配器：`openai_completions.hpp`、`openai_responses.hpp`、`anthropic_messages.hpp`、
  `google.hpp`、`google_interactions.hpp`、`azure.hpp`、`bedrock.hpp`、`mistral.hpp`、`cloudflare.hpp`、
  `llama_cpp.hpp`、`pi_messages.hpp`、`adapter.hpp`；认证辅助 `aws_auth.hpp`、`google_vertex_auth.hpp`、
  `oauth.hpp`、`p256.hpp`、`sha256.hpp`。
- 模型目录与身份：`model_registry.hpp`（`ProviderConfig` 共享只读 + 写时复制、`models.json` 覆盖）、
  `identity.hpp`（默认 UA `pi-cpp/<版本>`）、`retry.hpp`、`overflow.hpp`、`strict_tool_rejections.hpp`、
  `constrained_sampling.hpp`、`schema_resolver.hpp`。
- 校验与媒体：`tool_schema.hpp`、`image.hpp`、`image_generation.hpp`、`classifier.hpp`、`zstd.hpp`。

### 2.3 `pi-cpp-agent`（`src/agent`）

- `agent.hpp` / `agent.cpp`：`AgentOptions`、`Agent::prompt()`/`continueRun()`、steering/follow-up 双循环、
  并行与顺序工具执行、取消（`cancel.hpp` 的 `CancelToken`）、重试边界、turn 钩子
  （`convertToLlm`/`transformContext`/`prepareRequest`/`finishTurn`/`prepareNextTurn`）、
  工具前/后钩子与 `message_end` 钩子、run limits。
- `types.hpp`：消息、事件（`AgentEvent`）、`Tool`/`ToolResult`、工具执行上下文与结果 JSON 化。
- `nested_tool_calls.hpp`：嵌套工具调用记录（`<parentToolCallId>/<n>`）、上限与 usage 汇总。
- 只依赖 `pi-cpp-ai`；不感知会话文件、终端、插件或 RPC。

### 2.4 `pi-cpp-tools`（`src/tools`）

- `read.cpp`、`write.cpp`、`edit.cpp`、`bash.cpp`/`bash_command.cpp`、`search.cpp`（`grep`/`find`/`ls`）、
  `truncate.cpp`、`path_utils.cpp`。
- `createDefaultTools()` 及各 `create*Tool()` 工厂，输出统一的 `pi::agent::Tool`。
- `search.cpp` 优先调用随包分发的 `rg`/`fd`，缺失时回退 PATH/`<agentDir>/bin`；`bash` 通过
  `bash.path`/`PI_CPP_BASH` 选择 shell（POSIX `/bin/sh` 或 Windows WSL/Git Bash），行为见
  [`search-backends.md`](search-backends.md) 与 [`edit-and-paths.md`](edit-and-paths.md)。

### 2.5 `pi-cpp-session`（`src/session`）

- `session.hpp` / `session.cpp`：`SessionStore`（v3 JSONL 读写、leaf/parent 树、fork/clone、append 方法）、
  v1/v2 读取迁移、标签、自定义条目与用量条目、HTML/Markdown 导出辅助。
- `compaction.cpp`：`shouldCompact()`、`prepareCompaction()`、`compactSession()`、分支摘要。
- `skills.cpp`、`prompt_templates.cpp`、`prompt_history.cpp`、`usage_totals.cpp`。

### 2.6 `pi-cpp-js`（`src/runtime/src/js`）

- `js_runtime.{hpp,cpp}`：`JsRuntime`/`JsValue`/`JsError` RAII 封装、JSON 互转、全局 `setTimeout`/
  `clearTimeout`、Promise/microtask 泵、`setExecutionDeadline`（看门狗中断）与
  `suspendExecutionDeadline`/`resumeExecutionDeadline`。
- `js_module.{hpp,cpp}`：`VirtualModules`（虚拟模块注册表）与 `JsModuleSystem`（相对/绝对路径、
  `node_modules`、JSON、`.json`、ESM/CJS、虚拟模块解析；TS 源码经 `TsTranspiler` 处理后加载）。
- `js_ts_transpile.{hpp,cpp}`：包装 `third_party/ts-strip`，按源码内容 hash 写入
  `<cacheDir>/<sha256>.js`，原子落盘；不支持的语法返回诊断。
- `js_loop.{hpp,cpp}`：`JsLoop`（专职线程 + 任务队列 + 定时器/微任务泵 + 看门狗期限）与
  `PromiseResolver`（跨线程安全 settlement，经队列回到 loop 线程执行）。

### 2.7 `pi-cpp-runtime`（`src/runtime`）

| 文件/目录 | 职责 |
| --- | --- |
| `src/main.cpp` → `rpc.cpp::runCli` | 子命令分派（`auth`/`mcp`/`sessions`/`stats`/`doctor`/`completion`/`packages`/`plugins`/`config`/`import`/`share`/`bug`/`usage`/`update` 及包别名）、`--help`/`--version`、模式分派 |
| `config.{hpp,cpp}` | CLI 参数解析（`parseCli`）、配置根与 settings 加载/合并、环境变量、信任判定输入、模型/provider 装配、`RuntimeConfig`、`loadConfig()`、内置能力开关与工具过滤 |
| `trust.{hpp,cpp}`、`session_resolve.*`、`file_args.*` | 项目信任存储/判定、会话文件解析、`@file` 与 stdin 输入处理 |
| `rpc.cpp` | 核心 `RpcServer`：命令循环、JSONL 请求/响应/事件、Agent 运行线程、会话管理、工具/模型/压缩/导出、UI 桥、插件宿主与 MCP 装配、钩子分发、`get_plugins`、`pluginHostBridge`、`runCli` |
| `tui.cpp`、`keybindings.*`、`clipboard.*` | FTXUI 行式 TUI（仅作为 RPC 子进程客户端：`JsonlProcess` 启动 `pi-cpp --mode rpc`）、键位、剪贴板 |
| `plugins/` | 插件子系统：`plugin_host.{hpp,cpp}`（发现/加载/调度/宿主桥/诊断）、`plugin_virtual_modules.{hpp,cpp}`（注册 `pi-cpp` 虚拟模块并提供内嵌 JS 资源）、`plugin_codemode_worker.*`（codemode 独立 QuickJS worker）、`plugin_sqlite.*`（codemode 的 SQLite 桥）；JS 资源在 `resources/plugins/`（`runtime_prelude.js`、`host_bootstrap.js`、`modules/PiCpp.js`） |
| `mcp.{hpp,cpp}`、`mcp_cli.*`、`mcp_oauth.*` | MCP stdio/Streamable HTTP 客户端、OAuth、资源/提示/采样/elicitation、CLI |
| `packages.{hpp,cpp}`、`packages_cli.*`、`packages_manager.*` | 原生包状态/安装/CLI、settings `packages` 解析与过滤、插件/skill/prompt 资源注入、`plugins` 静态清单检查（`discoverPluginEntries`、`runPluginsCli`） |
| `auth.{hpp,cpp}`、`auth_cli.*`、`oauth_flows.*` | 凭据解析/store、OAuth 登录刷新、`auth` CLI |
| `builtin_catalog.*`、`model_refresh.*` | 内嵌模型目录数据、`update models` 刷新 |
| `media_tools.*`、`tool_search.*` | 图像生成/分类工具桥、deferred/codemode 工具注册表 |
| `changelog.hpp`、`ecosystem_cli.*`、`crash_log.cpp`、`zip_writer.*`、`prompt_history_store.*` | 变更记录、`doctor`/`sessions`/`stats`/`completion`/`bug`/`share`/`import`/`usage`/`update` 子命令、崩溃记录、zip 导出、prompt history 持久化 |
| `include/pi/runtime/` | 公开头：`runtime.hpp`、`auth.hpp`、`trust.hpp`、`crash_log.hpp` |

## 3. 调用关系

### 3.1 启动装配

```text
main → runCli
  ├─ 子命令（auth/mcp/.../plugins/...）直接分派到各自 CLI 实现
  └─ parseCli → loadConfig
       ├─ 定位配置根（--agent-dir / PI_CPP_AGENT_DIR / XDG / APPDATA）
       ├─ 读取用户 settings、受信任项目 .pi-cpp/settings.json、信任判定、模型注册表与凭据
       └─ 解析 --plugin、packages、内置扩展开关
  → RpcServer 构造（模式 rpc/text/json 共用）
       ├─ 业务工具/媒体工具 → 构造 PluginHost(cwd, userDir, enabled, reserved, packagePaths,
       │        excludes, projectTrusted, cliPaths) → 发现/加载插件 → 应用 CLI flag 值
       ├─ 构造 McpHost（含插件 setup 阶段注册的 MCP server）
       ├─ Agent（tools = 内置工具 + 插件工具 + MCP 工具 + deferred/codemode 目录）
       ├─ SessionStore / prompt history / 扩展 UI 队列
       └─ 发射 session_start → resources.discover 钩子 → 刷新插件宿主快照
```

`RpcServer` 在 `src/runtime/src/rpc.cpp` 中拥有 `pluginHost_`、`mcp_`、`agent_`、`session_`；插件
与宿主的双向交互都经由这里装配的回调：

- `PluginHost::setUiHandler` → `RpcServer::handleExtensionUiRequest`（UI 请求转为
  `extension_ui_request` 事件并经响应队列等待客户端答复）。
- `PluginHost::setHostBridge` → `RpcServer::pluginHostBridge`（会话/模型/设置/MCP/工具执行等
  需要运行时状态的操作）。
- `PluginHost::updateHostSnapshot` ← `RpcServer::refreshPluginSnapshot()`（把 session、model、
  tools、settings、activeToolNames、flagValues、allModels 等写入宿主快照供插件同步读取）。

### 3.2 一轮对话（RPC 与 TUI 共用）

```text
RPC 命令 / TUI → RpcServer（prompt / steer / follow_up）
  → input 钩子（可 handled / transform）
  → 用户消息入队；后台 run 线程执行 Agent::prompt()
       → before_agent_start 钩子（可替换 systemPrompt）
       → context / context_with_system 钩子
       → before_provider_request / before_provider_headers 钩子
       → StreamClient → Provider 适配器 → 流式事件
       → 工具调用：beforeToolCall（tool_call 钩子）→ 工具执行 → afterToolCall（tool_result 钩子）
       → message_end 钩子、turn_end / agent_before_settle 钩子
  → 结果写入 SessionStore（JSONL）并作为 RPC 事件输出
```

压缩路径额外触发 `session_before_compact`，并可消费插件返回的自定义摘要；`/tree`/`switch_leaf`
触发 `session_before_tree`。消息压缩/摘要与上下文边界条目经 `commitBoundaryDrafts` 持久化。

### 3.3 插件调用链

```text
PluginHost（C++ 主线程）
  ├─ JsLoop::callSync（后台 JS loop 线程）
  │    └─ JsRuntime（QuickJS 上下文，加载 runtime prelude + bootstrap + 插件模块）
  │         ├─ importModule(pluginPath) → TsTranspiler（如为 TS）→ QuickJS 字节码缓存
  │         ├─ 默认导出检查 __piCppPlugin → 全局 __pi_cpp_activate_plugin
  │         └─ plugin.setup(api)（api/ctx 由 resources/plugins/modules/PiCpp.js 构造）
  │
  ├─ 工具/命令/快捷键/事件回调 → JsLoop::callSync/post → 插件 handler
  │    ├─ pluginHost.call("plugin.sync", op, params)  同步宿主操作（fs/env/ui/session/注册查询…）
  │    └─ pluginHost.callAsync("plugin.async", op, …) 异步宿主操作（exec / http）
  │          → 宿主工作线程 → Core::runAsyncHostOp → PromiseResolver 回到 loop 线程
  │          → 进度/流式分块经 emitPluginEvent → __pi_cpp_plugin_event(opId, kind, payload)
  │
  └─ 插件内部同步桥（registerTool/on/sendMessage/...）→ host_bootstrap.js 状态
       → tool.register / command.register / shortcut.register / flag.register / provider/mcp 注册
       → Core 记录并在 buildSnapshots()/syncExtensionRegistrations() 反映到运行时
```

`runtime_prelude.js`（标准 Web/JS 全局）、`host_bootstrap.js`（自有 API 的扩展注册/事件钩子分发
核心与 `__pi_cpp_bridge`）与 `modules/PiCpp.js`（公共 `pi-cpp` 模块）在构建期由
`cmake/generate_plugin_js_header.cmake` 嵌入 `plugin_js_sources.hpp`（`kRuntimePrelude`/`kBootstrap`/
`kPiCpp`）；`plugin_virtual_modules.cpp` 将 `pi-cpp` 注册为唯一虚拟模块，并在宿主创建 QuickJS
上下文后依次求值 prelude 与 bootstrap。`host_bootstrap.js` 内部的 `__pi_cpp_*` 全局属于实现细节，
不是插件公共契约。

### 3.4 codemode

`codemode` 是核心内置工具（`rpc.cpp` 的 `CoreCodemodeTool`），由 `plugin_codemode_worker.*` 在独立
QuickJS 环境中执行用户脚本，并通过宿主桥调用工具目录（`codemode.tool`）、激活工具
（`codemode.setActiveTools`）以及 `models.classify`/`models.generateImages`。因此 codemode 不依赖
`PluginHost` 的插件加载流程，但共享宿主桥接约定。

### 3.5 TUI 桥接

`runTui()`（`tui.cpp`）用 `JsonlProcess` 启动 `pi-cpp --mode rpc` 子进程并转发 CLI 参数；TUI 仅
维护视图、输入、本地选择器与终端协议，所有会话、工具、插件、MCP 状态都在 RPC 子进程中。扩展 UI
请求通过 RPC `extension_ui_request` / `extension_ui_response` 往返。

## 4. 进程与线程模型

| 执行体 | 位置 | 说明 |
| --- | --- | --- |
| 主线程 / 命令循环 | `RpcServer`（`rpc.cpp`） | 读取 JSONL 命令、分发处理、输出响应/事件；会话与工具状态在此串行化 |
| Agent 运行线程 | `RpcServer::startRunThread` | 执行 `Agent::prompt()`，流式事件经输出队列回写；`abort`/`steer` 跨线程安全 |
| 插件 JS 线程 | 每个 `PluginHost` 一个 `JsLoop` | 独占 `JsRuntime` 与 `JsModuleSystem`；所有加载、回调、事件经 `callSync`/`post` 序列化 |
| 插件异步工作线程 | `Core::runAsyncHostOp` | 仅 `plugin.exec`/`plugin.http.request`；完成后通过 `PromiseResolver` 在 JS 线程结算 |
| 媒体任务 worker | `RpcServer::runMediaTask`（`rpc.cpp`） | `generate_images`/`classify` 的 RPC 请求在 detached 线程执行 provider 调用；状态/结果登记于 `mediaTasks_`，事件/响应经线程安全输出写回；`shutdownMediaTasks` 取消并等待回收 |
| codemode worker | `plugin_codemode_worker.*` | 独立 `JsLoop` 运行 codemode 脚本，超时/内存限制独立 |
| 缓存预热/刷新 | `RpcServer` | 模型目录缓存预热、`update models` 等后台任务 |
| TUI 子进程 | `tui.cpp` | 独立的 `pi-cpp --mode rpc` 进程；TUI 进程本身只做渲染与 RPC 客户端 |

看门狗：`JsRuntime` 维护执行期限。`PluginHost` 的每次入口调用（模块加载/工厂、`setup`、
工具、命令、快捷键、钩子/事件、UI/渲染回调）都由 `ExtensionWatchdog` 设置墙钟预算
（`extensionWatchdogTimeoutMs()`，默认 30000 ms，`PI_CPP_PLUGIN_TIMEOUT_MS` 可覆盖，`0` 关闭，上限
3600000 ms）；QuickJS 中断处理中止超时脚本。`await` 未结算 Promise 期间期限暂停并在结算后恢复，
等待宿主 Promise 本身有 300000 ms 上限。`JsLoop` 对微任务/定时器泵也应用期限。

HTTP 流式：`StreamClient` 在调用线程同步读 SSE/WebSocket 并向 sink 投递 `StreamEvent`；插件
`ctx.http.fetch` 走 `pi::ai::HttpClient`/流式回调，在工作线程中执行，取消由 `AsyncOpState` 标志
驱动。

## 5. 配置、状态与持久化

- **配置根**：Linux/macOS `$XDG_CONFIG_HOME/pi-cpp`（默认 `~/.config/pi-cpp`），Windows
  `%APPDATA%\pi-cpp`；`PI_CPP_AGENT_DIR` 或 `--agent-dir` 可覆盖。根目录下收敛 `settings.json`、
  `models.json`、`auth.json`、`mcp.json`、`mcp-auth.json`、`mcp-cache.json`、`trust.json`、
  `plugins/`、`skills/`、`prompts/`、`sessions/`、`cache/plugins/`、`git/`、`packages/`、
  `crashes.json`、`prompt-history.jsonl` 等。
- **项目目录**：仅 `<cwd>/.pi-cpp/`（`settings.json`、`mcp.json`、`plugins/`、`skills/`、`prompts/`、
  `git/`、`packages/`、`packages.json`）。除上下文文件（`AGENTS.md` 等）外，项目配置与资源受
  `trust.json` / `--approve` / `defaultProjectTrust` 门控，详见 [`project-settings.md`](project-settings.md)。
- **会话**：`<agentDir>/sessions/`（可用 `PI_CPP_SESSION_DIR` / `--session-dir` 覆盖）下的
  pi Session v3 JSONL；会话条目包含消息、工具结果、压缩、分支摘要、标签、自定义条目与用量条目。
- **插件缓存**：`<agentDir>/cache/plugins/` 保存 TS 转译结果与 QuickJS 字节码，按源码内容 hash
  与格式版本寻址。
- **扩展资源**：插件从 `.pi-cpp/plugins`、`<agentDir>/plugins`、settings `plugins`、`--plugin`、
  packages 的 `pi-cpp.plugins` 发现；`skills`/`prompts` 由 `pi-cpp-session` 与 runtime 资源加载器
  合并。

## 6. 构建与扩展点

- 核心 Agent/工具/RPC 不依赖插件即可运行；`PluginHost` 为空或全部插件加载失败时只输出诊断。
- 可替换/扩展位置：
  - Provider 与协议适配：`src/ai`（`ProviderConfig.api` 选择适配器，`models.json` 覆盖）；
  - 工具：内置工具在 `src/tools`，插件工具经 `PluginHost` 合并进 `Agent`；
  - 资源：skills / prompt templates / 上下文文件 / MCP server；
  - 外部集成：RPC 命令与事件（见 [`rpc-conformance.md`](rpc-conformance.md)）；
  - C++ 嵌入：`ai`/`agent`/`tools`/`session` 静态库（见 [`sdk.md`](sdk.md)）。
- 构建选项、依赖与测试矩阵见 [`install.md`](install.md) 与 [`ci.md`](ci.md)。
