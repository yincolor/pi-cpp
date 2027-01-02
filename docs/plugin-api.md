# 插件 API 参考（`pi-cpp` v0.2）

本页是插件公共契约的逐项清单：每个导出的用途、参数、返回值、权限/限制与源码位置。
插件编写流程、目录约定与生命周期见 [`plugins.md`](plugins.md)；面向分发的全接口总清单见
[`api-reference.md`](api-reference.md)；架构与线程模型见 [`architecture.md`](architecture.md)。

**契约范围**：只有从 `pi-cpp` 模块导入的符号、`setup(api)` 的 `api` 对象，以及回调收到的 `ctx`
属于公共 API。`globalThis` 上的内部辅助（`pluginHost`、`__pi_cpp_*`、bootstrap 注入的
`Buffer`/`process`/`fetch` 等）属于宿主实现细节，不保证兼容，插件不应依赖。

源码缩写：

| 缩写 | 文件 |
| --- | --- |
| `PiCpp.js` | `resources/plugins/modules/PiCpp.js`（通过 `pi-cpp` 虚拟模块加载） |
| `bootstrap.js` | `resources/plugins/host_bootstrap.js`（内部宿主 bootstrap） |
| `plugin_host.cpp` | `src/runtime/src/plugins/plugin_host.cpp` |
| `plugin_host.hpp` | `src/runtime/src/plugins/plugin_host.hpp` |
| `plugin_virtual_modules.cpp` | `src/runtime/src/plugins/plugin_virtual_modules.cpp` |
| `rpc.cpp` | `src/runtime/src/rpc.cpp` |
| `config.cpp` | `src/runtime/src/config.cpp` |
| `packages_cli.cpp` | `src/runtime/src/packages_cli.cpp` |

## 1. 模块导出

`pi-cpp` 只导出以下三个符号（`PiCpp.js:861`）：

### `definePlugin(definition)`

- **用途**：声明插件入口；入口模块必须默认导出其返回值。
- **参数**：`definition` 对象：
  - `name?: string`：插件展示名（默认取入口名：文件去扩展名或 `index.*` 的父目录名）。
  - `setup(api): void | Promise<void>`（必填）：注册/初始化逻辑；返回 Promise 时宿主等待完成。
- **返回**：内部标记对象 `{__piCppPlugin: true, name, setup}`，宿主据此识别。
- **限制/错误**：`definition` 非对象或 `setup` 非函数时抛出 `TypeError`；加载失败记为
  `status: "failed"`；模块没有 `definePlugin` 默认导出或默认导出为函数（旧 pi 风格）记为
  `status: "skipped"`，并输出诊断。
- **源码**：`PiCpp.js:861`；宿主校验与激活 `plugin_host.cpp`、`PiCpp.js`。

### `schema`

轻量 JSON Schema 构造器，仅生成普通对象，不执行校验（校验由宿主工具参数管线完成）。
`PiCpp.js`。

| 方法 | 签名 | 返回 |
| --- | --- | --- |
| `schema.object` | `object(properties, required?)` | `{type:"object", properties, required?}`；`required` 仅非空数组时输出 |
| `schema.string` | `string(options?)` | `{type:"string", ...options}` |
| `schema.number` | `number(options?)` | `{type:"number", ...options}` |
| `schema.integer` | `integer(options?)` | `{type:"integer", ...options}` |
| `schema.boolean` | `boolean(options?)` | `{type:"boolean", ...options}` |
| `schema.array` | `array(items?, options?)` | `{type:"array", items, ...options}` |
| `schema.enum` | `enum(values, options?)` | `{type:"string", enum: values.map(String), ...options}` |
| `schema.any` | `any(options?)` | `{...options}` |

限制：`enum` 仅生成字符串枚举；`required` 会逐项 `String()`；没有 `oneOf`/`$ref` 等高级构造，
可直接手写标准 JSON Schema 对象代替。

### `createAbortController()`

- **用途**：创建用于取消 `ctx.exec` / `ctx.http.fetch` 的控制器。
- **参数**：无。
- **返回**：`{ signal, abort(reason?) }`。`signal` 含 `aborted: boolean`、`reason: any`、
  `addEventListener("abort", fn)`、`removeEventListener("abort", fn)`；`abort()` 只生效一次，
  同步调用监听器（异常被吞掉）。
- **限制**：不是完整 DOM `AbortSignal`（无 `throwIfAborted`、无 `{once:true}` 选项、不传播到子
  controller）。
- **源码**：`PiCpp.js:10`；取消处理 `PiCpp.js:183`、`plugin_host.cpp:1446`。

## 2. `api`（`setup(api)` 参数）

`api` 由 `createOwnApi()` 构造（`PiCpp.js:731`），在插件生命周期内有效。

### 2.1 只读属性

| 属性 | 类型 | 说明 | 源码 |
| --- | --- | --- | --- |
| `api.plugin` | `Readonly<{name, path, cwd}>` | 当前插件名、入口绝对路径、工作目录；冻结对象 | `PiCpp.js:731` |
| `api.cwd` | `string` | 工作目录（同 `api.plugin.cwd`） | `PiCpp.js:731` |

### 2.2 注册类方法

#### `api.registerTool(def)`

- **用途**：向 Agent 注册工具，工具进入模型工具集或 deferred/codemode 目录。
- **参数**：`def` 对象：

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `name` | `string` | 是 | 工具名；不能与保留名冲突（见限制） |
| `label` | `string` | 否 | 展示名，默认 `name` |
| `description` | `string` | 否 | 给模型的描述，默认 `""` |
| `parameters` | JSON Schema 对象 | 否 | 默认 `{type:"object", properties:{}}` |
| `exposure` | `"direct" \| "deferred" \| "codemode" \| "hidden"` | 否 | 默认 `direct`；`deferred` 由 `tool_search` 加载；`codemode` 进入 codemode 工具目录（存在时自动激活 codemode 工具，同样可被 `tool_search` 加载）；`hidden` 不进入模型工具集与目录 |
| `namespace` | `string` | 否 | codemode/工具目录命名空间元数据 |
| `defaultActive` | `boolean` | 否 | 工具元数据（写入宿主工具目录/快照） |
| `outputSchema` | JSON Schema 对象 | 否 | 输出 schema 元数据 |
| `promptSnippet` | `string` | 否 | 工具提示片段（写入快照/系统提示组装） |
| `promptGuidelines` | `string[]` | 否 | 提示指南数组 |
| `reachesTools` | JSON 值 | 否 | 嵌套工具可达性元数据 |
| `execute` | `(input, ctx) => any \| Promise<any>` | 是 | 工具实现，见 §2.5 |

