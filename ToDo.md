# pi-cpp ToDo（会话交接快照）

> **范围与现行边界唯一来源：[`docs/scope.md`](docs/scope.md)**（2027-01-02 冻结：自有精简 C++ harness，RPC 为主入口，pi 兼容与 Node 扩展后端已移除）。
> 能力与限制见 [`docs/gap-analysis.md`](docs/gap-analysis.md)；插件契约 [`docs/plugins.md`](docs/plugins.md)；验收 [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md)。
> 基线（2027-01-02）：构建无告警；`ctest` **20 项**（portable 14 项）；无 `/dev/pts` 环境 `ctest -LE pty` **19/19 通过**；默认 UA `pi-cpp/0.1.0`；配置根 `~/.config/pi-cpp`；项目目录 `.pi-cpp/`。

## 最新状态（2027-01-02：自有化收敛 + 插件 API v0.2 + P2.4 回归重建）

- **范围冻结**：B（UA/配置根/项目目录）+ A（15 项 parity 工具/文档删除）实施；P2-C profiling、P2-D 看门狗、P2-G 资源拆分实施。
- **放弃 Node.js 与 pi 兼容**：删除 Node 扩展后端/回退与旧虚拟模块/Node 内置 shim/默认函数插件加载；QuickJS 为唯一插件运行时。
- **自有插件 API v0.1**：`pi-cpp` 模块（`definePlugin`、`schema`、工具/命令/快捷键/flag/事件/UI/session/provider/MCP 注册与宿主能力 `ctx.fs/env/exec/http/ui/session`）；发现路径 `.pi-cpp/plugins/` 与 `<agentDir>/plugins/`（trust 门控）。
- **本轮收敛（2027-01-02）**：
  - 资源与构建：恢复 `resources/plugins/host_bootstrap.js` + `modules/PiCpp.js`，`cmake/generate_plugin_js_header.cmake` 生成 `plugin_js_sources.hpp`（修复干净构建下 `kBootstrap` 缺失）；旧 `resources/pi_ext_js`、`third_party/node-js` 已删。
  - 内部命名自有化：`src/runtime/src/plugins/`（`PluginHost`、`plugin_host.*`、`plugin_codemode_worker.*`、`plugin_sqlite.*`、`plugin_virtual_modules.*`）；ctest `plugins`；`pluginHost.call` / `pluginHost.callAsync` 与 `__pi_cpp_*` 全局；`PI_CPP_PLUGIN_TIMEOUT_MS`/`PI_CPP_PLUGIN_PROFILE`；缓存 `<agentDir>/cache/plugins/`；会话 custom 类型 `pi-cpp.tool-search-loaded`/`pi-cpp.virtual-model-state`。
  - 清单自有化：`package.json` 使用 `"pi-cpp": {plugins, skills, prompts}`（拒绝旧 `"pi"`）；settings `packages[]` 过滤键 `plugins`；原生包 CLI 使用 `pi-cpp-package.json` + `resources.plugins`（拒绝 `pi-package.json`/`resources.extensions`）；示例包与夹具迁移。
  - 异步宿主调用：新增 `pluginHost.callAsync`；`ctx.exec`/`ctx.http.fetch` 在宿主工作线程执行并经 `JsLoop::PromiseResolver` 结算；await 期间看门狗暂停计时并在 settle 后恢复（`JsRuntime::suspend/resumeExecutionDeadline`），入口 await 上限提升到 300000 ms。
  - 测试：`plugins` 新增异步 exec（await 期间定时器触发）与看门狗暂停回归；修复 `rpc_test.py` 缺失的 `MCP_SERVER_SCRIPT`/旧插件夹具，迁移 `test_tool_search_and_exposure`、`test_extension_event_api`、`test_cli_extension_resources`、`test_reload_hot_reload`、`test_pi_config_cli`、`test_example_plugin_packages` 到自有插件 API/清单。
  - 文档：重写 `docs/plugins.md`、`docs/packages.md`、`docs/acceptance-runbook.md`、`docs/gap-analysis.md`、`ToDo.md` 与 `CHANGELOG.md`；同步 README、`docs/scope.md`、`docs/ci.md`、`docs/tool-search.md`、`docs/project-settings.md` 等残留引用。
  - 术语统一（P1.1）：CLI `--plugin`/`--no-plugins`、`plugins list|info|validate`、settings `plugins`（旧键迁移诊断）、`pi config` 资源类型与写入键 `plugins`、`warnings` 键 `plugins`、verbose `plugins=`；packages 内部资源类型统一 `plugins`；旧 `--extension`/`--no-extensions`/`extensions` 子命令返回迁移错误；shell completion/help/docs/tests/fixtures 同步（见 `docs/scope.md` §6.7）。
