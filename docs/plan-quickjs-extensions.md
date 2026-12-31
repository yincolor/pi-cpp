# 整改方案：引入 QuickJS，直接兼容 pi-agent 扩展（替换自研可执行扩展协议）

> 状态：**方案已定稿（2026-12-25）；M0–M5 主体、M2-B/C 余项、M3-B 网络/worker、Node API 多批补全及
> 真实 npm 抽样/pi-mcp-adapter 完整链路已完成（2026-12-26 更新）；后续按 ToDo.md “下面的计划”推进**。本文档是实施方的主要依据。
> M2 实现说明见 `docs/pi-extensions.md`。
> 实施进度见 §9 各项前的标记与 `Done.md`。
> 涉及文档：`Goal.md`、`ToDo.md`、`GAPS.md`、`docs/extensions.md`、`docs/extension-events.md`
> 已按本方案同步更新。
>
> 用户决策（2026-12-25 确认）：① 旧协议文档与代码归档到 `tmp/废弃自研协议/`，不删除；
> ② 不做 pi-rust native 协议（目标仅对齐原版 pi-agent 插件扩展）；③ node 后端 M5 可选（同意）；
> ④ TS 转译直接用 C++ 实现为 `third_party/ts-strip/` 独立库，确保语义等价并加大测试。

## 1. 决策与背景

- **原方案**：pi-cpp 使用「自有可执行扩展协议」——`extension.json` manifest + 外部可执行程序
  stdio 行分隔 JSON-RPC（`tool/call`、`wrapper/before|after`、`command/execute`、`ui/*`、`event/*`），
  明确不做 TS/JS 扩展运行时。
- **新方案**：学习 pi-rust（`tmp/pi-rust-0.13.9`）的做法，引入内嵌 QuickJS 运行时，
  **直接兼容 pi-agent（pi 1.11，`tmp/pi-1.11.0`）的 TS/JS 扩展**；废弃并删除自研可执行扩展协议。
- 理由：自研协议没有任何存量生态，扩展需专门为 pi-cpp 编写；pi-agent 扩展生态已有
  pi-rust 用 QuickJS 跑通的先例（pi-rust 已解决“无 Node 环境下跑 pi 扩展”的全部关键问题），
  跟随其架构能以最小探索成本获得真实扩展兼容性。
- 目标：真实 pi-agent 扩展（TypeScript 源码、`package.json` `pi.extensions` 清单、
  `@earendil-works/pi-ai`/`pi-agent-core`/`pi-tui`/`typebox` 虚拟模块）不经修改（或少量修改）
  即可在 pi-cpp 上加载运行。

## 2. 参考实现分析（已核实）

### 2.1 pi-rust 的整体架构

| 层 | 位置（pi-rust 0.13.9） | 说明 |
| --- | --- | --- |
| QuickJS 引擎 | `cmake/quickjs.cmake`（FetchContent 上游 quickjs-ng v0.16.2） | **quickjs-ng**（MIT，社区维护版），现使用上游原版无本地补丁；自带 CMakeLists，纯 C99（历史：早期曾临时复用 pi-rust 补丁版） |
| JS 运行时 crate | `crates/pi-js/` | QuickJS 封装：事件循环/定时器、阻塞调用（`blocking_with`）、中断、CJS/ESM 解析（`resolve/`、`modules/`）、TS 转译（oxc，`transpile/`）、可选的真实 Node 后端（`node_backend/`） |
| Node 内建模块 | `crates/pi-js/src/js/*.js` + `src/node/*.rs` | Node 22 内建模块重实现：JS 层从 Node stdlib 移植（MIT），原生层用 Rust；不支持 API 抛 `ERR_PI_UNSUPPORTED`（`unsupported.rs` 维护 UNSUPPORTED_APIS / DIFFERENCES 两张表） |
| 扩展宿主 | `crates/pi-coding-agent/src/extensions/` | 虚拟模块表（`modules.rs`）、48 个 host JS 模块（`js/*.js`）、宿主操作分发（`ops*.rs`：`ext.sync`/`ext.async`）、`ExtensionRunner`（每会话一个 JS runtime）、registry 快照、loader（`loader.rs`）、backend 选择（`backend.rs`）、上游 MIT JS vendoring（`vendor.json.gz` + `vendor.rs`） |
| 原生扩展协议 | `docs/extensions/native-protocol.md` | pi-rust 自己的 native 扩展协议；**pi-cpp 不做**（用户已确认，目标仅对齐原版 pi-agent 插件扩展能力） |

关键机制（pi-cpp 将照搬的）：

1. **桥接模式**：host JS 模块是纯 JS（`js/bridge.js` 定义 `call(op, ...)` →
   `piHost.call("ext.sync", op, ...args)` / `piHost.call("ext.async", ...)`）；C++ 侧只需实现
   一个通用 host function + 按 op 名分发表。op 名与参数格式直接对齐 pi-rust `ops*.rs`，
   因此 pi-rust 的 host JS 文件可几乎原样复用。
2. **虚拟模块表**（对齐上游 `virtual-modules.ts`）：`typebox`(+`compile`/`value`)、
   `@earendil-works/pi-ai`(+`compat`/`models`/`oauth`/`providers/all`)、`pi-agent-core`、
   `pi-tui`、`pi-coding-agent`，以及 `@mariozechner/*` 别名。其中 typebox/pi-tui/pi-agent-core
   等以**上游 MIT 源码 vendored** 形式提供，host JS 模块只做 re-export + 宿主桥。
3. **loader**（对齐上游 `loader.ts`）：目录入口 = `package.json` 的 `pi.extensions` 数组，
   否则 `index.ts`/`index.js`；扩展目录扫描 = 直接 `*.ts`/`*.js` 文件、子目录 index、
   子目录 package.json 声明；`pi.native` 清单**不做**（检测到时输出「不支持」诊断）。
4. **ExtensionRunner**：每个会话一个 JS runtime；扩展发布 registry 快照
   （tools/commands/flags/shortcuts/renderers/handlers）；会话切换/`/reload` 时重建 runner；
   事件按处理器 Map 分发。
5. **backend 选择**：`--extension-runtime quickjs|node|auto`（默认 auto：QuickJS 优先、加载失败
   回退系统 Node；`quickjs`/`node` 严格模式）。pi-cpp 先做 quickjs，`node` 后端列入 M5 可选。
   后续策略（2026-12-25 用户确认）：QuickJS 只维护最小常用 Node 兼容层，不追求 100% Node API；
   复杂扩展由系统 Node 兜底。

### 2.2 pi 1.11 扩展 API 面（兼容目标）

- 入口：TS/JS 模块，`export default` 一个 `Extension`（`handlers`/`tools`/`commands`/
  `flags`/`shortcuts`/`messageRenderers`/`toolRenderers`/`markdownTransformer`/`entryRenderers`）。
