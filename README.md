# pi-cpp

pi-cpp 是一个**自有的 C++17 coding harness**：把模型调用、Agent 循环、工具执行、会话持久化、扩展运行时、MCP 与终端界面收敛到一个独立的可执行文件中，并以 **RPC 模式作为主要对外入口**供编辑器、自动化脚本和其他程序调用，同时保留完整的 CLI 与交互式 TUI。

它源自对 [pi coding agent](https://github.com/badlogic/pi-mono) 的 C++ 重实现；自 2027-01-02 起**范围冻结为自有精简 harness**，上游 pi 1.12.0 仅作历史行为参考，不再追平上游版本（见 [`docs/scope.md`](docs/scope.md)）。

它不是包装脚本或简单 CLI 前端：AI 适配器、Agent 双循环、工具系统、Session v3、QuickJS 扩展宿主、MCP 客户端和 TUI 均由 C++ 实现，核心分层库也可以单独嵌入其他 C++ 项目（见 [`docs/sdk.md`](docs/sdk.md)）。

**核心特点一览**

- **RPC 优先**：严格 JSONL 协议覆盖 prompt、steer、abort、会话、设置、扩展 UI、模型/统计等命令，既是其他程序的集成接口，也是 TUI 的唯一状态后端。
- **单二进制、自包含**：不依赖 Python/Node 运行时；搜索工具 `fd`/`rg` 随包分发；QuickJS 插件运行时内嵌 quickjs-ng。
- **全链路流式 Agent**：多协议 Provider、流式 thinking/tool calls、prompt caching、自动重试、上下文压缩、并行工具调用与双循环消息。
- **可扩展**：内嵌 quickjs-ng 的 TS/JS 插件运行时 + TS 类型剥离 + 字节码缓存；系统 Node 扩展后端与 pi 兼容层已移除，QuickJS 是唯一运行时；插件使用 pi-cpp 自有插件 API v0.2（`pi-cpp` 模块 + 显式宿主能力：fs/exec/http 流式与取消/模型/嵌套工具调用/会话，见 [`docs/plugins.md`](docs/plugins.md)）。
- **工程化与离线友好**：v3 会话与树/分支、项目信任、XDG 单配置根、包管理、崩溃记录、`doctor` / `bug` 诊断、完整 CTest 与多平台 CI/打包。

当前状态（2027-01-02）：本地 `ctest` 注册 **20 项**（其中 **14 项 portable**）；GitHub Actions CI 已全部成功（Linux 全量、Windows MSVC portable + 便携 ZIP、Debian 12 全量与 deb/rpm/tar 打包，并含 sanitizer/coverage/benchmark 三个 job）。配置根统一为 `~/.config/pi-cpp`（Windows `%APPDATA%\pi-cpp`），默认 User-Agent 为 `pi-cpp/<版本>`，不再读取 `~/.pi/agent` 与项目 `.pi/`。上游 parity 工具/文档与真实接口脚本已按范围冻结删除；系统 Node 扩展后端、pi 扩展 API/虚拟模块、Node 内置 shim 与 `packages` 的 npm 源均已移除，插件统一使用 QuickJS 上的 `pi-cpp` 自有插件 API。Linux 真实 Kitty/xterm 终端验收通过，本地远程 MCP/OAuth 验收通过。

## 定位与设计原则

1. **RPC 是一等契约**：所有会话、扩展、MCP、工具与模型能力都通过 RPC 暴露；TUI 也只是 RPC 的一个客户端，避免出现两套状态机。
2. **单二进制、静态分层**：五层 C++ 静态库按单向依赖组织（`runtime → session → agent → ai`、`tools → agent → ai`），核心逻辑不依赖终端或进程入口，可嵌入复用。
3. **插件是可选边界**：QuickJS 插件通过 pi-cpp 自有 `pi-cpp` 模块（`definePlugin` + 显式宿主能力）接入；核心 Agent/工具/RPC 不依赖插件即可工作。
4. **精简冻结、以自身需要演进**：不再因为上游新增而新增功能；删除只针对明确不用的项；变更按 L0/L1/L2/L3 分层规则评审（见 [`docs/scope.md`](docs/scope.md)）。
5. **可诊断、可离线验证**：协议与适配器由单元/mock/PTY 集成与 conformance 夹具覆盖；内嵌模型目录和搜索工具，构建完成后可离线复用依赖缓存。

## 功能总览

### 执行模式

| 模式 | 入口 | 用途 |
| --- | --- | --- |
| **RPC** | `--mode rpc` | 主集成入口：stdin/stdout JSONL 请求、响应与事件流；覆盖 prompt、steer/follow-up、abort、会话/树、设置、扩展 UI、模型/统计、导出等命令 |
| **交互式 TUI** | 直接运行（TTY） | FTXUI 终端界面；通过 RPC 子进程复用会话/扩展/MCP/工具逻辑 |
| **Print/Text** | `-p` / `--print` | 单次运行并输出最终 assistant 文本 |
| **JSON** | `--mode json` | 输出结构化事件流，便于脚本消费 |
| **子进程桥接** | TUI → `pi-cpp --mode rpc` | TUI 只负责渲染/输入与本地选择器，所有业务状态由 RPC 子进程持有 |

RPC 协议细节与一致性夹具见 [`docs/rpc-conformance.md`](docs/rpc-conformance.md)；插件通过 `ctx` 宿主能力访问文件/进程/网络等（见 [`docs/plugins.md`](docs/plugins.md)）。

### Agent 内核

- 双循环模型：steering / follow-up 消息队列、turn 中途引导与排队补充。
- 并行工具调用、取消/中止、自动重试、超时与 run limits（max turns / max cost 等）。
- 上下文管理：自动/手动压缩、分支摘要、prompt caching 与缓存保留策略。
- 工具生命周期钩子：参数校验、`beforeToolCall`/`afterToolCall`、`onUpdate` 部分结果、结构化 `details`/`structuredContent`。
- 项目信任、权限边界、输出结构化 schema 与错误模型。

### Provider 与 AI 能力

- 多协议适配器：OpenAI Completions/Responses、OpenAI Codex（SSE/WebSocket）、Anthropic Messages、Google GenAI/Vertex/Interactions、Azure Responses、Amazon Bedrock ConverseStream、Mistral、Cloudflare、llama.cpp、pi-messages 等。
- 流式解码、thinking/reasoning 级别、tool calls、usage/cost 统计、服务端错误分类与重试、strict tools、请求级 `onPayload` 与 `debug=1` 诊断。
- 内嵌模型目录（44 provider / 1964 模型）：按 provider 分批解析、`ModelRegistry` 共享只读 + 写时复制、`models.json` 覆盖、`update models` 刷新与账户个性化目录。
- 凭据：API key、环境变量插值、`!command`、`auth.json`、OAuth 登录/刷新（10 个内置 flow）与 `auth` CLI；统一 `identity` 生成默认 UA `pi-cpp/<版本>`（provider 强制专用 UA 保留）。
- 图像处理（解码/EXIF/缩放/编码、图像生成）与分类器调用。

### 工具系统

内置 7 个核心工具：`read`、`write`、`edit`、`bash`、`grep`、`find`、`ls`，并附带：

- `grep`/`find` 优先使用随包分发的内置 `ripgrep` 与 `fd`（Linux/Windows x86_64/aarch64、macOS arm64），不依赖系统安装或运行时下载；缺失时回退 `<agentDir>/bin` 与 `PATH`。
- `bash` 跨平台语义：POSIX shell / Windows 走 `bash.path`、`PI_CPP_BASH` 指定的 WSL 或 Git Bash（不回退 cmd/PowerShell），支持超时、后台进程保活检测与取消。
- 工具结果截断与快照、参数 JSON Schema 校验、编辑路径/权限检查。
- QuickJS `codemode` JS 脚本工具（独立 worker 执行与超时/内存限制）、`tool_search` 延迟工具发现，以及 MCP 代理/按需资源工具。
- 插件可注册自定义工具、命令、快捷键、provider 与 MCP server；MCP 工具默认按 `codemode` exposure 暴露（可配置 `direct`/`deferred`/`hidden`）。

### 会话与上下文

- **Session v3** 兼容（可读迁移 v1/v2）：JSONL 条目、leaf/parent 树、fork/clone、上下文压缩与分支摘要。
- 会话续接与选择：`--continue`、`--resume`、`--session <path|id>`、`--fork`、`--session-id`、`--session-dir`、`--no-session`；`import` 导入已有 JSONL 会话；prompt history 跨进程持久化。
- 导出与统计：HTML/Markdown/JSONL 导出、session stats、`/share`、`/tree` 分支切换。
- 上下文文件：`AGENTS.md`/`AGENTS.override.md`/`CLAUDE.md` 祖先链与 git worktree shadow 规则、`SYSTEM.md`/`APPEND_SYSTEM.md`。
- 资源加载：skills、prompt templates（`/skill:` 命令、模板展开）、项目/用户设置合并与项目信任门控；配置详见 [`docs/project-settings.md`](docs/project-settings.md)。

### 插件扩展（QuickJS 自有 API）

- 内嵌 **quickjs-ng**，加载 pi-cpp 自有 TypeScript/JavaScript 插件；唯一虚拟模块为 `pi-cpp`（`definePlugin` + 显式 `ctx` 宿主能力），不再提供 pi/Node 兼容虚拟模块。
- 插件目录：`.pi-cpp/plugins/` 与 `<agentDir>/plugins/`（项目目录受 trust 门控），以及显式 `-e` 路径和 packages 资源。
- 插件能力：工具（JSON Schema 参数、exposure/namespace/元数据、部分更新）、命令、快捷键、flag、事件生命周期钩子（tool/message/input/context/provider/resources/turn 及 `session_before_compact`/`session_before_tree` 等透传钩子）、UI（notify/confirm/select/input/editor/status/widget/编辑器文本）、`ctx.fs`（文本/字节/stat/mkdir/remove/rename）、`ctx.env`、`ctx.exec`（异步 + `AbortSignal` 取消 + stdout/stderr 进度）、`ctx.http.fetch`（缓冲/流式/二进制/取消）、`ctx.models`（图像/分类模型）、`ctx.executeTool`（嵌套调用）、`ctx.session`、provider/MCP 注册（含注销）、消息注入与 usage 记录；自带轻量 `schema` 与 `createAbortController`（替代 TypeBox）。
- **TS 类型剥离**由 `third_party/ts-strip` 在运行时完成，结果与 QuickJS 字节码写入 `<agentDir>/cache/plugins/`；不支持的语法/模块导入显式诊断并跳过该插件。
- **异步宿主调用**：`ctx.exec` 与 `ctx.http.fetch` 通过 `pluginHost.callAsync` 在工作线程执行（Promise 经 `JsLoop::PromiseResolver` 回到 loop 线程结算），await 期间不阻塞插件定时器/回调；await 期间看门狗预算暂停并在 settle 后恢复。
- **执行看门狗**：插件入口默认 30s 执行期限（`PI_CPP_PLUGIN_TIMEOUT_MS` 可配置，`0` 关闭），死循环会被中断为明确错误，运行时仍可继续处理后续请求。
- **加载 profiling 与诊断**：`PI_CPP_PLUGIN_PROFILE=1` 输出 discover/setup/bootstrap/import/apply/snapshots/transpile/bytecode 与最慢插件耗时；RPC `get_plugins` 返回每个插件的加载状态/耗时/错误与缓存统计；`pi-cpp doctor` 含 `plugins` 静态检查。
- 清单字段：`package.json` 使用 `"pi-cpp": {plugins, skills, prompts}`（旧 `"pi"` 被拒绝）；原生包 CLI 使用 `pi-cpp-package.json`。
- 本版本不提供 Node 内置模块仿真、pi SDK 模块、durable/telemetry/chord 等占位模块。宿主协议与 API 详见 [`docs/plugins.md`](docs/plugins.md)。

### MCP

- **stdio** 与 **Streamable HTTP** transport，将服务器工具注册为 `mcp__<server>__<tool>`。
- OAuth：RFC 9728 protected resource metadata discovery、DCR/预注册/CIMD、PKCE、refresh、401 重试、403 `insufficient_scope` step-up、`lastChallenge`、外部登录重连与 logout 清理。
- 生命周期：连接/自动重连、`tools/list_changed` 刷新、`lazy: true` 延迟连接、`mcp-cache.json` 工具缓存、exposure（`direct`/`deferred`/`hidden`/`codemode`）与 reserved 工具名保护。
- `resources/templates/read`、`prompts/list/get`、服务端 sampling/elicitation；`pi-cpp mcp add/remove/list/login/logout` CLI 与项目级 trusted `mcp.json`。详见 [`docs/mcp.md`](docs/mcp.md)。

### Packages、配置与 CLI

- settings `packages` 配置：仅支持本地目录与 git 源（npm 源已移除），读取 `package.json` 的 `"pi-cpp"` 清单（`plugins`/`skills`/`prompts`，默认发现 `plugins/`），过滤对象使用 `plugins`/`skills`/`prompts` 与 `PI_OFFLINE`；原生包 CLI 使用 `pi-cpp-package.json`（`resources.plugins`）。
- `pi-cpp packages add|remove|list|info|enable|disable|update|validate`；`pi-cpp config` 列出并开关包内资源。
- 常用子命令：`auth`、`mcp`、`packages`、`plugins`、`config`、`sessions`、`stats`、`doctor`、`completion`、`import`、`share`、`bug`、`usage`、`update`。
- 内置 CHANGELOG 数据、`/changelog`、版本更新「What's New」与扩展更新提示；崩溃记录与 `bug` 诊断包。

### TUI 体验

- 基于 FTXUI 的行式 TUI：流式输出、折叠 thinking、工具调用/结果展示、状态/通知区与累计成本。
- md4c 0.5.3 Markdown 渲染：标题、段落、强调、链接、引用、列表/任务列表、表格、代码块。
- 真实终端键盘协议：Kitty keyboard protocol / xterm modifyOtherKeys，支持 `Shift+Enter` 多行输入与通用 CSI-u 解析。
- 终端图片协议自动探测（Kitty graphics / iTerm2 OSC 1337 / Unicode 半块回退）与剪贴板图片粘贴。
- 本地选择器：模型、推理级别、会话恢复、`/tree` 分支切换、`/settings`、MCP、扩展 select 搜索；设置热更新、项目信任提示、扩展 status/widget。

## 架构

### 总体分层

```text
                    ┌──────────────────────────────────────────────┐
                    │                pi-cpp 可执行文件              │
                    │   CLI / Print / JSON / RPC Server / TUI      │
                    └──────────────────────┬───────────────────────┘
                                           │
                    ┌──────────────────────▼───────────────────────┐
                    │ runtime  pi-cpp-runtime（pi::runtime）        │
                    │  模式分派 · RPC JSONL · TUI 桥 · 配置/信任     │
                    │  凭据/更新 · MCP 客户端 · packages · 扩展宿主  │
                    │  会话恢复/导出 · doctor/bug/crash log         │
                    └──────┬──────────────┬───────────────┬─────────┘
                           │              │               │
                ┌──────────▼───┐   ┌──────▼──────┐  ┌─────▼──────────┐
                │ session      │   │ tools       │  │ js runtime     │
                │ pi-cpp-      │   │ pi-cpp-     │  │ pi-cpp-js      │
                │ session      │   │ tools       │  │ QuickJS/模块/TS │
                │ v3/投影/导入 │   │ 内置/媒体/  │  │ 字节码/事件循环 │
                └──────┬───────┘   │ codemode    │  └─────┬──────────┘
                       │           └──────┬──────┘        │
                       │                  │               │
                ┌──────▼──────────────────▼───────────────▼──────┐
                │ agent  pi-cpp-agent（pi::agent）               │
                │  Agent 双循环 · 消息/事件 · 工具编排/并行 ·     │
                │  取消 · 压缩/摘要钩子 · 嵌套工具调用            │
                └──────────────────────┬─────────────────────────┘
                                       │
                ┌──────────────────────▼─────────────────────────┐
                │ ai  pi-cpp-ai（pi::ai）                        │
                │  StreamClient · HTTP/SSE/WebSocket · JSON       │
                │  Provider 适配器 · 模型目录/Registry · 凭据/OAuth│
                │  重试/溢出/工具 Schema · 图像/分类              │
                └────────────────────────────────────────────────┘
```

依赖方向严格单向：`runtime → session → agent → ai`、`tools → agent → ai`、`runtime → pi-cpp-js → ai`（`pi-cpp-js` 位于 `src/runtime/src/js`，供扩展宿主使用）。禁止下层包含上层头文件。

| 模块 / 目标 | 源目录 | 命名空间 | 职责 |
| --- | --- | --- | --- |
| `pi-cpp-ai` | `src/ai` | `pi::ai` | Provider 协议适配、流式客户端、HTTP/SSE/WebSocket、模型目录与 Registry、身份、OAuth/凭据、重试、工具参数校验、图像/分类、JSON |
| `pi-cpp-agent` | `src/agent` | `pi::agent` | Agent 双循环、消息与事件模型、工具调用编排、并行/嵌套调用、取消 token、压缩与摘要接口 |
| `pi-cpp-tools` | `src/tools` | `pi::tools` | `bash`/`read`/`write`/`edit`/`grep`/`find`/`ls` 等内置工具与媒体/codemode 支撑 |
| `pi-cpp-session` | `src/session` | `pi::session` | Session v3 存储、投影、树/分支、导入导出、usage、skills 与 prompt templates |
| `pi-cpp-js` | `src/runtime/src/js` | `pi::runtime::js` | QuickJS RAII 封装、ESM/CJS/JSON/虚拟模块系统、TS 类型剥离与缓存、JsLoop 事件循环与定时器、字节码缓存 |
| `pi-cpp-runtime` | `src/runtime` | `pi::runtime` | 应用面：CLI 参数与配置、信任、RPC、TUI、扩展宿主、MCP、packages、认证 CLI、会话恢复、诊断与更新 |
| 可执行 `pi-cpp` | `src/runtime/src/main.cpp` | — | 进程入口，按参数分派 CLI/print/json/rpc/TUI 与子命令 |

对外 C++ SDK 导出 `ai`/`agent`/`tools`/`session` 四个静态库与 CMake package config（`find_package(pi-cpp)`）；`runtime` 作为应用面随可执行文件分发。详见 [`docs/sdk.md`](docs/sdk.md)。

### 进程与线程模型

- **单进程 CLI/RPC**：`--mode rpc` 在 stdin/stdout 上读写 JSONL；请求与响应带 `id` 配对，流式进度与扩展 UI 请求作为事件输出，命令在运行时会话对象上串行/异步执行。
- **TUI 子进程桥接**：交互式 TUI 通过 `JsonlProcess` 启动自身的 `pi-cpp --mode rpc` 子进程并转发常用 CLI 参数；会话、扩展、MCP、工具、压缩与模型状态全部由 RPC 子进程持有，TUI 仅维护视图、输入与少量本地选择器。
- **QuickJS 插件线程**：每个 `PluginHost` 在需要时创建一个 `JsLoop` 线程，独占一个 `JsRuntime` 与 `JsModuleSystem`；加载、事件、工具、命令及 UI 回调都通过 `callSync`/`post` 序列化到 loop 线程执行。宿主通过 `pluginHost.call`（同步快速操作）与 `pluginHost.callAsync`（`exec`/HTTP 等工作线程操作，经 `PromiseResolver` 结算）桥回 C++ `Core`；`codemode` 使用独立的 worker loop。
- **看门狗**：插件入口由 `ExtensionWatchdog` 设置墙钟期限，QuickJS 中断处理在到期时中止脚本；`JsLoop` 对微任务/定时器泵同样限时，避免无限微任务或零延迟定时器链；await 宿主 Promise 期间预算暂停。
- **HTTP/流式**：`StreamClient` 在调用线程同步消费 SSE/WebSocket 并投递 `StreamEvent`；sink 抛 `CancelException` 或取消回调触发中止。

### 关键流程

**1) 启动装配**

