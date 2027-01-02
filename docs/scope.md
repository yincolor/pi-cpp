# pi-cpp 精简边界与冻结方案

> 定案日期：2027-01-02。状态：**已冻结并已执行**（B 身份/配置改动 + A 删除清单均已于当日落地）。
> 上游 pi 1.12.0 仅作**历史行为参考**，不再是验收基准；不再承诺“与上游一致”。
> 本文件是范围决策的唯一现行来源；与旧版 parity 文档冲突时以本文件为准。

## 1. 定位

pi-cpp 是**自有的 C++ coding harness**，主要作为 **RPC 服务供其他程序调用**，同时保留 CLI/TUI 直接使用。
目标从“复刻 pi-agent”改为“以自身契约演进”：功能取舍按自身需要决定，不再跟随上游版本节奏。

## 2. 分层边界

### L0 核心（自有契约，对外稳定）

- **RPC 模式（主入口）**：现有全部 RPC 命令与事件流作为一等对外 API 保留、独立文档化并版本化；
  不删除客户端已在用的命令，不新增“仅为了对齐上游”的命令。
- Agent 双循环、并行工具、重试/中止、流式输出。
- 7 个内置工具（bash/read/write/edit/grep/find/ls）与截断/快照行为。
- Session 持久化/恢复/树/fork/压缩与分支摘要、prompt caching。
- **全部 provider 与 OAuth 流程**（套餐/网关类流程一并保留；细节见 §4）。
- 配置/凭据、模型目录、崩溃记录、行式 TUI、RPC 错误模型。

### L1 可选内置（保留，边界隔离）

- **MCP**：stdio、Streamable HTTP、OAuth、resources/prompts/sampling/elicitation。
- **上下文文件**：`AGENTS.md`/`CLAUDE.md`、skills、prompt templates。
- **QuickJS 扩展宿主**：唯一扩展运行时（系统 Node 后端与回退已移除，见 §6.5）；当前 pi 扩展 API/虚拟
  模块兼容面作为迁移前过渡，将替换为 pi-cpp 自有插件 API（仅 QuickJS 能力 + 显式宿主 API）。
- **packages、codemode、tool_search**：保留（因 QuickJS 扩展生态保留而继续维护）。

### L2 冻结兼容（只修 bug，不扩展）

- pi 扩展 API 及虚拟模块表（250 模块 / 17 个有意 stub）：不再追加上游新导出/新模块；按 2027-01-02
  决定将被 pi-cpp 自有插件 API 替换并删除（§6.5）。
- 现有 RPC 线协议：冻结；变更须作为本项目协议变更评审（文档 + 版本号）。
- 上游模型目录快照与各 provider 适配：冻结；上游更新默认不跟进，按需手动引入。
- `pi` 兼容命名/路径中仅剩的模拟项（`PI_AI_VERSION`、虚拟 `package.json` 版本等）：
  为扩展兼容**暂时保留**，后续在扩展 API 重定义（L3-C）时统一处理。

### L3 明确不做 / 后续再议

- 原生 durable 引擎、chord 跨进程运行时、telemetry 原生引擎（维持占位/shim）。
- 跟随上游 pi 新版本做 parity 对齐；上游对拍门禁不再作为验收条件。
- **Pi 兼容与 Node 后端（2027-01-02 决定放弃）**：系统 Node 扩展后端已移除；pi 扩展 API 与虚拟模块
  兼容层将替换为 pi-cpp 自有插件 API（QuickJS + 显式宿主能力），packages 不再支持 npm 源（见 §6.5）。

## 3. 身份与配置（本轮冻结后执行）

- **User-Agent**：默认改为 `pi-cpp/<version>`；provider 强制的专用标识保持原样
  （如 GitHub Copilot 的 `GitHubCopilotChat/...`、Anthropic OAuth 的 `claude-cli/...` 等）。
  `attribution` 头是否保留按 provider 兼容性单独决定。
- **配置目录**：统一到 XDG 配置根，不再在用户家目录新增 `.pi`：
  - Linux/macOS：`$XDG_CONFIG_HOME/pi-cpp`，默认 `~/.config/pi-cpp`（**无前导点**）；
  - Windows：`%APPDATA%\pi-cpp`；
  - 覆盖变量：保留 `PI_CPP_AGENT_DIR`，移除 `PI_CODING_AGENT_DIR`。
  - 目录内部布局参考原版 pi-agent 的 agentDir（`settings.json`/`models.json`/`auth.json`/`mcp.json`/
    `plugins/`/`skills/`/`prompts/`/`sessions/`/`cache/` 等），全部收敛在该根目录下，不再拆出其他家目录项。
  - **不保留 `~/.pi/agent` 与 `~/.config/.pi-cpp` 的读取兼容**；不做自动迁移（用户自行拷贝）。
  - 项目级目录：只识别 `.pi-cpp/`，不再扫描项目内 `.pi/`（待确认项，见 §6）。