- **返回**：`undefined`。
- **限制/错误**：
  - 缺少 `name`/`execute` 或类型错误在 `setup` 中同步抛出 `TypeError`，会导致该插件加载失败。
  - 与内置保留名（`read`、`write`、`edit`、`bash`、`grep`、`find`、`ls`、`generate_images`、
    `classify`、`codemode`）冲突时跳过并输出 `tool '<name>' conflicts with a built-in tool; skipped`。
  - 与已注册插件工具重名时保留先注册者，输出 `duplicate plugin tool '<name>'; skipped`（同一插件
    重复注册也只保留第一个）。
  - `parameters` 在每次模型调用前由宿主按 JSON Schema 校验/过滤；违规参数返回工具错误。
  - 暴露方式受全局工具过滤（`--tools`/`--no-tools`/`--no-builtin-tools`）约束；`hidden` 工具永不进入
    Agent 工具集。
- **源码**：`PiCpp.js:738`；注册处理 `plugin_host.cpp`；暴露分类
  `rpc.cpp:1712-1745`；工具执行与结果转换 `plugin_host.cpp:647`（`ExtTool`）/`2075`（`executeTool`）、`bootstrap.js` 的
  `callTool`。

#### `api.registerCommand(name, options)`

- **用途**：注册斜杠命令 `/<name>`（也可经 RPC `prompt` 输入 `/name args` 触发）。
- **参数**：
  - `name: string`（必填）；
  - `options: { description?: string, argumentHint?: string, handler(args: string, ctx) => any | Promise<any> }`，
    `handler` 必填。
- **返回**：`undefined`。
- **限制/错误**：
  - `handler` 返回值：
    - 字符串 → 作为新的用户 prompt 继续运行（宿主记录 prompt history 并以 prompt 方式注入）；
    - 对象 `{prompt: string}` 或 `{action: "prompt", text: string}` → 同上；
    - 对象 `{error: string}` → RPC 返回错误；
    - 其它对象/`undefined` → 仅标记命令已处理（`disposition: "handled"`），不触发模型请求。
  - 与已有插件命令或内建斜杠命令同名时保留先注册者/内建命令，输出
    `duplicate plugin command '<name>'; skipped`。
  - `name` 或 `handler` 非法在 `setup` 中抛出 `TypeError`。
  - 命令执行在 worker 线程进行，期间 RPC 命令循环保持可用（以支持命令内的 UI 交互）；同一时间
    命令串行。
- **源码**：`PiCpp.js:763`；注册 `plugin_host.cpp`；执行与返回值处理
  `plugin_host.cpp`、`rpc.cpp:7515-7570`。

#### `api.registerShortcut(shortcut, options)`

- **用途**：注册键盘快捷键回调（TUI/客户端通过 RPC `invoke_shortcut` 触发）。
- **参数**：
  - `shortcut: string`（必填），例如 `"ctrl+x"`、`"ctrl+alt+h"`；匹配时按小写比较。
  - `options: { description?: string, handler?: (ctx) => any }`；`handler` 可省略（仅登记）但触发时
    会报错 `Shortcut has no handler`。
- **返回**：`undefined`。
- **限制/错误**：`shortcut` 为空抛出 `TypeError`；未做重名去重（后注册者在匹配遍历中优先或按
  宿主查找顺序）；`handler` 返回值不驱动 prompt，只作为 RPC `invoke_shortcut` 的 `data` 返回。
- **源码**：`PiCpp.js:777`；注册 `plugin_host.cpp`；调用
  `plugin_host.cpp` 区域、`rpc.cpp:9503-9528`。

#### `api.registerFlag(name, options)`

- **用途**：声明插件自有 CLI flag（如 `--my-flag`），并参与 `api.getFlag()` 读取。
- **参数**：
  - `name: string`（必填，不带 `--`）；
  - `options?: { description?: string, type?: "boolean" | "string", default?: any }`，默认
    `type: "boolean"`。
- **返回**：`undefined`。
- **限制/行为**：
  - 宿主在全部插件 `setup` 完成后解析 CLI 未知选项（`config.cpp:657-675`）：
    `--flag` → `true`；`--flag=value` / `--flag value` → 字符串。`type: "string"` 缺值输出
    `Extension flag --<name> requires a value`；未注册的选项输出 `Unknown option(s): ...`；这些诊断
    只打印到 stderr，不阻止启动。
  - 无 `default` 且未传参时 `getFlag()` 返回 `undefined`。
  - 同名 flag 重复注册会覆盖注册元数据；已有值不会被默认值覆盖。
- **源码**：`PiCpp.js:787`；`bootstrap.js` `registerFlag`；`plugin_host.cpp`、
  `plugin_host.cpp`；`config.cpp:657-675`、`rpc.cpp:1615-1617`。

#### `api.on(event, handler)`

- **用途**：订阅生命周期事件/钩子（列表与返回语义见 §4）。
- **参数**：`event: string`、`handler(payload, ctx) => any | Promise<any>`。
- **返回**：取消订阅函数 `() => void`。
- **限制**：`handler` 非函数时注册被忽略并返回空函数。事件名先经 `EVENT_ALIASES` 映射为宿主事件名
  （`PiCpp.js`）；未列出的名称原样透传。处理器按插件加载顺序依次 `await` 调用；异常记录
  到 stderr 并继续其他处理器。同一事件同一插件注册多个 handler 时按注册顺序执行，钩子结果取
  合并/最后有效值（见 §4）。
- **源码**：`PiCpp.js:799`、`PiCpp.js:113`；分发 `bootstrap.js` `dispatchEvent`/`dispatchHook`；
  宿主触发点见 §4。

#### `api.registerMcpServer(name, config)` / `api.unregisterMcpServer(name)`

- **用途**：向宿主 MCP 管理器注册/注销一个 MCP server（stdio 或 HTTP）。
- **参数**：`name: string`（必填，服务器名）；`config` 为 MCP server 配置对象，字段与 `mcp.json`
  的 `mcpServers.<name>` 相同（如 `command`、`args`、`env`、`cwd`、`type`、`url`、`headers`、
  `timeout`、`exposure`、`toolExposure`、`enabled` 等，见 [`mcp.md`](mcp.md)）。
- **返回**：两者均返回 `undefined`。
- **限制**：
  - 仅在 MCP 功能启用时生效（`--no-mcp` 或 `-builtin:mcp` 时不会连接）。
  - 工具名冲突时自动加 hash 后缀，不覆盖已有工具/保留名。
  - 解注册会移除该 server 产生的工具并刷新；不影响 `mcp.json` 文件。
  - `setup` 期间注册的服务器在 MCP 客户端构造时一并连接；运行期注册/注销立即同步。
- **源码**：`PiCpp.js:791`；宿主注册/注销 `rpc.cpp:6310-6340`；构造期注入
  `rpc.cpp:1629-1633`；测试 `tests/rpc_test.py`（`mcp__res_ext__echo` 保留名用例）。

