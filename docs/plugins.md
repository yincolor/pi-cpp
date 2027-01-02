# 插件扩展（QuickJS 自有插件 API v0.2）

pi-cpp 的插件在**内嵌 quickjs-ng** 中运行，唯一受支持的插件 API 是从虚拟模块 `pi-cpp` 导入的
`definePlugin`（TypeScript 或 JavaScript）。本页说明插件机制、目录与文件约定、配置方式、编写流程、
生命周期与诊断；全部 API 的签名、参数、返回值、权限/限制与源码位置见
[`plugin-api.md`](plugin-api.md)。

> 边界：pi-cpp 不再提供系统 Node.js 扩展后端、Node 内置模块仿真或 pi 兼容虚拟模块；旧的默认导出
> 函数插件不会加载（输出诊断并跳过）。插件只能使用 `pi-cpp` 模块、标准 JavaScript 能力与宿主显式
> 暴露的 `ctx` 能力。标准 Web/JS 全局（`TextEncoder`/`TextDecoder`、`URL`/`URLSearchParams`、
> `AbortController`、`EventTarget`、`structuredClone`、`console`、定时器、`btoa`/`atob` 等）由
> `resources/plugins/runtime_prelude.js` 在插件模块之前注入；**不注入** `Buffer`/`process`/`require`/
> `fetch`/`global` 等 Node 或历史兼容全局。类型剥离、缓存与相关实现位于
> `resources/plugins/`、`src/runtime/src/js/` 与 `src/runtime/src/plugins/`。

## 1. 插件形态与文件约定

### 1.1 支持的入口

- 单文件插件：`*.ts`、`*.js`、`*.mts`、`*.cts`、`*.mjs`、`*.cjs`。
- 目录插件：目录下存在 `index.ts` / `index.js` / `index.mts` / `index.cts` / `index.mjs` / `index.cjs`
  之一；也可在 `package.json` 的 `pi-cpp.plugins` 中显式列出入口文件或含 index 的子目录。
- 容器目录：直接子项为上述文件或目录，逐一发现（按名称升序）；没有根 index 且没有
  `pi-cpp.plugins` 的目录，若含 `plugins/` 子目录，则把 `plugins/` 当作容器再扫描一层。
- 入口名：单文件取文件名去掉扩展名；`index.*` 入口取所在目录名。插件 `definePlugin({ name })`
  中声明的 `name` 会作为 `api.plugin.name` / `ctx.plugin` 暴露，并用于日志前缀。
- 模块导入：入口可使用 ESM `import` 导入相对路径的本地模块（`.ts`/`.js`/`.json` 等），也可使用
  `CommonJS` 入口并 `require` 相对模块；**没有** Node 内置模块（`node:fs`、`node:path` 等）与 pi SDK
  模块，`import "pi-cpp"` 是唯一由宿主提供的虚拟模块。TS/JS 中不要依赖 npm 安装步骤。

插件内推荐的目录布局：

```text
<project>/.pi-cpp/plugins/hello/
├── package.json          # 可选：声明 "pi-cpp": { "plugins": ["index.ts"] }
├── index.ts              # 入口：默认导出 definePlugin(...)
└── lib/format.ts         # 插件自己的本地模块（相对导入）
```

或写成单文件 `<project>/.pi-cpp/plugins/hello.ts`。

### 1.2 发现位置与作用域

`PluginHost::discoverEntries()`（`src/runtime/src/plugins/plugin_host.cpp`）按以下来源发现入口，
同一绝对路径只加载第一次出现的条目：

| 顺序 | 来源 | 路径 | 说明 |
| --- | --- | --- | --- |
| 1 | 项目插件 | `<cwd>/.pi-cpp/plugins/` | 仅在项目受信任时加载（`scope: "project"`）；未受信任时输出 `pi-cpp: plugin: project .pi-cpp/plugins ignored because project is not trusted` |
| 2 | 用户插件 | `<agentDir>/plugins/` | 默认 `~/.config/pi-cpp/plugins/`（`scope: "user"`） |
| 3 | 配置/包资源 | settings `plugins`、settings `packages` 解析出的插件路径 | 由 `loadConfig` 传入 `extraPaths`（`scope: "user"`），受 `-path`/`!pattern` 排除规则影响 |
| 4 | 显式 CLI | `--plugin <path>` / `--plugin <dir>` | 临时作用域（`scope: "temporary"`），不受排除规则影响，且 `--no-plugins` 下仍加载 |