```text
argv / env
  → config.cpp：定位配置根（XDG / %APPDATA% / PI_CPP_AGENT_DIR / --agent-dir）
  → 加载用户与项目 settings、trust、环境变量覆盖、模型目录与 models.json/auth.json
  → 构建工具集（内置工具 + skills/prompts/context files + packages + 扩展快照）
  → 构建 MCP 客户端（mcp.json / OAuth / lazy 连接）
  → 进入模式：RPC / TUI / print / json / 子命令
```

**2) 一轮对话（RPC 或 TUI 共用）**

```text
client/TUI → rpc.cpp 命令
  → AgentSession 组装上下文与系统提示（含 before_agent_start 等扩展钩子）
  → provider 适配器 / StreamClient → 流式 assistant 事件
  → 若有工具调用：并行执行（beforeToolCall/afterToolCall 钩子、取消、更新回调）
  → 工具结果回填 → 再次调用模型，直到得到最终回复或触发限制
  → 会话条目写入 Session v3（JSONL）→ 事件发回 client/TUI
```

**3) QuickJS 扩展调用链**

```text
PluginHost 发现（项目 .pi-cpp/plugins、用户 plugins、settings、-e、packages）
  → 信任门控 + TS 剥离/缓存
  → JsModuleSystem 加载 `pi-cpp` 模块（资源位于 resources/plugins/，构建期嵌入）
  → host_bootstrap 注入内部辅助（__pi_cpp_activate_plugin / __pi_cpp_call_tool / __pi_cpp_dispatch_event 等）
  → 插件 setup(api) 注册工具/命令/钩子 → 生成宿主快照（工具、命令、UI 能力）
运行时：宿主 callSync/post → ExtensionWatchdog → JS handler
        → pluginHost.call(kind, op, …) → Core::dispatchSync 宿主快速操作（fs/注册/UI/会话）
        → pluginHost.callAsync(kind, op, …) → 工作线程执行（exec/HTTP）→ Promise 在 loop 线程结算
        → 插件 UI 请求经 RPC extension_ui_request 与客户端往返
```