#### `api.registerProvider(name, config)` / `api.unregisterProvider(name)`

- **用途**：向模型注册表注册/注销自定义 provider（无需修改 `models.json`）。
- **参数**：
  - `name: string`，或 `api.registerProvider({name|id, ...config})` 单对象形式；
  - `config` 字段与 `models.json` provider 一致：`name?`、`baseUrl?`、`api?`、`apiKey?`
    （缺省用 `"virtual"`）、`headers?: Record<string,string>`、`models?: Array<{id, name?, api?,
    baseUrl?, reasoning?, contextWindow?, maxTokens?, input?, cost?}>` 等。
- **返回**：`undefined`。
- **限制**：注册立即调用 `syncExtensionRegistrations()` 刷新 `config.registry`；同名重复注册会替换。
  未提供 `models` 时该 provider 无可用模型（可配合 `models.json`/自定义 id 查询）。注销后该 provider
  从注册表移除，已选中的模型不自动切换。
- **源码**：`PiCpp.js:819`；注册 `plugin_host.cpp`；注册表同步
  `rpc.cpp:5387-5405`、`rpc.cpp:5336-5372`。

### 2.3 查询与交互方法

| 方法 | 用途 | 参数 | 返回 | 限制/说明 | 源码 |
| --- | --- | --- | --- | --- | --- |
| `api.getActiveTools()` | 当前激活工具名 | — | `string[]` | 读取宿主快照 `activeToolNames`；无快照时回退已注册工具名 | `PiCpp.js:731`；`plugin_host.cpp` |
| `api.setActiveTools(names)` | 设置当前激活工具集 | `names: string[]` | `undefined` | 通过 `tools.setActive` 立即更新宿主激活工具并刷新快照（无宿主桥时记录为待应用）；只启用工具目录中存在的名称，未列出的当前工具会被停用；非数组项被忽略 | `PiCpp.js:731`；`plugin_host.cpp`；`rpc.cpp:6163-6172`、`1872-1902` |
| `api.getAllTools()` | 列出工具目录 | — | `object[]` | 返回宿主快照 `allTools`（无则 `tools`）；每项含 `name`/`description`/`parameters` 等元数据，不含可执行函数 | `PiCpp.js:731`；`plugin_host.cpp` |
| `api.getFlag(name)` | 读取插件 flag 值 | `name: string` | `any`（未设置为 `undefined`） | 读取快照 `flagValues` 或内部表；CLI 值在 `setup` 后写入 | `PiCpp.js:731`；`plugin_host.cpp` |
| `api.getFlags()` | 列出已注册 flag 声明 | — | `Array<{name, description, type, defaultValue?}>` | 只含插件 `registerFlag` 声明，不含内建 CLI 选项 | `PiCpp.js:731`；`plugin_host.cpp` |
| `api.getSettings()` | 读取当前设置摘要 | — | `object` | 宿主快照 `settings`（cwd/agentDir/model/thinkingLevel/compaction/flags 等摘要），不是完整 `settings.json`；随会话/配置刷新 | `PiCpp.js:731`；`plugin_host.cpp`；`rpc.cpp:6715` 起 |
| `api.getModel()` | 读取当前模型 | — | model JSON 对象或 `undefined` | 宿主快照 `model`；无模型时为 `undefined` | `PiCpp.js:731`；`bootstrap.js` |
| `api.getMcpServers()` | 列出插件注册的 MCP server | — | `object[]` | 来自插件注册表（`mcp.list`），不是 `mcp.json` 的全部服务器 | `PiCpp.js:731`；`plugin_host.cpp` |
| `api.sendMessage(message, options?)` | 向当前 Agent 注入消息 | `message`: 字符串或 `{text?, content?, customType?}`；`options?: {deliverAs?: "steer"\|"followUp"}` | `Promise<void>` | 空文本为 no-op；`deliverAs` 决定忙碌时排队方式；带 `customType` 时同时写入自定义消息会话条目；内部触发宿主 prompt 流程 | `PiCpp.js:832`；`bootstrap.js`；`rpc.cpp:6199-6215` |
| `api.sendUserMessage(text, options?)` | 以用户消息注入文本 | `text: string`；`options?` 同上 | `Promise<void>` | 同上，文本取 `text` | `PiCpp.js:843`；`rpc.cpp:6199-6215` |
| `api.log(message)` | 写 stderr 日志 | `message: any`（转字符串） | `undefined` | 前缀 `pi-cpp: plugin:`；同步 | `PiCpp.js:705`；`plugin_host.cpp` |

### 2.4 工具回调上下文（`execute(input, ctx)`）

- `input`：模型给出的参数对象（已按 `parameters` schema 校验/过滤后的结果，可能为 `{}`）。
- `ctx`：在通用 `ctx`（§3）基础上附加：
  - `ctx.toolCallId: string`：本次工具调用 id；
  - `ctx.signal`：宿主取消信号（`aborted` 等；当前工具回调收到的 `signal` 为 `undefined` 或宿主传入对象）；
  - `ctx.update(partial)`：发送部分结果更新（`partial` 可为字符串或结果对象，规则同返回值但不要求
    `content`）；由宿主 `tool.update` 推送到 `onUpdate` 回调。
- **返回值**（同步或 Promise 均可）：
  - 字符串 → 转为 `{content: [{type:"text", text}]}`；
  - 对象 → 允许字段：
    - `content?: ContentBlock[]`（`{type:"text", text}`、`{type:"image", data, mimeType}` 等）；
    - `text?: string`（`content` 缺省时转为单个 text 块）；
    - `details?: any`、`structuredContent?: any`、`isError?: boolean`、`terminate?: boolean`、
      `usage?: {...}`。
  - 其它类型 → `{content: []}`。
- **错误**：`execute` 抛异常会被宿主包装为 `isError: true` 的工具结果（错误文本给模型）；工具调用
  期间若被取消/超时，宿主按对应错误返回。**权限**：拥有完整 `ctx` 能力（文件、进程、网络），以用户
  权限执行。
- **源码**：`PiCpp.js:738`、`PiCpp.js:715`；`plugin_host.cpp:647`（`ExtTool`）。

### 2.5 命令与快捷键回调上下文

- `api.registerCommand` 的 `handler(args, ctx)`：`args` 为 `/name` 后的原始参数字符串（无参数时为
  `""`）；`ctx` 为通用 `ctx`（无 `toolCallId`/`update`）。
- `api.registerShortcut` 的 `handler(ctx)`：`ctx` 为通用 `ctx`。
- **源码**：`PiCpp.js:763`、`bootstrap.js` `callCommand`/`callShortcut`。

## 3. `ctx` 宿主能力

