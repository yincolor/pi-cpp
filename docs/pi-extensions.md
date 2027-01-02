# pi-agent 兼容扩展（QuickJS/Node 宿主，M2-A/B/C + M3-A + M4 + M5）

pi-cpp 使用内嵌 QuickJS（`cmake/quickjs.cmake` 通过 FetchContent 获取的上游 quickjs-ng v0.16.2，
引擎源码不施加本地补丁）加载原版 pi-agent 风格的 TypeScript/JavaScript 扩展。旧的可执行扩展协议（`extension.json` + JSONL）已在 M4 归档到
`tmp/废弃自研协议/`，主线不再加载；新扩展应使用本文档描述的 QuickJS 扩展。

方案与后续里程碑（M2-C、M5）见 [`plan-quickjs-extensions.md`](plan-quickjs-extensions.md)。

## 1. 扩展目录与加载规则

发现顺序（每个条目为独立扩展）：

1. 项目：`<cwd>/.pi/extensions/`
   - 直接文件：`*.ts` / `*.js` / `*.mts` / `*.cts` / `*.mjs` / `*.cjs`
   - 子目录（按目录名排序）：
     - 若含 `package.json` 且 `pi.extensions` 为数组：加载其中声明的相对路径（文件或目录；
       目录入口会探测 `index.{ts,js,mts,cts,mjs,cjs}`，以 `!` 开头或含 `*` 的 pattern 跳过）
     - 若含 `extensions/` 目录：扫描其中一层（文件、子目录或其 `package.json`）
     - 否则加载 `index.ts` / `index.js` / `index.mts` / `index.cts` / `index.mjs` / `index.cjs`
   - 项目未 trusted（`--approve`/settings/trust 解析后）时整目录跳过，stderr 输出
     `pi-cpp: extension: project .pi/extensions ignored because project is not trusted`
2. 用户：`<agentDir>/extensions/`（规则同上，始终受信任）
3. 设置路径：settings `extensions` 指定的文件或目录（受信任，受排除项控制）
4. 显式路径：`-e/--extension <path|builtin:name>`（可重复；相对路径按 cwd 解析；scope 为
   `temporary`，不受排除项控制，`--no-extensions` 下仍加载）。`builtin:<name>` 只接受
   `mcp` / `llama.cpp` / `codemode` / `tool-search`，未知名字输出
   `pi-cpp: extensions: Unknown built-in extension: builtin:<name>`。
5. 排除：`excludedPaths` 前缀/精确匹配、`excludePatterns` glob（对文件名/路径；显式 `-e` 路径豁免）

`package.json` 中 `pi.native` 仅解析并输出「不支持」诊断（用户已确定不做 pi-rust native 协议）。
`<cwd>/.pi-cpp/extensions` 旧目录不再扫描；检测到该目录时 stderr 输出一次性移除提示。

加载失败（语法错误、TS 不支持语法、缺 default export、工厂抛错）会输出
`pi-cpp: extension: failed to load extension '<path>': <message>` 并跳过该扩展，不影响其他扩展。

TS 文件经 `third_party/ts-strip` 在运行时剥离类型（不改变行/列位置），结果缓存到
`<agentDir>/cache/pi-ext-js/<sha256>.js`（目录 0700）。`.d.ts` 不可执行。

支持范围：类型注解、`interface`/`type`、`declare`、泛型、`as`/`satisfies`、非空 `!`、
`import/export type`、类修饰符/`implements`/类型参数、`this` 参数、`<Type>expr` 断言、
`constructor` 参数属性（生成 `this.<name> = <name>;`，此时输出长度会变化）等；
**不支持** `enum`、runtime `namespace` 声明、装饰器、JSX、`import x = require()`（加载时报错）。
普通类型剥离仍保持字节长度/换行；参数属性代码生成例外。

### 真实 npm 扩展抽样

`scripts/smoke_pi_npm.py` 从 npm registry 按 `keywords:pi-package` 抽样（或 `--packages` 指定
固定名单），下载 tarball（不执行 lifecycle scripts，可选隔离 `npm install --ignore-scripts`），
解包到临时项目并按 `package.json` 的 `pi.extensions` / 约定目录加载，统计 load_failures、安装
失败、无扩展入口与依赖过重跳过。脚本头部有安全说明，不会在项目目录执行脚本。2026-12-25 的
12 包抽样结果：QuickJS 2 loaded / 7 load_failed / 1 install_failed / 1 no_extension /
1 skipped_heavy；Node 后端 5 loaded / 5 load_failed / 1 no_extension / 1 skipped_heavy。
2026-12-26 定向回归（真实 npm 包 + 本地安装依赖，仅忽略 lifecycle scripts）：pi-web-access 0.49.0
（4 commands）、pi-subagents 0.91.0（19 commands）、pi-mcp-adapter 7.0.1（3 commands）、
pi-claude-bridge 0.13.4 均可在 QuickJS 下加载；期间修复 ts-strip 嵌套泛型 `>>>`/多行箭头返回类型/
对象字面量泛型方法/私有字段/换行前非空断言/属性访问后的 `as`，host 错误 `.code`（ENOENT 等）、
`import.meta.dirname/filename`、CJS require 内置默认导出（events 等）、`file://` URL fs 路径、
全局 Event/EventTarget/Web Streams，以及 pi SDK shim 缺失导出/stub。
2026-12-26 进一步跑通 `pi-mcp-adapter` 完整链路：修复 string flag 默认值（不再出现
`Ignoring --mcp-project-servers`）、真实交互式 `child_process.spawn` 与 setTimeout handle `unref` 后，
stdio MCP mock server 完成 initialize/initialized/tools/resources/prompts 握手与 metadata cache；
通过 mock model 驱动 `mcp` proxy tool 执行 `tools/call`，返回 `echo:mcp-hi` 并完成最终回复。HTTP
MCP mock 同样完成完整发现链路。
2026-12-26 扩大 npm 抽样（28 个候选，metadata 2 个超时，实际 sampling 26 个）：首轮 QuickJS `loaded` 11/26，
其余含 13 个 `install_failed`（npm install 超时，受 registry 网络/未缓存依赖限制）、1 `no_extension`
（glimpseui）、1 `skipped_heavy`（openwiki，deps=27）；另有定向复测 pi-web-access 0.49.0（4 commands）、
pi-subagents 0.91.0（19 commands）、pi-mcp-adapter 7.0.1（3 commands）、pi-claude-bridge 0.13.4
（0 commands）均 loaded。随后 P0 重跑并修复 13 个超时包：**12 个 QuickJS 干净加载**（pi-intercom 5 commands、
pi-background-tasks、@tintinweb/pi-subagents 1 command、pi-mcp-extension、pi-schedule-prompt 1 command、
@howaboua/pi-better-skills-tool、pi-lens 4.9.0 9 commands、@piewf/pi-ext-roles、@langchain/langsmith-pi-extension
1 command、pi-extensible-workflows、@plannotator/pi-extension 6 commands、@gotgenes/pi-permission-system
4 commands），1 个 `@onkernel/browser-loop` 依赖原生 `sharp` `.node` addon，QuickJS 明确拒绝加载
（需系统 Node/原生扩展后端）。因此累计抽样 **30 包：27 loaded / 1 load_failed(native addon) /
1 no_extension / 1 skipped_heavy**。
本轮新修复：ts-strip `as const satisfies` 链式类型剥离与模板表达式内正则/引号/嵌套模板扫描；
bootstrap 全局 `structuredClone`；pi-ai 补 `contentText`/`getDeclaredTools`/`renderSystemMessageUpdate`/
`getCurrentSystemMessage(messages)`/`getCurrentTools(messages)`/`CACHE_WARMING_MAX_IDLE_AGE_MS`/
`clampThinkingLevel`/`getSupportedThinkingLevels`；pi-coding-agent 补 `Theme`/`buildSessionProjection`/
`estimateTokens`/`shouldCompact`/`parseArgs`/`parseSessionEntries`/`formatDimensionNote`/`resizeImage`/
`convertToPng`/`stripFrontmatter`/`createAgentSession`/`DefaultResourceLoader`/`createMcpExtension`/
`getSelectListTheme` 与消息/工具渲染组件；pi-tui 补 `TuiAltScreen`/`TuiMainScreen`；新增最小
`@earendil-works/pi-durable` 虚拟模块（defineDoc/defineTask/defineExtension/defineTool/hook/section/
wrapSection/wrapTool、Entry 类/ROOT_CONVERSATION_ID、错误类与默认策略常量；`configure`/`Harness`/
`createFileStorage`/`createRegistry`/`registryReader`/`ConversationTranscript`/signal 等已实现
文件持久化与任务原语；`defineSignal`/`SubmissionSettled`、Harness 复杂任务调度（phases/checkpoint、
waiting/join policy、sleeping/until/signal、abort、重试/重启、任务图）与完整 Storage 记录接口
（conversations/entries/tasks/submissions/documents 及 delta/revision）已补齐；
`storage/memory`、`storage/jsonl`、`storage/sqlite`、`storage/indexeddb`、`storage/store` 及 `.node` 入口已实现，
SQLite 由 SQLite 3.50.4 静态库与宿主桥接，并提供 `node:sqlite` DatabaseSync/StatementSync shim）。图像 resize/convert 已接入宿主 media 后端
（`sdk.resizeImage`/`sdk.convertToPng` → `pi::ai::processImage`/`convertImageToPng`），
`buildSessionProjection`/`convertToLlm` 已按上游处理 leaf 路径、compaction、context_edit 与摘要消息。

