# pi-cpp 自有插件 API（v0.2）

> 状态（2027-01-02）：系统 Node 扩展后端、旧 pi 扩展 API/虚拟模块/Node 内置 shim 与
> `packages` 的 npm 源均已移除；pi-cpp 只提供内嵌 QuickJS 上的自有插件 API（模块名 `pi-cpp`）
> 与显式宿主能力。旧 pi 默认导出函数插件不会加载（会输出迁移诊断并跳过）。
>
> v0.2 在 v0.1 基础上补齐 `ctx.fs` 常用操作、`ctx.http` 二进制/流式/取消、`ctx.exec` 进度/取消、
> `ctx.models` 与 `ctx.executeTool`，以及运行时插件诊断（RPC `get_plugins`、`pi-cpp doctor`）。

## 1. 插件发现与加载

- 项目插件：`<cwd>/.pi-cpp/plugins/`（仅在项目受信任时加载；`trust` 敏感资源）。
- 用户插件：`<agentDir>/plugins/`（默认 `~/.config/pi-cpp/plugins/`）。
- 显式加载：`--plugin <path|builtin:name>`（可重复；`builtin:<name>` 可显式启用内置能力）；`--no-plugins` 关闭插件发现（显式 `--plugin` 仍生效）。
- 包内插件：`package.json` 的 `pi-cpp` 清单声明（`plugins` / `skills` / `prompts` 数组），
  或未声明时的 `plugins/` 目录 / `index.{ts,js,mts,cts,mjs,cjs}` 入口约定；
  旧 `package.json` 的 `"pi": {...}` 清单会被拒绝并输出迁移诊断：
  `package.json "pi" manifest is no longer supported; use "pi-cpp" with plugins/skills/prompts`。
- 入口文件：`*.ts` / `*.js` / `*.mts` / `*.cts` / `*.mjs` / `*.cjs`；目录入口支持
  `index.{ts,js,...}` 或 `package.json` 的 `pi-cpp.plugins`。目录入口的插件名取目录名。
- 运行时：内嵌 QuickJS（唯一运行时）；TS 类型剥离与磁盘/字节码缓存位于
  `<agentDir>/cache/plugins/`（内容寻址：缓存键包含源码内容 hash 与格式版本，源码变更即失效）；
  单个插件入口受执行看门狗限制（默认 30000 ms，`PI_CPP_PLUGIN_TIMEOUT_MS` 可覆盖，`0` 关闭）。
- 插件必须默认导出 `definePlugin(...)`；加载失败或使用旧 API 时输出诊断并跳过该插件，
  不影响其他插件与宿主。插件加载诊断（来源/耗时/失败原因/跳过原因）可通过 RPC `get_plugins`
  与 `PI_CPP_PLUGIN_PROFILE=1` 查看，并可通过 `pi-cpp doctor` 做静态清单检查。

## 2. 最小示例

```ts
import { definePlugin, schema, createAbortController } from "pi-cpp";

export default definePlugin({
  name: "hello",
  setup(api) {
    api.on("session.start", (event, ctx) => {
      ctx.log("session started: " + String(event && event.reason || ""));
    });

    api.registerTool({
      name: "hello",
      description: "Read a file and run a command",
      // 工具参数使用标准 JSON Schema；可用 pi-cpp 导出的 schema 轻量构造器
      parameters: schema.object({ path: schema.string({ description: "file path" }) }, ["path"]),
      async execute(input, ctx) {
        const text = ctx.fs.readText(input.path);
        const out = await ctx.exec("printf done", {
          onStdout: (chunk) => ctx.log(chunk),
        });
        ctx.update({ text: "working..." }); // 部分结果更新
        return {
          text: text + ":" + out.stdout,
          details: { path: input.path, bytes: ctx.fs.stat(input.path)?.size ?? 0 },
        };
      },
    });

    api.registerCommand("hello", {
      description: "Say hello",
      handler: async (args, ctx) => {
        const controller = createAbortController();
        const req = ctx.http.fetch("https://example.com/stream", {
          stream: true,
          signal: controller.signal,
        });
        ctx.ui.notify("hello " + args.trim(), "info");
        return "prompt: continue with " + args.trim();
      },
    });
  },
});
```

## 3. 注册 API（`setup(api)`）

