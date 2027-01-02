# pi-cpp API 参考清单

> 适用版本：pi-cpp 0.1.0（2027-01-02，插件 API v0.2）。本文件是便于分发的对外接口总清单；
> 逐项细节与源码位置见 [`plugin-api.md`](plugin-api.md)、[`rpc-conformance.md`](rpc-conformance.md)、
> [`plugins.md`](plugins.md) 与 [`architecture.md`](architecture.md)。

## 0. 接口总览

| 接口面 | 入口 | 说明 |
| --- | --- | --- |
| RPC | `pi-cpp --mode rpc` | stdin/stdout JSONL；63 个命令 + 事件流，主集成入口 |
| CLI | `pi-cpp [options] [command]` | 运行模式参数与 14 个子命令 |
| 内建斜杠命令 | RPC `prompt` / TUI 输入 `/...` | 21 个内建命令 + `/skill:<name>` + 插件命令 |
| Agent 工具 | 模型工具调用 | 7 个内置工具、`codemode`、`tool_search`、媒体工具、MCP 工具、插件工具 |
| 插件 API | `import ... from "pi-cpp"` | QuickJS（TS/JS）插件模块、`api` 与 `ctx` |
| C++ SDK | `find_package(pi-cpp)` | `ai`/`agent`/`tools`/`session` 四个静态库与公开头 |
| 环境变量 | 进程环境 | 配置根、会话目录、离线、插件看门狗/profiling 等 |

## 1. RPC API

### 1.1 传输与消息格式

- 传输：stdin 每行一个 JSON 请求，stdout 每行一个 JSON 响应或事件（严格 LF JSONL）。
- 请求：`{"id": "可选字符串", "type": "<命令名>", ...字段}`；无 `id` 的请求不回响应。
- 响应：`{"id": "...", "type": "response", "command": "<命令名>", "success": true, "data": {...}}`；
  失败为 `{"id": "...", "type": "response", "command": "...", "success": false, "error": "..."}`。
- 事件：`{"type": "<事件名>", ...}` 无 `id`，与响应交错输出。
- 客户端响应插件 UI 请求：发送 `{"type": "extension_ui_response", "id": "<UI 请求 id>", ...}`。

### 1.2 命令清单（63 个）

**状态、配置与插件**

| 命令 | 用途 | 关键请求字段 / 说明 |
| --- | --- | --- |
| `get_state` | 当前运行状态概要 | — （返回 model、thinkingLevel、steering/followUpMode、sessionId/File/Name、messageCount、pendingMessageCount、isStreaming、isCompacting、autoCompactionEnabled、changelog 相关等） |
| `get_ui_settings` | TUI/UI 设置摘要 | — （showImages、imageWidthCells、hideThinkingBlock、theme、tuiMode、notices、warnings、changelog 设置等） |
| `get_plugins` | 插件运行时诊断与缓存统计 | — （`loaded`、`plugins[]`：name/path/scope/project/status/loadMs/error、`cache`：transpileFiles/transpileCacheHits/bytecodeHits/bytecodeWrites） |
| `get_messages` | 当前会话消息列表（含 system/custom） | — |
| `update_settings` | 合并并持久化设置 | `patch: object`（如 compaction、steeringMode、followUpMode、transport 等） |
| `reload` | 热重载 settings/资源/插件/MCP/认证 | 需空闲；返回成功或忙碌错误 |

**对话与队列**

| 命令 | 用途 | 关键请求字段 / 说明 |
| --- | --- | --- |
| `prompt` | 发送用户消息并开始/排队运行 | `message`、`images?`、`streamingBehavior?`；以 `/` 开头命中内建/插件命令或模板时按命令处理；返回 `data.disposition` 或正常 prompt 响应 |
| `steer` | 向当前运行注入 steering 消息 | `message` |
| `follow_up` | 排队 follow-up 消息 | `message` |
| `abort` | 中止当前 Agent 运行 | — |
| `clear_queue` | 清空排队消息 | — |
| `set_steering_mode` | 设置 steering 投递模式 | `mode`（如 `all` / `one-at-a-time`） |
| `set_follow_up_mode` | 设置 follow-up 投递模式 | `mode` |