可重复运行级 smoke：
- MCP 全链路：`python3 scripts/smoke_pi_mcp_runtime.py --package-dir <已安装依赖的 pi-mcp-adapter 目录>`
  （内建 stdio MCP mock 与 OpenAI SSE mock model，验证 `mcp` proxy tool 返回 `echo:mcp-hi`
  且最终回复 `mcp done`，无 stderr；已实测通过）；无真实依赖包/凭据时可加 `--dry-run`
  只校验 `--pi-cpp` 与配置并输出计划 JSON，不启动 mock/不发请求；
- 注册/初始化级：`python3 scripts/smoke_pi_npm.py --runtime-smoke ...` 在加载后追加
  `get_state`/`get_messages` RPC 校验（已用本地合成扩展包 selftest 验证 `runtime_ok=true`）。
  脚本同时为子进程设置 `NODE_OPTIONS=--dns-result-order=ipv4first --no-network-family-autoselection`
  以规避 npm/Node 在不可达 IPv6 路由上的连接超时。
- P0 shim/运行时修复：pi-ai/compat 补 `anthropicMessagesApi()`；ExtensionContext `modelRegistry` 补
  `getProvider`/`getRegisteredProviderConfig`/`getRegisteredNativeProvider`/`getRegisteredProviderIds`/
  `registerProvider`/`unregisterProvider` 与共享 JS 状态；pi-coding-agent 补 `ProjectTrustStore`/
  `DefaultPackageManager`/`loadSkills`/`loadSkillsFromDir`/`createCodemodeExtension`/
  `createToolSearchExtension`/`getSelectListTheme`/`getSettingsListTheme`/`parseSkillBlock`/
  `sessionEntryToContextMessages`/`truncateToVisualLines`/更多消息组件；pi-agent-core 补
  `AgentHarness`/`AgentHarnessTool`/`AgentTool`/`InMemorySessionRepo`；pi-ai 补 `createProvider`/
  `envApiKeyAuth`/`isContextOverflow` 及 `providers/all`、`api/constrained-sampling`、
  `api/openai-prompt-cache`、`api/openai-responses-shared`、`api/simple-options` 子路径；TypeBox
  补顶层命名导出（`Unsafe` 等）与 CJS `module.exports = { ... }` 命名导出探测；模块解析补 package
  self-reference（包名导入）、`#imports`（package.json `imports`）、`import.meta.resolve`、
  模块未找到错误 `.code="ERR_MODULE_NOT_FOUND"`、`.node`/`.so` 原生 addon 快速拒绝；
  node:os 补 `uptime`/`loadavg`/`networkInterfaces`/`machine`/`availableParallelism`；
  node:child_process 导出 `ChildProcess`；`perf_hooks` 补 `constants`（GC 常量）；
  node:fs `promises.open`/FileHandle 与 `readSync` 切片 host op（避免读取整个 `/proc/self/exe`）；
  ts-strip 修复去掉 postfix `!` 后错误保持 expect_operand 导致后续 `if` 被吞的问题。
（详见 `docs/plan-quickjs-extensions.md` M5 后续 2 与 `Done.md`）。随后 P1 兼容修复已落地：
TS 参数属性、runtime namespace 误判、CJS 命名导入 facade、`createRequire`、`node:crypto`
`createSign`/`createVerify`/`createCipheriv`/`createDecipheriv`、CommonJS 导出/TypeBox `Unsafe`、
Node fs/buffer/events/process 常用导出；定向复测中 `@juicesharp/rpiv-ask-user-question`、
`@dietrichgebert/ponytail`、`context-mode` 已加载成功；后续已继续修复 `pi-web-access`/`pi-claude-bridge`/
`pi-subagents`/`pi-mcp-adapter`，见上。

## 2. 扩展入口与 API（M2-A/B/C）

### 扩展运行时选择

- `--extension-runtime quickjs|node|auto`（默认 `auto`），或 env
  `PI_EXTENSION_RUNTIME`，或 settings `extensionRuntime`（优先级 CLI > env > settings）。
- `quickjs`：严格内嵌 quickjs-ng（零外部依赖），不回退 Node；用于调试和验证最小兼容层。
- `node`：严格使用系统 `node`（要求 22+，可用 `PI_NODE_EXECUTABLE` 指定路径）在 worker_threads
  中运行扩展；扩展可使用完整真实 Node 内建与全局对象；Node 不可用/启动失败时输出错误，不回退
  QuickJS。