- `ExtensionContext`：`ui`、`mode`、`hasUI`、`cwd`、`sessionManager`(只读)、`modelRegistry`、
  `model`、`scopedModels`、`thinkingLevel`、`isIdle()`、`isProjectTrusted()`、`signal`、
  `abort()`、`hasPendingMessages()`、`shutdown()`、`getContextUsage()`、`compact()`、
  `getSystemPrompt()`。
- `ExtensionCommandContext` 扩展：`newSession()`、`fork()`、`navigateTree()`、
  `switchSession()`、`reload()`；`ReplacedSessionContext`：`sendMessage()`、`sendUserMessage()`。
- 工具：`defineTool`（parameters/schema、`exposure` direct|model-only|codemode|deferred|hidden、
  `namespace`、`prepareArguments`、`prepareLoadout`、`reachesTools`、`directCallError`、
  `renderCall`/`renderResult`/`renderShell`、`outputSchema`、`constrainedSampling`、
  `annotations`、`execute()` + `ExtensionToolContext.executeTool()`（嵌套工具）。
- 事件：40+ 事件类型（session 生命周期、agent/turn/message/tool、provider 请求/响应、
  compaction、tree、boundary、input、userBash、trust、resources、mcp 变更、UI prompt、
  model/thinking 选择、cache warming 等）。
- UI：`ExtensionUIContext`（select/confirm/input/editor/notify/setStatus/setWidget/setTitle/
  setEditorText + custom 组件、autocomplete、editor factory、terminal input handler、
  working indicator、overlay、clipboard）。
- 发现：`cwd/.pi/extensions/`、`agentDir/extensions/`、packages（`package.json` `pi.extensions`）。

## 3. pi-cpp 目标架构

```
build/_deps/pi_quickjs_external-src/ ← FetchContent 拉取的上游 quickjs-ng v0.16.2（cmake/quickjs.cmake）
src/runtime/src/js/                  ← 新 C++17 层（建议命名 pi-cpp-js）
  js_runtime.{hpp,cpp}               QuickJS RAII 封装：runtime/context、pi::ai::Json ⇄ JSValue、
                                     中断（JS_SetInterruptHandler ← CancelToken）、全局对象/宿主函数
  js_module.{hpp,cpp}                模块加载：ESM + CJS（含 require-ESM 补丁路径）、
                                     虚拟模块表、相对路径解析、字节码编译（可选）
  js_loop.{hpp,cpp}                  事件循环线程：timers、JS_ExecutePendingJob、
                                     阻塞调用（等价 rquickjs blocking_with：任务队列 + condition_variable）、
                                     async op 结果回填（promise resolve/reject）
  js_ts_transpile.{hpp,cpp}          TS 转译（见 §5）
src/runtime/src/pi_ext/              ← pi-agent 扩展宿主（替代 extensions.{hpp,cpp}）
  pi_ext_host.{hpp,cpp}              ExtensionRunner 等价物：每会话一个 runtime/线程、registry、
                                     ui handler、事件分发、provider 钩子、虚拟模型（后续）
  pi_ext_loader.{hpp,cpp}            发现/清单（package.json pi.extensions / index / 目录扫描 /
                                     pi.native 解析占位）+ trust 门控 + 诊断
  pi_ext_registry.{hpp,cpp}          注册表快照（tools/commands/flags/shortcuts/renderers/handlers）
  pi_ext_ops.{hpp,cpp}               ext.sync / ext.async 分发（op 名对齐 pi-rust ops*.rs）
  pi_ext_ops_session.cpp / _ui / _host / _sdk / _ai / _builtins ...   按域拆分的 op 实现
  pi_ext_events.{hpp,cpp}            事件总线：订阅 → 上游事件名 → C++ 侧 AgentEvent/session 事件源
  pi_ext_tools.{hpp,cpp}             工具注册 → pi::agent::ToolPtr；execute/update 回调、
                                     nested executeTool、wrapper API（wrapToolDefinition）
  pi_ext_commands.{hpp,cpp}          slash 命令注册/执行 → RPC prompt 分发
  pi_ext_provider.{hpp,cpp}          provider/api 替换、virtualModel register（M4）
resources/pi_ext_js/                 ← vendored JS（嵌入二进制，CMake bin2c 生成 .cpp）
  node/                              Node 内建 JS 层（适配自 pi-rust crates/pi-js/src/js/*.js）
  host/                              host JS 模块（适配自 pi-rust extensions/js/*.js）
  vendor/                            上游 MIT 源码：typebox/build、pi-tui/src、marked、partial-json、
                                     pi-ai utils、pi-agent-core/src（自 tmp/pi-1.11.0/packages/ 提取）
  unsupported.js                     ERR_PI_UNSUPPORTED / DIFFERENCES 表（对齐 pi-rust unsupported.rs）
```

数据流：

- 加载：`PiExtHost::load()` → loader 收集入口文件 → runner 线程启动 QuickJS →
  逐文件 TS 转译（磁盘缓存）→ ESM 导入 → 扩展 `export default` 安装 → 发布 registry 快照。
- 工具调用：Agent 经 `beforeToolCall/afterToolCall` 与 `tools()` 接入（与现在相同位置）；
  扩展工具 execute 通过阻塞调用进 runner 线程执行 JS；流式 update 走 `tool_execution_update`
  事件或 `onUpdate` 回调桥。
- 事件：C++ 侧现有事件源（`RpcServer::onAgentEvent`、session 生命周期、model/thinking 变更等）
  改投递到 `pi_ext_events` 按上游事件名分发（替换现在的 `emitEvent("event/<name>")`）。
- UI：扩展调用 ui op → `PiExtHost::uiHandler` → 现有 RPC `extension_ui_request` /
  `extension_ui_response` 线协议与 TUI 渲染（线协议保持不变，减少改动面）。
- 每会话重建：session 切换 / fork / clone / reload 时销毁旧 runner、构建新 runner
  （等价现在的 `session_shutdown`/`session_start` 生命周期，但事件语义对齐上游）。

## 4. Vendoring 清单与许可

全部在 `third_party/` 或 `resources/pi_ext_js/` 内复制，构建全程离线：