**模型与思考级别**

| 命令 | 用途 | 关键请求字段 |
| --- | --- | --- |
| `set_model` | 切换当前模型 | `provider`、`modelId` |
| `cycle_model` | 在当前可用模型间循环 | `direction?`（`"backward"` 或布尔 `backward`） |
| `get_available_models` | 列出可用模型 | — |
| `set_thinking_level` | 设置思考级别 | `level`（`off/minimal/low/medium/high/xhigh/max`） |
| `cycle_thinking_level` | 在可用级别间循环 | — |
| `get_available_thinking_levels` | 列出可用思考级别 | — |

**会话、树与导出**

| 命令 | 用途 | 关键请求字段 / 说明 |
| --- | --- | --- |
| `new_session` | 新建会话（可选名称） | `name?` |
| `switch_session` | 切换到已有会话 | `sessionPath`（缺失字段返回错误） |
| `import_session` | 导入会话 JSONL | `path`、`sessionId?` |
| `get_session_stats` | 当前会话统计与会话树 | — |
| `get_entries` | 获取会话条目 | `since?`（从此 entry id 之后开始） |
| `get_tree` | 获取会话树结构 | — |
| `switch_leaf` | 切换分支叶子（可触发分支摘要） | `entryId`；返回 `cancelled?`/`leafId` 等 |
| `set_session_name` | 设置会话名 | `name` |
| `set_label` | 设置/清除条目标签 | `entryId`、`label?`（字符串或 `null`） |
| `get_last_assistant_text` | 获取最后一条 assistant 文本 | — |
| `fork` | 从指定用户消息处分叉新会话 | `entryId` |
| `clone` | 克隆当前会话 | — |
| `get_fork_messages` | 可 fork 的用户消息列表 | — |
| `compact` | 手动压缩（可自定义摘要指令） | `customInstructions?`；同步执行，不可中止 |
| `set_auto_compaction` | 开关自动压缩 | `enabled: boolean` |
| `set_auto_retry` | 开关自动重试 | `enabled: boolean` |
| `abort_retry` | 中止正在等待的重试 | — |
| `export_html` | 导出当前会话 HTML | `outputPath?`（默认 `pi-cpp-session-<stem>.html`） |
| `share_session` | 导出分享 HTML（可上传 gist） | `gist?`、`output?`、`destination?` |
| `create_bug_report` | 生成脱敏 bug 报告（本地） | `hint?`、`includeTranscript?`、`includeSummary?`、`outputPath?` |

**工具、媒体、MCP 与信任**

| 命令 | 用途 | 关键请求字段 |
| --- | --- | --- |
| `bash` | 执行用户 shell 命令（受 bash 工具配置约束） | `command`、`excludeFromContext?`；输出经 `bash_execution_update` 事件流式返回 |
| `abort_bash` | 中止正在执行的 user bash | — |
| `generate_images` | 图像生成；后台 worker 执行，默认响应半兼容原形状 | `provider?`、`model?`、`prompt?`/`input?`、`aspectRatio?`、`size?`、`sessionId?`、`metadata?`、`timeoutMs?`、`async?`、`progress?` |
| `classify` | 分类模型调用；后台 worker 执行，默认响应兼容原形状 | `provider?`、`model?`、`context?` 或顶层 `state`/`images`/`questions`、`sessionId?`、`temperature?`、`timeoutMs?`、`async?`、`progress?` |
| `get_media_task` | 查询媒体任务状态/结果 | `taskId?` 或 `requestId?`；返回 `{taskId, command, status, async, requestId?, createdAt, startedAt?, finishedAt?, durationMs?, result?, error?}` |
| `cancel_media` | 取消排队/运行中的媒体任务 | `taskId?` 或 `requestId?`；返回 `{taskId, cancelled, status}` |
| `get_commands` | 列出可用斜杠命令（内建/插件/模板/skills） | — |
| `get_shortcuts` | 列出插件快捷键 | — |
| `invoke_shortcut` | 触发插件快捷键 | `shortcut` |
| `get_mcp_status` | MCP server 状态与工具计数 | — |
| `get_trust_status` | 项目信任状态与可选项 | — |
| `set_project_trust` | 写入项目信任决定 | `updates: Array<{path, decision}>` |
| `get_cache_warming_status` | 缓存预热状态 | — |