- `auto`（默认）：自包含优先。先用 QuickJS；若扩展所在 package.json 声明
  `pi.runtime == "node"` 或扩展包内存在 `.node` addon，直接走系统 Node；否则若 QuickJS 加载
  失败（例如导入不支持的 Node 模块/导出或 TS 语法不支持），则用系统 Node 重新加载全部扩展。
  Node 不可用或回退也失败时保留 QuickJS 的诊断/已加载结果，不崩溃。
- 策略边界：QuickJS 只维护最小常用 Node 兼容层，不追求 100% Node API；复杂扩展/原生 addon
  由系统 Node 兜底。回退只覆盖加载/初始化阶段失败，运行期才触发的未支持 API 需显式切换 Node。
- **路线决策（2027-01-02，用户确认）**：维持上述 QuickJS 自包含 + 系统 Node `auto`/显式兜底策略；
  不实施“全部扩展迁移 Node + 每插件 `vm` 白名单 + 预编译内置 JS 扩展 + 删除 QuickJS”的整体改造。
  `vm` 上下文不是安全沙箱，且全量迁移不会消除宿主桥/Node 依赖/codemode 成本。
  后续仅按真实扩展失败做最小兼容修复；`tmp/extension-runtime-node-vm-*.md` 为未采纳评估，不构成施工计划。

入口模块 `export default` 一个函数（可为 async）：

```ts
import type { ExtensionAPI } from "@earendil-works/pi-coding-agent";
import { Type } from "typebox";
import * as fs from "node:fs";

export default function (pi: ExtensionAPI) {
  pi.registerTool({ ... });
  pi.registerCommand("hello", { description: "say hi", async handler(args, ctx) { ... } });
  pi.on("session_start", (event, ctx) => { ... });
}
```

工厂在宿主加载时同步/异步执行完毕；之后注册的工具/命令/事件处理器进入宿主注册表。

### 已实现的 `pi` API

- `on(event, handler)` → 取消订阅函数；事件对象 `event.type` 由宿主设置，处理器签名
  `(event, ctx)`，支持 async/Promise（每个事件逐个 await）。
- `registerTool(def)`：`name`、`label`、`description`、`parameters`（TypeBox/JSON Schema）、
  `exposure`（默认 `direct`；`deferred` 由 `tool_search` 加载，`codemode` 由核心 `codemode` worker 的 namespace/搜索 API 调用）、
  `namespace`、`defaultActive`、`execute(toolCallId, params, signal, onUpdate, ctx)`。
  返回 `{content, details?, structuredContent?, isError?, terminate?}`；`onUpdate(partial)`
  会经 host op `tool.update` 回调到 Agent 的 `ToolUpdateCallback`。
  与内置工具同名或在 `reservedToolNames` 中时输出诊断并跳过注册；重名扩展工具后者跳过。
- `registerCommand(name, { description, argumentHint, handler })`：
  `handler(args, ctx)` 可返回字符串（作为新的 user prompt 继续运行）或
  `{action:"prompt", text}` / `{prompt}` / `{error}`；也可以直接使用 `ctx.ui` 等。
- `registerFlag(name, options)`：注册 flag 与默认值，`getFlag(name)` 返回当前值或 `undefined`
  （string flag 未设置时不返回 false）。支持 CLI 未知参数 `--name=value` / `--name value` /
  `--name` 覆盖已注册 flag（boolean 置 true，string 需要值），未知参数与缺值输出诊断。
- `registerShortcut(shortcut, options)`：登记 shortcut 元数据与 `handler(ctx)`；RPC 提供
  `get_shortcuts` / `invoke_shortcut`，TUI 对已注册的 `ctrl+<letter>` 等快捷键直接分发。
- `registerProvider(name, config)` / `unregisterProvider(name)`：运行时向模型注册表添加/移除
  provider 与模型（基础字段：baseUrl/api/apiKey/headers/models）。
- `registerVirtualModel(def)` / `unregisterVirtualModel(id)`：注册虚拟模型并接入请求路径。
  `route(request, ctx)` 接收 `{model, provider, id, api, messages, tools, reasoningEffort?,
  thinkingLevel, reason, sessionId, previous?, state?}`，返回 `{model, thinkingLevel?, state?}`
  指定物理模型（`ctx.modelRegistry.find(provider,id)`）；`state` 持久化到会话自定义条目
  `pi.virtual-model-state`，`previous` 来自上一轮 assistant 消息，`reason` 为 `user`/`continuation`。
- `registerMcpServer(name, config)` / `unregisterMcpServer(name)` / `getMcpServers()`：
  扩展注册的 MCP 配置在启动构建工具集时接入 `McpHost`（与 `mcp.json` 同名时 `mcp.json` 优先），
  运行时调用 bridge 的 `mcp.register`/`mcp.unregister` 对应 `addServer`/`removeServer`；RPC/工具
  可直接使用 `mcp__<server>__<tool>`。
- `registerMessageRenderer(customType, renderer)` / `registerEntryRenderer(customType, renderer)`：
  渲染自定义消息/条目为行式组件（支持返回字符串、字符串数组或带 `render(width)` 的组件，
  可访问 `pi-tui` 的 Text/Box/Container 与 mock theme）。
- `registerToolRenderer(resolver)`：`resolver(toolName, next) => { renderCall?, renderResult?,
  renderShell? }`；工具定义自身的 `renderCall`/`renderResult` 作为 `next()` 的基础结果。
- `registerMarkdownTransformer(fn, { messageTypes? })`：在 TUI 渲染 Markdown 前变换文本，
  默认 `["user","assistant","assistant-thinking"]`。
- `registerToolResultExpander`：记录扩展器（工具结果展开渲染暂未接线）。
- `registerModel` / `registerOAuthProvider`：占位。
- `getCommands()`：返回宿主命令列表（含扩展命令与 host 提供的 prompt/skill 元数据；
  字段 `name`/`description`/`argumentHint`/`source`/`sourceInfo` 与 RPC `get_commands` 同构）。
- `getActiveTools()` / `setActiveTools(names)`：读取/设置当前 Agent 的 active tools；
  `setActiveTools` 通过宿主 bridge 实际更新 `agent_->tools()` 并刷新快照（MCP/重载/工具搜索共用）。
- `getAllTools()`：返回完整工具目录（含未激活的可用/延迟工具，name/label/description/parameters）。
- `getSettings()`：返回宿主当前生效设置摘要（只读快照）。
- `sendMessage(message, options)` / `sendUserMessage(text, options)`：经宿主桥接进入 Agent
  （忙碌时按 options.deliverAs / 默认 followUp 排队，空闲时启动 prompt；自定义消息可记入 session）。