`--no-plugins` 关闭来源 1–3 的自动发现（项目/用户目录与 settings/package 插件），不关闭显式
`--plugin` 路径。目录扫描对每个容器内条目按文件名排序；目录内的 `package.json` 解析规则：

```json
{
  "name": "my-plugin",
  "version": "1.0.0",
  "pi-cpp": {
    "plugins": ["index.ts", "plugins/admin"]
  }
}
```

- `pi-cpp.plugins` 为数组时，其中的相对路径（文件或含 `index.*` 的目录）作为该包的入口；含 `!` 或
  `*` 的条目在运行时发现中被忽略（排除/通配由包资源过滤处理）。
- 未声明 `pi-cpp.plugins` 时，若目录有根 `index.*` 则作为单个插件；否则尝试扫描 `plugins/` 容器。
- 旧 `package.json` 的 `"pi": {...}` 清单不再支持；发现阶段输出
  `package.json "pi" manifest is no longer supported; use "pi-cpp" with plugins/skills/prompts`。
- `pi-cpp.native` 声明会被明确诊断 `pi-cpp.native is not supported by pi-cpp`（无原生插件机制）。
- 原生包 CLI（`pi-cpp-package.json`）通过 `resources.plugins` 声明插件路径，见 [`packages.md`](packages.md)。

### 1.3 内置能力开关（`builtin:`）

`--plugin builtin:<name>` 与 settings `plugins` 中的 `builtin:<name>`/`+builtin:<name>`/
`-builtin:<name>` 控制内置能力，而不是加载 JS 文件。当前可用名称（`src/runtime/src/config.cpp:2346`、
`src/runtime/src/config.cpp:3049`）：

| 名称 | 作用 | 相关开关 |
| --- | --- | --- |
| `mcp` | 启用 MCP 客户端（stdio/HTTP 服务器连接与工具） | `--no-mcp` 始终优先禁用 |
| `codemode` | 启用内置 `codemode` 工具 | `--no-plugins` 下默认关闭，显式 `builtin:codemode` 可开启 |
| `tool-search` | 启用 `tool_search` 延迟工具发现 | 同上 |
| `llama.cpp` | 记录为内置项开关（`get_state.builtins`）；llama.cpp provider 仍按 auth/models 配置自动发现 | 同上 |

`api.registerMcpServer` 注册的服务器与 MCP 开关相互独立：MCP 被禁用时不会连接。

## 2. 配置方式

### 2.1 CLI

```bash
pi-cpp --plugin ./my-plugin.ts              # 显式加载单文件（可重复）
pi-cpp --plugin ./my-plugins/               # 显式加载目录（按容器规则发现）
pi-cpp --plugin builtin:codemode            # 显式启用内置能力
pi-cpp --no-plugins                         # 关闭自动发现（显式 --plugin 仍生效）
```

旧 `--extension`/`-e`、`--no-extensions`/`-ne` 会返回迁移错误（退出码 2），不会静默兼容。

### 2.2 Settings

用户 `<agentDir>/settings.json` 与受信任项目 `<cwd>/.pi-cpp/settings.json` 中的 `plugins` 数组：

```json
{
  "plugins": [
    "./local/extra-plugin.ts",
    "+/opt/shared/team-plugin",
    "-./experiments/disabled.ts",
    "!**/generated/**",
    "builtin:tool-search"
  ]
}
```