| 内容 | 来源 | 许可 | 说明 |
| --- | --- | --- | --- |
| quickjs-ng | GitHub quickjs-ng v0.16.2 tarball（`cmake/quickjs.cmake` FetchContent，SHA256 锁定） | MIT | 上游原版无补丁；配置阶段下载，缓存于 `build/_deps`；用其 CMakeLists 编静态库 |
| Node 内建 JS 层 | `tmp/pi-rust-0.13.9/crates/pi-js/src/js/*.js` | MIT（Node stdlib 衍生） | 仅需适配其 native binding 调用点（见 §6） |
| host JS 模块 | `tmp/pi-rust-0.13.9/crates/pi-coding-agent/src/extensions/js/*.js`（48 个） | MIT | 依赖 op 名对齐即可复用 |
| 上游 vendored JS | `tmp/pi-rust-0.13.9/crates/pi-coding-agent/src/extensions/vendor.json.gz` 内文件清单（typebox、pi-tui、marked、partial-json、pi-ai utils、pi-agent-core） | MIT | 可直接解包复用，或从 `tmp/pi-1.11.0/packages/{agent,tui,ai}` 提取等价源码 |
| UNSUPPORTED_APIS 表 | `tmp/pi-rust-0.13.9/crates/pi-js/src/unsupported.rs` | MIT | 转成 `unsupported.js`/C++ 表 |
| ts-strip（自研） | 本仓库 `third_party/ts-strip/` 新建 | 自研（算法参照 ts-blank-space，MIT 思路） | C++17 TS 类型剥离库，见 §5 |

注意事项：

- FetchContent 拉取的 quickjs-ng 源码自带 LICENSE；`resources/pi_ext_js/` 附 `LICENSES.md`
  记录每个来源与许可（Node stdlib、quickjs-ng、typebox、pi-tui、pi 1.11 MIT、pi-rust MIT）。
- pi-rust 的 host JS 与 node JS 与 Rust 绑定耦合点必须替换为 C++ 等价物：
  - `internalBinding('...')` / pi-rust 原生调用 → C++ 侧注册同名 binding 函数；
  - `ext.sync`/`ext.async`（`piHost.call`）→ C++ 注册 `piHost` 对象；
  - 无法等价实现的 native 功能先按 `ERR_PI_UNSUPPORTED` 处理并登记 DIFFERENCES。

## 5. TS 转译方案（用户已确认：直接用 C++ 编写）

约束：pi-rust 用 oxc（Rust-only），不可用；运行时不允许依赖 Node；构建不联网。

**方案（两级，均已定案）：**

1. **bundled SDK 源码（typebox/pi-tui/pi-agent-core/pi-ai utils）在 vendor 时一次性预转译**：
   开发机用一次性脚本（node + tsc，或直接借用 pi-rust 已转译产物）生成纯 JS 提交进仓库；
   终端用户构建不需要任何 TS 工具。pi-rust 的 `vendor.json.gz` 里 typebox 已是 JS
   （`typebox/build/index.mjs`），pi-tui/pi-agent-core 是 TS——若 pi-rust 仓库内有转译缓存
   可用则直接取，否则开发机脚本一次性生成。
2. **用户扩展代码在运行时转译：自研 C++17 库 `third_party/ts-strip/`**（用户指定「直接引入
   C++ 编写，做成单独库放 third_party/，确保语义等价，多做测试」）：
   - 算法参照 ts-blank-space（词法状态机剥离类型注解，无语义变换）；接口：
     `std::optional<std::string> strip(const std::string& ts, std::string& diagnostics)`，
     剥离失败返回 nullopt 并给出行列号诊断；库自身不依赖 QuickJS（可单测）。
   - 转译结果按内容哈希缓存到 `<agentDir>/cache/pi-ext-js/<hash>.js`（目录 0700，
     与 pi-rust cache_dir 策略一致）；`js_ts_transpile.{hpp,cpp}` 只做缓存与接线。
   - **语义等价验证（重点，测试量要足）**：
     - 单测覆盖 TS 剥离规则全集：类型注解/interface/type/enum/namespace/declare/
       implements/参数属性/`!`/`as`/泛型/可选链与空合/模板字符串/注释与正则歧义等；
     - 差分语料：从 `tmp/pi-1.11.0` 与 `tmp/pi-rust-0.13.9` 抽取真实 TS 源文件
       （扩展/工具/pi-tui 组件等）作为语料，开发期用 `tsc`/ts-blank-space 生成期望输出
       commit 进测试夹具，`ctest` 逐文件对比剥离结果（含错误用例的行列号诊断）；
     - 运行时等价测试：剥离产物在 QuickJS 上加载执行的行为与 pi-rust（oxc）产物一致
       （抽样断言）。
   - 明确不支持：JSX、decorator 语义、const enum 内联等（登记 DIFFERENCES；扩展生态基本用不到）。

## 6. Node 内建模块分级

pi-rust 的 Node 兼容是最大工程面。按扩展真实依赖分级实施：

- **M3-A（地基，几乎所有扩展依赖）**：`console`、`process`（env/cwd/argv/versions/platform/
  nextTick/exit/hrtime）、`timers`、`events`、`buffer`、`path`、`url`、`querystring`、`util`
  （promisify/inspect/types）、`string_decoder`、`errors`、`assert`、`os`（常用子集）、
  `perf_hooks` 子集、`stream` 最小实现（供 fs/fetch 使用）、`fs`+`fs/promises`（read/write/
  append/readdir/stat/mkdir/rm/exists/realpath/utimes/chmod 等常用子集）、`fetch`/`Headers`/
  `FormData`/`Request`/`Response`/`TextEncoder`/`TextDecoder`（后端复用 pi-cpp HTTP 客户端）、
  `crypto` 子集（randomBytes/createHash/Hmac/pbkdf2/timingSafeEqual；后端 OpenSSL 或 vendored
  轻量实现）、`zlib`（gzip/gunzip/deflate/inflate，后端 zlib）。
- **M3-B（常见但非必需）**：`child_process`（spawnSync/execSync 经 reproc；异步 spawn/exec）、
  `worker_threads`（std::thread + 消息传递）、`net`/`http`（如扩展自建 server 才需要）、
  `WebAssembly`（quickjs-ng 无解释器；pi-rust 有 wasm.rs，后续可选）、`sqlite`（后续可选）。
- **其余**：抛 `ERR_PI_UNSUPPORTED`，与 pi-rust `UNSUPPORTED_APIS` 表对齐（差异登记
  DIFFERENCES）。

## 7. pi 虚拟模块与宿主 op 分级

op 名与 pi-rust `ops*.rs` 保持一致，便于复用 host JS：

- **M2-A（最小可用 SDK）**：`createExtension`/`createExtensionAPI`/`createRuntime`（api.js）、
  工具（defineTool/exposure/execute/更新回调/`toolDescriptor` 快照）、命令注册与执行、
  事件总线（订阅 + 基础事件）、`ctx` 基础（cwd/mode/hasUI/isIdle/abort/shutdown/model/
  thinkingLevel/isProjectTrusted/getSystemPrompt）、UI 现有 9 方法（ops_ui）、
  typebox 三模块、`pi-ai` 基础（message/tool result 类型工具函数）。