- `appendEntry` / `setSessionName` / `getSessionName` / `setLabel` / `getModel` /
  `getMcpServers` / `getFlag` / `getFlags` / `exec`（经宿主 `node.child_process.execSync`，返回
  `{code,stdout,stderr,killed}`）/ `registerPendingNamespace` / `getPendingNamespaces`：接入宿主快照/桥接；
  `setLabel(entryId, label)` 通过 `session.setLabel` 写入 session label 条目并刷新 tree；
  `ctx.ui` 补 `theme`/`getAllThemes`/`getTheme`/`setTheme`：主题运行时子系统明确不做，
  `setTheme`、插件对 `noopTheme` 的修改与资源 `themePaths` 都直接抛出
  `Theme runtime is not supported in pi-cpp`（扩展修改主题将失败/崩溃）；`getAllThemes` 返回 `[]`。
- `setModel(model)` / `setThinkingLevel(level)` / `getThinkingLevel()`：经宿主桥接修改当前会话
  模型/思考级别并更新快照。
- Registry 包装：`@earendil-works/pi-agent-core` 与 `@earendil-works/pi-coding-agent` 导出
  `wrapToolDefinition` / `wrapToolDefinitions`；工具定义支持 `prepareArguments`。

### `ctx.ui` 扩展能力（M2-C）

- `custom(factory, options)`：行式自定义面板。factory 接收
  `(tui, theme, keybindings, done)`，返回带 `render(width)`/`handleInput(data)`/`dispose?()`
  的组件；`done(result)` 结束并 resolve Promise。支持 `overlay`、`overlayOptions`（静态或函数）、
  `onHandle(handle)`（handle 提供 hide/setHidden/isHidden/focus/unfocus/isFocused/getBounds，
  当前 getBounds 返回 undefined）。RPC 以 `extension_ui_request` method=`custom` 发送行内容，
  `customClose` 结束；客户端/TUI 用 `custom_ui_input`/`custom_ui_cancel` 发送输入/取消。
- `onTerminalInput(handler)`：注册原始输入处理器，返回取消函数；handler 返回 `{consume:true}`
  或 `{data:...}`；RPC `terminal_input` 返回裁决，TUI 在事件转发前调用。
- `setWorkingMessage` / `setWorkingVisible` / `setWorkingIndicator({frames, intervalMs})` /
  `setHiddenThinkingLabel`：控制 TUI streaming 状态区。
- `setFooter(factory)` / `setHeader(factory)`：渲染行式页脚/页眉（null 恢复默认）。
- `pasteToEditor` / `getEditorText` / `setEditorText`。
- `addAutocompleteProvider(factory)`：包装内置 provider（`getSuggestions`/`applyCompletion`/
  `shouldTriggerFileCompletion`/`triggerCharacters`）；RPC `autocomplete_get`/
  `autocomplete_apply` 调用扩展链。
- `setEditorComponent(factory)` / `getEditorComponent()`：自定义输入编辑器组件（行式渲染 +
  `editor_input`，TUI 启用后接管按键并支持 `onSubmit`/`onChange`/`onEscape`/`onCtrlD` 事件）；
  `setToolsExpanded`/`getToolsExpanded`。
- `getCommands()` / `getActiveTools()` / `setActiveTools()` / 会话与模型 API 同前述。

### `ctx`（工具与命令上下文，M2-A/B/C）

- `cwd`、`mode`（`"rpc"`）、`hasUI`（true）、`isIdle()`、`isProjectTrusted()`、
  `signal`（undefined）、`getSystemPrompt()`、`abort()`、`shutdown()`、
  `getContextUsage()`、`compact(options?)`、`hasPendingMessages()`、
  `getSystemPromptOptions()`、`waitForIdle()`
- `sessionManager` 只读视图（来自宿主快照）：`getSessionId()`、`getSessionFile()`、
  `getSessionName()`、`getCwd()`、`getSessionDir()`、`getLeafId()`、`getEntries()`、
  `getBranch()`、`getTree()`（已填充会话树）
- `modelRegistry`（由快照 `models` 构建：`find`/`get`/`getAll`/`getAvailable`/`resolve`）；
  `model`、`scopedModels`、`thinkingLevel` 来自快照；虚拟模型会出现在模型目录中（api=`pi-virtual`）
- 工具上下文额外提供 `tools` 列表与 `executeTool(name, args, options?)`（经宿主桥接执行
  当前会话中的工具，嵌套调用 ID 为 `<id>/nested`）
- 命令上下文额外方法：`newSession()` / `fork(entryId)` / `navigateTree(targetId)` /
  `switchSession(sessionPath)` / `reload()` / `sendMessage` / `sendUserMessage`
  （同步调用宿主桥接；session 变更会触发会话事件与快照刷新）
- `ui`：
  - `select(title, options, opts?)` → `Promise<string | undefined>`（取消/无值返回 undefined）
  - `confirm(title, message, opts?)` → `Promise<boolean>`
  - `input(title, placeholder?)` → `Promise<string | undefined>`
  - `editor(title, prefill?)` → `Promise<string | undefined>`
  - `notify(message, type?)`、`setStatus(key, text)`、`setWidget(key, lines, opts?)`、
    `setTitle(title)`、`setEditorText(text)`（同步触发 RPC `extension_ui_request` 事件）
  - `custom(factory, options?)`：行式自定义面板（支持 promise 结果/overlay 标记/onHandle，见下）
  - `onTerminalInput`、`setWorkingMessage`/`setWorkingVisible`/`setWorkingIndicator`、
    `setFooter`/`setHeader`、`setEditorComponent`、`addAutocompleteProvider` 等已接入（见下）

UI 线协议保持与旧实现一致：宿主调用 C++ `UiHandler`（RPC 侧转成 `extension_ui_request`，
TUI/客户端以 `extension_ui_response` 回应）。`ui.select` 等同步阻塞在 JS loop 线程，
RPC 主线程仍可处理响应；扩展代码侧 `await ctx.ui.select(...)` 收到已解析结果。

### 事件（M2-A/B）

`pi.on(event, handler)` 可订阅任意事件名；观察型事件通过 `emitEvent` 异步投递（不阻塞
Agent/RPC），拦截型钩子通过同步桥接往返。已接入：

- 会话生命周期：`session_start` / `session_shutdown`（reason: startup/reload/new/switch/...）、
  `resources_discover`（startup/reload，观察）
- Agent 事件：`agent_start`/`agent_end`、`turn_start`/`turn_end`、`message_start`/
  `message_update`/`message_end`、`tool_execution_start`/`tool_execution_update`/
  `tool_execution_end`
- `model_changed`、`thinking_level_changed`、`user_bash`（观察）
- 拦截钩子：`input`（transform/handled）、`tool_call`（修改 input / block）、
  `tool_result`（修改 content/details/isError）、`before_provider_request`、
  `before_provider_headers`、`after_provider_response`（近似 status）
- 通过 `PiExtHost::emitEvent` 可发送任意自定义事件