- 普通路径或 `+path`：追加插件入口/目录；相对路径用户级相对配置根、项目级相对 `<cwd>/.pi-cpp`。
- `-path`：精确排除默认发现或追加路径中的该路径；`!glob`：glob 排除。
- `builtin:<name>` / `+builtin:<name>`：启用内置能力；`-builtin:<name>`：禁用。
- 旧键 `extensions` 会被忽略并输出迁移诊断。

### 2.3 包资源

settings `packages` 中的包（本地目录或 git）可通过 `package.json` 的
`"pi-cpp": {"plugins": [...]}` 贡献插件入口，条目还可用对象形式的过滤字段 `plugins`/`skills`/
`prompts` 显式包含或排除；原生包 CLI 的 `pi-cpp-package.json` 使用 `resources.plugins`。解析与安装
规则见 [`packages.md`](packages.md)。

### 2.4 插件自定义命令行 Flag

插件在 `setup` 中调用 `api.registerFlag(name, { description?, type?: "boolean"|"string", default? })`
后，宿主把未识别的 CLI 选项按插件 flag 解析（`src/runtime/src/config.cpp:657`）：

- `--flag`（boolean）→ `true`；`--flag=value` 或 `--flag value` → 字符串值。
- 未知 flag 输出 `pi-cpp: plugin flags: Unknown option(s): ...`；`string` 类型缺值输出
  `--<name> requires a value`。
- 插件内通过 `api.getFlag(name)` / `api.getFlags()` 读取；`getFlags()` 返回注册声明的元数据数组。
- flag 在插件 `setup` 之后、插件快照生成前由宿主应用到 `flagValues`，随后对所有插件可见。

### 2.5 环境变量

| 变量 | 作用 | 默认 |
| --- | --- | --- |
| `PI_CPP_PLUGIN_TIMEOUT_MS` | 单次插件入口执行预算（毫秒） | `30000`；`0` 关闭看门狗；最大 `3600000` |
| `PI_CPP_PLUGIN_PROFILE` | 非空且不为 `0` 时输出加载阶段耗时与缓存统计到 stderr | 关闭 |
| `PI_CPP_AGENT_DIR` | 配置根（决定用户 `plugins/` 与 `cache/plugins/` 位置） | 见 [`architecture.md`](architecture.md) |

## 3. 编写插件：完整流程

### 第 1 步：选择位置

- 项目内开发：`<cwd>/.pi-cpp/plugins/<name>/index.ts`，配合 `--approve`（或信任存储）加载。
- 个人全局：`<agentDir>/plugins/<name>/index.ts`，自动加载，适合本机工具。
- 临时试验：任意路径 + `--plugin`，不污染项目目录。

### 第 2 步：创建入口并声明 `definePlugin`

入口必须**默认导出** `definePlugin({ setup(api) { ... } })`。`name` 可选，仅用于展示/日志；
`setup(api)` 可以是同步函数，也可以返回 Promise（宿主等待其完成，最长 300000 ms）。

```ts
// .pi-cpp/plugins/hello/index.ts
import { definePlugin, schema } from "pi-cpp";

export default definePlugin({
  name: "hello",
  setup(api) {
    // 注册发生在 setup 内（同步或 await 之前/之后均可，加载会等到 setup 完成）
  },
});
```

TypeScript 采用**类型剥离**而非完整 `tsc`：支持接口/类型注解/泛型/`enum`/`namespace` 等常见语法，
不执行类型检查；装饰器、JSX 等不支持的语法会产生诊断并以加载失败处理（`skipped` 或 `failed`）。
详见 [`plugin-api.md`](plugin-api.md) §7。

### 第 3 步：在 `setup(api)` 中注册能力

```ts
import { definePlugin, schema } from "pi-cpp";

export default definePlugin({
  name: "hello",
  setup(api) {
    api.on("session.start", (event, ctx) => {
      ctx.log("session started: " + String(event.reason || ""));
    });

    api.registerTool({
      name: "hello_file",
      description: "Read a file and report its size",
      parameters: schema.object({ path: schema.string({ description: "file path" }) }, ["path"]),
      async execute(input, ctx) {
        const text = ctx.fs.readText(input.path);
        const info = ctx.fs.stat(input.path);
        return {
          text: text.slice(0, 200),
          details: { path: input.path, bytes: info ? info.size : 0 },
        };
      },
    });

    api.registerCommand("hello", {
      description: "Greet and continue with a prompt",
      handler: async (args, ctx) => {
        ctx.ui.notify("hello " + args.trim(), "info");
        return "Continue with: " + args.trim(); // 字符串返回值会作为新的用户 prompt
      },
    });
  },
});
```