**4) 持久化与目录布局**

- 用户配置根：Linux/macOS `$XDG_CONFIG_HOME/pi-cpp`（默认 `~/.config/pi-cpp`），Windows `%APPDATA%\pi-cpp`；可用 `PI_CPP_AGENT_DIR` 或 `--agent-dir` 覆盖；不再读取 `~/.pi/agent` 或 `~/.config/.pi-cpp`。
- 根目录下收敛 `settings.json`、`models.json`、`auth.json`、`mcp.json`、`mcp-auth.json`、`mcp-cache.json`、`trust.json`、`plugins/`、`skills/`、`prompts/`、`sessions/`、`cache/plugins/`、`git/`、`packages/` 等；会话目录默认在根下 `sessions/`，可用 `PI_CPP_SESSION_DIR` 或 `--session-dir` 覆盖。
- 项目级只识别 `<cwd>/.pi-cpp/`（`settings.json`、`mcp.json`、`plugins/`、`skills/`、`prompts/`、`git/`、`packages/` 等），其中的 trust 敏感资源仅在项目受信任时加载；不扫描项目 `.pi/`。
- 会话文件为 pi Session v3 JSONL（含 header、message、compaction、branch summary、label 等条目与 leaf/parent 树关系），读取兼容 v1/v2 迁移。