事件处理器抛错会输出到 stderr（`[extName] event handler error: ...`），不终止其他扩展。
逐事件字段与剩余缺口见 [`extension-events.md`](extension-events.md)。

## 3. 虚拟模块

模块系统（`src/runtime/src/js/js_module.*`）加载以下虚拟模块（无需安装 node_modules）：

- `typebox`、`typebox/value`、`typebox/compile`（及 `@sinclair/typebox*` 别名）：
  `Type` 常用构造器（String/Number/Integer/Boolean/Null/Any/Unknown/Never/Literal/Array/
  Tuple/Object/Optional/Union/Intersect/Record/Enum/Readonly/Partial/Required/Pick/Omit/
  Ref/RegExp/Date）；`Value.Check`/`Errors`、`Compile` 最小 JSON Schema 校验；
  `Type.Object` 自动生成 `required`（`Type.Optional` 除外）。
- `@earendil-works/pi-coding-agent`（及 `@mariozechner/...` 别名）：
  `VERSION`、`defineTool`、`getAgentDir`、`withFileMutationQueue`、`formatReadLineRange`、
  `createReadTool`/`createBashTool`/`createEditTool`/`createWriteTool`/`createFindTool`/
  `createGrepTool`/`createLsTool`/`createPowerShellTool`（含 `*ToolDefinition` 与
  `createCodingTools`/`createReadOnlyTools`）已改为宿主桥接工具（元数据来自 `tools.listAll`，
  执行经 `tools.execute`）；`SessionManager` 支持内存/JSONL 持久化（create/open/inMemory/
  forkFrom、entries/branch/tree、message/custom/model/thinking/compaction/branch_summary/
  label/session_info/context_edit 追加与 `buildSessionContext`/`buildSessionProjection`）；
  `AgentSession` 基于 `pi-agent-core` 的 `Agent` 封装（subscribe/prompt/steer/followUp/abort/
  waitForIdle/setModel/setThinkingLevel/tools/session/compact/bindExtensions/dispose，并把
  `message_end` 写回 SessionManager，`compact` 使用 `prepareCompaction`/`compact` 生成摘要并写入
  compaction entry，`bindExtensions` 应用 `extensionFactories`/resourceLoader 工厂并提供嵌套
  `ExtensionAPI`）；`createAgentSession` 组装 modelRuntime/sessionManager/settings/resourceLoader/
  tools/customTools/extensionFactories；`ModelRuntime` 基于宿主模型快照与 `sdk.streamStart/poll/
  abort/dispose`（按 chunk 增量事件 + 请求级取消，旧 `sdk.streamSimple` 为兼容回退）桥接执行模型
  请求（`getModels/getModel/getProvider(s)/stream/streamSimple/complete/completeSimple/
  registerProvider`，`create`/`refresh`；`pi-ai`/`pi-ai/compat` 同步提供 `stream`/`streamSimple`/
  `complete`/`completeSimple`）；`DefaultResourceLoader`/`SettingsManager` 提供常用配置/资源
  访问器；扩展运行时/加载面：`createExtensionRuntime`（含 `McpServerRegistry`/pending 注册队列/
  失效机制）、`ExtensionRunner`（bindCore/bindCommandContext/context/tool context/command context/
  flags/shortcuts/commands/invalidate/emit* 系列）、`discoverAndLoadExtensions`/`loadExtensions`/
  `loadExtensionsCached`/`loadExtensionFromFactory`（扫描 `.pi/.pi-cpp/extensions`、agentDir/extensions、
  显式路径、package.json `pi.extensions` 与 index.ts/index.js，经动态 `import()` 加载并初始化扩展
  API）及 `wrapRegisteredTool(s)`；`ModelRegistry`（包装 `ModelRuntime`）+ `resolveCliModel`/
  `resolveModelScopeWithDiagnostics`/`resolveModelReference`/`resolveModelScopeFromModels`；
  `AgentSessionRuntime`/`createAgentSessionRuntime`/`createAgentSessionServices`/
  `createAgentSessionFromServices`；`generateDiffString`/`generateUnifiedPatch`/
  `detectSupportedImageMimeType(FromFile)`；`DefaultResourceLoader` 返回结构对齐上游
  （`LoadExtensionsResult`/`{skills,diagnostics}` 等）并遵守 project trust 过滤；
  `loadSkills`/`loadSkillsFromDir`/`formatSkillsForPrompt`/`parseSkillBlock` 实现技能发现与
  格式化；compaction 系列（`prepareCompaction`/`compact`/`generateSummary(WithUsage)`/
  `generateBranchSummary`/`calculateContextTokens`/`findCutPoint`/`findTurnStartIndex`/
  `collectEntriesForBranchSummary`/`prepareBranchEntries`/`serializeConversation` 等）实现最小可运行
  语义；`ProjectTrustStore` 读写 `trust.json` 并向上查找祖先；`createToolSearchExtension` 注册并
  实现 `tool_search`；`createMcpExtension`/`loadMcpConfig` 读取/合并 `mcp.json` 并调用
  `pi.registerMcpServer`（含 resources 3 工具、`/mcp` 状态/重连/启停/exposure 管理与配置回写）；
  `createCodemodeExtension` 注册 `codemode` 工具并在独立 worker 线程/QuickJS 运行时执行脚本
  （硬超时、内存上限、宿主工具桥；非宿主环境保留扩展 JS 域 fallback），注入工具/模型/搜索 API；核心
  同时内置 `codemode` 工具（默认不激活，可由 `--tools`/settings 选择或 MCP codemode exposure 自动激活，
  支持 `codemode.mode/inlineBudget/timeoutMs/memoryLimitMb` 设置、tool store 持久化与提示词段）；
  `DefaultPackageManager.resolve` 支持本地/已安装包解析与 `onMissing` 回调；重新导出 `Text`/`Box`/`Editor`/`CustomEditor`；
  补充导出 `CURRENT_SESSION_VERSION`/`VIRTUAL_MODEL_STATE_ENTRY`/`migrateSessionEntries`/
  `getLatestCompactionEntry`/`buildContextEntries`/`createSyntheticSourceInfo`/
  `readStoredCredential`/`hasTrustRequiringProjectResources`/`createLocalBashOperations`，
  并在 direct/local 扩展 API 与 SessionManager 接入 `appendUsage`。