## 4. 保留全套 provider 的代价（已确认接受）

保留全部 provider/OAuth 流程不是阻塞项，但需明确以下成本：

- 模型目录仍内嵌 44 provider / 1964 模型（常驻约 5.8 MB、`--list-models` 峰值约 24 MB）；
  暂不做按需加载/裁剪，接受该内存与启动开销。
- 各 provider 专用流程（Radius、Google AI Ultra、Kimi、Meta、xAI、Copilot、Bedrock、Vertex 等）
  继续随代码维护与测试；部分 OAuth 客户端 ID 属于上游 pi 生态，保留但属于“冻结集成”，
  上游端点变化默认不跟进，且当前无 API key 无法实机复验，仅 mock 覆盖。
- 改 UA 后需同步更新 mock 断言；provider 专用 UA/头不受影响。

## 5. 变更规则（冻结期）

1. 新需求先归层：L0 需评审；L1 按需；L2 只修 bug。
2. 不再因为“上游有”而实现功能；不新增 parity 脚本/文档/门禁。
3. 删除只针对**明确不用**的项，并先列出清单经用户确认后执行。

## 6. 冻结实施记录（2027-01-02）

### 6.1 身份与配置（B，已实施）

- 默认 User-Agent 改为 `pi-cpp/0.1.0`（`kPiCppVersion`，C++ 与 JS shim 同步；provider 强制专用 UA 保留，
  如 `GitHubCopilotChat/0.35.0`、`claude-cli/2.1.322`）；mock 断言同步更新。
- 配置根统一为 `$XDG_CONFIG_HOME/pi-cpp`（默认 `~/.config/pi-cpp`；Windows `%APPDATA%\pi-cpp`），
  `PI_CPP_AGENT_DIR` 覆盖；移除 `~/.pi/agent`、`~/.config/.pi-cpp` 与 `PI_CODING_AGENT_DIR` 兼容；
  会话目录环境变量改为 `PI_CPP_SESSION_DIR`。
- 项目级目录只识别 `.pi-cpp/`（settings/mcp/plugins/skills/prompts/packages 存储等），不再扫描项目 `.pi/`。
- 扩展/技能/提示词/信任/包管理/诊断（doctor、bug report）等路径同步更新，测试同步。

### 6.2 删除清单（A，已全部执行）

- 脚本/工作流：`scripts/install_pi_baseline.sh`、`scripts/compare_rpc.py`、`scripts/check_rpc_schema.py`、
  `scripts/audit_pi_ext_exports.py`、`scripts/smoke_pi_examples.py`、`scripts/smoke_pi_mcp_runtime.py`、
  `scripts/smoke_pi_npm.py`、`scripts/real_provider_e2e.py`、`.github/workflows/real-provider.yml`。
- 测试/夹具/注册：`tests/fixtures/rpc-baseline/`、ctest `rpc_upstream_parity` / `smoke_pi_examples` /
  `audit_pi_ext_exports`、`rpc_test.py::test_script_dry_runs`；`ctest` 23 → **20 项**（portable 14 项）。
- 历史 parity 文档：`docs/parity-status-2026-12-29.md`、`docs/parity-audit-2026-12-28.md`、`GAPS.md`、
  `docs/plan-quickjs-extensions.md`、`Done.md`。
- 保留文档中的历史引用已清理/加注（README、ci、auth、packages、extensions、node-compat、gap-analysis、
  project-settings、acceptance-runbook、Goal）。

### 6.3 后续

- 扩展自有插件 API（C 档）已提前启动（2027-01-02 用户决定，见 §6.5）。

### 6.4 扩展运行时收尾 P2-D / P2-G（已实施）