### 项目结构

```text
src/
  ai/       pi-cpp-ai       Provider 适配器、HTTP/SSE/WebSocket、模型与凭据、图像/分类
  agent/    pi-cpp-agent    Agent 循环、消息/事件模型、工具编排、取消与嵌套调用
  tools/    pi-cpp-tools    文件/Shell/搜索/媒体/codemode 等工具实现
  session/  pi-cpp-session  Session v3 持久化、投影、导入导出、skills/prompts
  runtime/  pi-cpp-runtime  CLI、RPC、TUI、扩展宿主、MCP、配置、packages 与诊断
    include/pi/runtime/     公开 SDK 头
    src/
      main.cpp              进程入口与模式/子命令分派
      rpc.cpp               RPC JSONL 协议与运行时会话
      tui.cpp               FTXUI TUI（经 RPC 子进程）
      config.cpp            配置根/设置/信任/模型与资源装配
      mcp.cpp / mcp_cli.cpp MCP 客户端与 CLI
      packages*.cpp         packages 解析、安装与资源注入
      auth*.cpp             OAuth flow、凭据与 auth CLI
      js/                   QuickJS 封装、模块系统、TS 剥离、事件循环
      plugins/              插件宿主（plugin_host、pi-cpp 模块、自有插件 API、codemode worker、SQLite 桥）
third_party/                第三方源码与内置 fd/rg、md4c、reproc、ts-strip 等
resources/plugins/          嵌入式资源（host_bootstrap.js 与 modules/PiCpp.js）
cmake/                      FetchContent、FTXUI overlay 与头文件生成脚本
tests/                      单元测试、RPC/PTY 集成测试、夹具与 Mock HTTP/SSE
scripts/                    测试运行、conformance、coverage、benchmark 与打包辅助
docs/                       各模块行为、协议与验收文档
```