- `@earendil-works/pi-ai`（及别名）：`Type`、`StringEnum`、`uuidv7`/`uuidv4`/`randomUUID`、
  内容判断辅助，宿主桥接的 `stream`/`streamSimple`/`complete`/`completeSimple`；`/compat` 提供
  `completeSimple`/`normalizeContext`/system prompt 辅助，`/oauth` 空模块。
  `/providers/all` 从宿主内置目录（`builtin_catalog_data.inc`，44 provider / 1964 模型；宿主按
  provider 分片解析、以紧凑兼容字段保存并以 `modelToFullJson()` 重建完整模型条目）提供
  `getBuiltinModel(s)`/`getBuiltinImageModel(s)`/`getBuiltinClassifierModel(s)`/`getAllBuiltinModels`/
  `getBuiltinProviders`/`getBuiltinModelDataGeneratedAt` 以及 `builtinModels(options)`（函数，返回
  已注册 43 个 provider 的 registry）与 `builtinProviders()`；每个 `providers/<id>` 工厂模块与
  `providers/<id>.models` 目录模块按需生成（后者导出 `<ID>_MODELS`/`<ID>_IMAGE_MODELS`/
  `<ID>_CLASSIFIER_MODELS`，按 id 键控，`<ID>` 为 provider id 大写并把 `-` 换成 `_`）；
  `createModels()` 的 `stream`/`streamSimple`/`complete`/`completeSimple` 转发宿主模型运行时。
  `api/llama-cpp-classify.lazy`/`api/typesafe-system-one.lazy` 的 `classify()` 经宿主
  `models.classify` 调用 C++ 分类器，`bedrock-provider` 别名模块返回内置 `amazon-bedrock` 工厂。
  `*-ai-gateway`/`cloudflare-workers-ai` 保持上游 `AIGateway`/`WorkersAI` 命名。
  `scripts/audit_pi_ext_exports.py` 除缺失导出外还会列出「只抛错/声明不支持」的 stub 导出
  （`--stubs` 显示干净结果，`--fail-on-stubs` 让其变为失败）。
- `@earendil-works/pi-agent-core`：实现 `Agent` 状态机（system prompt/工具声明、消息队列、
  subscribe 事件、prompt/continue/abort/waitForIdle/reset、steering/followUp、convertToLlm/
  transformContext、prepareRequest/prepareNextTurn/finishTurn、before/afterToolCall、工具校验与
  顺序/并行执行、toolCall/toolResult 消息、错误与 aborted 语义）；导出低层 `runAgentLoop`/
  `runAgentLoopContinue`/`agentLoop`/`agentLoopContinue`/`runToolCall`、`DEFAULT_AGENT_IDENTITY`、
  `validateToolArguments`/`validateToolCall`（pi-ai 导出，含 schema 校验/coercion/structuredClone 与
  pi-schema 风格错误文本）、`PI_ATTRIBUTION`/`PI_AI_VERSION`/`mergeClientIdentity`/`formatUserAgent`/
  `getIdentityHeaders`/`getAttributionHeaders`/`getOpenCodeSessionHeaders`/`withClientIdentity`、
  `setDefaultStreamFn`/`getDefaultStreamFn`、`streamProxy`（经 fetch 流式读取代理 SSE，按块增量解析 `start`/`text_*`/`thinking_*`/`toolcall_*`/`done`/`error`，含 tool-call 参数增量与终态 metadata、提前 EOF 报错、AbortSignal 取消与代理错误消息）、
  `wrapToolDefinition(s)`；兼容旧 API 的 `AgentHarness`（模型/工具切换、on 钩子、订阅、followUp/
  steer、toolContext 传递）与 `InMemorySessionRepo`（内存 session entries/append）。
- `@earendil-works/pi-tui`：最小占位实现（`Text`/`Box`/`Editor`/`CustomEditor`/`SelectList`/
  `Container`/`TUI`、`Key` 代理、`matchesKey` 恒 false、`visibleWidth`/`truncateToWidth`/
  `wrapTextWithAnsi`/`getCapabilities`）；M2-C 的行式渲染器/custom 面板已基于此实现，更完整的 pi-tui 组件与主题仍未做。

## 4. Node 内建模块子集（M3-A）

完整兼容矩阵、未支持模块/API 列表与差异见 [`node-compat.md`](node-compat.md)；运行时可通过
虚拟模块 `pi:unsupported` 读取 `UNSUPPORTED_MODULES`/`UNSUPPORTED_APIS`/`DIFFERENCES`。

M3-A 已实现：

- `node:console` / 全局 `console`、`node:querystring`、`node:string_decoder`、`node:perf_hooks`
- 增强 `Buffer`（数值读写、编码、copy/fill/indexOf/swap/toJSON 等）、`TextEncoder` encodeInto、
  `TextDecoder` stream/BOM、全局 `Blob`/`Headers`/`Request`/`Response`/`FormData`/`fetch`/
  `btoa`/`atob`/`URLSearchParams`/`AbortController`
- `node:fs`/`fs/promises` 新增 truncate/symlink/readlink/utimes 等及完整 promises；`node:url`
  URL/URLSearchParams 写回、`node:util` format 修正与 `node:util/types`
- `node:crypto`：createHash/createHmac/pbkdf2/hkdf/webcrypto.subtle（含 RSA-PSS/RSASSA/ECDSA/ECDH 非对称）/sign/verify/AES-CBC/GCM、密钥生成、X509Certificate 真实解析校验等，详见 `docs/node-compat.md`
- `node:zlib`：同步/回调/流 API + crc32（宿主 zlib；无 brotli/zstd）
- `node:console`/`node:perf_hooks`/`node:test`、`node:punycode`/`url.domainTo*`/`path.matchesGlob`/`path.win32`、
  `node:fs`（glob/cp/watch/realpath/Stats）、`readline/promises`、`stream` 扩展
- `node:stream`、`stream/consumers`、`stream/web`、`stream/promises`、`node:timers/promises`、
  `node:assert`（含 strict 命名空间）、`node:constants`、`node:module`、`node:events`
  （prependListener/once/EventEmitter.on 异步迭代）
- `node:child_process`：execSync/spawnSync/execFileSync + exec/execFile 伪异步 + `spawn` POSIX 真实
  交互式管道子进程（MCP stdio 可用）；
  `fork` 使用系统 `node` 启动 JS 模块（非 IPC，`send` 仍抛 `ERR_PI_UNSUPPORTED`）
- `fetch` 经宿主 libcurl 流式桥（`node.fetchStart/poll/abort/dispose`，GET/POST/任意方法、headers、
  `Response.body` 流式读取、AbortSignal 取消；旧缓冲 `node.fetch` 保留回退；见 node-compat 差异）
- `node:sqlite`：`DatabaseSync`/`StatementSync` 基础 SQL/事务/参数绑定/查询/关闭，经宿主 SQLite 静态库桥接；
  不完整支持 `backup`/session/extension 等高级 API
- 明确不支持的 Node 模块：`cluster`/`dgram`/`http2`/`repl`/`wasi` 导入即抛
  `ERR_PI_UNSUPPORTED`；`dns.resolve*`、`WebAssembly` 与完整 `worker_threads` 语义仍受限；
  `tls.connect` + ALPN、`crypto.generateKeyPair/createECDH/createDiffieHellman/scrypt/diffieHellman(serialized)`、
  `child_process.fork`（非 IPC）、worker `MessagePort` 转移/host-backed `MessageChannel` 与
  `moveMessagePortToContext` 已提供基础实现；
  `process.binding`/`dlopen`/`exit` 同样抛错。默认 `auto` 加载失败时会回退系统 Node，也可显式
  `--extension-runtime node`。