- **M2-B（会话与高级 ctx）**：`sessionManager` 只读视图、`scopedModels`、`modelRegistry`、
  `getContextUsage`/`compact`、`newSession`/`fork`/`navigateTree`/`switchSession`/`reload`/
  `sendMessage`/`sendUserMessage`（ReplacedSessionContext）、flags、shortcuts、
  provider 钩子（beforeProviderRequest/Headers、afterProviderResponse、providerStream）、
  virtualModel register/unregister、MCP registry 接入、resources 发现、storage、packages API、
  input/userBash/boundary/prompt/steer 事件、嵌套 executeTool、wrapper API
  （wrapToolDefinition）、deferred/codemode 暴露与 tool_search 接线、login bridge（OAuth 升级）。
- **M2-C（渲染与 TUI 深度，✅ 已完成于 M5）**：messageRenderers/toolRenderers/entryRenderers/
  markdownTransformer、autocomplete/editor factory/terminal input handler/working indicator/
  overlay、theme/keybindings 访问、custom UI 组件（TUI 侧实现）。
- `@earendil-works/pi-ai/oauth`：先按 pi-rust 一样给空模块，后续补 OAuth API。

## 8. 旧实现迁移对照表

| 现有能力（extensions.{hpp,cpp}） | 迁移去向 |
| --- | --- |
| `extension.json` + 可执行进程 + JSONL 协议 | **移除**：代码/测试/文档归档到 `tmp/废弃自研协议/`（不删除，见 §10.1）；主线构建与文档不再包含 |
| 工具注册（`tool/call`） | `defineTool` + `tool.execute` op（M2-A） |
| wrapper before/after（allow/deny/modify/modify_result） | 上游 wrapper API（`wrapToolDefinition`，M2-B） |
| 命令（`command/execute`，prompt/handled/error） | `RegisteredCommand` + command op（M2-A） |
| `ui/*` 9 方法 | ops_ui 同名 op；RPC 线协议 `extension_ui_request/response` 保留（M2-A） |
| `events` manifest 订阅 + `event/<name>` 通知 | 上游事件总线按事件名订阅（M2-A/B） |
| 发现目录 `.pi-cpp/extensions`、`.pi/extensions`、agentDir/extensions | 改为上游规则：`cwd/.pi/extensions`、`agentDir/extensions`、packages；`.pi-cpp/extensions` 不再扫描（可在迁移期输出一次性诊断提示） |
| trust 门控 + stderr 诊断 | 保留（作用于项目 `.pi/extensions` 与项目 packages） |
| `extensions list/info/validate` CLI | 改为解析 pi manifest（package.json `pi.extensions` / index 入口）；旧 extension.json 校验逻辑随旧宿主归档 |
| packages `resources.extensions` | 解析包内 `pi.extensions` 声明（对齐上游/pi-rust loader） |
| `get_commands` sourceInfo（source:"extension"） | 保留字段结构，取值对齐上游 `SourceInfo` |
| reservedToolNames（内建工具名保护） | 保留语义，在 registry 合并时校验 |
| `/reload` 生命周期（shutdown/start 事件） | 保留时机，事件语义对齐上游（每会话重建 runner） |
| `examples/packages/pi-squeeze/extensions/pi-squeeze/extension.json` | 迁移为该扩展的 TS 版本（测试夹具） |
| `docs/extensions.md`、`docs/extension-events.md` | 重写为 QuickJS 运行时文档（实施完成后） |

保留不动：RPC `extension_ui_request/response` 线协议与 TUI 渲染、Agent 的
before/after 工具钩子接入点、`--no-extensions`、项目 trust 诊断文本格式。

## 9. 分阶段实施计划（M0–M5）

每阶段必须：构建无告警、ctest 全绿、相关 docs 同步、`Done.md` 追加记录。

- **M0 — 引擎接入与最小封装（✅ 已完成 2026-12-25；来源已更新）**：最初拷贝 quickjs-ng（含 pi-rust 补丁）
  到 `third_party/quickjs`，现改为 `cmake/quickjs.cmake` 通过 FetchContent 获取上游原版 quickjs-ng v0.16.2（约 5.8 MB；根 CMake 以 `QJS_*` 选项
  EXCLUDE_FROM_ALL 接入，静态库目标 `qjs`，不构建 qjs CLI/示例且禁用其 install 规则）；
  新增目标 `pi-cpp-js`（`src/runtime/src/js/js_runtime.{hpp,cpp}`），依赖 `pi-cpp-ai` 与 `qjs`：
  `JsError`/`JsValue`（RAII 引用计数 + copy/move/release/borrow）与 `JsRuntime`
  （runtime/context 生命周期、`eval`/`evalModule`、globalObject、`toJson`/`fromJson`
  遵循 JSON.stringify 语义（undefined/function/symbol 对象省略、数组转 null；BigInt/函数/
  symbol/循环深度拒绝）、`runPendingJobs`、`setTimeout`/`clearTimeout` + `runDueTimers` +
  `runUntilIdle`（含延迟等待）、`requestInterrupt`/`clearInterrupt`（JS 中断处理器）、
  `setMemoryLimit`/`setMaxStackSize`、跨上下文校验）；测试 `tests/test_js_runtime.cpp`
  （目标 `pi-cpp-test-js`，ctest 名称 `js_runtime`）覆盖 eval/JSON 往返/RAII 语义/上下文隔离/
  promise 链/timer 参数与嵌套/clearTimeout/延迟 timer/异常消息与 stack/语法错误恢复/
  JSON 形状语义/BigInt/循环引用/getter 异常/timer 回调异常/interrupt/memory limit/带挂起
  timer 析构/模块评估。
  - 已知限制（M1 范围）：`JsRuntime` 非线程安全（事件循环线程与阻塞调用桥在 M1 的
    `js_loop` 实现）；无模块加载器/虚拟模块表/TS 转译（M1）；Node 内建仅 `setTimeout`/
    `clearTimeout`（M3 补全）；`evalModule` 无 host loader（静态 import 暂不可用）。