## 构建与安装

### 环境要求

- CMake 3.20+，C++17 编译器（GCC 8+ / Clang 7+ / MSVC 2019+）。
- 必需开发库：libcurl、OpenSSL、zlib、zstd、libpng、libjpeg（缺少时配置阶段直接报错）。
- 可选：libwebp（缺少时仅 WebP 图像转换/预览降级）。
- 可选测试依赖：系统 Node.js（仅 `mock_remote_mcp*` 远程 MCP 测试夹具使用，非插件运行时依赖）。
- 首次配置需访问 `codeload.github.com` 下载固定版本依赖：`simdjson`、Asio、FTXUI、quickjs-ng；之后可离线复用缓存。
- `reproc`、`ts-strip`、`md4c` 与预编译 `fd`/`rg` 已 vendored 在 `third_party/`。

Debian/Ubuntu 示例：

```bash
sudo apt-get install -y cmake ninja-build g++ pkg-config \
  libcurl4-openssl-dev libssl-dev zlib1g-dev libzstd-dev \
  libpng-dev libjpeg-dev libwebp-dev dpkg-dev rpm file
```

### 编译与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure -j$(nproc)
```

> `CMakeLists.txt` 未指定 `CMAKE_BUILD_TYPE` 时默认使用 Debug；发布/分发请显式使用 Release，必要时 `strip` 调试符号以减小二进制体积。

首次配置后可离线复用：

```bash
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
```

也可使用 `CMakePresets.json`：`cmake --preset dev|release|ci|sanitizer|coverage`。更完整的平台依赖、安装与更新说明见 [`docs/install.md`](docs/install.md)。

### 安装与打包

```bash
scripts/install.sh --prefix "$HOME/.local"
# 或
cmake --install build --prefix "$HOME/.local"
```

发布产物通过 CPack 生成：Linux `deb`/`rpm`/通用 `tar.gz`，Windows 便携 `ZIP`；推送 `vX.Y.Z` tag 时 CI 创建 GitHub Release 并附加产物。安装包内置 `libexec/pi-cpp/bin/{fd,rg}` 与第三方许可证。

## 快速使用

```bash
# 交互式 TUI
./build/pi-cpp

