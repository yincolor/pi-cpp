# 插件协议扩展评估与设计（P2）

本页记录对插件协议潜在扩展方向的**需求评估**与**协议设计草案**，对应 [`scope.md`](scope.md) §2 L3
与 [`plugins.md`](plugins.md) §7。结论：截至 2027-01-02，检索当前代码、测试、夹具与文档后，
**没有任何一项存在可验证的真实需求**，因此本轮不向插件公共契约新增能力；`pi-cpp` 插件 API 保持
v0.2，以下仅作为未来进入 L1 前的设计与验收依据。

## 1. 评估方法

- 检索范围：`src/runtime/src/rpc.cpp`、`src/runtime/src/plugins/*`、`resources/plugins/*`、
  `tests/test_plugins.cpp`、`tests/rpc_test.py`、`tests/fixtures/rpc/*`、`docs/*`、`ToDo.md`。
- 需求判定标准（满足任一才考虑实现）：
  1. 有明确的真实使用场景/调用方（测试、示例、集成方或可复现工作流）；
  2. 现有 `pi-cpp` 插件 API 无法以可接受方式完成该场景；
  3. 不破坏现有插件 API/PiCpp.js/RPC 协议兼容性；
  4. 能在 L1 内提供清晰的生命周期、错误模型与可自动化验收。
- 现状：`ctx.ui` 已提供 `notify`/`confirm`/`select`/`input`/`editor`/状态/widget/编辑器文本；
  `ctx.exec` 提供一次性 stdin、流式输出、取消与超时；`ctx.http.fetch` 支持流式响应与取消；
  插件回调运行在单一 QuickJS loop 线程，宿主异步 op 不阻塞定时器/其他回调；RPC 渲染/补全/
  编辑器桥命令仅为协议兼容返回固定默认值。

## 2. 评估结论总览

| 方向 | 现有能力/缺口 | 检索到的真实需求 | 本轮决策 |
| --- | --- | --- | --- |
| 自定义渲染组件 | 无插件渲染注册；RPC `render_message`/`render_entry`/`render_tool`/`transform_markdown` 返回默认值；TUI 仅行式渲染/Markdown | 无：无测试/示例/集成方使用渲染钩子；P1 已确认并移除旧桥接 | 暂不实现，保留协议形状；设计草案见 §3.1 |
| 自定义编辑器协议 | `ctx.ui.editor()` 仅文本输入/提交；无按键事件、光标/选区状态、自定义组件 | 无：现有插件仅使用 `ctx.ui.editor` 文本能力；TUI 是行式输入 | 暂不实现；设计草案见 §3.2 |
| 虚拟模型路由 | `api.registerProvider` 可注册静态 provider/model；请求级 `provider.before_request` 可改 payload 但不能按请求选物理模型/记录路由 | 无：使用 `models.json` + 多 provider 即可满足现有场景；无路由规则/状态条目需求 | 暂不实现；设计草案见 §3.3 |
| 交互式子进程句柄 | `ctx.exec` 支持一次性 `input`、输出流、cancel、timeout；无持续 stdin 写/关闭/信号/多路复用 | 无：现有插件通过一次性命令/HTTP 完成任务；无交互式 REPL/长驻进程插件样例 | 暂不实现；设计草案见 §3.4 |
| worker 线程 | 所有插件回调单 JS 线程串行；CPU 长任务受看门狗限制；codemode 已有独立 QuickJS worker（仅脚本执行） | 无：重 I/O 由宿主异步 op 解决；无插件 CPU 密集计算或并行回调需求 | 暂不实现；设计草案见 §3.5 |
| 插件间通信 | 无跨插件总线；可通过会话条目、工具、命令、事件间接协作 | 无：没有多插件协作测试或文档用例 | 暂不实现；设计草案见 §3.6 |

> 说明：RPC `render_message` 等与 `autocomplete_*`/`editor_*`/`custom_ui_*` 命令继续保留，调用返回
> 确定性默认值（见 [`api-reference.md`](api-reference.md) §1.2 与 [`plugin-api.md`](plugin-api.md) §6）。
> 它们不属于插件公共契约，未来若实现对应协议将复用这些命令名与事件名。

## 3. 协议设计草案（未实现）

统一约束（适用于全部方向）：