- **M1 — JS 运行时层（✅ 已完成 2026-12-25）**：
  - `third_party/ts-strip/`（C++17 独立库 `pi-ts-strip`，接口 `ts_strip.hpp`：
    `strip(source)` / `strip(source, diagnostics)`，保留字节长度/换行/列位置，类型段替换为空格；
    支持类型注解、interface/type alias、declare、泛型/类型参数、`as`/`satisfies`、非空 `!`、
    import/export type、类修饰符/类型参数/implements、`this` 参数、参数属性代码生成等；
    enum/runtime namespace 声明/decorators/import-equals 给出诊断失败；JSX 不支持）。测试
    `tests/test_ts_strip.cpp`（ctest `ts_strip`）：规则单测 + `tests/fixtures/ts-strip/` 10 个
    upstream pi 1.11 真实 TS 文件差分语料（tsc 生成 expected，忽略注释/尾逗号比较代码等价，
    并校验字节长度与换行数不变）。
  - `src/runtime/src/js/js_ts_transpile.{hpp,cpp}`：`TsTranspiler` 封装 ts-strip +
    `<cache_dir>/<sha256(version+source)>.js` 内容寻址磁盘缓存（首次创建目录 0700、临时文件
    rename 原子落盘、失败可降级不写缓存、`.d.ts` 拒绝、诊断带文件名）；测试覆盖首次/缓存命中/
    不同源码新条目/JS 透传/错误诊断。
  - `src/runtime/src/js/js_module.{hpp,cpp}`：`VirtualModules`（addSource/addJson/addAlias/
    canonical/find/names/clear）与 `JsModuleSystem`（每运行时一个，安装 QuickJS module loader）：
    ESM（`JS_LoadModule` + promise/jobs/timers 泵直至完成，支持 top-level await）、
    CommonJS 包装执行（`exports/require/module/__filename/__dirname`、缓存与循环依赖、
    `require` of ESM 走 `JS_RequireModule` 补丁、require JSON 解析）、JSON 默认导出 facade、
    CJS→ESM 默认导出 facade、TS 文件自动转译、虚拟模块源/JSON/别名/虚拟相对路径、
    文件/目录/扩展探测（.js/.mjs/.cjs/.ts/.mts/.cts/.json）、`node_modules` 向上查找、
    package.json `exports`（import/require/node/default 条件、子路径、简单 `*` 模式）/
    `module`/`main`/index、路径归一化与 `resolveSpecifier` 公开接口。测试
    `tests/test_js_module.cpp`（ctest `js_module`）覆盖虚拟源/别名/相对虚拟路径/虚拟 JSON、
    TS 模块与缓存、JSON import/require、CJS 缓存/循环/__filename/__dirname/require ESM/JSON、
    ESM 导入 CJS/JSON、plain `.js` 格式判定、package exports/subpath/主入口/index/向上查找、
    扩展/目录 index 探测、top-level await、缺失/转译/求值/语法错误传播。
  - `src/runtime/src/js/js_loop.{hpp,cpp}`：独立事件循环线程拥有 `JsRuntime`；
    `post`/`runSync`/`callSync<R>`（任务队列 + condition_variable + promise/future 跨线程阻塞调用，
    任务异常回传、同线程直接执行、stop 流程 drain 队列）、定时器唤醒 (JsRuntime wake callback +
    nextTimerDue) 与微任务连续泵、`newPromise(PromiseResolver*)` + 线程安全 `PromiseResolver::
    resolve(Json)/reject(string)`（异步结果回填、重复 settle 忽略、销毁清理）、
    `requestInterrupt()/clearInterrupt()`（外部线程安全的 QuickJS interrupt 标志）、
    `setErrorHandler`（timer/job/plain task 未捕获异常，默认写 stderr）。测试
    `tests/test_js_loop.cpp`（ctest `js_loop`）覆盖跨线程 callSync/post 顺序/线程归属、
    C++ 与 JS 异常回传、timer/嵌套 timer、promise resolve/reject/跨线程 resolve/resolver move/
    重复 resolve、timer 异常 error handler 与恢复、忙循环 interrupt 与恢复、stop 幂等与
    stop 后行为。
  - 已知限制（M2/M3 范围）：无字节码预编译缓存（M5 可选）；无 import attributes / import maps /
    远程 URL；Node 内建模块仍未实现（M3，`node:` 报错）；CJS 被 ESM 导入时仅提供 default export
    （暂无 cjs-module-lexer 式命名导出探测）；TS 路径别名/`paths` 与 `.js` 导入自动映射 `.ts`
    未实现；JSX/decorators/enum/namespace 仍不支持；`JsLoop` 的 resolve/reject 使用 Json 值
    （暂不直接传 JS 闭包/句柄），timer 异常走 error handler 不 reject promise。
- **M2 — 扩展宿主 MVP（✅ 已完成 2026-12-25，M2-A；详见 `docs/pi-extensions.md`）**：
  - `src/runtime/src/pi_ext/pi_ext_host.{hpp,cpp}`：`PiExtHost`（发现/清单/trust 门控/排除规则/
    注册表快照）、`Core`（`piHost.call` 同步 op 分发、工具执行/更新回调、命令执行、事件异步投递、
    UI 桥）、`ExtTool`（`pi::agent::Tool` 适配）、Node fs/process/os/crypto/child_process ops；
  - `src/runtime/src/pi_ext/pi_ext_virtual_modules.{hpp,cpp}`：bootstrap JS
    （`__pi_create_api`/`__pi_call_tool`/`__pi_call_command`/`__pi_dispatch_event`）、
    typebox(+value/compile)、pi-coding-agent/pi-ai/pi-agent-core/pi-tui 虚拟模块与别名、
    Node 内建最小集（process/console 基础/Buffer/TextEncoder/timers/fs+promises/path/os/
    events/util/url/assert/child_process/crypto/stream 空模块）；
  - 功能面：`pi.on`（session_start/session_shutdown + agent 事件 + 自定义）、`registerTool`
    （description/parameters/execute/onUpdate/exposure/namespace/reserved 冲突）、
    `registerCommand`（返回 prompt/错误）、`getCommands`、`ctx.ui` 9 方法（经既有 RPC
    `extension_ui_request/response` 线协议）、ctx 基础字段/最小 sessionManager/modelRegistry、
    flags/shortcuts 记录占位；
  - `rpc.cpp` 接入：旧 `ExtensionHost`（迁移期保留）与 `PiExtHost` 双宿主并行，合并 tools/
    exposures/commands/events/UI/`get_commands`/`extensionCount`，`--no-extensions` 与
    `performReload` 同步；组合 before/after hooks（QuickJS hook 当前 allow 默认，wrapper API 属 M2-B）；
  - 测试：`tests/test_pi_ext_host.cpp`（ctest `pi_ext`）+ `tests/rpc_test.py::test_pi_ext_quickjs`
    真实 pi-agent 风格 TS 扩展端到端（typebox + node:fs/path + 工具 + 命令 + UI select/notify +
    session_start 事件）；
  - 未做（归后续里程碑）：M2-B 完整事件集/拦截/会话 API/provider/virtualModel/wrapper/嵌套工具，
    M2-C renderers/custom 组件，完整 Node 内建（console/fetch/zlib/stream/worker_threads 等）、
    pi-tui 完整组件；旧 `.pi-cpp/extensions` 仍由旧宿主加载直至 M4 归档；
  - 验收：真实 TS 扩展端到端跑通；`compare_rpc.py` 0 diff。