每次回调收到的 `ctx` 由 `createContext()` 创建（`PiCpp.js:294`；内部上下文来自
`bootstrap.js`）。所有能力都在**宿主进程内以当前用户权限**执行；相对路径以当前 cwd
（`ctx.cwd`）为基准（`plugin_host.cpp:608` `resolveFsPath`）。

### 3.1 通用属性与方法

| 成员 | 类型 | 说明 | 源码 |
| --- | --- | --- | --- |
| `ctx.cwd` | `string` | 当前工作目录 | `PiCpp.js:294` |
| `ctx.plugin` | `string` | 插件名（`definePlugin.name` 或入口名） | `PiCpp.js:294` |
| `ctx.signal` | `any` | 宿主传入的信号（工具回调可被取消时提供；其它回调通常为 `undefined`） | `PiCpp.js:294` |
| `ctx.toolCallId` | `string \| undefined` | 仅工具回调设置 | `PiCpp.js:294`、`PiCpp.js:738` |
| `ctx.update(partial)` | `(partial) => void` | 仅工具回调设置；发送部分结果 | `PiCpp.js:60`、`PiCpp.js:738` |
| `ctx.log(message)` | `(message) => void` | 写 stderr（`pi-cpp: plugin:` 前缀）；同步 | `PiCpp.js:705`；`plugin_host.cpp` |

### 3.2 `ctx.fs`

同步文件系统操作（调用期间阻塞插件 JS 线程，但每次调用很轻量；大文件/网络请用 `ctx.http`）。
所有方法同步返回或抛错；`path` 支持绝对路径、相对 cwd 路径与 `file://` URI（不做 `~` 展开）。
写入类方法（`writeText`/`writeBytes`）会自动创建父目录；`rename` 也会创建目标父目录。
错误带 Node 风格前缀：`ENOENT`、`EEXIST`、`ENOTEMPTY`、`EACCES`、`EIO` 等。
`PiCpp.js:294`；宿主实现 `plugin_host.cpp`。

| 方法 | 参数 | 返回 | 说明/错误 |
| --- | --- | --- | --- |
| `readText(path)` | `path: string` | `string`（UTF-8 原始字节转字符串） | 文件不存在/不可读抛 `ENOENT`/`EIO` |
| `writeText(path, text, options?)` | `text: string`；`options?: {append?: boolean}` | `undefined` | 默认截断写入；自动建父目录；失败抛 `EACCES`/`EIO` |
| `readBytes(path)` | `path: string` | `Uint8Array` | 读取原始字节（经 base64 桥） |
| `writeBytes(path, data, options?)` | `data: string \| Uint8Array \| number[]`；`options?: {append?}` | `undefined` | 字符串按 UTF-8 编码；自动建父目录 |
| `exists(path)` | `path: string` | `boolean` | 权限等错误按不存在返回 `false` |
| `readdir(path)` | `path: string` | `string[]` | 仅名称（不递归），已排序；路径不存在抛 `ENOENT` |
| `stat(path)` | `path: string` | `{size, mtimeMs, isFile, isDirectory, isSymlink} \| null` | 链接信息取 `symlink_status`；目标信息取 `status`；缺失返回 `null`；`size` 仅普通文件非 0 |
| `mkdir(path, options?)` | `options?: {recursive?: boolean}` | `true` | 非递归且已存在抛 `EEXIST`；递归模式已存在不报错；失败抛 `EIO` |
| `remove(path, options?)` | `options?: {recursive?: boolean}` | `boolean` | 缺失返回 `false`；非递归删非空目录抛 `ENOTEMPTY`；递归删除目录树（不跟随链接失败等错误抛 `EIO`/`EACCES`） |
| `rename(from, to)` | `from`, `to: string` | `true` | 源缺失抛 `ENOENT`；目标父目录自动创建；失败抛 `EIO` |

限制：不支持符号链接创建/读链/权限/时间修改；无 chmod/chown；所有路径均以进程权限访问，无沙箱。
`readText` 不校验 UTF-8 编码。

### 3.3 `ctx.env`

| 方法 | 参数 | 返回 | 说明 | 源码 |
| --- | --- | --- | --- | --- |
| `env.get(name)` | `name: string` | `string \| undefined` | 读取宿主进程环境变量；不存在返回 `undefined`；不能写入/枚举 | `PiCpp.js:294`；`plugin_host.cpp` |

### 3.4 `ctx.exec(command, options?)` / `ctx.exec(argv, options?)`

- **用途**：异步执行 shell 命令或直接执行可执行文件。
- **参数**：
  - `command: string`：经 shell 执行（POSIX `/bin/sh -c`）；
  - `argv: string[]`：直接执行 `argv[0]`（`execvp`，不经 shell）；也支持
    `exec(command, argv, options)` 形式；
  - `options?: { cwd?, timeoutMs?, env?, input?, signal?, onStdout?, onStderr? }`：
    - `cwd`：工作目录，默认 `ctx.cwd`；
    - `timeoutMs`：超时毫秒，默认 `30000`；显式 `0` 关闭超时（负值会立即超时）；
    - `env`：在继承宿主环境基础上覆盖/新增的环境变量（值按字符串处理）；
    - `input`：一次性写入子进程 stdin 的字符串（写完后关闭 stdin，不支持交互式双向写）；
    - `signal`：`AbortSignal` 风格对象；已中止立即拒绝；
    - `onStdout(chunk: string)` / `onStderr(chunk: string)`：输出进度回调，分块为 UTF-8 解码文本。
- **返回**：`Promise<{code: number, stdout: string, stderr: string}>`。超时返回 `code: 124`；
  被信号杀死返回 `128 + signal`；`timedOut`/`aborted` 原始字段在取消时转为 `AbortError` 拒绝
  （`error.name === "AbortError"`，`message` 取 `signal.reason` 或默认文本）。`stdout`/`stderr`
  在缓冲返回中总是完整文本（即使同时使用了进度回调）。
- **权限/限制**：以用户权限执行任意命令；无沙箱/环境白名单。POSIX 支持进度、取消与超时；Windows
  走 `_popen`（合并 stderr 到 stdout），不支持进度回调、取消与超时中断；`argv` 直接执行仅 POSIX
  完整支持。子进程环境变量为宿主环境 + `env`。
- **源码**：`PiCpp.js:294`；宿主 `plugin_host.cpp`、`runPluginExec`
  `plugin_host.cpp`；异步注册/取消 `plugin_host.cpp`。

### 3.5 `ctx.http.fetch(url, options?)`

- **用途**：异步 HTTP(S) 请求（libcurl）。
- **参数**：`url: string`；`options?: { method?, headers?, body?, timeoutMs?, signal?, stream? }`：
  - `method`：默认 `"GET"`（转大写）；
  - `headers`：`Record<string,string>`；
  - `body`：`string | Uint8Array`（字符串按 UTF-8 编码；空值不发 body）；
  - `timeoutMs`：默认 `30000`；`<= 0` 时按 30000 处理；
  - `signal`：取消信号；已中止立即拒绝；
  - `stream`：`false`（默认）缓冲整个响应；`true` 时响应头到达即 resolve，正文分块推送。
