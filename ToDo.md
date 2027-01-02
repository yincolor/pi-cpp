# pi-cpp ToDo（会话交接快照）

> **范围与现行边界唯一来源：[`docs/scope.md`](docs/scope.md)**（2027-01-02 冻结：自有精简 C++ harness，RPC 为主入口，pi 兼容与 Node 扩展后端已移除）。
> 能力与限制见 [`docs/gap-analysis.md`](docs/gap-analysis.md)；插件契约 [`docs/plugins.md`](docs/plugins.md)；验收 [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md)。
> 基线（2027-01-02）：构建无告警；`ctest` **20 项**（portable 14 项）；无 `/dev/pts` 环境 `ctest -LE pty` **19/19 通过**；默认 UA `pi-cpp/0.1.0`；配置根 `~/.config/pi-cpp`；项目目录 `.pi-cpp/`。

## 最新状态（2027-01-02：自有化收敛完成）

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
- **验证**：`ctest -LE pty` 19/19 通过（含 `plugins`、`rpc_conformance`）；关键 RPC 用例逐个通过（`test_own_plugin_api`、`test_tool_search_and_exposure`、`test_extension_event_api`、`test_pi_config_cli`、`test_example_plugin_packages`、`test_cli_extension_resources`、`test_reload_hot_reload`、`test_batch_b_settings`、`test_extension_ui_details`）。

## 下一步（按需排期）

1. **重建 RPC 回归**：按自有插件 API 补回此前随旧兼容层移除的 TUI bridge、信任门控组合、slash 命令全集、settings 剩余键与媒体 RPC 用例。
2. **插件 API v0.2**：补 `ctx.fs` 常用操作（stat/mkdir/remove/rename/readBytes/writeBytes）；`ctx.http` 流式/取消/二进制响应；`ctx.exec` 进度/取消；真实会话中验证 `ctx.session` 落盘与 reload 恢复；插件诊断/列表（`plugins list`/doctor）。
3. **Host bootstrap 裁剪**：`host_bootstrap.js` 中历史通用桥接逻辑可按插件协议继续精简。
4. **真实环境验收（需外部凭据/机器）**：非 DeepSeek provider、外部 MCP/OAuth、macOS/Windows 终端实机（按 `docs/acceptance-runbook.md` 执行）。
5. **明确不做/暂缓**：Node 扩展后端、npm 源、pi 兼容虚拟模块、chord/durable/telemetry 原生引擎、PowerShell 工具、模型目录按需加载、clang 工具链（linter/formatter）、marketplace/远程分发。