- **M3 — 内建模块补全（部分完成：M3-A 100% + M3-B child_process 基础，2026-12-25）**：
  M3-A：console/querystring/string_decoder/perf_hooks/fs 扩展/util/url/URLSearchParams/crypto
  （hash+hmac+pbkdf2）/zlib/stream+consumers+web/timers-promises/assert+strict/constants/module/
  events/child_process 同步+伪异步 spawn+exec/全局 fetch+Headers+Request+Response+Blob+FormData+
  AbortController/Buffer 扩展；`resources/pi_ext_js/unsupported.js` 表（`pi:unsupported` 虚拟模块）
  + 未支持模块导入抛 `ERR_PI_UNSUPPORTED`；文档 `docs/node-compat.md`；pi-rust node_buffer/
  node_core 移植夹具（`tests/fixtures/node-compat/*.fixture.js` + Node 生成 `*.expected.json`）
  与 RPC `fetch` 端到端测试。
  **M3-B 剩余未做**：worker_threads（真实线程+消息传递）、net/http/https 客户端与服务器、
  WebAssembly、sqlite、async_hooks/diagnostics_channel 等；当前统一按 `ERR_PI_UNSUPPORTED`
  处理并登记在 tables/DIFFERENCES。
- **M4 — 归档旧实现 + 高级 op（✅ 已完成 2026-12-25；详见 `Done.md`）**：
  - 归档：`extensions.{hpp,cpp}`、旧 `docs/extensions.md`/`docs/extension-events.md`
    （存入为 `*-legacy.md`）、`examples/packages/pi-squeeze` 的 `extension.json`+`squeeze.py`、
    旧 `tests/rpc_test.py` 快照、旧 `packages_cli.cpp` 快照，全部移入/复制到
    `tmp/废弃自研协议/`（见其 README）；CMake/rpc 移除旧宿主；`rpc.cpp` 仅保留 `PiExtHost`；
    `.pi-cpp/extensions` 不再扫描（stderr 一次性迁移提示）；`extensions` CLI 重写为 pi 入口
    （package.json `pi.extensions`/index）、`extensions validate/info/list` 按新规则实现；
    `examples/packages/pi-squeeze` 迁移为 TS 扩展（`tool_result` 钩子）；`docs/extensions.md`、
    `docs/extension-events.md` 重写；相关 docs（packages/project-settings/tool-search/reload/
    import-and-history）同步；`rpc_test.py` 旧协议用例全部迁为 QuickJS 扩展（含 TUI/commands/
    trust/settings/packages/tool_search/events/reload），已无 `extension.json` 夹具残留；
  - M2-B（已落地部分）：扩展上下文快照 `host.snapshot` 与宿主桥接 `hostBridge`；
    `sessionManager` 只读视图（id/file/name/cwd/dir/leafId/entries/branch；tree 暂空）；
    `modelRegistry`/model/scopedModels/thinkingLevel/getContextUsage/compact/systemPrompt/
    getSystemPromptOptions/waitForIdle；`newSession`/`fork`/`navigateTree`/`switchSession`/
    `reload`/`abort`/`sendMessage`/`sendUserMessage`/`appendEntry`/`setSessionName`；
    `tool_call`/`tool_result` 同步钩子（block/修改 input/content/details/isError）；`input`
    变换/handled；`before_provider_request`/`before_provider_headers`/`after_provider_response`
    （经 RPC StreamFn 包装）；`user_bash`/`resources_discover`/`model_changed`/
    `thinking_level_changed` 观察事件；`prepareArguments`、嵌套 `ctx.executeTool`、
    `wrapToolDefinition(s)` 导出；`registerFlag`+`getFlag`/`getFlags`、`registerShortcut`、
    `getAllTools`/`getSettings`/`getMcpServers`、`registerProvider`/`unregisterProvider`
    （写入模型注册表）、`registerVirtualModel`/`unregisterVirtualModel`（记录）、
    `registerMcpServer`/`unregisterMcpServer`（记录）；`session.tree`/扩展 MCP 连接/
    virtualModel 路由/完整 provider 请求体替换等仍为后续限制；
  - 测试：新增 `rpc_test.py::test_pi_ext_advanced`；`test_pi_ext_host.cpp` 移除旧协议夹具；
    全量 rpc_test 迁移并通过。