- **返回**：`Promise<Response>`：

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `ok` | `boolean` | 有响应且状态码 2xx |
| `status` | `number` | HTTP 状态码（传输失败且无响应时为 `0`） |
| `headers` | `Record<string,string>` | 响应头，键统一小写，重复键后者覆盖 |
| `body` | 异步可迭代/Reader 对象 | `for await (const chunk of res.body)` 或 `res.body.getReader().read()`；chunk 为 `Uint8Array`；`read()` 返回 `{done, value}` 或 `{done:true}`，出错时 reject |
| `text()` | `() => Promise<string>` | 读取全部正文并 UTF-8 解码 |
| `bytes()` | `() => Promise<Uint8Array>` | 读取全部正文 |
| `json()` | `() => Promise<any>` | 读取全部正文并 `JSON.parse` |

- **错误/限制**：
  - 传输层失败且无响应状态 → 抛 `Error("HTTP request failed: ...")`；非 2xx 状态**不抛错**，
    返回 `ok:false` 的响应，可正常读取正文。
  - 取消 → `AbortError`；流式响应被取消/出错时 `body` 后续读取以 `AbortError`/`Error` reject。
  - 缓冲式 `text()`/`bytes()`/`json()` 可重复调用；流式响应正文只能消费一次（`text()`/`bytes()`/
    `json()` 与手动读 `body` 互斥，共享同一 reader）。缓冲式响应的 `body` 仍提供单块流。
  - `meta`/重定向/压缩由 libcurl 默认处理；不提供 cookie 罐、客户端证书配置或响应大小上限；
    继承进程代理环境（不读取 settings `httpProxy`）。
- **源码**：`PiCpp.js:294`；宿主缓冲分支 `plugin_host.cpp`；流式分支
  `openPluginHttpStream` `plugin_host.cpp`、进度事件 `plugin_host.cpp`。

### 3.6 `ctx.models`

按模型类型访问宿主模型注册表（媒体能力，见 [`media-tools.md`](media-tools.md)）。`PiCpp.js:294`；
`bootstrap.js`。

| 方法 | 参数 | 返回 | 限制/说明 |
| --- | --- | --- | --- |
| `list(type?, provider?)` | `type?: "chat"\|"image"\|"classifier"`（默认 `"chat"`）；`provider?: string` | `Model[]` | 同步；来自宿主快照 `allModels`；按 `model.type`（缺省按 chat）与 provider 过滤 |
| `get(type, provider, id)` | 三个字符串 | `Model \| undefined` | 同步；`provider`/`id` 类型不对时内部抛错被捕获返回 `undefined`；未找到返回 `undefined` |
| `generateImages(model, request, options?)` | `model` 为 `list("image")` 模型对象；`request`：`{prompt?, input?}`（`input` 为内容块数组，`prompt` 转文本块）；`options?` 透传（如 `aspectRatio`、`size`、`timeoutMs`、`metadata`） | `Promise<ImageResult>` | 异步；`model` 必须含字符串 `provider`/`id`，否则立即 reject；错误结果以 `{stopReason:"error", errorMessage, output:[]}` 返回（网络/参数错误会 reject） |
| `classify(model, context, options?)` | `model` 为 `list("classifier")` 模型对象；`context`：`{state?, images?, questions}`；`options?` 透传（`temperature`、`timeoutMs` 等） | `Promise<ClassifierResult>` | 异步；`model` 校验同上；错误结果 `{stopReason:"error", errorMessage, answers:{}}` |

限制：模型对象来自快照，过期/未启用模型可能在宿主返回错误；插件桥的 `generateImages`/`classify`
仍在宿主命令线程内同步执行核心调用（`Promise` 在桥接返回后结算）；无取消参数。RPC 命令
`generate_images`/`classify` 走独立媒体 worker 并支持任务/事件/取消，见 [`media-tools.md`](media-tools.md)。

### 3.7 `ctx.executeTool(name, args?, options?)`

- **用途**：在插件回调中调用另一个工具（嵌套工具调用），复用工具的校验、前后钩子与会话/事件管道。
- **参数**：`name: string`；`args?: object`（默认 `{}`）；`options?: object`（当前宿主保留未使用）。
- **返回**：`Promise<object>`：工具结果 JSON（含 `content`、`details?`、`structuredContent?`、
  `isError`、`usage?`、`durationMs?`）；在工具回调内调用时自动带上父 `toolCallId`，结果记录为父结果的
  `nestedCalls`。
- **限制**：同步桥调用后包装为 Promise（仍在插件 JS 线程内同步执行），耗时工具可能阻塞 JS 线程；
  未知工具/参数错误以 `isError:true` 的结果返回而不是 reject（桥接异常才 reject）；嵌套调用受
  `NestedCallLimits` 限制（最多 256 次、单次参数 8 KiB、总参数 32 KiB）；被 `block` 的调用同样返回
  错误结果；codemode 内部走独立实现。
- **源码**：`PiCpp.js:527`；`bootstrap.js` `callTool` 内 `executeTool`；宿主
  `rpc.cpp:6276-6300`；嵌套调用管线 `src/agent/src/nested_tool_calls.cpp`、`docs/sdk.md` §3.5。

### 3.8 `ctx.ui`

由宿主 TUI 或 RPC 客户端驱动。`PiCpp.js:294`；`bootstrap.js`；宿主
`plugin_host.cpp`。交互方法在无 UI 环境返回默认值。

| 方法 | 参数 | 返回 | 说明/限制 |
| --- | --- | --- | --- |
| `notify(message, type?)` | `type?: string`（如 `"info"`/`"warning"`/`"success"`/`"error"`） | `undefined` | 发 `notify` UI 请求；`type` 省略时 RPC 字段 `notifyType` 不出现 |
| `confirm(title, message?, options?)` | `options?: {timeout?: number(ms), signal?}` | `Promise<boolean>` | 超时/取消/无 UI 返回 `false`；`signal` 已中止直接返回 `false` 不发请求 |
| `select(title, options: string[], opts?)` | `opts?: {timeout?, signal?}` | `Promise<string \| undefined>` | 超时/取消/无 UI 返回 `undefined`；选项转为字符串数组 |
| `input(title, placeholder?, opts?)` | `opts?: {timeout?, signal?}` | `Promise<string \| undefined>` | 超时/取消/无 UI 返回 `undefined` |
| `editor(title, prefill?)` | `prefill?: string` | `Promise<string \| undefined>` | 获取多行编辑文本；取消/无 UI 返回 `undefined` |
| `setStatus(key, text?)` | `text?: string` | `undefined` | 设置或清除（`undefined`）状态项；`text` 省略时请求不含 `statusText` |
| `setWidget(key, lines?, opts?)` | `lines?: string[]`（也接受单个字符串/函数，函数在渲染时生成行）；`opts?: {placement?: string}` | `undefined` | 设置或清除（`undefined`）widget；`placement` 透传 |
| `setTitle(title)` | `title: string` | `undefined` | 设置终端标题 |
| `setWorkingMessage(message?)` | `message?: string` | `undefined` | 设置/清除工作提示文本 |
| `setWorkingVisible(visible)` | `boolean` | `undefined` | 显示/隐藏工作指示区 |
| `setEditorText(text)` | `string` | `undefined` | 设置输入框文本 |
| `getEditorText()` | — | `string` | 读取当前输入框文本；无法读取时返回 `""` |