**M3-B 已落地/剩余**：`worker_threads`、`net`/`http(s)` 服务端/客户端、`dns.lookup`、TLS 服务端、
`domain`/`trace_events`/`inspector` 已补基础实现，`node:sqlite` 已提供宿主桥接 shim；剩余 WebAssembly、dgram/http2 及完整
worker/socket 语义按约定由系统 Node 兜底（详见 `docs/node-compat.md`）。


## 5. 实现结构

- `src/runtime/src/pi_ext/pi_ext_host.{hpp,cpp}`：`PiExtHost`（发现/信任门控/加载/注册表快照）、
  `Core`（host op 同步分发、UI 桥、工具/命令执行、Node fs/process/os/crypto/child_process ops）、
  `ExtTool`（`pi::agent::Tool` 适配）、事件异步投递、命令路由。
- `src/runtime/src/pi_ext/pi_ext_virtual_modules.{hpp,cpp}`：虚拟模块与 bootstrap JS
  （`globalThis.__pi_create_api` / `__pi_call_tool` / `__pi_call_command` /
  `__pi_dispatch_event`，`globalThis.piHost.call` 宿主桥）。
- 线程模型：每个 `PiExtHost` 在需要时创建 `JsLoop` 线程，持有独立 `JsRuntime` 与
  `JsModuleSystem`（cwd + `<agentDir>/cache/pi-ext-js`）；所有 JS 访问（加载/事件/工具/命令）
  都通过 `loop.callSync` 或 `loop.post` 在 loop 线程执行；构造时在 loop 线程内完成注册，
  之后在宿主线程生成工具/命令快照。析构时先在 loop 线程释放 `JsModuleSystem`，再停止 loop。
- RPC 接入：`rpc.cpp` 仅持有 `PiExtHost`；工具列表应用 exposure（deferred 进入 tool_search，
  codemode 由内置 `codemode` 工具按 namespace/搜索 API 调用，hidden 不进入模型工具列表；MCP 默认
  `codemode` 并自动激活 codemode 工具），命令列表/执行、事件广播、集成 UI 与
  `get_commands`/`extensionCount`、`performReload` 重建均走 QuickJS 宿主；
  `--no-extensions` 禁用扩展。M4 起旧可执行扩展宿主已归档移除。

## 6. 测试

- `tests/test_pi_ext_host.cpp`（ctest `pi_ext`）：真实 TS 扩展（typebox + node:fs/path）
  注册工具（参数 schema/required、execute/onUpdate/details）、命令
  （`ctx.ui.select/confirm/notify` 与 `pi.getCommands()`）、`session_start`/自定义事件、
  用户 `package.json` `pi.extensions` 扩展、project trust 跳过、extra path/reserved 冲突/
  排除规则、M3 Node 内建大覆盖与 pi-rust Node 夹具对比。
- `tests/rpc_test.py::test_pi_ext_quickjs`：RPC 端到端（`.pi/extensions` TS 扩展）：
  `session_start` 事件、`get_commands` 元数据（source/sourceInfo/path）、`/piextcmd` 命令
  + `extension_ui_request` select/notify 往返 + 命令返回 prompt 进入 agent 流程、
  Mock 模型调用扩展工具并校验工具结果、`fetch` GET/POST。
- `tests/rpc_test.py::test_pi_ext_advanced`（M4/M2-B）：`prepareArguments`、嵌套
  `ctx.executeTool`、`tool_call` block/input 修改、`tool_result` 内容修改、`input` transform、
  `before_provider_request`/`before_provider_headers`/`after_provider_response`、session 快照
  （sessionId/entries/model/thinking/flag/tools/settings/mcp）、`sendUserMessage`、
  `newSession`、`user_bash`、`resources_discover`（startup/reload）。
- `tests/rpc_test.py` 其余迁移用例（extension host/commands & UI/tool_search/trust/settings/
  packages/TUI/events/reload）均已改为 `.pi/extensions` 的 QuickJS 扩展或 TS 扩展入口。

## 7. 已知限制（M5 后）

- M2-B 当前限制：`provider` 注册/替换与 `virtualModel` 路由、扩展 MCP 实际连接、`session.tree`、
  `context`/`context_with_system`/`before_agent_start`/`agent_before_settle`、`session_before_*`、
  `turn_end` boundary、`message_end` 替换、`provider_stream_event`、`user_bash` result 替换、
  `ui_prompt_start/end`、`resources_discover` 消费、custom compact `firstKeptEntryId`/`tokensBefore`、
  `session_compact_failed`、摘要 retry 事件、tool_search 持久化、CLI flags、shortcuts TUI 分发、
  `setActiveTools` 真实联动、session tree label rename、`user_bash` custom `operations`
  （流式 `onData`、取消、fail-closed）、缺失 SDK helpers 与 `appendUsage` 已落地（详见 `GAPS.md`）；仍缺：
  MCP remove resource 清理与运行时 reserved 冲突已在 P0-7 补齐；本批已补 extension storage/packages API、
  `pi-durable` 文件/SQLite 持久化与任务原语（`storage/sqlite`、`storage/memory`、`storage/jsonl`、
  `node:sqlite` shim）、`createMcpExtension` 资源/管理器、codemode 独立 worker 执行与
  工具元数据/`tools.execute` 校验与 hooks；`pi-coding-agent` 宿主桥已补 `sdk.streamContinue`（onPayload/onResponse）、
  Codex WebSocket transport 与 identity UA。
- Keybindings 运行时：`src/runtime/src/keybindings.{hpp,cpp}` 提供平台默认、legacy 迁移、用户覆盖/禁用、
  冲突诊断与 resolved 映射；`keybindings.json` 经 RPC `get_ui_settings`/settings 摘要与 `/reload` 热更新，
  TUI 主输入与模态面板按 action 分发（支持 thinking 显隐、模型前进/后退、tools expand、session 操作等）。
  主题运行时子系统明确不做，插件/扩展尝试修改主题会直接抛错/崩溃。
- M2-C 剩余：自定义组件/渲染器为**行式**（80 列；mock theme 不含颜色/样式；`overlayOptions`
  仅记录，TUI 以面板模态展示，不是真悬浮叠加；`handle.getBounds()` 返回 undefined；
  `registerToolResultExpander` 未接入渲染；自定义编辑器以行式显示，不接管完整 TUI 键位/光标；
  pi-tui 提供常用组件 shim（含 TuiAltScreen/TuiMainScreen 等）但无完整主题/组件库；TUI 渲染缓存
  以文本/参数哈希为键，动态外部状态变化需触发重绘/事件才会刷新）。