- **M5 — 渲染与后端（✅ 主体完成 2026-12-25）**：
  - M2-C（已完成）：
    - `registerMessageRenderer` / `registerEntryRenderer` / `registerToolRenderer` /
      `registerMarkdownTransformer` / `registerToolResultExpander` API 注册并在 JS 侧保存；
      RPC 新增 `render_message` / `render_entry` / `render_tool` / `transform_markdown`
      命令；pi-tui 最小组件（Text/Box/Container）与 mock theme 支持行式组件渲染；
      工具定义 `renderCall`/`renderResult` 与 resolver 链 `(toolName, next)` 支持；
      工具结果支持 `renderShell`。
    - `ctx.ui` 扩展：`custom(factory, options)` 行式面板（overlay/onHandle/异步工厂/`done(result)`、
      `handleInput`、`dispose`）、`onTerminalInput`（consume/data）、`setWorkingMessage`/
      `setWorkingVisible`/`setWorkingIndicator`/`setHiddenThinkingLabel`、`setFooter`/`setHeader`、
      `pasteToEditor`/`getEditorText`、`addAutocompleteProvider`、`setEditorComponent`/
      `getEditorComponent`、`setToolsExpanded`/`getToolsExpanded`；RPC 新增
      `autocomplete_get`/`autocomplete_apply`、`terminal_input`、`custom_ui_input`/
      `custom_ui_cancel`、`render_editor`/`editor_input` 及对应 `extension_ui_request` 事件。
    - TUI 接线：自定义面板模态（逐键转发 `custom_ui_input`、Esc 取消）、工具/自定义消息/
      自定义条目渲染缓存、Markdown 变换缓存（user/assistant）、终端输入钩子 consume/变换、
      自定义编辑器输入与行式渲染、working message / indicator、footer/header 行、状态保持。
    - RPC `get_messages` 会把当前分支上 `display:true` 的 `custom_message` 条目以
      `role:"custom"` 形式输出，供 TUI/客户端应用自定义消息渲染器。
    - 测试：`tests/rpc_test.py::test_pi_ext_m2c` 同时在 QuickJS 与 Node 后端验证全部 renderer/
      transformer/autocomplete/terminal input/custom UI/working 事件/appendEntry/工具执行。
  - Node 后端（已完成）：`--extension-runtime quickjs|node|auto`，也读取
    `PI_EXTENSION_RUNTIME` 与 settings `extensionRuntime`（优先级 CLI > env > settings）；
    `auto` 优先 QuickJS，加载失败（或 package.json `pi.runtime == "node"` / `.node` addon 预检）
    时改用系统 Node；`quickjs`/`node` 为严格模式不互相回退；系统 Node 不可用/回退失败时保留
    QuickJS 结果与诊断。
    `src/runtime/src/pi_ext/node_backend.{hpp,cpp}` 生成 main/worker 引导脚本，用 `node`
    （要求 Node 22+）worker_threads 运行扩展，JSONL stdio 通信 + MessageChannel/SharedArrayBuffer
    同步 `piHost.call` 桥接；`module.registerHooks` 提供 pi SDK 虚拟模块与别名，Node 原生处理
    ESM/CJS/JSON/TS strip-types 与真实 `node:*` 内建；`NodeBackend` 复用同一 bootstrap JS 与
    `Core` 同步 op；Node 管道写入忽略 SIGPIPE 防止启动失败崩溃宿主。已知限制：Windows 构建暂不支持
    Node 后端进程创建；Node 后端的嵌套扩展工具 `ctx.executeTool` 返回明确错误（避免同步桥死锁）；
    worker 内无 QuickJS unsupported 表（Node 原生模块能力更完整）。
  - M5 后续（2026-12-25）：QuickJS bytecode 缓存（`<cache_dir>/bytecode/*.qjs`，源码/key 内容寻址、
    首次编译写入、后续进程复用；非独立预编译 CLI）；pi-tui/pi-coding-agent/pi-ai 导出兼容 shim；
    官方 pi examples 70/70 在 QuickJS 与 Node 后端加载通过（`scripts/smoke_pi_examples.py`）；
    M2-B 补齐 `session.tree`、`before_provider_request` messages/tools 替换、`context`/
    `context_with_system`、`before_agent_start`（systemPrompt 覆盖）、`agent_before_settle`；
    M3-B 补齐 `readline`、`async_hooks`、`diagnostics_channel`、`tty`、`v8`、`vm`、`http`/`https`
    客户端（基于 fetch 桥，服务器仍不支持）。
  - 明确不做（用户 2026-12-25 确认）：真悬浮 overlay/坐标焦点、完整 pi-tui 主题/组件库、富自定义
    编辑器完整交互；只做行式 UI + 导出兼容 shim。
  - 剩余未做：真实 npm registry 扩展大规模抽样（受离线约束，仅官方 examples）；Node 后端 Windows
    实现（无 Windows 工具链/实机验证）；`worker_threads`/`net`/`http` 服务器/`WebAssembly`/`sqlite`/
    `tls` 等 QuickJS 模块；virtualModel 实际路由、扩展注册 MCP 实际连接、`session_before_*` 取消钩子、
    extensions storage/packages API（如有）。
  - 测试/验收：`ctest 12/12`；完整 `rpc_test.py` 通过（含 M2-C QuickJS/Node/auto）；
    `compare_rpc.py` 0 diff。

### M5 后续 2（2026-12-25）：真实 npm 抽样、网络/并发模块、M2-B 余项

- **真实 npm 抽样**：新增 `scripts/smoke_pi_npm.py`（registry 搜索/固定名单、tarball 解包、隔离
  `npm install --ignore-scripts`、按 pi 入口加载、超时/重/缓存/JSON 输出）。`pi_ext_host.cpp`
  增强包入口发现：`pi.extensions` 支持目录入口（探测 `index.*`）、扫描包根 `extensions/` 一层。
  12 包抽样：QuickJS 2 loaded（pi-sleep-agent/cc-safety-net）、7 load_failed（TS parameter
  properties、runtime namespace、CJS 命名导出 parse、node:crypto.createSign、createRequire）、
  1 install_failed、1 no_extension、1 skipped_heavy；Node 后端 5 loaded（billion-context/
  pi-sleep-agent/context-mode/ponytail/cc-safety-net）、5 load_failed、1 no_extension、
  1 skipped_heavy（Node 在 TS `.js`→`.ts` 解析/模块找包上也有环境差异）。QuickJS 已补
  `SHELL_COMMAND_ENV_VAR`/`getShellConfig`/fs fd API/`opendirSync`/buffer constants/
  `child_process.execFile`/`node:dns`（lookup）/URL 全局与 `node:url` 导出/util.format 修正/
  NodeNext `.js`→`.ts` 解析/`import.meta.url` 设置。
- **QuickJS 网络与 worker 模块（M3-B 续）**：实现 `node:net`（Socket/Server/connect/BlockList，
  宿主非阻塞 socket + 轮询）、`node:http`/`node:https` 服务端（ServerResponse、Content-Length
  体、HTTPS OpenSSL key/cert）、`node:worker_threads`（独立 JsLoop/QuickJS 线程、workerData、
  parentPort、Worker 消息、MessageChannel/MessagePort、worker 内受限宿主 op）、`node:tls`
  服务端、`node:domain`/`node:trace_events`/`node:inspector` 最小实现；同步 `unsupported.js`
  与 `docs/node-compat.md`，剩余 unsupported：cluster/dgram/http2/punycode/repl/sqlite/test/wasi。
  新增 `rpc_test.py::test_pi_ext_net_worker`。
- **M2-B 余项**：virtualModel 实际路由（`pi.registerVirtualModel` 注册到模型目录、请求时调用
  `route()`、解析物理模型/thinkingLevel/state、持久化 `pi.virtual-model-state` custom entry）；
  扩展 MCP 实际连接（加载期 `registeredMcpServers` 传入 `McpHost`，运行时 `mcp.register`/
  `mcp.unregister` 走 `addServer/removeServer`）；`session_before_switch/fork/tree/compact`
  取消与自定义 compact summary/details/usage、`session_compact` 事件；`session_before_*`
  preparation 字段对齐。新增 `rpc_test.py::test_pi_ext_m2b_remaining`。
- **验证**：构建无告警；ctest 12/12；rpc_test 全绿（含 net_worker/m2b_remaining）；compare_rpc 0 diff；
  examples smoke 70/70（QuickJS/Node）；npm smoke 结果如上。
- **仍遗留**：npm 抽样暴露的 QuickJS 兼容缺口（crypto createSign、CJS 命名导出、createRequire、
  TS parameter properties/runtime namespace 等）；`dgram`/`http2`/`sqlite`/`test`/`punycode`/
  `repl`/`wasi`/WebAssembly；HTTP chunked/keep-alive、`tls.connect`、Windows socket、worker 完整
  语义；`session_before_tree` branch summary、MCP remove 资源
  工具清理与运行时 reserved 冲突；Node 后端 Windows、真实 npm 更大规模抽样。

### M5 后续 3（2026-12-25）：npm 抽样兼容修复（P1）

- **ts-strip**：`namespace` 仅在后跟标识符/字符串时视为声明（修复 `${namespace}__` 等标识符
  误报）；支持 constructor 参数属性代码生成（`this.x=x;` 插入构造体开头，输出长度例外）。