限制：UI 交互依赖 RPC 客户端应答；客户端不响应时按 `timeout` 超时（若提供）或保持等待；宿主
不提供自定义渲染组件、主题编辑、粘贴等其它 UI 方法。

### 3.9 `ctx.session`

`PiCpp.js:294`；宿主 `plugin_host.cpp`、`rpc.cpp:6185-6214`、`session.*` 桥接。
会话未激活（如 `--no-session`）时写入类方法静默 no-op。

| 方法 | 参数 | 返回 | 说明/限制 |
| --- | --- | --- | --- |
| `appendEntry(type, data)` | `type: string`；`data?: any` | `undefined` | 追加 `custom` 类型会话条目；同步写盘；空 `type` 仍可能写入（宿主允许） |
| `appendUsage(record)` | `{kind?, provider?, model?, usage?: {input?,output?,cacheRead?,cacheWrite?,...}, note?}` | `undefined` | 追加用量条目；`kind` 默认 `"extension"`；不影响模型调用用量统计 |
| `getEntries()` | — | `any[]` | 读取宿主最新快照中的会话条目（`plugin.session.info`），非实时同步；无会话返回 `[]` |
| `getSessionId()` | — | `string` | 读取宿主最新快照/`meta.sessionId`；无会话返回 `""` |
| `setName(name)` | `string` | `undefined` | 设置会话名（写盘并刷新） |
| `setLabel(entryId, label)` | `entryId: string`；`label?: string \| null` | `undefined` | 设置/清除条目标签；无效 entryId 由宿主处理（无操作或报错） |

### 3.10 `ctx.log` / `api.log`

同步写 stderr：`pi-cpp: plugin: <message>`。不受 `quietStartup` 等开关影响。二者等价
（`PiCpp.js:705`、`PiCpp.js:705`；`plugin_host.cpp`）。

## 4. 事件与钩子

`api.on(event, handler)` 中的 `event` 可为下表自有名称（经 `PiCpp.js` 映射）或任意未映射名称
（原样作为宿主事件名）。处理器签名 `(payload, ctx) => any | Promise<any>`；同步/异步返回值中
`undefined`/`null` 表示不改写，对象按对应语义合并/替换。

| 自有事件 | 宿主事件 | 触发时机 | `payload` 主要字段 | 返回值/副作用 | 源码 |
| --- | --- | --- | --- | --- | --- |
| `session.start` | `session_start` | 启动/重载/新建/切换会话后 | `reason`、`sessionId`、`cwd`、`sessionFile?`、`sessionName?` | 无返回约定（通知） | `rpc.cpp:2673-2683`、`2255`、`8903` |
| `session.end` | `session_shutdown` | 关闭/重载/新建/切换前 | 同上 | 无返回约定 | `rpc.cpp:2211`、`2323`、`8780` |
| `project_trust` | `project_trust` | 启动时项目有 trust 敏感资源且插件已加载 | `cwd` | 无返回约定 | `rpc.cpp:2333-2341` |
| `tool.before` | `tool_call` | 每次工具执行前（含嵌套） | `type`、`toolCallId`、`toolName`、`input`、`parentToolCallId?` | 可原地修改 `payload.input`；返回 `{block?:bool, reason?:string, terminate?:bool, input?:object}` 阻止/替换输入/终止 | `plugin_host.cpp` |
| `tool.after` | `tool_result` | 每次工具执行后 | `toolCallId`、`toolName`、`input`、`content`、`details?`、`structuredContent?`、`isError`、`parentToolCallId?` | 返回 `{content?, details?, structuredContent?, isError?, usage?}` 改写结果 | `plugin_host.cpp` |
| `message.end` | `message_end` | 会话消息（assistant/user/toolResult 等）持久化前 | `message`（序列化消息） | 返回 `{message}` 且 `role` 相同才替换 | `rpc.cpp:2345-2360` |
| `input` | `input` | 处理 prompt 输入前（RPC 路径） | `text`、`source` | 返回 `{action:"handled"}` 拦截输入；`{action:"transform", text?, images?}` 改写文本（当前 RPC 路径仅应用 `text`） | `rpc.cpp:7376-7392`；`bootstrap.js:34` |
| `agent.start` | `agent_start` | 一次 run 开始 | 事件宿主负载 | 通知 | `rpc.cpp:3236-3305` |
| `agent.end` | `agent_end` | 一次 run 结束 | 结果/错误等 | 通知 | `rpc.cpp:3236-3305` |
| `agent.settled` | `agent_settled` | Agent 完全空闲 | 状态 | 通知 | `rpc.cpp:3301` |
| `agent.before_settle` | `agent_before_settle` | 即将空闲前 | `outcome`、`entries`、`continue`、`context` | 返回 `{entries?, continue?}` 注入会话条目；`continue:true` 在可继续时再跑一轮 | `rpc.cpp:2553-2578` |
| `agent.before_start` | `before_agent_start` | 每次用户 prompt 开始前 | `prompt`/上下文信息 | 返回 `{systemPrompt}` 可覆盖本轮系统提示 | `rpc.cpp:5205-5230` |
| `context` | `context` | 每次模型请求构造上下文时 | `messages` 等上下文 | 返回 `{messages}` 替换上下文消息 | `rpc.cpp:4995-5008` |
| `context.with_system` | `context_with_system` | 同上，带系统提示版本 | 上下文 + system | 返回 `{messages?}`（可含 system） | `rpc.cpp:5010-5018` |
| `provider.before_request` | `before_provider_request` | 每次 Provider 请求前 | `{payload}`（请求 payload 含 messages/tools/systemPrompt/maxTokens/temperature/reasoningEffort 等） | 直接返回新的 payload 对象（返回 `undefined` 表示不改）；宿主读取其中的 `systemPrompt`/`maxTokens`/`temperature`/`reasoningEffort`/`messages`/`tools` | `rpc.cpp:5020-5056`；`bootstrap.js:34` |
| `provider.before_headers` | `before_provider_headers` | 请求头发送前 | `{headers}`（键值对象） | 原地修改 `event.headers`（返回值被忽略）；修改后的完整 headers 覆盖 provider 默认头与额外头 | `rpc.cpp:5058-5074`；`bootstrap.js:34` |
| `provider.after_response` | `after_provider_response` | Provider 响应后 | 响应元数据 | 通知 | `rpc.cpp:5116-5127` |
| `provider.stream_event` | `provider_stream_event` | 流式事件分发 | 流事件 | 通知 | `rpc.cpp:5089-5101` |
| `resources.discover` | `resources_discover` | 启动/重载/刷新资源 | `cwd`、`reason` | 返回 `{skillPaths?, promptPaths?, themePaths?}` 追加资源路径；非空 `themePaths` 会记录 `Theme runtime is not supported in pi-cpp` 且不使用主题路径 | `rpc.cpp:1229-1250`；`bootstrap.js:34` |
| `turn.end` | `turn_end` | 每轮结束（assistant + tool results 之后） | `outcome`、`entries`、`continue`、`context`、`messageEntryId?`、`toolResultEntryIds` | 返回 `{entries?, continue?}` 注入会话条目/继续一轮 | `rpc.cpp:2500-2550` |
| `user.bash` | `user_bash` | 执行用户 bash 命令前 | `{command, cwd, excludeFromContext}` | 返回 `undefined` 本地执行；`{result:{output, exitCode?, cancelled?, truncated?, fullOutputPath?, fullOutputError?}}` 接管结果；`{operations}` 形式由 bootstrap 转为操作句柄并由宿主执行；非法返回值 fail-closed 抛错 | `rpc.cpp:10362-10425`；`bootstrap.js:54` |