**插件 UI / 渲染 / 补全钩子**

| 命令 | 用途 | 关键请求字段 |
| --- | --- | --- |
| `render_message` | 自定义消息渲染（无插件钩子；固定返回空对象 `{}`） | `customType`、`message`、`options?`、`width?` |
| `render_entry` | 自定义条目渲染（固定返回 `{}`） | `customType`、`entry`、`options?`、`width?` |
| `render_tool` | 工具调用/结果渲染（固定返回 `{}`） | `toolName`、`phase`、`payload`、`options?`、`context?`、`width?` |
| `transform_markdown` | Markdown 变换（固定原样返回 `text`） | `text`、`context?` |
| `autocomplete_get` | 补全建议（固定无建议，响应不含 `data`） | `lines`、`cursorLine`、`cursorCol`、`force?` |
| `autocomplete_apply` | 应用补全建议（固定回显 `lines`/`cursorLine`/`cursorCol`） | `lines`、`cursorLine`、`cursorCol`、`item`、`prefix` |
| `terminal_input` | 终端输入拦截（固定未处理，响应不含 `data`） | `data` |
| `render_editor` | 自定义编辑器渲染（固定返回 `{}`） | `width?`、`context?` |
| `editor_input` | 自定义编辑器输入（固定 `{handled:false}`） | `data` |
| `custom_ui_input` | 自定义 UI 组件输入（固定 `{handled:false}`） | `customId`、`data` |
| `custom_ui_cancel` | 关闭自定义 UI 组件 | `customId` |

> `render_*`、自定义组件/编辑器等命令仅为协议兼容保留；pi-cpp 自有插件 API v0.2 未暴露对应注册
> 方法，调用时返回固定默认值（见 [`plugin-api.md`](plugin-api.md) §7 与
> [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)）。

### 1.3 事件流

- **命令与交互**：`response`、`extension_ui_request`（方法包括 `select`/`confirm`/`input`/`editor`/
  `notify`/`setStatus`/`setWidget`/`setTitle`/`setEditorText`/`setWorkingMessage`/`setWorkingVisible`
  等，客户端以 `extension_ui_response` 应答）。
- **Agent 与消息**：`agent_start`、`agent_end`、`agent_settled`、`turn_start`、`turn_end`、
  `message_start`、`message_update`、`message_end`。
- **工具与媒体**：`tool_execution_start`、`tool_execution_update`、`tool_execution_end`、`bash_execution_update`、`media_task_update`（`generate_images`/`classify` 任务生命周期；`result` 仅在 `completed` 出现）。
- **队列/模型/会话**：`queue_update`、`model_changed`、`thinking_level_changed`、`session_info_changed`、
  `session_notice`、`session_tree`、`entry_appended`。
- **压缩与重试**：`compaction_start`、`compaction_end`、`auto_retry_start`、`auto_retry_end`、
  `summarization_retry_scheduled`、`summarization_retry_attempt_start`、`summarization_retry_finished`。
- **扩展/插件钩子事件**（广播给插件，不推给 RPC 客户端）：`session_start`、`session_shutdown`、
  `session_before_*`、`session_compact*`、`ui_prompt_start`/`ui_prompt_end`、`project_trust`、
  `resources_discover`、`before_provider_request`、`after_provider_response` 等。