可选能力（命令、快捷键、flag、MCP server、provider、事件钩子、`ctx.fs/exec/http/models/...`）
按需添加；完整字段见 [`plugin-api.md`](plugin-api.md)。

### 第 4 步：本地验证

```bash
# 静态检查清单与入口（不执行插件代码）
pi-cpp plugins validate .pi-cpp/plugins/hello
pi-cpp plugins list
pi-cpp doctor --json            # 含 plugins 静态检查

# 用 RPC 实际加载（需要项目可信）
pi-cpp --mode rpc --approve --cwd <workdir> --agent-dir <agentdir>
# 发送 {"id":"1","type":"get_plugins"} 查看 loaded/status/loadMs/error
# 发送 {"id":"2","type":"prompt","message":"/hello world"}
```

`pi-cpp plugins info <name|path>` 输出清单、入口与诊断；`get_plugins`（RPC）返回运行时每个条目的
`name/path/scope/project/status/loadMs/error` 与缓存统计。更多诊断见 §6。

### 第 5 步：打包分发（可选）

- 工具/命令类插件可做成资源包：`package.json` 使用 `pi-cpp.plugins`（配合 settings `packages`），
  或做成 `pi-cpp-package.json` 原生包（`pi-cpp packages add <dir>`）。示例见
  `examples/packages/pi-squeeze`。
- 分发给团队时可直接提交到仓库 `.pi-cpp/plugins/`，或放到用户配置根的 `plugins/` 目录。

## 4. 生命周期

```text
启动 / reload
  │
  ├─ 1. 发现：项目 .pi-cpp/plugins（受信任）→ 用户 plugins/ → settings/包路径 → --plugin
  │       按文件/目录约定解析入口，按绝对路径去重
  ├─ 2. 加载（逐插件、相互隔离）：
  │       模块导入（TS 类型剥离 + 缓存）→ 校验默认导出 definePlugin
  │       → 调用 __pi_cpp_activate_plugin → 构造 api/ctx → setup(api)（等待 Promise）
  │       失败/超时/旧格式：记录 diagnostics，跳过该插件，不影响其他插件
  ├─ 3. 注册生效：工具/命令/快捷键/flag/事件/MCP/provider 进入宿主记录；
  │       重名工具/命令保留先注册者；保留名（内置工具、generate_images/classify、codemode）拒绝
  ├─ 4. 装配：应用 CLI flag 值 → 生成工具与命令快照 → 构造 MCP → 生成 Agent 工具集
  └─ 5. 运行期：
          · 事件/钩子（session.start、tool.before/after、input、provider.* …）
          · 工具调用、命令（/name）、快捷键、UI 请求与响应
          · 会话/模型/设置变化时宿主刷新快照（refreshPluginSnapshot）
          · /reload 或 RPC reload：先向旧宿主派发 session.end（reason:"reload"）
            → 销毁旧 PluginHost 并重新发现/加载新插件 → 新宿主派发 session.start(reason:"reload")
```

要点：

- **`setup` 只执行一次**（每次加载/重载各一次）；在其中完成注册即可。事件回调可随时异步等待，
  但每次回调本身受看门狗约束。
- **回调隔离**：事件处理器抛出的异常被记录到 stderr（`pi-cpp: plugin:` 前缀），不会中止其他插件；
  工具抛错会转为工具错误结果；命令抛错返回 RPC 错误。
- **异步宿主调用**：`ctx.exec` 与 `ctx.http.fetch` 在宿主工作线程执行，`await` 期间插件 JS 线程
  可继续处理定时器与其他回调，看门狗预算暂停；等待 Promise 上限 300000 ms。