**透传事件**（未列在上表，直接使用宿主事件名）：`session_before_compact`、`session_before_tree`、
`session_compact`、`session_compact_failed`、`ui_prompt_start`/`ui_prompt_end`、`entry_appended`、
`cache_warming_decision` 等；处理器返回值按宿主对应协议解析：

- `session_before_compact`：返回 `{cancel:true}` 取消；或 `{compaction:{summary, firstKeptEntryId?,
  tokensBefore?, details?, usage?}}` 使用插件提供的摘要（标记来自插件）；见
  `rpc.cpp:10560-10600`、[`compaction.md`](compaction.md)。
- `session_before_tree`：返回 `{cancel:true}`、`{summary?, customInstructions?, replaceInstructions?,
  label?}`；见 `rpc.cpp:9200-9260`。

钩子调用限制：每个处理器同步段与 Promise 等需求的 CPU 预算受看门狗限制；单个处理器抛错会被记录
（事件）或由对应钩子兜底（agent 层钩子）；一个事件的多个处理器按插件顺序执行，结果通常取最后
返回的对象/字段合并。

## 5. 宿主桥协议（内部）

插件作者无需直接使用；此处供理解行为与调试。实现在 `plugin_host.cpp` 的
`installPiHost`（安装 `pluginHost.call`/`callAsync`）与 `PiCpp.js` 的 `callAsyncHost`。

- **同步桥**：`pluginHost.call("plugin.sync", op, params)` → C++ `PluginHost::Core::dispatchSync`
  （`plugin_host.cpp` 处理 `plugin.*`，其它内部 op 走独立分发）。用于 `ctx.fs`、`ctx.env`、`ctx.log`、
  注册/查询/UI/会话/嵌套工具调用等。调用占用 JS 线程；返回 JSON 或抛出错误。
- **异步桥**：`pluginHost.callAsync("plugin.async", op, params)` → 返回 Promise；只接受 `plugin.exec` 与
  `plugin.http.request`（其它 op reject `operation is not supported via callAsync: <op>`）。C++ 在
  detached 工作线程运行 `runAsyncHostOp`（`plugin_host.cpp`），通过 `JsLoop::PromiseResolver`
  回到 JS 线程 resolve/reject。
- **opId 与取消**：插件为每次异步调用生成 `opId` 放入 `_opId`；宿主登记 `AsyncOpState`；插件
  `signal` 的 abort 监听调用 `pluginHost.call("plugin.sync", "plugin.cancel", {opId})`
  （`plugin_host.cpp:1446`）置位取消标志。`exec` 在轮询中终止子进程并返回 `{aborted:true}`；
  `http` 通过 `HttpOptions::isCancelled` 中止并返回 `{aborted:true}`。未取消的操作完成后若
  `keepAlive` 未置位则从注册表移除。
- **进度事件**：宿主 `emitPluginEvent(opId, kind, payload)`（`plugin_host.cpp`）经
  `JsLoop::post` 调用全局 `__pi_cpp_plugin_event(opId, kind, payload)`：
  - `exec.stdout` / `exec.stderr`：base64 文本分块；
  - `http.chunk`：base64 正文分块；`http.done`：`{status, error, aborted}` 终止事件（流式 handler
    在 `http.done` 返回 `true` 后释放）。
- **超时与关闭**：`plugin.exec`/`http` 的 `timeoutMs` 由宿主操作执行（默认 30000 ms）；宿主析构先
  停止 `JsLoop`，未结算的 `PromiseResolver` 被忽略（不阻塞关闭）；流式请求在宿主销毁后不再投递事件。

## 6. 运行时环境、执行预算与缓存

- **运行时**：内嵌 quickjs-ng。可用标准 JavaScript 语法与内建对象、相对模块导入与 JSON 导入。
  在 `host_bootstrap.js` 与插件模块之前，`resources/plugins/runtime_prelude.js` 会注入一组
  经过筛选的标准 Web/JS 全局（**无** Node 兼容全局）：
  - `TextEncoder` / `TextDecoder`（utf-8 / utf-16le）
  - `URL` / `URLSearchParams`（含常用属性与 `searchParams`）
  - `AbortController` / `AbortSignal`、`Event` / `CustomEvent` / `EventTarget`
  - `structuredClone`、`btoa` / `atob`
  - `console`（log/info/debug/warn/error/trace/dir/assert/time/timeEnd/count/countReset/group/groupEnd/table；
    输出转交宿主 `plugin.log`，带 `pi-cpp: plugin:` 前缀）
  - 定时器 `setTimeout`/`clearTimeout`/`setInterval`/`clearInterval`/`setImmediate`/`clearImmediate`/
    `queueMicrotask`（由 `JsLoop` 驱动，受执行预算与看门狗约束）
  - `Intl` 精简回退（若运行时未提供）

  不注入 `Buffer`、`process`、`require`、`fetch`、`global` 等旧兼容/SDK 全局；I/O 与网络一律使用
  `ctx.fs`、`ctx.env`、`ctx.exec`、`ctx.http.fetch` 等显式宿主 API。标准全局属于运行时环境而非
  `pi-cpp` 模块导出，不属于稳定 API 契约（可能存在细节差异）。