具体字段见 `tests/fixtures/rpc/*.json` 与 `src/runtime/src/rpc.cpp`。

## 2. CLI

### 2.1 子命令（14 个 + 包别名）

| 命令 | 用途 |
| --- | --- |
| `auth` | 登录/登出/检查/打印凭据（`login|logout|check|print-api-key|print-bearer-token ...`） |
| `mcp` | MCP 服务器管理（`add|remove|list|login|logout ...`） |
| `sessions` | 会话列表/删除/清理（`list|rm|prune`） |
| `stats` | 离线会话用量与成本聚合（`--all`、`--since`、`--json`） |
| `doctor` | 配置/凭据/MCP/插件静态检查（`--json`） |
| `completion` | 生成 shell 补全（`bash|zsh|fish|powershell`） |
| `packages` | 包管理（`add|remove|list|info|enable|disable|update|validate ...`） |
| `plugins` | 插件静态清单（`list|info|validate [--json]`，不执行插件代码） |
| `config` | 列出/开关包与资源（`[-l|--local] [-a|--approve] [--json]`） |
| `import` | 导入会话 JSONL |
| `share` | 会话导出为分享 HTML（`--gist` 可选上传） |
| `bug` | 生成脱敏本地 bug 报告（不上传） |
| `usage` | 本地用量统计（`--all`、`--json`） |
| `update` | 更新动作（`self|pi|models|packages|plugins|all|<package>`） |

包别名：`install`、`remove`、`uninstall`、`list` 等价于 `packages <动作>`；`update <source>` 等价于
`packages update <source>`。旧 `extensions` 子命令返回迁移错误（退出码 2）。

### 2.2 运行选项（`pi-cpp [options] [messages...]`）

- **模式/输出**：`-p`/`--print`、`--mode text|json|rpc`、`--export <input> [output]`、`--list-models [search]`、
  `--help`/`-h`、`--version`/`-v`
- **模型/思考**：`--provider <id>`、`--model <id>`、`--thinking <level>`、`--api-key <key>`、
  `--models <list>`、`--tools`/`-t`、`--exclude-tools`/`-xt`、`--no-tools`/`-nt`、`--no-builtin-tools`/`-nbt`
- **配置/会话**：`--agent-dir <dir>`、`--cwd <dir>`、`--session <path|id>`、`--session-id <id>`、
  `--session-dir <dir>`、`-c`/`--continue`、`-r`/`--resume`、`--fork <path|id>`、`-n`/`--name <name>`、
  `--no-session`、`--offline`、`--verbose`
- **上下文/资源**：`--system-prompt <text>`、`--append-system-prompt <text>`、`--skill <path>`（可重复）、
  `--prompt-template <path>`（可重复）、`--no-skills`/`-ns`、`--no-prompt-templates`/`-np`、
  `--no-context-files`/`-nc`、`--theme <path>`、`--use-theme <name>`、`--no-themes`、`--tui-mode regular|fullscreen`
- **插件/信任**：`--plugin <path|builtin:name>`（可重复；builtin 名称 `mcp`/`codemode`/`tool-search`/`llama.cpp`）、
  `--no-plugins`、`--no-mcp`、`--approve`/`-a`、`--no-approve`/`-na`；未识别的 `--<name>` 作为插件 flag 解析
- **限制/附件**：`--max-turns <n>`、`--max-cost <usd>`、`--output-schema <json|file>`、`@path` 附件、`--` 结束选项

## 3. 内建斜杠命令（21 个 + `/skill:<name>`）