- **宿主可随时变化**：会话切换、`/reload`、模型/工具集更新后，旧 `api` 上的读取（`getModel()`、
  `getSettings()`、`getAllTools()`、`ctx.session.getEntries()`）看到的是最新宿主快照；注册本身
  不随会话切换重复执行，只有重载才会重建插件。
- **信任边界**：项目插件在未受信任时不加载；`--plugin` 显式路径与用户插件直接加载。重载不会重新
  判定 trust，但会按当前 trust 状态重新扫描项目目录。

## 5. 最小可用示例（可直接运行）

目录：

```text
<work>/.pi-cpp/plugins/hello/
├── package.json
└── index.ts
```

`package.json`（可选；不写时也能通过根 `index.ts` 发现）：

```json
{
  "name": "hello-plugin",
  "version": "0.1.0",
  "pi-cpp": { "plugins": ["index.ts"] }
}
```

`index.ts`：

```ts
import { definePlugin, schema, createAbortController } from "pi-cpp";

export default definePlugin({
  name: "hello",
  setup(api) {
    api.registerFlag("hello-prefix", {
      description: "Prefix used by the hello tool",
      type: "string",
      default: "hi",
    });

    api.on("session.start", (event, ctx) => {
      ctx.log("hello plugin loaded (reason=" + String(event.reason || "startup") + ")");
    });

    api.registerTool({
      name: "hello_echo",
      description: "Echo text with a prefix and the current cwd",
      parameters: schema.object({ text: schema.string() }, ["text"]),
      async execute(input, ctx) {
        const prefix = api.getFlag("hello-prefix") || "hi";
        const file = "hello-output.txt";
        ctx.fs.writeText(file, prefix + ":" + input.text);
        const out = await ctx.exec("printf ok", { timeoutMs: 5000 });
        return {
          text: ctx.fs.readText(file) + " (" + out.stdout.trim() + ")",
          details: { cwd: ctx.cwd, bytes: ctx.fs.stat(file).size },
        };
      },
    });

    api.registerCommand("hello-cmd", {
      description: "Show a notification and start a prompt",
      argumentHint: "<name>",
      handler: async (args, ctx) => {
        const name = args.trim() || "world";
        ctx.ui.notify("Hello, " + name + "!", "info");
        return "Say hello to " + name;
      },
    });

    api.registerShortcut("ctrl+alt+h", {
      description: "Notify from hello plugin",
      handler: (ctx) => {
        ctx.ui.notify("shortcut fired", "info");
      },
    });
  },
});
```

运行与预期：

```bash
pi-cpp --mode rpc --approve --cwd <work> --agent-dir <agent_dir>
```

1. 发送 `{"id":"1","type":"get_plugins"}`：返回 `loaded: 1`，`plugins[0]` 为
   `name: "hello"`、`status: "loaded"`、`scope: "project"`、`path` 指向 `hello/index.ts`。
2. 发送 `{"id":"2","type":"prompt","message":"/hello-cmd Bob"}`：先收到
   `extension_ui_request`（`method: "notify"`），随后以 `"Say hello to Bob"` 作为用户 prompt 继续运行。
3. 让模型调用 `hello_echo`（或由 `/hello-cmd` 后的对话触发）：工具结果文本为
   `hi:<text> (ok)`，并在 cwd 下生成 `hello-output.txt`。
4. 启动时 stderr 出现 `pi-cpp: plugin: hello plugin loaded (reason=startup)`。

## 6. 诊断、日志与测试

- **stderr 日志**：`ctx.log()`/`api.log()` 输出 `pi-cpp: plugin: <message>`；加载失败、跳过、重名
  注册、未信任忽略等也带 `pi-cpp: plugin:` 前缀。
- **运行时诊断**：RPC `get_plugins` 返回 `{loaded, plugins:[{name,path,scope,project,status,loadMs,error?}], cache:{transpileFiles,transpileCacheHits,bytecodeHits,bytecodeWrites}}`
  （`src/runtime/src/rpc.cpp:6398`）。`status` 为 `loaded` / `failed` / `skipped`。