- `api.plugin`：`{ name, path, cwd }` 只读信息；`api.cwd` 当前工作目录。
- `api.registerTool(def)`：注册工具。
  - 字段：`name`（必填）、`label?`、`description?`、`parameters?`（JSON Schema，默认空 object）、
    `exposure?`（`direct` | `deferred` | `codemode` | `hidden`，默认 `direct`；`deferred` 进入
    `tool_search`，`hidden` 不暴露给模型，`codemode` 供 codemode 脚本按 namespace/搜索调用）、
    `namespace?`、`defaultActive?`、`outputSchema?`、`promptSnippet?`、`promptGuidelines?`、
    `reachesTools?`、`execute(input, ctx)`（必填，可 async）。
  - 返回值：字符串或 `{ text?, content?, details?, structuredContent?, isError?, terminate?, usage? }`；
    `content` 为内容块数组（`{type:"text", text}` / `{type:"image", ...}`）。
  - `ctx.update(partial)` 发送部分结果（同样接受字符串或上述对象）。
  - 重名工具/命令保留先注册者，并输出 `duplicate plugin tool/command` 日志跳过后续注册。
- `schema`（从 `pi-cpp` 导入的轻量 JSON Schema 构造器，替代外部 TypeBox 依赖）：
  `schema.object(properties, required?)`、`schema.string/number/integer/boolean(options?)`、
  `schema.array(items?, options?)`、`schema.enum(values, options?)`、`schema.any(options?)`。
- `createAbortController()`（从 `pi-cpp` 导入）：返回 `{ signal, abort(reason?) }`，`signal` 支持
  `aborted`、`reason`、`addEventListener("abort", fn)`、`removeEventListener("abort", fn)`；
  传给 `ctx.exec` / `ctx.http.fetch` 的 `options.signal` 可在进行中取消操作。
- `api.registerCommand(name, { description?, argumentHint?, handler(args, ctx) })`：
  `handler` 可返回字符串（作为新的 user prompt 继续运行）或命令结果对象（沿用宿主命令协议）。
- `api.registerShortcut(shortcut, { description?, handler(ctx) })`。
- `api.registerFlag(name, { description?, type?, default? })`。
- `api.registerMcpServer(name, config)` / `api.unregisterMcpServer(name)`：注册/注销插件 MCP server
  配置（与宿主 MCP 管理器集成；注销后清理其资源工具）。
- `api.on(event, handler)`：订阅事件，返回取消订阅函数；`handler(payload, ctx)`。
- `api.getActiveTools()` / `api.setActiveTools(names)` / `api.getAllTools()`。
- `api.getFlag(name)` / `api.getFlags()`；`api.getSettings()`、`api.getModel()`、`api.getMcpServers()`。
- `api.registerProvider(name, config)` / `api.unregisterProvider(name)`：向模型注册表注册自定义 provider
  （config 字段与 `models.json` provider 一致：`baseUrl`/`api`/`apiKey`/`headers`/`models` 等）。
- `api.sendMessage(message, options?)` / `api.sendUserMessage(text, options?)`：向当前 Agent 会话注入消息
  （忙碌时按宿主队列语义排队）。
- `api.log(message)`：写入宿主 stderr（带 `pi-cpp: plugin:` 前缀）。

### 事件名

自有事件名映射到当前宿主钩子；未列出的名称按原样透传（可用于自定义事件，如
`session_before_compact`、`session_before_tree`、`session_compact_failed`、
`ui_prompt_start`/`ui_prompt_end`）：

| 自有事件 | 宿主钩子/事件 |
| --- | --- |
| `session.start` / `session.end` | `session_start` / `session_shutdown` |
| `tool.before` / `tool.after` | `tool_call` / `tool_result` |
| `message.end` / `turn.end` | `message_end` / `turn_end` |
| `agent.start` / `agent.end` / `agent.settled` / `agent.before_settle` | `agent_start` / `agent_end` / `agent_settled` / `agent_before_settle` |
| `agent.before_start` | `before_agent_start`（可返回 `{systemPrompt?}`） |
| `context` / `context.with_system` | `context` / `context_with_system`（可返回 `{messages?}`） |
| `provider.before_request` | `before_provider_request`（返回新的 `payload` 或 `undefined`，可改 systemPrompt/maxTokens/temperature/tools 等） |
| `provider.before_headers` | `before_provider_headers`（原地修改 `event.headers`，返回 `{headers}` 亦可） |
| `provider.after_response` / `provider.stream_event` | 通知事件 |
| `resources.discover` / `user.bash` / `input` | 同名宿主事件 |