- **P2-D 插件死循环看门狗**：QuickJS 插件入口（模块加载/工厂、工具、命令、hook/事件、UI/渲染回调）
  带墙钟执行期限，默认 30000 ms，`PI_CPP_PLUGIN_TIMEOUT_MS` 可覆盖（0 关闭，最大 3600000 ms）；
  超时由 QuickJS 中断处理中止并报 `JavaScript execution timed out after N ms (possible infinite loop)`。
  `JsLoop` 对微任务/定时器泵同样限时；回调被中止后运行时仍可继续使用，加载阶段超时按该插件加载失败处理
  （Node 回退已移除，见 §6.5）。`await` 外部 Promise（如异步宿主调用）期间看门狗暂停计时，settle 后恢复。
- **P2-G 虚拟模块资源拆分**：最初将 `plugin_virtual_modules.cpp` 中内嵌 JS 拆分到独立资源文件；
  删除 pi 兼容层后资源收敛为 `resources/plugins/host_bootstrap.js` + `resources/plugins/modules/PiCpp.js`，
  由 `cmake/generate_plugin_js_header.cmake` 生成 `plugin_js_sources.hpp`（`kBootstrap`/`kPiCpp`），
  源码与资源职责分离，无运行时行为变化（见 §6.6）。

### 6.5 放弃 Node.js 与 pi 兼容（2027-01-02 用户决定）

- **决定**：不再做 pi 兼容，也放弃系统 Node.js 扩展后端：插件扩展只使用 QuickJS 能提供的能力，
  按 pi-cpp 自己的能力/API 开发；packages 不再支持 npm 源（只保留本地目录与 git）。
- **已实施（本轮）**：删除 `node_backend.*` 与 `--extension-runtime`/`PI_EXTENSION_RUNTIME`/settings
  `extensionRuntime`/`PI_NODE_EXECUTABLE` 逻辑、`pi.runtime == "node"` 与 `.node` addon 探测及 Node
  自动回退；扩展宿主只保留内嵌 QuickJS 运行时；相关测试与文档同步。
- **第一步已实施（2027-01-02）**：pi-cpp 自有插件 API v0.1 与最小宿主能力落地（见 [`plugins.md`](plugins.md)）：
  - 插件模块 `pi-cpp`（`definePlugin({name, setup(api)})`）注册工具（JSON Schema 参数）/命令/快捷键/flag/
    MCP server/事件；`.pi-cpp/plugins/` 与 `<agentDir>/plugins/` 发现路径（受项目信任门控）。
  - 显式 `ctx` 宿主能力：`fs`（readText/writeText/exists/readdir）、`env.get`、`exec`、
    `http.fetch`（缓冲式）、`ui`（notify/confirm/select/input）、`session`（appendEntry/entries/name/label）、
    日志与事件映射（`session.start`、`tool.before` 等）。
  - 新增 C++ 宿主 op `plugin.*`（不依赖 Node 虚拟模块）；单测与 RPC 测试覆盖（旧 pi 兼容层随后删除，见下）。
  - 已吸收旧 API 精华：轻量 `schema` JSON Schema 构造器（替代 TypeBox）、工具 exposure/namespace/元数据、
    完整生命周期钩子映射与返回语义（tool/message/input/context/provider/resources/turn boundary）、
    UI status/widget/working/editor 文本、flags/provider/MCP 注册、会话 usage/消息注入等；Node 模块仿真与
    pi SDK 虚拟模块不吸收，自定义渲染/虚拟模型路由等复杂扩展点待真实需求后自有设计。
- **第二步已实施（2027-01-02）**：
  - 删除全部旧 pi/Node 虚拟模块与资源（仅保留 `PiCpp.js` 与内部宿主 bootstrap，现位于 `resources/plugins/`）、`unsupported.js`、`third_party/node-js` 嵌入与 CMake 生成块。
  - 删除旧 `.pi-cpp/extensions` / `<agentDir>/extensions` 发现路径与默认导出函数（旧 pi API）加载路径；只加载 `.pi-cpp/plugins` / `<agentDir>/plugins` 的 `definePlugin(...)` 插件。
  - `packages` 移除 npm 源与 git 包的 node_modules 安装，仅保留本地目录与 git（`npm:` source 返回明确错误）。
  - 重写插件单测为自有插件测试（现 `tests/test_plugins.cpp`）；迁移 `rpc_conformance`/UI 夹具到自有 API；删除依赖旧 pi 扩展/Node shim/rpc SDK 的旧测试与夹具；旧文档 `pi-extensions.md`/`node-compat.md`/`extensions.md`/`extension-events.md` 删除。
- **第三步已实施（§6.6）**：内部命名自有化、清单字段自有化、异步宿主调用、遗留测试夹具修复与文档收敛。