- **js_module**：CJS ESM facade 静态收集 `exports.x`/`exports["x"]`/`Object.defineProperty` 命名
  导出并生成 `const __pi_eN = ...; export { ... as x }`；package exports wildcard 支持条件对象
  （如 `"./*": { "import": "./dist/.../*" }`）；新增 `__pi_js_module.requireFrom` 供
  `createRequire` 同步 require 相对/CJS/内置模块。
- **QuickJS Node 模块补全**：`node:crypto` 新增 Sign/Verify/createSign/createVerify/sign/verify、
  AES CBC/GCM `createCipheriv`/`createDecipheriv`、randomInt/randomFill/KeyObject/X509Certificate
  占位；宿主新增 `node.crypto.sign`/`verify`/`cipher` OpenSSL ops；`node:fs` 补 fd 变更、
  link/linkSync、createWriteStream、大量回调 API/命名导出；`node:buffer` 补 isUtf8/isAscii/
  transcode/Blob/File；`node:events`/`node:process` 补常用命名导出；TypeBox 补 `Unsafe` 等；
  bootstrap 新增最小 `Intl`（NumberFormat/Collator/DateTimeFormat 等）；`pi-coding-agent` shim
  补 `buildSessionContext`。
- **定向复测**：`@juicesharp/rpiv-ask-user-question`、`@dietrichgebert/ponytail`、`context-mode`
  加载成功；`pi-web-access`/`pi-claude-bridge` 已越过此前失败点但仍有缺失导出/依赖问题；
  `pi-subagents`/`pi-mcp-adapter` 仍待修复（crypto IPC/TS 语法等）。
- **测试**：`test_ts_strip` 增加参数属性/namespace 标识符用例；`test_js_module` 增加 CJS 命名
  导入 facade 用例。

### M5 后续 4（2026-12-26）：Node API 多批补全 + npm 大样本 + MCP 完整链路

- Node API：原版 punycode/minimatch、fs 补全 + path.win32、util + child_process、stream/zlib/readline、
  crypto.hkdf/webcrypto/module.resolve、console/perf_hooks/node:test；bootstrap 补 Event/EventTarget/
  Web Streams/structuredClone；详见 `docs/node-compat.md` 与 `Done.md`。
- pi-mcp-adapter：flag 默认值、真实交互式 POSIX `child_process.spawn`、setTimeout handle `unref`、
  HTTP/stdio MCP mock 握手与 metadata cache、mock model 驱动 proxy tool `tools/call` 成功。
- ts-strip：多级泛型 `>>>`/多行箭头/对象泛型方法/`#private`/换行前非空断言/属性后 `as`/`as const satisfies`
  链/模板表达式正则引号与嵌套模板。
- npm 大样本：28 候选（26 sampling）QuickJS loaded 11，另 4 定向包 loaded，累计 30 包 loaded 15；
  13 个 `install_failed` 为 npm install 15s 超时（网络/未缓存依赖）；详见 `docs/pi-extensions.md`。
- 已知限制：pi-durable 与图像 resize/convert 为加载级 shim；QuickJS 不支持模块由系统 Node 兜底。
- **2026-12-31 补记**：QuickJS `node:http` 服务端 chunked 请求体/HTTP/1.1 keep-alive、`webcrypto.subtle` 非对称（RSA-PSS/RSASSA/ECDSA/ECDH）、`X509Certificate` 真实解析校验、`pi config` 包内资源开关已补；剩余长尾为 worker SharedArrayBuffer/完整 transferable、fork IPC、dgram/cluster/http2/repl/wasi/WebAssembly、Windows socket。
- 下一步：见 `ToDo.md` “下面的计划（按优先级）”。

## 10. 已确认决策与实施策略

1. **旧协议处理（用户已确认）**：旧协议相关文档和代码文件在 M4 **移入 `tmp/废弃自研协议/`
   目录，不直接删除**。该目录是自研代码归档区（用户指定），不违反「`tmp/` 上游参考只读」
   约定（后者只针对 pi-1.11.0 / pi-rust-0.13.9 / libs）。归档范围：`extensions.{hpp,cpp}`、
   `docs/extensions.md`、`docs/extension-events.md` 旧版内容、`examples/packages/pi-squeeze`
   的 extension.json 夹具、`test_extension_event_api` 旧实现、extensions CLI 旧校验逻辑等。
   主线构建/文档/测试在 M4 后无旧协议残留。不长期双协议共存。
2. **native 扩展（用户已确认）**：pi-rust `docs/extensions/native-protocol.md` **不做**——
   引入 QuickJS 的目的就是对齐原版 pi-agent 的插件扩展能力；`pi.native` 清单检测到即输出
   「不支持」诊断。
3. **node 后端（`--extension-runtime node`）**：用户确认可以——M5 可选；后续（2026-12-25）
   确认默认 `auto` 为 QuickJS 优先、加载失败回退系统 Node，`node`/`quickjs` 为严格模式。
4. **TS 转译（用户已确认）**：直接 C++ 编写，单独库 `third_party/ts-strip/`，语义等价 +
   加大测试（见 §5）。
5. **MSVC 构建**：quickjs-ng 官方支持 MSVC；如遇问题，Windows 可先用 MinGW 构建验证，
   问题登记 DIFFERENCES。
6. **性能**：TS 转译有磁盘缓存；pi-rust 的 oxc 级转译速度与 bytecode prefetch 非必需
   （扩展体量小），列为 M5 可选。
7. **`.pi-cpp/extensions` 旧目录**：迁移后不再扫描；若检测到旧 `extension.json` 目录存在，
   stderr 输出一次性提示「pi-cpp 旧扩展协议已移除，请迁移到 pi 扩展」。
8. **权限/沙箱**：与现在一致——扩展按用户权限运行（无沙箱），信任门控不变；
   QuickJS 本身隔离了 JS 层内存安全，但 fs/child_process 等能力不做额外限制（同 pi-rust）。

## 11. 验收标准（M4 完成时）

- 构建无告警；`ctest` 全绿（含新增 QuickJS/pi_ext 测试）。
- `python3 scripts/compare_rpc.py` 默认场景 0 diff。
- 真实 pi-agent 风格 TS 扩展夹具端到端（工具/命令/事件/UI）通过；
  从 pi-rust/上游测试集移植的扩展夹具通过率记录在 GAPS。
- 旧扩展协议代码/文档/测试全部归档至 `tmp/废弃自研协议/`，主线构建/文档/测试无 `extension.json` 残留。
- `docs/extensions.md`、`docs/extension-events.md` 重写为 QuickJS 实现文档；
  `Goal.md`/`GAPS.md`/`ToDo.md`/`Done.md` 一致。