| 命令 | 用途 |
| --- | --- |
| `/help` | 列出可用命令与说明 |
| `/reload` | 热重载 settings/资源/插件/MCP/认证 |
| `/compact [instructions]` | 手动压缩上下文（可带自定义摘要指令） |
| `/model [<provider>/<model>]` | 查询或切换模型 |
| `/thinking [level]` | 查询或设置思考级别 |
| `/name <name>` | 设置会话名称 |
| `/new [name]` | 新建会话 |
| `/status` | 当前模型/思考级别/会话/流式状态/累计成本 |
| `/export [html\|md\|jsonl] [path]` | 导出当前会话 |
| `/mcp` | 已连接 MCP 服务器与工具摘要 |
| `/settings` | 生效设置摘要（TUI 为可编辑菜单） |
| `/copy` | 返回最后一条 assistant 文本 |
| `/logout <provider>` | 删除可写 `auth.json` 中该 provider 凭据 |
| `/login` | 登录（TUI 本地交互；RPC prompt 返回指引） |
| `/share [--gist] [--output <file>]` | 导出分享 HTML |
| `/bug [message] [--json] [--output <file>]` | 生成脱敏本地报告 |
| `/trust` | 查询项目信任状态（TUI 可选择保存） |
| `/scoped-models` | TUI 本地：选择可循环模型（写 `enabledModels`） |
| `/import <session.jsonl>` | TUI 本地：导入并切换到会话 |
| `/changelog` | TUI 本地：查看内置 CHANGELOG |
| `/hotkeys` | TUI 本地：查看生效键位与插件快捷键 |
| `/skill:<name> [args]` | 展开 skill 内容为提示块 |

另支持 prompt templates（`/<template>`）与插件通过 `api.registerCommand` 注册的命令。完整语义见
[`slash-commands.md`](slash-commands.md)。

## 4. Agent 工具

| 工具 | 来源 | 参数（`*` 必填） |
| --- | --- | --- |
| `read` | 内置 | `path*`、`offset?`、`limit?`（图像自动处理/缩放） |
| `write` | 内置 | `path*`、`content*` |
| `edit` | 内置 | `path*`、`edits*: [{oldText*, newText*}]`（兼容顶层 oldText/newText） |
| `bash` | 内置 | `command*`、`timeout?`（秒） |
| `grep` | 内置 | `pattern*`、`path?`、`glob?`、`ignoreCase?`、`literal?`、`context?`、`limit?` |
| `find` | 内置 | `pattern*`、`path?`、`limit?` |
| `ls` | 内置 | `path?`、`limit?` |
| `codemode` | 核心内置（独立 QuickJS worker） | 脚本执行与工具/模型/存储桥（见 [`tool-search.md`](tool-search.md)、`rpc.cpp`） |
| `tool_search` | 核心内置（存在 deferred 工具时自动启用） | `query*`、`limit?`（默认 8） |
| `generate_images` | 配置了图像模型时注册 | `prompt?`、`input?`、`provider?`、`model?`、`aspectRatio?`、`size?`、`timeoutMs?` |
| `classify` | 配置了分类模型时注册 | `provider?`、`model?`、`context?` 或 `state`/`images`/`questions`、`sessionId?`、`temperature?`、`timeoutMs?` |
| `mcp__<server>__<tool>` | MCP 服务器 | 由服务器工具 schema 定义 |
| 自定义工具 | 插件 `api.registerTool` | 插件通过 `parameters` 声明的 JSON Schema |

内置工具行为见 [`tool-validation.md`](tool-validation.md)、[`edit-and-paths.md`](edit-and-paths.md)、
[`search-backends.md`](search-backends.md)、[`media-tools.md`](media-tools.md)。

## 5. 插件 API（`import ... from "pi-cpp"`）

### 5.1 模块导出

| 导出 | 签名 | 用途 |
| --- | --- | --- |
| `definePlugin` | `definePlugin({name?, setup(api)})` | 默认导出的插件入口；`setup` 可同步或返回 Promise |
| `schema` | `object/string/number/integer/boolean/array/enum/any` | 轻量 JSON Schema 构造器 |
| `createAbortController` | `createAbortController() -> {signal, abort(reason?)}` | 取消 `ctx.exec` / `ctx.http.fetch` |

### 5.2 `api`（`setup(api)` 参数）