- **插件 API v0.2 与 P2.4 回归重建（2027-01-02）**：
  - v0.2：`ctx.fs` 补齐 `stat/mkdir/remove/rename/readBytes/writeBytes`；`ctx.http.fetch` 增加 `bytes()`、异步流式 `body` 与 `signal` 取消（`/pi-stream` chunked mock 端点）；`ctx.exec` 增加 `signal` 取消与 `onStdout`/`onStderr` 进度；新增 `ctx.models`、`ctx.executeTool`、`api.unregisterMcpServer`、`createAbortController()`；`ctx.session.getEntries()/getSessionId()` 读最新快照；宿主异步 op 注册表 + `plugin.cancel` + `__pi_cpp_plugin_event` 进度事件；bootstrap 同步桥（sendMessage/executeTool/models.*）修复为 sync+Promise（不再误用 callAsync）。
  - 诊断：PluginHost 记录 per-plugin 来源/状态/耗时/错误 + 缓存统计；RPC `get_plugins`；`pi-cpp doctor` 增加 `plugins` 静态检查；目录入口按目录名命名；缓存按源码 hash 失效验证。
  - 测试：`plugins` 单测补 v0.2 fs/exec 进度+取消、setup 抛错隔离、重复注册、缓存失效与诊断；RPC 新增 `test_plugin_api_v2`、`test_plugin_session_persistence`、`test_plugin_diagnostics`；重建 18 个旧用例（信任门控、slash 命令全集、remaining settings、prompt order、branch summary、nested tool calls、media RPC、plugin tools/hooks、commands/UI、packages/CLI、MCP p0-7、flags/shortcuts/active tools、hook semantics、changelog/settings、TUI bridge、auto compaction、package aliases）。
  - 文档：`docs/plugins.md` v0.2、`docs/scope.md` §6.8、`docs/gap-analysis.md`、`docs/project-settings.md`、`docs/media-tools.md`、`docs/slash-commands.md`、`docs/tui.md`、`docs/terminal-acceptance.md`、`README.md`、`CHANGELOG.md` 同步。
- **验证**：`ctest -LE pty` 19/19 通过（含 `plugins`、`rpc_conformance`）；全部非 PTY RPC 用例（76 项）逐个通过；TUI/PTY 用例（`test_tui_bridge`、`test_changelog_and_settings` 的 TUI 部分等）需 `/dev/pts`，容器内未跑、由 CI 覆盖。

## 下一步（按需排期）

1. **Host bootstrap 裁剪**：`host_bootstrap.js` 中历史通用桥接逻辑可按插件协议继续精简。
2. **真实环境验收（需外部凭据/机器）**：非 DeepSeek provider、外部 MCP/OAuth、macOS/Windows 终端实机（按 `docs/acceptance-runbook.md` 执行）。
3. **插件协议再扩展（按需）**：自定义渲染组件/编辑器协议、虚拟模型路由、交互式子进程句柄、worker 线程、插件间通信。
4. **明确不做/暂缓**：Node 扩展后端、npm 源、pi 兼容虚拟模块、chord/durable/telemetry 原生引擎、PowerShell 工具、模型目录按需加载、clang 工具链（linter/formatter）、marketplace/远程分发。