钩子返回语义（与宿主一致，均已为自有事件名文档化）：
- `tool.before`：可原地修改 `event.input`，或返回 `{ block?, reason?, terminate? }` 阻止/终止调用。
- `tool.after`：返回 `{ content?, details?, structuredContent?, isError?, usage? }` 改写工具结果。
- `message.end`：返回 `{ message }` 替换同 role 消息。
- `input`：返回 `{ action: "handled" }` 或 `{ action: "transform", text?, images? }`。
- `resources.discover`：返回 `{ skillPaths?, promptPaths? }` 追加资源路径（`themePaths` 不支持）。
- `turn.end` / `agent.before_settle`：返回 `{ entries?, continue? }` 注入会话条目或继续一轮。
- `user.bash`：返回 `undefined` 本地执行，或 `{ operations }` / `{ result }` 接管（fail-closed 校验）。

## 4. 宿主能力（`ctx`）

每个回调收到的 `ctx` 提供显式 pi-cpp 宿主能力（不提供 Node 内置模块，也不提供 pi SDK 模块）：

| 能力 | 方法 | 调用方式 |
| --- | --- | --- |
| 基本信息 | `ctx.cwd`、`ctx.plugin`（插件名）、`ctx.signal`、`ctx.toolCallId`（工具回调）、`ctx.update(partial)`（工具回调） | 属性/同步 |
| `ctx.fs` | `readText(path)`、`writeText(path, text, {append?})`（自动创建父目录）、`readBytes(path)` → `Uint8Array`、`writeBytes(path, bytes, {append?})`、`exists(path)`、`readdir(path)`、`stat(path)` → `{size, mtimeMs, isFile, isDirectory, isSymlink}` 或 `null`、`mkdir(path, {recursive?})`、`remove(path, {recursive?})` → 是否删除、`rename(from, to)`；相对路径相对项目 cwd | 同步（快速本地 I/O） |
| `ctx.env` | `get(name)`（不存在返回 `undefined`） | 同步 |
| `ctx.exec` | `exec(command, options?)`（shell 命令）或 `exec(argv[], options?)`；`options`: `{cwd?, timeoutMs?, env?, input?, signal?, onStdout?(chunk), onStderr?(chunk)}`，默认超时 30000 ms；返回 `{code, stdout, stderr}` | **异步**（返回 Promise） |
| `ctx.http` | `fetch(url, {method?, headers?, body?, timeoutMs?, signal?, stream?})`：返回 `{ok, status, headers, body, text(), bytes(), json()}`；`body` 为异步流（`for await (const chunk of res.body)` 或 `res.body.getReader().read()`，chunk 为 `Uint8Array`）；`stream: true` 时首部到达即 resolve，后续分块推送；默认缓冲式（单块流）；默认超时 30000 ms | **异步**（返回 Promise） |
| `ctx.models` | `list(type?, provider?)`、`get(type, provider, id)`、`generateImages(model, request, options?)`、`classify(model, context, options?)`（按模型类型访问图像/分类模型，见 `docs/media-tools.md`） | 同步/异步（`generateImages`/`classify` 返回 Promise） |
| `ctx.executeTool` | `executeTool(name, args?)`：在工具回调内嵌套调用其它工具（`toolCallId` 自动作为父调用，结果记录 `nestedCalls`） | 返回 Promise |
| `ctx.ui` | `notify(message, type?)`、`confirm(title, message?, opts?)`、`select(title, options, opts?)`、`input(title, placeholder?, opts?)`、`editor(title, prefill?)`、`setStatus(key, text?)`、`setWidget(key, lines?, opts?)`、`setTitle(title)`、`setWorkingMessage(message?)`、`setWorkingVisible(visible)`、`setEditorText(text)`、`getEditorText()` | 受宿主 TUI/RPC UI 协议驱动 |
| `ctx.session` | `appendEntry(type, data)`、`appendUsage(record)`、`getEntries()`（读取最新宿主快照）、`getSessionId()`、`setName(name)`、`setLabel(entryId, label)` | 同步/宿主桥 |
| 日志 | `ctx.log(message)` / `api.log(message)` | 同步 |

### 错误与取消语义

- `ctx.fs` 错误带 Node 风格前缀：`ENOENT: ...`、`EEXIST: file already exists, mkdir '...'`、
  `ENOTEMPTY: directory not empty, rmdir '...'`、`EIO: ...`；`stat()`/`exists()` 对缺失路径分别返回
  `null`/`false`（不抛错）；`remove()` 对缺失路径返回 `false`。
- `ctx.exec` / `ctx.http.fetch` 传入已中止的 `signal` 会立即以 `AbortError` 拒绝；进行中中止由宿主
  取消当前操作（`plugin.cancel`，终止子进程 / 中止 curl 传输），Promise 以 `AbortError` 拒绝
  （`error.name === "AbortError"`，`error.message` 取 `signal.reason`）。
