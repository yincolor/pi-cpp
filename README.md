# pi-cpp

pi-cpp 是一个**自有的 C++17 coding harness**：把模型调用、Agent 循环、工具执行、会话持久化、
QuickJS 插件运行时、MCP 与终端界面收敛到一个可执行文件中，以 **RPC 模式作为主要对外入口**供编辑器、
自动化脚本和其他程序调用，同时提供完整的 CLI 与交互式 TUI。

它最初源自对 [pi coding agent](https://github.com/badlogic/pi-mono) 的 C++ 重实现；自 2027-01-02 起
**范围冻结为自有精简 harness**，上游 pi 仅作历史行为参考，不再追平上游版本（见
[`docs/scope.md`](docs/scope.md)）。AI 适配器、Agent 双循环、工具系统、Session v3、QuickJS 插件宿主、
MCP 客户端和 TUI 均由 C++ 实现，核心分层库也可单独嵌入其他 C++ 项目（见 [`docs/sdk.md`](docs/sdk.md)）。

## 核心特点

- **RPC 优先**：严格 JSONL 协议覆盖 prompt、steer、abort、会话/树、设置、模型/统计、扩展 UI、插件诊断
  等命令与事件流；既是外部集成接口，也是 TUI 的唯一状态后端。
- **单二进制、自包含**：不依赖 Python/Node 运行时；`fd`/`rg` 搜索工具随包分发；QuickJS 运行时内嵌
  quickjs-ng。
- **全链路流式 Agent**：多协议 Provider、流式 thinking/tool calls、prompt caching、自动重试、上下文
  压缩、并行与嵌套工具调用、双循环消息队列。
- **自有插件扩展**：内嵌 QuickJS + TS 类型剥离 + 字节码缓存；插件使用 `pi-cpp` 模块
  （`definePlugin` + 显式宿主能力），不需要 Node.js，不提供旧 pi 兼容层。
- **工程化**：v3 会话与树/分支、项目信任、XDG 单配置根、packages、崩溃记录、`doctor`/`bug` 诊断、
  CTest 与 CI/打包。

当前状态：`ctest` 20 项（其中 portable 14 项）；默认 UA `pi-cpp/<版本>`；配置根
`~/.config/pi-cpp`（Windows `%APPDATA%\pi-cpp`）；项目目录仅识别 `<cwd>/.pi-cpp/`。

## 快速开始

```bash
# 构建（依赖见 docs/install.md；CMake Presets: dev / release / ci / sanitizer / coverage）
cmake --preset dev
cmake --build build -j

# 运行
./build/pi-cpp                                  # 交互式 TUI
./build/pi-cpp -p "解释当前仓库的模块结构"       # 单次运行，输出最终文本
./build/pi-cpp --mode json -p "hello"           # 结构化事件流
./build/pi-cpp --mode rpc                       # RPC（stdin/stdout JSONL）
./build/pi-cpp --provider openai --model gpt-4.1-mini
./build/pi-cpp --plugin ./my-plugin.ts          # 显式加载插件
./build/pi-cpp doctor                           # 配置/凭据/MCP/插件静态检查
./build/pi-cpp plugins list                     # 插件清单
./build/pi-cpp --help
```

## 功能概览

| 领域 | 能力 | 文档 |
| --- | --- | --- |
| 执行模式 | RPC（主入口，63 个命令 + `extension_ui_response`）、TUI（经 RPC 子进程）、print/text、JSON 事件流 | [`rpc-conformance.md`](docs/rpc-conformance.md)、[`tui.md`](docs/tui.md) |
| Agent 内核 | steering/follow-up 双循环、并行与嵌套工具调用、取消、重试、压缩/分支摘要、run limits、工具输出 schema 与重试、生命周期钩子 | [`architecture.md`](docs/architecture.md)、[`compaction.md`](docs/compaction.md)、[`retry.md`](docs/retry.md)、[`run-limits.md`](docs/run-limits.md) |
| 工具系统 | 内置 `read`/`write`/`edit`/`bash`/`grep`/`find`/`ls`；`codemode`、`tool_search`；媒体工具 `generate_images`/`classify`（按模型配置注册）；MCP 工具 `mcp__<server>__<tool>`；插件工具；随包分发 `rg`/`fd` | [`search-backends.md`](docs/search-backends.md)、[`tool-search.md`](docs/tool-search.md)、[`tool-validation.md`](docs/tool-validation.md)、[`media-tools.md`](docs/media-tools.md)、[`edit-and-paths.md`](docs/edit-and-paths.md) |
| Provider 与 AI | 内嵌模型目录（44 provider）、`models.json` 覆盖、`update models`、多协议流式适配、OAuth/API key/命令凭据、身份 UA、图像与分类模型 | [`auth.md`](docs/auth.md)、[`bedrock.md`](docs/bedrock.md)、[`image-processing.md`](docs/image-processing.md) |
| 会话与上下文 | Session v3（兼容读取 v1/v2）、树/分支/fork/clone/导入/导出/分享、上下文文件、skills、prompt templates、prompt history、`@file` 附件 | [`cli-sessions.md`](docs/cli-sessions.md)、[`import-and-history.md`](docs/import-and-history.md) |
| 插件扩展 | QuickJS 唯一运行时；`pi-cpp` 模块导出 `definePlugin`/`schema`/`createAbortController`；`api` 注册与查询（工具/命令/快捷键/flag/MCP/provider/事件/消息/工具集/设置/模型）；`ctx` 能力（fs/env/exec/http/models/executeTool/ui/session/log/update）；异步宿主调用与取消；看门狗与诊断 | [`plugins.md`](docs/plugins.md)、[`plugin-api.md`](docs/plugin-api.md) |
| MCP | stdio + Streamable HTTP、OAuth（DCR/PKCE/refresh/step-up）、resources/prompts/sampling/elicitation、tool 刷新与 exposure、`mcp` CLI、插件注册 MCP server | [`mcp.md`](docs/mcp.md) |
| Packages 与配置 | settings `packages`（本地目录与 git）、`package.json` `"pi-cpp"` 清单、原生包 `pi-cpp-package.json`、用户/项目设置与项目信任、`plugins` 静态清单 | [`packages.md`](docs/packages.md)、[`project-settings.md`](docs/project-settings.md) |
| CLI 子命令 | `auth`、`mcp`、`sessions`、`stats`、`doctor`、`completion`、`packages`、`plugins`、`config`、`import`、`share`、`bug`、`usage`、`update`；包别名 `install`/`remove`/`uninstall`/`list` | [`ecosystem-cli.md`](docs/ecosystem-cli.md) |
| 诊断与可观测 | `doctor`、`bug`（本地脱敏报告，不上传）、`stats`、`usage`、崩溃记录、RPC `get_plugins`/`get_cache_warming_status`、插件 profiling 与看门狗 | [`capabilities.md`](docs/capabilities.md)、[`plugin-api.md`](docs/plugin-api.md) |
| C++ SDK | 公开头与静态库 `pi-cpp-ai`/`agent`/`tools`/`session`，CMake `find_package(pi-cpp)` 与 pkg-config | [`sdk.md`](docs/sdk.md) |
| 终端体验 | FTXUI 行式 TUI、Markdown 渲染、Kitty/xterm 键盘协议、终端图片协议、本地选择器、21 个内建斜杠命令 + `/skill:<name>`、插件命令/快捷键/UI | [`tui.md`](docs/tui.md)、[`terminal-acceptance.md`](docs/terminal-acceptance.md)、[`slash-commands.md`](docs/slash-commands.md)、[`reload.md`](docs/reload.md) |

### 对外 API 一览

**RPC 命令**（`--mode rpc`，63 个；另接受 `extension_ui_response` 响应）

- 状态与配置：`get_state`、`get_ui_settings`、`get_plugins`、`get_messages`、`update_settings`、`reload`
- 对话与队列：`prompt`、`steer`、`follow_up`、`abort`、`clear_queue`、`set_steering_mode`、`set_follow_up_mode`
- 模型与思考：`set_model`、`cycle_model`、`get_available_models`、`set_thinking_level`、`cycle_thinking_level`、`get_available_thinking_levels`
- 会话与树：`switch_session`、`import_session`、`new_session`、`get_session_stats`、`get_entries`、`get_tree`、`switch_leaf`、`set_session_name`、`set_label`、`get_last_assistant_text`、`fork`、`clone`、`get_fork_messages`、`compact`、`set_auto_compaction`、`set_auto_retry`、`abort_retry`
- 导出/分享/诊断：`export_html`、`share_session`、`create_bug_report`、`get_trust_status`、`set_project_trust`、`get_cache_warming_status`
- 工具与媒体：`bash`、`abort_bash`、`generate_images`、`classify`、`get_media_task`、`cancel_media`、`get_commands`、`get_shortcuts`、`invoke_shortcut`、`get_mcp_status`
- 插件 UI/渲染/补全钩子：`render_message`、`render_entry`、`render_tool`、`transform_markdown`、`autocomplete_get`、`autocomplete_apply`、`terminal_input`、`render_editor`、`editor_input`、`custom_ui_input`、`custom_ui_cancel`

事件流包含流式消息/工具/Agent 事件、命令响应、`extension_ui_request` 及压缩/重载等事件；协议与夹具见
[`docs/rpc-conformance.md`](docs/rpc-conformance.md)。

**内建斜杠命令**（RPC `prompt` 与 TUI 内建，共 21 个 + `/skill:<name>`）

`/help`、`/reload`、`/compact`、`/model`、`/thinking`、`/name`、`/new`、`/status`、`/export`、`/mcp`、
`/settings`、`/copy`、`/logout`、`/login`、`/share`、`/bug`、`/trust`、`/scoped-models`、`/import`、
`/changelog`、`/hotkeys`；skill 命令 `/skill:<name>`（`enableSkillCommands` 控制命令发现），以及插件
通过 `api.registerCommand` 注册的命令。详见 [`docs/slash-commands.md`](docs/slash-commands.md)。

**插件 API**（`import ... from "pi-cpp"`；完整清单见 [`docs/plugin-api.md`](docs/plugin-api.md)）

- 导出：`definePlugin({name?, setup(api)})`、`schema`（`object`/`string`/`number`/`integer`/`boolean`/`array`/`enum`/`any`）、`createAbortController()`
- 注册：`api.registerTool`、`api.registerCommand`、`api.registerShortcut`、`api.registerFlag`、`api.registerMcpServer`、`api.unregisterMcpServer`、`api.registerProvider`、`api.unregisterProvider`、`api.on`
- 查询与交互：`api.plugin`、`api.cwd`、`api.getActiveTools`、`api.setActiveTools`、`api.getAllTools`、`api.getFlag`、`api.getFlags`、`api.getSettings`、`api.getModel`、`api.getMcpServers`、`api.sendMessage`、`api.sendUserMessage`、`api.log`
- 宿主能力：`ctx.cwd`、`ctx.plugin`、`ctx.signal`、`ctx.toolCallId`、`ctx.update`、`ctx.log`、`ctx.fs`（`readText`/`writeText`/`readBytes`/`writeBytes`/`exists`/`readdir`/`stat`/`mkdir`/`remove`/`rename`）、`ctx.env.get`、`ctx.exec`、`ctx.http.fetch`、`ctx.models`（`list`/`get`/`generateImages`/`classify`）、`ctx.executeTool`、`ctx.ui`（`notify`/`confirm`/`select`/`input`/`editor`/`setStatus`/`setWidget`/`setTitle`/`setWorkingMessage`/`setWorkingVisible`/`setEditorText`/`getEditorText`）、`ctx.session`（`appendEntry`/`appendUsage`/`getEntries`/`getSessionId`/`setName`/`setLabel`）
- 事件（21 个映射名）：`session.start`、`session.end`、`project_trust`、`tool.before`、`tool.after`、`message.end`、`input`、`turn.end`、`user.bash`、`agent.start`、`agent.end`、`agent.settled`、`agent.before_settle`、`agent.before_start`、`context`、`context.with_system`、`provider.before_request`、`provider.before_headers`、`provider.after_response`、`provider.stream_event`、`resources.discover`；以及透传事件 `session_before_compact`、`session_before_tree`、`session_compact`、`session_compact_failed`、`ui_prompt_start`/`ui_prompt_end`、`entry_appended`、`cache_warming_decision` 等。

**环境变量（常用）**：`PI_CPP_AGENT_DIR`、`PI_CPP_SESSION_DIR`、`PI_OFFLINE`、`PI_CPP_PLUGIN_TIMEOUT_MS`、
`PI_CPP_PLUGIN_PROFILE`、`PI_CPP_HTTP_PROXY`、`PI_CPP_HTTP_IDLE_TIMEOUT_MS`、`PI_CPP_OAUTH_NO_BROWSER`、
`PI_CPP_BASH`、`PI_CATALOG_BASE_URL`、`PI_CACHE_RETENTION`、`PI_SELF_UPDATE_COMMAND`、`PI_MODELS_UPDATE_COMMAND`。

## 插件扩展速览

插件是运行在进程内 QuickJS 中的 TS/JS 模块，入口默认导出 `definePlugin({ setup(api) { ... } })`，
通过 `api` 注册工具/命令/快捷键/flag/MCP server/provider/事件，通过回调的 `ctx` 访问宿主能力：

```ts
// .pi-cpp/plugins/hello/index.ts
import { definePlugin, schema } from "pi-cpp";

export default definePlugin({
  name: "hello",
  setup(api) {
    api.registerTool({
      name: "hello_file",
      description: "Read the first 200 characters of a file",
      parameters: schema.object({ path: schema.string() }, ["path"]),
      async execute(input, ctx) {
        return { text: ctx.fs.readText(input.path).slice(0, 200) };
      },
    });
  },
});
```

插件从 `<cwd>/.pi-cpp/plugins/`（项目需受信任）、`<agentDir>/plugins/`、`--plugin <path>`、settings
`plugins` 与 packages 发现。完整编写流程、配置与生命周期见 [`docs/plugins.md`](docs/plugins.md)，
全部 API（用途/参数/返回/限制/源码位置）见 [`docs/plugin-api.md`](docs/plugin-api.md)，完整对外接口清单见 [`docs/api-reference.md`](docs/api-reference.md)。

## 架构概览

```text
pi-cpp 可执行文件（CLI 子命令 / print / JSON / RPC Server / TUI 子进程桥）
  └─ pi-cpp-runtime  runtime：配置与信任、RPC 核心、TUI、MCP、packages、插件宿主、codemode、诊断
       ├─ pi-cpp-session ── pi-cpp-agent ── pi-cpp-ai
       ├─ pi-cpp-tools   ── pi-cpp-agent ── pi-cpp-ai
       └─ pi-cpp-js      ── pi-cpp-ai、quickjs-ng、ts-strip
```

- 依赖单向：`runtime → session → agent → ai`、`tools → agent`、`js → ai`，禁止反向包含。
- RPC 服务端持有全部状态；TUI 启动 `pi-cpp --mode rpc` 子进程作为唯一状态来源。
- 插件在独立 `JsLoop` 线程运行；`ctx.exec`/`ctx.http.fetch` 经宿主工作线程执行并通过
  `PromiseResolver` 回到 JS 线程；每次插件入口调用受执行看门狗约束（默认 30 s）。
- SDK 导出 `ai`/`agent`/`tools`/`session` 四个静态库与 CMake package config；`runtime`/`js` 不导出。

模块职责、依赖图、线程模型与启动/对话/插件调用链详见 [`docs/architecture.md`](docs/architecture.md)。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure -j$(nproc)

# 或使用预设
cmake --preset release && cmake --build build-release -j
```

- 必需的开发库：libcurl、OpenSSL、zlib、zstd、libpng、libjpeg（缺失时配置阶段报错）；可选 libwebp。
- 首次配置通过 FetchContent 下载固定版本 `simdjson`、`Asio`、`FTXUI`、`quickjs-ng`；之后可离线复用
  （`-DFETCHCONTENT_FULLY_DISCONNECTED=ON`）。`reproc`、`ts-strip`、`md4c` 与预编译 `fd`/`rg` 已 vendored。
- 测试：`ctest` 20 项；无 `/dev/pts` 的环境用 `ctest -LE pty`（19 项）或 `-L portable`（14 项）。
  `mock_remote_mcp*` 夹具脚本需要 Node（仅测试依赖，插件运行时不依赖 Node）。
- 安装/打包（deb/rpm/tar.gz/Windows ZIP）、SDK 安装与 CI 细节见 [`docs/install.md`](docs/install.md)
  与 [`docs/ci.md`](docs/ci.md)。

## 文档索引

**总览**

| 文档 | 内容 |
| --- | --- |
| [`docs/architecture.md`](docs/architecture.md) | 模块划分、职责、依赖与调用关系、线程与存储模型 |
| [`docs/scope.md`](docs/scope.md) | 定位、L0–L3 范围边界与变更规则 |
| [`docs/capabilities.md`](docs/capabilities.md) | 能力现状、自动化覆盖与已知限制 |
| [`docs/plugin-protocol-extensions.md`](docs/plugin-protocol-extensions.md) | 插件协议扩展评估与设计（P2；当前无明确需求，暂不实现） |
| [`docs/performance-baseline.md`](docs/performance-baseline.md) | 性能与体积基线（环境、基准数据、复现方式） |
| [`docs/api-reference.md`](docs/api-reference.md) | 对外 API 清单（RPC/CLI/斜杠命令/工具/插件/环境变量/SDK，适合分发） |
| [`docs/sdk.md`](docs/sdk.md) | C++ SDK 公开头、静态库与嵌入方式 |
| [`docs/plugins.md`](docs/plugins.md) | 插件机制、目录/文件约定、配置、编写流程、生命周期、诊断 |
| [`docs/plugin-api.md`](docs/plugin-api.md) | 插件 API 参考（用途/参数/返回值/限制/源码位置） |

**模块与行为**

| 文档 | 内容 |
| --- | --- |
| [`docs/rpc-conformance.md`](docs/rpc-conformance.md) | RPC JSONL 协议与一致性夹具 |
| [`docs/tui.md`](docs/tui.md)、[`docs/terminal-acceptance.md`](docs/terminal-acceptance.md)、[`docs/slash-commands.md`](docs/slash-commands.md)、[`docs/reload.md`](docs/reload.md) | TUI、终端协议与验收、斜杠命令、热重载 |
| [`docs/mcp.md`](docs/mcp.md) | MCP 客户端、OAuth 与生命周期 |
| [`docs/packages.md`](docs/packages.md)、[`docs/ecosystem-cli.md`](docs/ecosystem-cli.md)、[`docs/project-settings.md`](docs/project-settings.md) | 包管理、CLI 子命令、设置合并与项目信任 |
| [`docs/auth.md`](docs/auth.md)、[`docs/bedrock.md`](docs/bedrock.md) | Provider 认证、OAuth 流程、Bedrock 细节 |
| [`docs/cli-sessions.md`](docs/cli-sessions.md)、[`docs/import-and-history.md`](docs/import-and-history.md) | 会话选择、`@file` 附件、导入与 prompt history |
| [`docs/compaction.md`](docs/compaction.md)、[`docs/retry.md`](docs/retry.md)、[`docs/run-limits.md`](docs/run-limits.md) | 压缩/分支摘要、重试、运行限制 |
| [`docs/search-backends.md`](docs/search-backends.md)、[`docs/tool-search.md`](docs/tool-search.md)、[`docs/tool-validation.md`](docs/tool-validation.md)、[`docs/edit-and-paths.md`](docs/edit-and-paths.md)、[`docs/media-tools.md`](docs/media-tools.md)、[`docs/image-processing.md`](docs/image-processing.md) | 搜索工具、延迟工具发现、参数校验、编辑与路径、媒体工具、图像处理 |

**工程与验收**

| 文档 | 内容 |
| --- | --- |
| [`docs/install.md`](docs/install.md)、[`docs/ci.md`](docs/ci.md) | 依赖、构建、安装、打包与 CI 矩阵 |
| [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) | 本地自动化、插件、RPC、真实服务与 TUI 验收流程 |
| [`CHANGELOG.md`](CHANGELOG.md)、[`ToDo.md`](ToDo.md)、[`Agent.md`](Agent.md) | 变更记录、待办快照、项目约定 |

## 许可证

本项目采用 GNU Affero General Public License v3.0（AGPL-3.0），详见 [`LICENSE`](LICENSE)。第三方依赖
及其许可证信息见 `third_party/` 与安装包内的 `share/doc/pi-cpp/licenses/`。