- 新增能力必须通过 `pi-cpp` 模块显式导出/注册，不恢复 Node/pi 兼容层与隐式全局。
- 新增宿主能力走现有同步/异步宿主桥（`pluginHost.call`/`callAsync`），不新开 RPC 控制通道。
- 任何涉及 UI/渲染的往返使用现有 `extension_ui_request`/`extension_ui_response` 或新增文档化
  RPC 事件；不得要求客户端理解未文档化内部结构。
- 所有新 API 必须有 `tests/test_plugins.cpp` 行为测试、`tests/rpc_test.py` 端到端测试、文档更新与
  `scripts/check_api_docs.py` 覆盖。
- 看门狗、单线程模型与项目信任门控保持生效；新增线程/子进程须纳入 `shutdown()` 回收。

### 3.1 自定义渲染组件

- **触发条件**：出现需要插件富文本/组件渲染且行式文本（`ctx.ui.notify`/`setWidget`/消息内容）无法
  满足的真实插件，同时 RPC 客户端愿意消费结构化渲染描述。
- **建议 API**（v0.3 候选）：`api.registerMessageRenderer(customType, { render(message, options) })`、
  `api.registerToolRenderer(toolName, { call?, result? })`、`api.transformMarkdown(fn)`；返回结构化的
  行/块描述（`{kind:"text"|"lines"|"image"|"component", ...}`），而非直接访问 TUI 对象。
- **宿主协议**：`render_message`/`render_entry`/`render_tool`/`transform_markdown` 调用插件回调，
  经现有请求/响应形状返回渲染树；失败回退为默认文本渲染并记录诊断。TUI 先支持文本/行块，
  组件/图片块按客户端能力降级。
- **限制**：渲染不得执行阻塞 I/O；受看门狗预算约束；不可修改会话/工具状态（只读视图）。
- **验收**：插件注册自定义 `customType` 渲染、未知类型回退、非法返回值回退、RPC 字段兼容旧客户端、
  看门狗超时恢复、`api_docs` 与 README/API 参考更新。

### 3.2 自定义编辑器协议

- **触发条件**：插件需要在 TUI/RPC 输入框中实现非纯文本交互（补全、模式切换、结构化表单）。
- **建议 API**（v0.3 候选）：`api.registerEditor({ initial, onKey?, onChange?, onSubmit? })` 或
  `ctx.ui.setCustomEditor(component)`；状态以 JSON 序列化传递（`lines`/`cursor`/`selection`/`data`），
  按键事件经 `editor_input` 传递，渲染经 `render_editor` 返回行/块。
- **宿主协议**：复用 `render_editor`/`editor_input`/`terminal_input` 命令；仅当插件注册了编辑器时
  启用，否则保持当前默认空实现（不破坏兼容）。客户端取消/超时释放插件侧会话状态。
- **限制**：不提供任意终端转义输出；一次仅一个活动自定义编辑器；按键往返有超时与看门狗预算；
  非 TUI 客户端可忽略或降级为文本 `ctx.ui.editor`。
- **验收**：注册/注销、按键往返、渲染更新、提交/取消、超时清理、无注册时保持默认响应、并发请求
  拒绝/排队策略、相关测试与文档。

### 3.3 虚拟模型路由

- **触发条件**：需要用单一模型选择按请求路由到不同物理模型/思考级别（按成本、任务或会话状态），
  且仅靠 `models.json` + provider 无法表达。
- **建议 API**（v0.3 候选）：`api.registerVirtualModel({ provider, id, name, route(request) })`，
  `route` 接收 `{messages, systemPrompt, tools, sessionId, modelId}` 返回
  `{provider, modelId, thinkingLevel?}`（同步校验/异步清理可选）；`api.unregisterVirtualModel`。
- **宿主行为**：模型解析阶段识别虚拟模型；每次请求前调用 `route` 并校验目标 chat 模型存在且未禁用；
  实际物理 provider/model/thinking 记录在 assistant 消息/用量与会话路由状态条目中；失败 fail-closed
  返回错误，不静默回退。
- **限制**：路由仅能选择已配置的物理模型（不动态创建 provider 能力）；不能修改消息内容（用现有
  `provider.before_request`）；路由状态条目需版本化并纳入会话导入/导出/导出 HTML。