- `ctx.exec` 超时返回 `code: 124`；外部 `kill` 等信号退出返回 `128 + signal`。
- `ctx.http.fetch` 传输错误（无响应状态）抛出 `HTTP request failed: <error>`；非 2xx 状态仍返回响应
  对象（`ok: false`，可读取 `body`/`text()`/`bytes()`/`json()`）；流式响应在读取过程中出错（含被取消）
  时，后续 `body` 读取以 `Error`/`AbortError` 拒绝。

### 宿主调用协议（同步 vs 异步）

插件运行在独立的 `JsLoop` 线程；TS 类型剥离、执行看门狗与字节码缓存均在该线程完成。
宿主桥暴露两个入口（内部全局 `pluginHost`）：

- `pluginHost.call(kind, op, params)`：同步宿主调用，直接进入 C++ `PluginHost::Core` 处理并返回
  JSON 结果/异常；用于快速、非阻塞操作（`plugin.sync`：`plugin.fs.*`、`plugin.env.get`、
  `plugin.host.info`、`plugin.session.info`、`plugin.log`、`plugin.cancel` 以及插件 API 内部的
  注册/UI/会话桥操作）。调用期间占用 JS 线程。
- `pluginHost.callAsync(kind, op, params)`：异步宿主调用，返回 Promise。当前只开放
  `plugin.exec` 与 `plugin.http.request`：C++ 在工作线程中执行阻塞 I/O，完成后通过
  `JsLoop::PromiseResolver` 在 loop 线程 resolve（结果 JSON）或 reject（`Error`）。
  因此 `await ctx.exec(...)` / `await ctx.http.fetch(...)` 不会阻塞插件线程上的其他回调、
  Promise 续体或 `setTimeout` 定时器；未开放给 `callAsync` 的 op 会 reject。
- 插件 API 侧为每个异步调用生成 `opId`（随参数 `_opId` 传递）并注册事件处理器；宿主通过
  `__pi_cpp_plugin_event(opId, kind, payload)` 把进度事件投递回 loop 线程：
  - `exec.stdout` / `exec.stderr`：base64 编码的输出分块（对应 `onStdout` / `onStderr`）；
  - `http.chunk`：base64 编码的响应体分块；`http.done`：`{status, error, aborted}` 终止事件
    （流式处理器保留到该事件后释放）。
- 取消：`signal` 触发时插件向宿主发送 `plugin.cancel {opId}`，宿主置位对应异步操作状态：
  `plugin.exec` 在轮询循环中终止子进程，`plugin.http.request` 通过 `HttpOptions::isCancelled`
  中止传输并返回 `{aborted: true}`。

时序与超时约定：
- 插件入口（加载/工厂、工具、命令、钩子/事件、UI 渲染回调）默认执行预算 30000 ms，
  `PI_CPP_PLUGIN_TIMEOUT_MS` 可覆盖（`0` 关闭，上限 3600000）；同步死循环由 QuickJS 中断处理中止，
  报 `JavaScript execution timed out after N ms (possible infinite loop)`。
- 在 `await` 一个尚未完成的 Promise 期间，看门狗预算**暂停计时**；Promise settle 后继续消耗剩余预算
  （即外部 I/O/等待时长不计入 CPU 执行预算）。等待 Promise 本身仍受 300000 ms 的宿主等待上限保护。
- `plugin.exec` 的 `timeoutMs`（默认 30000）与 `plugin.http.request` 的 `timeoutMs`（默认 30000）
  由宿主操作自身执行；失败/超时以 Promise rejection 或结果中的错误字段返回给插件。
- 工作线程任务在插件宿主销毁时不会阻塞关闭：loop 停止后 Promise 结算被忽略，线程自然结束；
  进行中的流式请求在宿主销毁后不再投递事件。

### 运行时诊断与治理

- `PI_CPP_PLUGIN_PROFILE=1`：启动时向 stderr 输出插件加载阶段耗时（发现/初始化/bootstrap/导入/apply/
  快照/TS 转译/字节码缓存命中与最慢插件）。
- 每个插件条目在加载时记录诊断信息：`{name, path, scope, project, status, loadMs, error?}`，
  `status` 为 `loaded` / `failed` / `skipped`；同时记录模块缓存统计
  `{transpileFiles, transpileCacheHits, bytecodeHits, bytecodeWrites}`。
- RPC 命令 `get_plugins` 返回上述运行时诊断（pi-cpp 扩展命令，不属于上游 RPC 协议）：
  `{"id": "...", "type": "get_plugins"}` →
  `{"success": true, "data": {"loaded": N, "plugins": [...], "cache": {...}}}`。