| 分类 | 方法 | 用途 |
| --- | --- | --- |
| 属性 | `api.plugin`、`api.cwd` | 插件 `{name, path, cwd}` 与当前 cwd |
| 注册 | `api.registerTool(def)` | 注册工具（name/description/parameters/exposure/namespace/…/execute） |
| 注册 | `api.registerCommand(name, {description?, argumentHint?, handler})` | 注册斜杠命令 |
| 注册 | `api.registerShortcut(shortcut, {description?, handler?})` | 注册快捷键 |
| 注册 | `api.registerFlag(name, {description?, type?, default?})` | 注册插件 CLI flag（`--<name>`） |
| 注册 | `api.registerMcpServer(name, config)` / `api.unregisterMcpServer(name)` | 注册/注销 MCP server（config 同 `mcp.json` 条目） |
| 注册 | `api.registerProvider(name, config)` / `api.unregisterProvider(name)` | 注册/注销模型 provider（config 同 `models.json` provider） |
| 事件 | `api.on(event, handler)` | 订阅事件/钩子，返回取消订阅函数 |
| 查询/交互 | `api.getActiveTools()`、`api.setActiveTools(names)`、`api.getAllTools()` | 读取/设置激活工具、读取工具目录 |
| 查询/交互 | `api.getFlag(name)`、`api.getFlags()` | 读取 flag 值与全部 flag 声明 |
| 查询/交互 | `api.getSettings()`、`api.getModel()`、`api.getMcpServers()` | 读取设置摘要、当前模型、已注册 MCP server |
| 查询/交互 | `api.sendMessage(message, options?)`、`api.sendUserMessage(text, options?)` | 向当前 Agent 会话注入消息（`deliverAs: steer/followUp`） |
| 日志 | `api.log(message)` | 写 stderr（`pi-cpp: plugin:` 前缀） |

### 5.3 `ctx`（回调上下文）

| 能力 | 成员 |
| --- | --- |
| 基本信息 | `ctx.cwd`、`ctx.plugin`、`ctx.signal`、`ctx.toolCallId`、`ctx.update(partial)`（仅工具）、`ctx.log(message)` |
| `ctx.fs` | `readText`、`writeText`、`readBytes`、`writeBytes`、`exists`、`readdir`、`stat`、`mkdir`、`remove`、`rename` |
| `ctx.env` | `get(name)` |
| `ctx.exec` | `exec(command \| argv, options?) -> Promise<{code, stdout, stderr}>`（cwd/timeoutMs/env/input/signal/onStdout/onStderr） |
| `ctx.http` | `fetch(url, {method?, headers?, body?, timeoutMs?, signal?, stream?})` → 响应 `{ok, status, headers, body, text(), bytes(), json()}` |
| `ctx.models` | `list(type?, provider?)`、`get(type, provider, id)`、`generateImages(model, request, options?)`、`classify(model, context, options?)` |
| `ctx.executeTool` | `executeTool(name, args?, options?)`（嵌套工具调用，返回结果 JSON） |
| `ctx.ui` | `notify`、`confirm`、`select`、`input`、`editor`、`setStatus`、`setWidget`、`setTitle`、`setWorkingMessage`、`setWorkingVisible`、`setEditorText`、`getEditorText` |
| `ctx.session` | `appendEntry(type, data)`、`appendUsage(record)`、`getEntries()`、`getSessionId()`、`setName(name)`、`setLabel(entryId, label)` |

### 5.4 插件事件（21 个映射名 + 透传）

`session.start`、`session.end`、`project_trust`、`tool.before`、`tool.after`、`message.end`、`input`、
`turn.end`、`user.bash`、`agent.start`、`agent.end`、`agent.settled`、`agent.before_settle`、
`agent.before_start`、`context`、`context.with_system`、`provider.before_request`、
`provider.before_headers`、`provider.after_response`、`provider.stream_event`、`resources.discover`。

透传宿主事件：`session_before_compact`、`session_before_tree`、`session_compact`、`session_compact_failed`、
`ui_prompt_start`/`ui_prompt_end`、`entry_appended`、`cache_warming_decision` 等。