- **静态检查**：`pi-cpp plugins list|info|validate [--json]` 与 `pi-cpp doctor` 的 `plugins` 检查
  （`src/runtime/src/packages_cli.cpp:1360`、`src/runtime/src/ecosystem_cli.cpp:1600`），只做文件/清单
  发现，不执行插件代码；未受信任项目的 `.pi-cpp/plugins` 给出 warning/忽略诊断。
- **加载 profiling**：`PI_CPP_PLUGIN_PROFILE=1` 输出 discover/setup/bootstrap/import/apply/snapshots、
  TS 转译/字节码缓存命中与最慢插件耗时（`src/runtime/src/plugins/plugin_host.cpp`）。
- **缓存**：TS 转译与 QuickJS 字节码位于 `<agentDir>/cache/plugins/`，按源码内容 hash 与格式版本
  寻址；修改源码后自动失效，不需要手动清缓存。
- **测试套件**：`ctest -R '^(plugins|rpc_conformance|api_docs)$'`；`tests/test_plugins.cpp` 覆盖自有
  插件 API、`ctx.fs`/`exec`/`http`/`session`、运行时 prelude 全局、看门狗、异步宿主调用、信任门控、
  失败隔离与缓存失效；
  `tests/rpc_test.py::test_plugin_api_v2`、`test_plugin_diagnostics`、`test_plugin_session_persistence`、
  `test_plugin_host_bridge_commands`、`test_plugin_hook_semantics`、
  `test_plugin_flags_shortcuts_active_tools` 等覆盖 RPC 端到端行为。`api_docs`（`scripts/check_api_docs.py`）
  校验 RPC/CLI/插件 API/斜杠命令文档清单与代码一致。

## 7. 限制与安全边界

- 插件在本进程内以**当前用户权限**运行；宿主 API 白名单是协议边界，不是安全沙箱。不要运行
  不可信来源的插件，尤其是项目插件（应只在受信任项目启用）。
- 不提供：Node 内置模块/`node_modules` 依赖安装、pi SDK/旧扩展 API 兼容、自定义渲染组件/编辑器协议、
  虚拟模型路由、交互式子进程句柄（`ctx.exec` 的 stdin 只在启动时写入一次）、worker 线程、插件间
  通信。旧桥接中的渲染/补全/编辑器/自定义 UI 钩子已移除；对应 RPC 命令仅保留协议形状并返回确定性
  默认值（不会调用插件）。以上扩展方向的需求评估与设计草案见
  [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)（当前无明确需求，暂不实现）。
- `ctx.fs` 可读写当前用户可访问的任意路径，相对路径以 cwd 为基准；不会做目录沙箱限制。
- `ctx.exec` 在 POSIX 使用 `/bin/sh -c` 或 `argv` 直接执行；Windows 使用 `_popen`（shell 输出合并到
  stdout，流式进度/取消/超时等待受平台实现限制）。外部 kill 信号退出码为 `128 + signal`，超时为 `124`。
- `ctx.http.fetch` 使用 libcurl，继承进程代理配置；缓冲式响应整体读入内存，大响应请用 `stream: true`。
- `ctx.ui` 的交互式方法在非交互/RPC 模式由客户端应答驱动；`confirm`/`select`/`input`/`editor`
  超时或取消时返回 `false`/`undefined`。无 UI 能力时交互方法直接返回默认空值。
- `ctx.session` 写入仅在会话激活时生效；`getEntries()` 返回最近一次宿主快照，刚通过
  `appendEntry()` 写入的条目可能在下一次快照刷新后才可见。
- 插件回调里长时间同步阻塞会占用 JS 线程并触发看门狗（默认 30 s）；大量 I/O 应使用 `await
  ctx.exec`/`ctx.http.fetch` 或拆分到多次回调。
- 具体 API 的限制与源码位置见 [`plugin-api.md`](plugin-api.md)。