# 单次运行
./build/pi-cpp -p "解释当前仓库并列出待办"

# JSON 事件流
./build/pi-cpp --mode json -p "hello"

# RPC 模式（JSONL stdin/stdout）
./build/pi-cpp --mode rpc

# 指定模型与配置目录
./build/pi-cpp --provider openai --model gpt-4.1-mini --agent-dir ~/.config/pi-cpp

# 加载插件
./build/pi-cpp --plugin ./my-plugin.ts

# 查看模型、诊断、会话与统计
./build/pi-cpp --list-models
./build/pi-cpp doctor
./build/pi-cpp sessions list
./build/pi-cpp stats --all
```

> Windows 上 `bash` 工具按 `bash.path` / `PI_CPP_BASH` 使用 WSL 或 Git Bash，不会回退 cmd/PowerShell。原生 Windows 下部分 QuickJS socket/server/spawn 能力不完整，复杂插件建议使用 WSL/Git Bash 或 Linux 环境。

## 测试与验收

- 完整回归：`ctest --test-dir build --output-on-failure -j$(nproc)`，共 **20 项**（`sse`、`js_module`、`js_loop`、`ts_strip`、`keybindings`、`plugins`、`js_runtime`、`catalog`、`config`、`core`、`agent`、`tools`、`session`、`ai_mock_sse`、`rpc`、`rpc_conformance`、`evals`、`models_refresh`、`mock_remote_mcp_protocol`、`mock_remote_mcp`；其中 `portable` 标签 **14 项**）。
- 本地无 PTY 环境可排除 `rpc`：`ctest --test-dir build -LE pty --output-on-failure`（19 项）；只跑跨平台测试：`ctest --test-dir build -L portable`（14 项）。
- RPC/PTY 集成：`python3 tests/rpc_test.py build/pi-cpp`；协议形状对拍：`python3 scripts/rpc_conformance.py --binary ./build/pi-cpp`。
- 插件加载 profiling：`PI_CPP_PLUGIN_PROFILE=1 ./build/pi-cpp --mode rpc ...`；插件执行看门狗：`PI_CPP_PLUGIN_TIMEOUT_MS`（默认 30000 ms，`0` 关闭）。
- CI 矩阵与跨平台说明：[`docs/ci.md`](docs/ci.md)；范围与边界：[`docs/scope.md`](docs/scope.md)（2027-01-02 冻结）；交接快照：[`ToDo.md`](ToDo.md)；历史目标见 `Goal.md`。

## 已知限制与边界

- **真实外部账号**：真实 provider 与外部 MCP/OAuth 账号验收仍待可用凭据；当前协议以 mock/本地服务验证为主（DeepSeek 曾实机通过，本地 `mock-remote-mcp` OAuth 8/8 通过）；真实接口验收脚本已随 2027-01-02 冻结删除。
- **配置与身份**：配置根为 `~/.config/pi-cpp`（`$XDG_CONFIG_HOME/pi-cpp`；Windows `%APPDATA%\pi-cpp`）；不再读取 `~/.pi/agent` 或项目 `.pi/`；默认 UA `pi-cpp/0.1.0`（provider 专用 UA 保留）。
- **macOS**：保留可移植代码与 macOS arm64 内置 `fd`/`rg`，但 macOS CI 已按需求移除，也暂不提供 macOS 安装包。
- **终端**：Linux 真实 Kitty 0.26.5 / XTerm 379 已各 31/31 验收；macOS Terminal/iTerm2 与 Windows Terminal 实机验收暂缓。
- **Windows**：CI 运行 MSVC portable 测试与便携 ZIP 校验；不运行 POSIX `tools`/`plugins`/`rpc` 集成测试；QuickJS socket/server/spawn 能力不完整。
- **Node.js 与 pi 兼容**：Node 扩展后端、pi 扩展 API/虚拟模块、Node 内置 shim、`packages` 的 npm 源均已移除（2027-01-02 决策）；插件只使用 `pi-cpp` 自有 API 与 QuickJS 能力。
- **插件 API 边界**：自有插件 API v0.2 不提供 Node 模块仿真、pi SDK 模块、自定义渲染组件/编辑器协议、虚拟模型路由、交互式子进程句柄与 worker 线程；这些能力待真实需求后以自有协议设计。
- **旧术语迁移**：`--extension`/`--no-extensions`、settings `extensions`、`pi-cpp extensions` 子命令已替换为 `--plugin`/`--no-plugins`、settings `plugins`、`pi-cpp plugins`；旧名称会返回明确迁移错误/诊断，不静默兼容。
- **明确不做/延后**：远程自更新与 Homebrew/npm 分发（项目尚未正式发布，本轮不做）；远程 packages 市场；themes 视觉运行时、真正 overlay/坐标焦点、fullscreen 视觉运行时（只接参数/诊断）；ACP 模式；PowerShell 工具；遥测；bug 上传服务；凭据从原版 pi 迁移。
- **分发**：Linux deb/rpm/tar 与 Windows ZIP 已接入 CI/Release 流程；正式 tag 发布待发版。

## 文档索引

| 文档 | 内容 |
| --- | --- |
| [`docs/scope.md`](docs/scope.md) | 范围冻结与精简边界（现行唯一来源） |
| [`docs/sdk.md`](docs/sdk.md) | 五层 C++ SDK、公开头、依赖方向与嵌入方式 |
| [`docs/rpc-conformance.md`](docs/rpc-conformance.md) | RPC JSONL 协议、`RpcClient` 与一致性测试 |
| [`docs/tui.md`](docs/tui.md)、[`docs/terminal-acceptance.md`](docs/terminal-acceptance.md) | TUI 架构、快捷键、Markdown、终端协议与验收记录 |
| [`docs/plugins.md`](docs/plugins.md) | pi-cpp 自有插件 API v0.2、事件/宿主能力、取消/流式协议与诊断 |
| [`docs/mcp.md`](docs/mcp.md) | MCP stdio/HTTP/OAuth 与生命周期 |
| [`docs/packages.md`](docs/packages.md) | packages 清单（`pi-cpp` / `pi-cpp-package.json`）、来源与过滤 |
| [`docs/project-settings.md`](docs/project-settings.md) | 项目/用户配置、合并语义与信任 |
| [`docs/auth.md`](docs/auth.md)、[`docs/bedrock.md`](docs/bedrock.md) | Provider 认证、OAuth 流程与 Bedrock 细节 |
| [`docs/cli-sessions.md`](docs/cli-sessions.md)、[`docs/import-and-history.md`](docs/import-and-history.md) | 会话参数、历史导入与 prompt history |
| [`docs/compaction.md`](docs/compaction.md)、[`docs/retry.md`](docs/retry.md)、[`docs/run-limits.md`](docs/run-limits.md) | 压缩、重试与运行限制 |
| [`docs/search-backends.md`](docs/search-backends.md)、[`docs/tool-search.md`](docs/tool-search.md)、[`docs/tool-validation.md`](docs/tool-validation.md) | 搜索工具、延迟工具搜索与参数校验 |
| [`docs/ci.md`](docs/ci.md)、[`docs/install.md`](docs/install.md)、[`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) | CI、构建安装分发与验收手册 |
| [`docs/gap-analysis.md`](docs/gap-analysis.md) | 当前能力与已知限制 |

## 许可证

本项目采用 GNU Affero General Public License v3.0（AGPL-3.0），详见 [`LICENSE`](LICENSE)。第三方依赖及其许可证信息见 `third_party/` 与安装包内的 `share/doc/pi-cpp/licenses/`。