- **TypeScript**：`TsTranspiler` 只做类型剥离（`third_party/ts-strip`）；不支持装饰器/JSX 等需要
  代码生成的语法时返回诊断并使该插件加载失败。剥离结果按内容 hash 缓存到
  `<agentDir>/cache/plugins/<sha256>.js`；QuickJS 字节码也缓存于同一目录，按源码内容/格式版本失效。
- **看门狗**：`extensionWatchdogTimeoutMs()`（`plugin_host.cpp`）默认 30000 ms，
  `PI_CPP_PLUGIN_TIMEOUT_MS` 覆盖（`0` 关闭，最大 3600000）；超时抛
  `JavaScript execution timed out after N ms (possible infinite loop)`。`await` 未完成 Promise 期间
  预算暂停，结算后恢复；单个 await 最长等待 300000 ms。`JsLoop` 对定时器/微任务泵同样限时。
- **线程安全**：所有插件回调在同一个 JS 线程串行执行；`ctx.exec`/`ctx.http.fetch` 的等待不阻塞
  定时器与其他回调（`Promise` 在 JS 线程结算）。插件代码不要假设跨线程并发。
- **加载诊断**：`PluginDiagnostic{name, path, scope, project, status, loadMs, error}`
  （`plugin_host.hpp`）与 `CacheStats`（`plugin_host.hpp`）；记录于 `PluginHost::loadAll`；
  RPC `get_plugins`（`rpc.cpp:6398-6429`）；`doctor` 静态检查（`ecosystem_cli.cpp:1600-1644`）。
- **桥命令边界**：RPC `render_message`/`render_entry`/`render_tool`/`transform_markdown`/
  `autocomplete_get`/`autocomplete_apply`/`terminal_input`/`render_editor`/`editor_input`/
  `custom_ui_input`/`custom_ui_cancel` 仅为协议形状保留；pi-cpp 不提供插件的自定义渲染/补全/编辑器
  钩子，这些命令返回确定性默认值（见 [`api-reference.md`](api-reference.md) §1.2）。

扩展方向（渲染/编辑器/虚拟模型/子进程句柄/worker/插件间通信）的需求评估与设计草案见
[`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)；当前无明确需求，插件 API 保持 v0.2。

## 7. 源码位置索引

> 行号会随代码演进；下表以当前实现为准（并尽量同时给出符号名以便检索）。

| 内容 | 位置 |
| --- | --- |
| 公共模块导出/实现 | `resources/plugins/modules/PiCpp.js`：`createAbortController` 10、`schema` 96、`createContext` 294、`createOwnApi` 731、`definePlugin` 861；事件映射 `EVENT_ALIASES` 71、异步桥 `callAsyncHost` 183、流 `createChunkStream` 233、`makeBufferedStream` 280 |
| 标准运行时全局 | `resources/plugins/runtime_prelude.js`（TextEncoder/TextDecoder、URL/URLSearchParams、AbortController/Signal、Event/EventTarget、structuredClone、console、定时器、btoa/atob、Intl 回退） |
| 宿主 bootstrap / 内部桥 | `resources/plugins/host_bootstrap.js`：`__pi_cpp_bridge` 64（`registerTool` 87/`registerCommand` 115/`registerShortcut` 133/`registerFlag` 145）、`dispatchEvent` 218、`dispatchHook` 252、`user_bash` 操作 446、全局入口 526-531 |
| 虚拟模块注册 | `src/runtime/src/plugins/plugin_virtual_modules.cpp`（`pi-cpp` 模块 + prelude/bootstrap 源） |
| 构建期资源嵌入 | `cmake/generate_plugin_js_header.cmake` → `plugin_js_sources.hpp`（`kRuntimePrelude`/`kBootstrap`/`kPiCpp`）；`CMakeLists.txt` 的 `pi-cpp-plugin-js-header` |
| 发现/优先级/清单 | `plugin_host.cpp` `PluginHost::discoverEntries` 2280；`packages_cli.cpp:1157-1434`（静态发现与 JSON） |
| 加载/看门狗/激活 | `plugin_host.cpp` `ExtensionWatchdog` 284、`extensionWatchdogTimeoutMs` 273、`PluginHost::loadAll` 2492 |
| 注册 op | `plugin_host.cpp` `handlePluginOp` 1387：`tool.register` 1695、`command.register` 1758、`flag.register` 1827、`shortcut.register` 1859、`provider.register` 1868、`mcp.register` 1900 |
| 工具/命令执行 | `plugin_host.cpp` `ExtTool` 492、`PluginHost::Core::executeTool`、`PluginHost::Core::executeCommand` 2106、`PluginHost::executeCommand` 3113 |
| 钩子分发 | `plugin_host.cpp` `PluginHost::Core::dispatchHookOnLoop` 812、`PluginHost::runHook` 2828、`PluginHost::runUserBashHook` 2839、`PluginHost::emitEvent` 2845 |
| 宿主桥/异步协议 | `plugin_host.cpp` `installPiHost`/`hostCallFunction`/`hostCallAsyncFunction`（约 647-790）、`emitPluginEvent` 1267、`openPluginHttpStream` 1282、`handlePluginOp` 1387（`plugin.fs.*` 1415、`plugin.cancel` 1446、`plugin.exec` 1568、`plugin.http.request` 1607）、`runAsyncHostOp` 1658 |
| 插件 UI 桥 | `plugin_host.cpp` `invokeUi` 825、`ui.*` 分发约 1982-2070；`rpc.cpp` 扩展 UI 请求队列 |
| 插件托管装配/事件触发 | `rpc.cpp:1603-1633`、`pluginHostBridge`（约 6066+）、`get_plugins`（6398-6429）、资源发现（1230-1275）、`message_end`（2345-2360）、上下文/provider 钩子（4995-5110）、`input`（7382） |
| 配置与开关 | `config.cpp:510-522`（`--plugin`/`--no-plugins`/迁移错误）、`657-675`（插件 flag 捕获）、`2346-2372`（`builtin:`）、`3049-3056`（`builtinExtensionActive`） |
| 静态 CLI / doctor | `packages_cli.cpp:1360-1406`、`1477-1660`（`runPluginsCli`）；`ecosystem_cli.cpp:1600-1644`（doctor `plugins`） |
| 运行环境 | `src/runtime/src/js/js_runtime.{hpp,cpp}`、`js_module.{hpp,cpp}`、`js_loop.{hpp,cpp}`、`js_ts_transpile.{hpp,cpp}` |
| 文档一致性检查 | `scripts/check_api_docs.py`（ctest `api_docs`） |
| 测试 | `tests/test_plugins.cpp`；`tests/rpc_test.py` 的插件用例（含 `test_plugin_host_bridge_commands`）；`tests/fixtures/rpc/plugins/*` |