### 6.6 自有化收敛（2027-01-02，已实施）

- **资源与构建**：恢复 `resources/plugins/host_bootstrap.js`（宿主 bootstrap）与 `resources/plugins/modules/PiCpp.js`；
  生成脚本改为 `cmake/generate_plugin_js_header.cmake` → `plugin_js_sources.hpp`，修复干净构建下 `kBootstrap` 缺失；
  `LICENSES.md` 随资源迁移。
- **内部命名**：`src/runtime/src/pi_ext/` → `src/runtime/src/plugins/`（`PluginHost`、`plugin_host.*`、
  `plugin_codemode_worker.*`、`plugin_sqlite.*`、`plugin_virtual_modules.*`）；ctest `pi_ext` → `plugins`；
  JS 桥 `piHost` → `pluginHost`、`__pi_*` → `__pi_cpp_*`；环境变量 `PI_CPP_PLUGIN_TIMEOUT_MS` /
  `PI_CPP_PLUGIN_PROFILE`；缓存 `<agentDir>/cache/plugins/`；会话 custom 类型 `pi-cpp.tool-search-loaded` /
  `pi-cpp.virtual-model-state`。
- **清单自有化**：`package.json` 使用 `"pi-cpp": {plugins, skills, prompts}` 并拒绝旧 `"pi"` 对象；
  包默认发现目录 `plugins/`；settings `packages[]` 过滤键 `plugins`；`pi-cpp config` 管理 `plugins/` 资源；
  原生包 CLI 改为 `pi-cpp-package.json` + `resources.plugins`（拒绝旧 `pi-package.json` / `resources.extensions`）；
  示例包与测试夹具迁移。
- **异步宿主调用协议**：`pluginHost.callAsync(kind, op, params) -> Promise`（`JsLoop::PromiseResolver` 结算，
  宿主工作线程执行）；`ctx.exec` 与 `ctx.http.fetch` 改为异步；新增
  `JsRuntime::suspendExecutionDeadline()/resumeExecutionDeadline()`，await 期间暂停看门狗预算并在 settle 后恢复；
  插件入口 Promise 等待上限 300000 ms。协议详见 [`plugins.md`](plugins.md) §4。
- **测试与文档**：`plugins` 单测补异步 exec（await 期间定时器触发）与看门狗暂停回归；修复 `rpc_test.py` 缺失的
  `MCP_SERVER_SCRIPT` 与旧插件夹具，迁移 `test_tool_search_and_exposure`、`test_extension_event_api`、
  `test_cli_extension_resources`、`test_reload_hot_reload`、`test_pi_config_cli`、`test_example_plugin_packages`；
  重写 `plugins.md`、`packages.md`、`acceptance-runbook.md`、`gap-analysis.md`、`ToDo.md`、`CHANGELOG.md`，
  同步 README 与其余文档残留引用。
- **后续（再议）**：插件协议扩展（自定义渲染/编辑器、流式 HTTP、虚拟模型路由等）、packages marketplace。

### 6.7 CLI/settings 术语统一（2027-01-02，已实施）

- CLI：`--plugin <path|builtin:name>`（可重复）与 `--no-plugins` 取代 `--extension`/`-e`、`--no-extensions`/`-ne`；
  `plugins list|info|validate` 取代 `extensions` 子命令；`pi-cpp update plugins` 取代 `update extensions`；
  shell completion 与 `--help` 同步更新；旧参数/子命令返回明确的迁移错误（退出码 2）。
- settings：顶层资源数组键 `extensions` → `plugins`（旧键输出迁移诊断并忽略）；`warnings` 默认键改为 `plugins`；
  `pi config` 的资源类型与写入键均为 `plugins`（扫描 `plugins/` 目录）。
- packages：内部资源类型与过滤统一为 `plugins`/`skills`/`prompts`；`pi-cpp plugins list --json` 等输出同步。
- 日志/诊断：启动 verbose `plugins=`、`pi-cpp: plugins:` 诊断前缀、`pi-cpp: plugin:` / `plugin-profile:` 等改用 plugin 术语；
  RPC 事件名（`extension_ui_request` 等）与部分协议字段保持兼容暂不改名。
- 测试：`tests/test_core.cpp` 设置解析改用 `plugins` 并断言旧 `extensions` 迁移诊断；
  `tests/rpc_test.py` 全部改用 `--plugin`/`--no-plugins`/`plugins` 并新增旧参数与旧子命令拒绝断言；
  `tests/fixtures/rpc/plugins/` 夹具目录与 conformance `"plugin"` 字段同步。