> 每个 API 的参数、返回值、错误与限制、源码位置见 [`plugin-api.md`](plugin-api.md)；目录/配置/生命周期与
> 可运行示例见 [`plugins.md`](plugins.md)。
>
> 运行时额外提供标准全局（`TextEncoder`/`TextDecoder`、`URL`/`URLSearchParams`、`AbortController`/
> `AbortSignal`、`Event`/`EventTarget`、`structuredClone`、`console`、定时器、`btoa`/`atob` 等，见
> `resources/plugins/runtime_prelude.js`）；不提供 `Buffer`/`process`/`require`/`fetch`/`global`。
> 渲染/补全/编辑器桥命令仅为协议兼容保留，返回固定默认值，不会调用插件。

## 6. 环境变量

| 变量 | 作用 |
| --- | --- |
| `PI_CPP_AGENT_DIR` | 覆盖配置根（默认 `~/.config/pi-cpp`，Windows `%APPDATA%\pi-cpp`） |
| `PI_CPP_SESSION_DIR` | 覆盖会话目录 |
| `PI_OFFLINE`（或 `--offline`） | 禁用启动期网络操作（版本检查、远端刷新等） |
| `PI_CPP_PLUGIN_TIMEOUT_MS` | 插件入口执行看门狗毫秒数（默认 30000，`0` 关闭，上限 3600000） |
| `PI_CPP_PLUGIN_PROFILE` | 非空且非 `0` 时输出插件加载阶段耗时与缓存统计 |
| `PI_CPP_HTTP_PROXY` | HTTP 代理 |
| `PI_CPP_HTTP_IDLE_TIMEOUT_MS` | HTTP 空闲超时 |
| `PI_CPP_OAUTH_NO_BROWSER` | OAuth 登录不自动打开浏览器 |
| `PI_CPP_BASH` | 指定 bash 可执行文件（Windows 上 WSL/Git Bash） |
| `PI_CATALOG_BASE_URL` | 覆盖模型目录刷新服务地址 |
| `PI_CACHE_RETENTION` | 缓存保留策略（如 `none`） |
| `PI_SELF_UPDATE_COMMAND` / `PI_MODELS_UPDATE_COMMAND` | `update self` / `update models` 的外部命令 |

`--api-key`、provider 环境变量（如 `OPENAI_API_KEY`、`ANTHROPIC_API_KEY` 等）与 `auth.json` 凭据规则
见 [`auth.md`](auth.md)。

## 7. C++ SDK

- 静态库：`pi-cpp-ai`、`pi-cpp-agent`、`pi-cpp-tools`、`pi-cpp-session`（`pi-cpp-runtime` 与
  `pi-cpp-js` 不进入导出集）。
- 公开头：`src/{ai,agent,tools,session,runtime}/include/pi/...`，安装到 `<prefix>/include/`。
- CMake：`find_package(pi-cpp)` 提供 `pi-cpp::pi-cpp-ai/agent/tools/session`；另生成 `lib/pkgconfig/pi-cpp.pc`。
- 入口：`pi::agent::Agent`、`pi::ai::StreamClient`/`ModelRegistry`、`pi::tools::createDefaultTools`、
  `pi::session::SessionStore`、`pi::runtime::runCli`/`runRpcMode` 等，详见 [`sdk.md`](sdk.md)。

## 8. 版本与兼容约定

- RPC 协议、CLI/settings 术语与插件公共契约（`pi-cpp` 模块 + `api`/`ctx`）按
  [`scope.md`](scope.md) 的 L0/L1/L2 规则演进；旧名/旧字段不静默兼容，会返回迁移错误或诊断。
- 插件 API 当前版本 v0.2；内部全局（`pluginHost`、`__pi_cpp_*` 等）不属于公共契约。
- 文档与行为不一致时以 `src/` 与 `tests/` 为准，并请提交文档修正。