- `pi-cpp doctor` 增加 `plugins` 检查：静态发现 `.pi-cpp/plugins`、`<agentDir>/plugins`、enabled
  包与配置路径中的插件入口，报告数量、来源/作用域/入口数与清单诊断（不执行插件代码）；
  项目未受信任时给出 warning。
- 缓存：TS 转译缓存与 QuickJS 字节码缓存均按源码内容 hash + 格式版本寻址，源码修改后自然失效。
- 健壮性：插件 `setup` 抛错/超时只使该插件加载失败，其他插件继续加载；重复工具/命令注册保留首个；
  `/reload` 重新发现并加载（含信任状态变化后的项目插件边界）。

## 5. 源码与资源布局

- `src/runtime/src/plugins/plugin_host.{hpp,cpp}`：插件发现、加载、宿主桥（`pluginHost.call` /
  `callAsync`）、工具/命令/事件/UI 调度、`plugin.*` 宿主操作与插件加载诊断。
- `src/runtime/src/plugins/plugin_virtual_modules.{hpp,cpp}`：虚拟模块注册（仅 `pi-cpp`）与宿主 bootstrap 导出。
- `src/runtime/src/plugins/plugin_codemode_worker.*`、`plugin_sqlite.*`：codemode worker 与 SQLite 桥。
- `resources/plugins/host_bootstrap.js`：QuickJS 宿主 bootstrap（内部 `__pi_cpp_*` 分发与调用辅助）。
- `resources/plugins/modules/PiCpp.js`：`pi-cpp` 插件 API 实现（由
  `cmake/generate_plugin_js_header.cmake` 嵌入为 `plugin_js_sources.hpp` 的 `kPiCpp`/`kBootstrap`）。
- 环境变量：`PI_CPP_PLUGIN_TIMEOUT_MS`、`PI_CPP_PLUGIN_PROFILE`；缓存：`<agentDir>/cache/plugins/`。
- 安全与边界：插件以用户权限运行；项目插件受项目 trust 门控；宿主能力为显式白名单，
  不暴露任意 Node API、`process`、动态原生模块；当前不支持交互式子进程句柄（stdin 仅在 `exec`
  开始时一次性写入）、worker 线程、自定义渲染组件/编辑器协议（后续按真实需求扩展）。

## 6. 测试

- `tests/test_plugins.cpp`（ctest `plugins`）：`.pi-cpp/plugins` 加载与 TS/JS 入口、`schema` 工具参数、
  工具/命令注册与执行、`ctx.fs`（含 v0.2 `stat/mkdir/remove/rename/readBytes/writeBytes`）、
  `ctx.env`、`ctx.exec`（含输出进度与 `AbortController` 取消）、`ctx.http`、快捷键、`session.start`、
  项目 trust 门控、看门狗（死循环工具/工厂）、异步宿主调用（`await ctx.exec` 期间定时器仍触发；
  看门狗在 await 期间暂停）、`setup` 抛错隔离、重复工具/命令跳过、源码修改后缓存失效、
  插件诊断/缓存统计、旧默认函数插件/已移除模块拒绝。
- `tests/rpc_test.py::test_own_plugin_api`：RPC 端到端命令触发 `ctx.http.fetch`（本地 mock HTTP）、
  `ctx.fs`、`ctx.exec`、`ctx.ui.notify` 与 `session.start` 事件。
- `tests/rpc_test.py::test_plugin_api_v2`：`ctx.http` `bytes()`/`text()`/流式 `body` 迭代/取消
  （`/pi-stream` mock 端点）、`ctx.exec` 输出进度与中止、`ctx.fs` v0.2 操作。
- `tests/rpc_test.py::test_plugin_session_persistence`：`ctx.session` 的 `appendEntry`/`appendUsage`/
  `setName`/`setLabel` 落盘与 `switch_session` 恢复。
- `tests/rpc_test.py::test_plugin_diagnostics`：`get_plugins` 的 loaded/failed/skipped 诊断、缓存统计
  复用与 `doctor` 的 `plugins` 检查。
- `tests/rpc_test.py::test_plugin_flags_shortcuts_active_tools`：flags、shortcuts、active tools、
  `appendUsage`/标签与 tree 标签。
- `tests/rpc_test.py::test_plugin_hook_semantics`：message/turn/user_bash/resources/compact/provider/UI
  各类钩子语义与返回协议。
- `tests/rpc_conformance.py` / `tests/fixtures/rpc/plugins/*`：RPC UI 协议插件夹具（自有 API）。