- **验收**：注册/注销、路由选择与校验、禁止路由到自身循环、路由状态持久化与恢复、错误事件/响应、
  `ctx.models` 与工具选择兼容、会话统计正确、测试与文档。

### 3.4 交互式子进程句柄

- **触发条件**：插件需要启动长驻子进程并持续读写 stdin、发送信号或复用进程（当前 `ctx.exec` 仅
  启动时写入一次 stdin 并等待结束）。
- **建议 API**（v0.3 候选）：`const proc = await ctx.spawn(command|argv, options)` 返回
  `{pid?, write(text), writeBytes(bytes), closeStdin(), kill(signal?), onStdout(cb), onStderr(cb),
  wait()}`；`signal`/`cwd`/`env` 选项与 `ctx.exec` 一致；默认不继承敏感环境变量。
- **宿主协议**：新增异步 op（`plugin.spawn.start/write/close/kill/wait`）与输出 chunk 事件，复用
  `AsyncOpState` 取消/`keepAlive` 模式；进程归宿主统一回收，宿主退出/插件 reload 时终止所有句柄。
- **限制**：需要背压（有界缓冲，写满时 Promise 等待）与输出大小上限；Windows 使用 `_popen` 无法提供
  完整双向 stdin/信号，应该能力不可用并明确报错；不提供 PTY。
- **验收**：双向读写、大输出背压、退出码/信号、取消/超时、reload/宿主关闭清理无僵尸进程、错误分支、
  测试与文档；Windows 平台明确限制测试。

### 3.5 worker 线程

- **触发条件**：插件存在 CPU 密集计算/长同步任务，导致看门狗超时或阻塞其他插件回调，且宿主异步
  线程无法覆盖（例如纯 JS 计算）。
- **建议 API**（v0.3 候选）：`const worker = api.createWorker(modulePath, { memoryLimitMb? })`；
  独立 QuickJS worker（复用 codemode worker 模式：独立 `JsLoop`、内存上限、超时/中断、`postMessage`/
  `onMessage`、`terminate()`）；worker 内可用精简运行时 prelude，但不直接访问宿主 `ctx`，需经消息
  请求宿主能力。
- **限制**：消息 JSON 序列化（structured clone 子集）；不共享宿主内存/闭包；单 worker 内存与 CPU
  配额受控；worker 文件需通过插件加载与信任检查；明确 `terminate` 与 `shutdown` 回收。
- **验收**：创建/消息/终止/内存与 CPU 限制、崩溃隔离、重载/关闭回收、无泄漏、测试与文档。

### 3.6 插件间通信

- **触发条件**：多个插件需要显式发现彼此或订阅命名事件/共享状态，而通过宿主事件与会话条目无法
  清晰表达。
- **建议 API**（v0.3 候选）：`api.events.emit(name, payload)` / `api.events.on(name, handler)`（仅插件
  命名空间内广播，带插件身份与命名空间前缀）或显式 `api.getPluginService(name)` 注册/发现协议；
  不暴露任意全局对象。
- **宿主协议**：事件分发在插件 JS 线程串行执行；异步处理器不阻塞发射方超过预算；错误隔离并记录
  诊断；不持久化插件间消息（需要持久化用 `ctx.session`）。
- **限制**：名称冲突/命名空间规则、payload 大小上限、订阅生命周期随 reload 清理、避免形成隐式
  依赖导致启动顺序不确定。
- **验收**：同命名空间收发、跨命名空间隔离、取消订阅、异常隔离、重载清理、payload 限制、文档与测试。

## 4. 兼容性与后续流程

- 任何方向落地前先更新 [`scope.md`](scope.md) 对应 L3 条目与本文档状态，再更新
  [`plugins.md`](plugins.md)、[`plugin-api.md`](plugin-api.md)、[`api-reference.md`](api-reference.md)。
- 旧字段/事件不删除；新增能力默认不启用或需要插件显式注册；未注册时保持现有默认行为。
- 若未来需求出现，建议优先级：插件事务/状态协作（§3.6 轻量事件）> 子进程句柄（§3.4）> 渲染（§3.1）
  = 编辑器（§3.2）> 虚拟模型（§3.3）> worker（§3.5）；最终以真实用例与验收成本决定。