### 6.8 自有插件 API v0.2 与 P2.4 RPC 回归重建（2027-01-02，已实施）

- **插件 API v0.2**：
  - `ctx.fs` 补齐 `stat`（缺失返回 `null`）、`mkdir`（`recursive`）、`remove`（`recursive`，缺失返回
    `false`）、`rename`、`readBytes`、`writeBytes`；错误带 Node 风格前缀（`ENOENT`/`EEXIST`/
    `ENOTEMPTY`/`EIO`）。
  - `ctx.http.fetch` 增加 `bytes()`、异步流式 `body`（`for await` / `getReader().read()`，
    `stream: true` 时首部到达即 resolve，分块经 `http.chunk` 推送，`http.done` 收尾）与
    `signal` 取消；缓冲式响应同样提供单块流 `body`。
  - `ctx.exec` 增加 `signal` 取消与 `onStdout`/`onStderr` 进度（`exec.stdout`/`exec.stderr` 事件）；
    取消以 `AbortError` 拒绝，超时返回 `code: 124`。
  - 新增 `ctx.models`（`list/get/generateImages/classify`）、`ctx.executeTool`（嵌套工具调用带
    `parentToolCallId`）、`api.unregisterMcpServer`、导出 `createAbortController()`；
    `ctx.session.getEntries()/getSessionId()` 改为读取最新宿主快照（`plugin.session.info`）。
  - 宿主协议：异步操作注册表（`_opId`）+ `plugin.cancel`；进度事件全局
    `__pi_cpp_plugin_event(opId, kind, payload)`；流式操作保持注册直至 `http.done`；
    `callAsync` 仍只开放 `plugin.exec`/`plugin.http.request`，bootstrap 中同步宿主桥
    （`sendMessage`/`executeTool`/`models.*`）改为同步调用 + Promise 包装。
  - 诊断与治理：`PluginHost` 记录每个插件条目的 `{name,path,scope,project,status,loadMs,error}`
    与模块缓存统计 `{transpileFiles,transpileCacheHits,bytecodeHits,bytecodeWrites}`；新增 RPC
    `get_plugins`（pi-cpp 扩展命令）；`pi-cpp doctor` 增加 `plugins` 静态检查（发现/清单诊断/
    trust warning，不执行插件代码）；目录入口插件按目录名命名；TS/字节码缓存按源码 hash +
    格式版本失效（回归覆盖）。
  - 健壮性：`setup` 抛错/超时只使该插件失败；重复工具/命令保留首个；源码修改后缓存失效。
- **P2.4 RPC 回归重建**（`tests/rpc_test.py`，按自有插件 API 与统一术语迁移）：
  - 恢复/迁移：`test_auto_compaction`、`test_builtin_slash_commands`、`test_package_command_aliases`、
    `test_project_trust_gating`、`test_remaining_settings_keys`、`test_plugin_prompt_order`、
    `test_branch_summary`、`test_nested_tool_calls`、`test_media_rpc_and_tools`、
    `test_plugin_tools_and_hooks`、`test_plugin_commands_and_ui`、`test_agent_packages_manager`、
    `test_packages_and_plugins_cli`、`test_mcp_p0_7`、`test_plugin_flags_shortcuts_active_tools`、
    `test_plugin_hook_semantics`、`test_changelog_and_settings`、`test_tui_bridge`。
  - 新增 v0.2 用例：`test_plugin_api_v2`、`test_plugin_session_persistence`、
    `test_plugin_diagnostics`。
  - 不再重建（旧 pi/Node 专有，或能力已被自有 API 测试覆盖）：`test_pi_ext_*`（quickjs/advanced/
    m2b/m2c/net_worker/runtime_fallback）、`test_rpc_client_compat`、`test_script_dry_runs`。
  - 夹具：mock 服务增加 `/pi-stream`（chunked 流式端点）；`test_tool_search_and_exposure` 补齐
    direct/deferred/hidden 工具；`test_media_rpc_and_tools` 插件改用 `ctx.models`。
- **验证**：全量构建无告警；`ctest -LE pty` 19/19；全部非 PTY RPC 用例（76 项）逐个通过；
  `test_changelog_and_settings` 的 RPC/设置校验部分通过（TUI/PTY 部分与 `test_tui_bridge` 需 PTY，
  由 CI 覆盖）。