- 扩展生态兼容：pi SDK shim 已覆盖 pi-ai/pi-coding-agent/pi-tui/pi-agent-core/pi-durable 常用导出；
  `@earendil-works/pi-agent-core` 的 `Agent` 循环/工具/hook/队列已具备运行语义，`AgentHarness`
  为兼容旧包（如 browser-loop 0.12）的轻量适配；`@earendil-works/pi-durable` 已提供文件持久化/
  Harness/transcript/signal 与任务调度运行语义，`storage/sqlite`/`storage/memory`/`storage/jsonl`、
  `storage/indexeddb`、`storage/store` 与 `node:sqlite` shim 已实现（支持完整 Storage 记录/文档接口、
  IndexedDB 对象仓库/索引与 Store owner 命名空间适配）；`pi-coding-agent` 的 `createAgentSession`/`AgentSession`/
  `ModelRuntime`/`SessionManager` 已可运行并通过宿主 `sdk.streamStart/poll/abort` 走真实模型后端
  （增量流式事件与请求级 abort；`sdk.streamSimple` 作为兼容回退），`AgentSession.compact` 基于
  compaction 工具写回 session，`bindExtensions` 应用 `extensionFactories`；技能加载/compaction/
  trust 持久化/`tool_search` 扩展可用；`codemode` 扩展工具可执行并注入工具/模型/搜索 API；
  `DefaultPackageManager.resolve` 支持解析与 `onMissing`；`createMcpExtension` 提供资源 3 工具与
  `/mcp` 状态/重连/启停/exposure/配置回写管理；`AgentSession` reload/extension bindings 已补齐（`session_shutdown`/`session_start`、settings/resource reload 与事件处理重挂载）；宿主内建工具 cwd 已支持按会话/上下文传递；`pi-durable` `env`/`env/node`、`images/fit`、`storage/sqlite/cloudflare`、`testing` 适配与 `pi-schema`/`pi-telemetry`/`pi-mcp` 扩展导出、`CombinedAutocompleteProvider` 已补齐；图像缩放不再是恒等/抛错：`@earendil-works/pi-images` 与 `pi-durable/images*`（含 `images/fit`、`*PhotonImages`、`*PiImages` 处理器与 `openImageJob`）经宿主 `images.fit` 调用 `src/ai/src/image.cpp`（解码、EXIF 方向、按框缩放、PNG/JPEG 编码），无编码器构建时返回明确的 omitted/undefined；SDK 子路径模块与 `@mariozechner` 别名及 `isModelType`/pi-ai utils/durable 全子路径/pi-codemode/pi-mcp 值导出已补齐；阶段1 又补 pi-codemode 全导出、`MemoryStorage`/`UsageDoc`/`addUsage`/`recordUsage`/`createSession`、pi-ai `EventStream`/`InMemory*Store`/`ModelsError`/`providers/*`/`compat`/utils、pi-images wasm 与 `InteractiveMode`/`physicalDependency`；type-only 导出仍由 ts-strip 剥离；pi-agent provider
  选项已转发到 streamFn 且 `onProviderStreamEvent` 在宿主流事件读取时回调，`onPayload` 改写真实
  HTTP 请求体与 `onResponse` 真实 HTTP 状态/头经 `sdk.streamContinue` 双向等待桥接透传到 C++ 适配器，
  `samplingParams`/`cacheRetention`/`metadata`/`timeoutMs` 已被宿主消费；`openai-codex-responses` 的
  WebSocket `transport`（`sse`/`websocket`/`websocket-cached`/`auto`）已由 libcurl WebSocket 客户端实现，
  含连接缓存/续写、连接限额与 `previous_response_not_found` 重试、流开始前 SSE 回退与 session 回退缓存；
  `identity` 已按 pi-ai 规则改写 User-Agent 与 attribution 头（含 OpenRouter/NVIDIA/OpenCode 与
  first-party client token）；`simple-options` 的 clamp/buildBaseOptions 为真实实现；
  `resizeImage`/`convertToPng` 已接入
  宿主 media 后端；`discoverAndLoadExtensions` 通过动态
  `import()` 加载文件（无 jiti 缓存/完整包管理器解析），`ExtensionRunner` 的 boundary/MCP/UI 细节
  与 `AgentSessionRuntime` 的 projectTrust/session services 仍有轻量近似；Node 模块缺口见
  `docs/node-compat.md`。
- M3-B 剩余（仅影响 QuickJS 后端）：`cluster`/`dgram`/`http2`/`repl`/`wasi`/`WebAssembly`、
  `dns.resolve*` 与完整 worker/socket 语义（导入/调用抛 `ERR_PI_UNSUPPORTED` 或受限；
  `tls.connect` + ALPN、常用 `crypto` 生成/派生/scrypt/`diffieHellman(serialized)`、非 IPC `fork`、
   worker `MessagePort` 转移/`MessageChannel`、`moveMessagePortToContext` 基础兼容已补，
  `pi-durable` `NodeExecutionEnv.watch()` 采用轮询实现；详见 `node-compat.md`，默认由系统 Node 兜底）。
- Node 后端：默认 `auto` 为 QuickJS 优先、加载失败回退系统 Node；要求系统 Node 22+，Windows
  构建暂不支持创建 Node 子进程（回退失败时保留 QuickJS 结果）；Node 后端的嵌套扩展工具
  `ctx.executeTool` 通过异步宿主桥（`hostCallAsync`/`hostResultAsync`）支持，不再因同步桥阻塞而报错；Node 子进程 stderr 警告（如
  MODULE_TYPELESS_PACKAGE_JSON）可能出现在 stderr；声明 `pi.runtime=="node"` 或 `.node` addon
  的扩展在 `auto` 下直接走系统 Node。
- 通用：QuickJS 已有 bytecode 缓存（`<agentDir>/cache/pi-ext-js/bytecode/*.qjs`，非独立预编译
  CLI）；无 import attributes/import maps；QuickJS CJS 被 ESM 导入仅 default export；无 sandbox
  （扩展以用户权限运行，信任门控只控制加载）；官方 pi examples 70/70 在 QuickJS 与 Node 后端加载通过
  （`scripts/smoke_pi_examples.py`）；真实 npm 累计抽样 30 包 QuickJS 27 loaded（详见本节
  “真实 npm 扩展抽样”）。
- TUI 深度功能（真悬浮 overlay/坐标焦点、完整 pi-tui 主题与组件库、富自定义编辑器完整交互）
  **明确不做**（用户 2026-12-25 确认）；仅提供 `@earendil-works/pi-tui` /
  `@earendil-works/pi-coding-agent` 常用导出兼容 shim（Text/Box/Container/SelectList/
  SettingsList/Input/Editor/Markdown/Spacer/Loader/CancellableLoader/HStack/VStack/ScrollView/
  Key/parseKey/matchesKey/visibleWidth/truncateToWidth/wrapTextWithAnsi/fuzzyFilter/
  capabilities/KeybindingsManager/BorderedLoader/DynamicBorder/parseFrontmatter/
  create*Tool* 等最小实现），避免扩展因 import 缺符号在加载阶段失败。
