# pi-cpp 对齐状态与剩余清单（2026-12-29）

本文是「实施状态 + 剩余差距」的唯一现行来源，取代
[`parity-audit-2026-12-28.md`](parity-audit-2026-12-28.md) 中的状态性结论（旧文档保留为历史审计记录）。
编号统一使用 `S/C/T/X/A/P/E` 类目；旧编号的对应关系见 §1，避免同一项出现两套说法。

标记：**P1** 影响兼容深度/迁移，**P2** 长尾，**P3** 明确延后。
规模：**S** ≈ 50–150 行 + 测试，**M** ≈ 300–800 行，**L** > 1000 行或需重构。

---

## 1. 编号约定与旧编号映射

| 前缀 | 类目 |
| --- | --- |
| `S` | settings 键（`settings.json`） |
| `C` | CLI 开关与子命令 |
| `T` | TUI 交互与斜杠命令 |
| `X` | 扩展运行时（虚拟模块/Node 兼容/沙箱） |
| `A` | Agent 与 SDK 语义 |
| `P` | 协议与工具长尾 |
| `E` | 工程化与验收 |

旧审计批次与条目映射（仅作历史对照）：

| 旧编号 | 旧主题 | 新编号 / 状态 |
| --- | --- | --- |
| ① | Node 后端版本守卫与降级 | 已完成 |
| ② | `-e/--extension`（含 `builtin:`） | 已完成 |
| ③ | 扩展事件 `model_select`/`thinking_level_select` | 已完成 |
| ④ | `providers/all` 与 provider 模块 | 已完成（`providers/<id>.models` 由 X3 补齐） |
| ⑤ | `pi-images` / `pi-durable/images*` | 已完成 |
| ⑥ | `--offline` / `--verbose` | 已完成 |
| ⑦ | `pi-messages` 适配器 | 已完成 |
| ⑧ | 7 个有行为含义的设置键 | `S1`–`S3` 已完成；剩余 `S4`–`S7` |
| ⑨ | 外部编辑器 Ctrl+G | 已完成（`T1`，见 §2） |
| ⑩ | 嵌套工具调用 `parentToolCallId` | 剩余 → `A1` |
| ⑪ | auth 迁移 `oauth.json`→`auth.json` | **已撤回** → §3 / `A5` |
| ⑫ | C++ 库 AgentOptions 钩子下沉 | 剩余 → `A2` |
| A1（旧） | `pi-messages` 协议缺失 | 已完成（⑦） |
| A2（旧） | `providers/all` 空对象/缺查询函数 | 已完成（④） |
| A3（旧） | 44 个 provider 工厂模块 | 已完成（④ + `X3`） |
| A4（旧） | `bedrock` / 两个 lazy `classify` 空壳 | 已完成（`X2`） |
| A5（旧） | `pi-images` / `pi-durable/images*` 空壳 | 已完成（⑤） |
| A6（旧） | `createModels().stream*` 抛错 | 已完成（`X1`） |
| B1（旧） | 扩展事件名/payload | 已完成（③） |
| B2（旧） | `parentToolCallId` | 剩余 → `A1` |
| B3（旧） | `AgentOptions` 钩子 | 剩余 → `A2` |
| B4（旧） | 虚拟模型 | **误判**：`registerVirtualModel` 已实现（见 §3 备注） |
| B5（旧） | provider composer / billing | 剩余 → `A6` |
| B6（旧） | auth 迁移 | **已撤回** → §3 / `A5` |
| B7（旧） | cache warming | 剩余 → `A3` |
| B8（旧） | usage 汇总模型 | 剩余 → `A4` |
| C1（旧） | 搜索后端语义差异 | 剩余 → `P3` |
| C2（旧） | 工具 details 对拍 | 剩余 → `P2` |
| D1（旧） | `-e` 缺失 | 已完成（②） |
| D3（旧） | QuickJS Node 内建缺口 | 剩余 → `X8` |
| D4（旧） | ts-strip 语法缺口 | 剩余 → `X11` |
| D5（旧） | Node 后端 Windows | 剩余 → `X10` |
| D6（旧） | 审计只看名称 | 已完成（`X9`） |
| E1 / E2（旧） | 真实 OAuth/MCP、MCPApps UI | 剩余 → `E6`；MCPApps UI 不做 |
| F1（旧） | 外部编辑器 | 已完成（`T1`，见 §2） |
| F2（旧） | 图片粘贴 | 剩余 → `T2` |
| F3（旧） | `tuiMode`/fullscreen | 剩余 → `C2`（键见 `S12`） |
| F4（旧） | 终端实机验收 | 剩余 → `E3` 备注 |
| G1（旧） | 真实 provider 账号 | 剩余 → `E2` |
| G2（旧） | macOS CI | 剩余 → `E3` |
| G3（旧） | 预编译发布物 | 剩余 → `E4`（现仅 deb/rpm） |
| G4（旧） | C++ SDK 文档 | 剩余 → `E5` |
| T1–T2（旧） | Node 版本守卫 / 测试基线漂移 | 已完成（① 的守卫 + 基线文档修正） |
| T3（旧） | `compare_rpc.py` 不可复现 | 剩余 → `E1` |

> 旧编号 `A5`（pi-images）与本文 `A5`（auth 迁移）同名不同义：前者已完成（⑤），后者已撤回（§3）。

---

## 2. 已完成项（逐项：现状 / 改动位置 / 验证）

| 编号 | 现状 | 改动位置 | 验证 |
| --- | --- | --- | --- |
| ① Node 版本守卫 + `auto` 回退诊断 | `node`/`auto` 启动探测 Node ≥ 22.15，不满足时降级并给出诊断 | [node_backend.cpp](src/runtime/src/pi_ext/node_backend.cpp)、[pi_ext_host.cpp](src/runtime/src/pi_ext/pi_ext_host.cpp) | `ctest -R pi_ext`；`rpc_test.node_runtime_available()` 能力探测跳过 |
| ② `-e/--extension`（含 `builtin:`） | 可重复；`builtin:<name>` 强制启用内置扩展；`--no-extensions` 下仍加载 CLI 扩展；排除项对 `-e` 不生效；未知内置/不存在路径产生非致命诊断 | [config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[pi_ext_host.cpp](src/runtime/src/pi_ext/pi_ext_host.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `rpc_test.test_cli_extension_resources`（相对 cwd 解析、`-ne` 组合、`builtin:mcp` 后 `/settings`） |
| ③ 扩展事件对齐 | `model_select`/`thinking_level_select` 名称与 payload 对齐上游，补发 `project_trust` | [rpc.cpp](src/runtime/src/rpc.cpp)、[extension-events.md](extension-events.md) | `ctest -R (pi_ext|rpc)`；`docs/extension-events.md` 用例说明 |
| ④ `providers/all` 与 43 个工厂 | `builtinModels(options)` 为函数并返回可写 registry；补齐 `getBuiltin*`/`getAllBuiltinModels`/`getBuiltinModelDataGeneratedAt`/`builtinProviders`；44 provider、1964 模型（`providers/all` 跳过 `google-ai-ultra`） | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp)、[builtin_catalog.cpp](src/runtime/src/builtin_catalog.cpp) | `ctest -R pi_ext`（工厂数量、逐 provider 模型查询、`builtinModels` 为函数） |
| ⑤ 图像桥接真实缩放 | `pi-images` 与 `pi-durable/images*` 经宿主 `images.fit` 调 C++ 解码/EXIF/缩放/编码；`openImageJob` 实现 `check/fit/shrink/png/jpeg`；`images/fit` 的 `atob` 二进制损坏已修 | [image.cpp](src/ai/src/image.cpp)、[pi_ext_host.cpp](src/runtime/src/pi_ext/pi_ext_host.cpp)、[pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext`（16×16 PNG → 8×8，6 个处理器 + job + `fitImages` 共 4 条断言） |
| ⑥ `--offline` / `--verbose` | `--offline` 在任何子命令前置 `PI_OFFLINE=1`+`PI_SKIP_VERSION_CHECK=1`；`--verbose` 打印启动详情并转发给 TUI 子进程 | [rpc.cpp](src/runtime/src/rpc.cpp)、[config.cpp](src/runtime/src/config.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `models_refresh_test.py`（`--offline` 零请求、`refreshed=0`）；`rpc_test.test_verbose_startup_details` |
| ⑦ `pi-messages` 适配器 | `POST <baseUrl>/messages`，`{model, context:{messages}, options}`；pi 原生消息与 `toolsAdded` system 消息；解码 `text/thinking/toolcall/done/error`、usage/cost、`pi_messages_rewrite` 诊断、缺终止事件报错、HTTP 错误含 code | [pi_messages.cpp](src/ai/src/pi_messages.cpp)、[adapter.cpp](src/ai/src/adapter.cpp) | `ctest -R (ai_mock_sse|core)`；`rpc_test.test_pi_messages_provider`（`--provider radius` 端到端） |
| `X1` `createModels().stream*` | 转发宿主流式（root 直调本地实现；`models` 模块 import root），不再抛 “Model runtime is not attached” | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext`（`streamSimple`/`complete` 得到宿主 `bridge-reply`） |
| `X2` `bedrock` + 两个 lazy `classify` | `bedrock-provider` 返回内置 `amazon-bedrock` 工厂；`llama-cpp-classify.lazy`/`typesafe-system-one.lazy` 的 `classify()` 经宿主 `models.classify` 调 C++ 分类器 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext`（`bedrockProvider()` 形状、两个 `classify` 可调用并返回带 `stopReason` 对象） |
| `X3` `providers/<id>.models` | 为 44 个 provider 生成 `<ID>_MODELS` / `<ID>_IMAGE_MODELS` / `<ID>_CLASSIFIER_MODELS`（按 id 键控）并注册 mariozechner 别名 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext`（`GROQ_MODELS`、`ANTHROPIC_MODELS`、`RADIUS_*` = 41/11/8） |
| `X9` 审计脚本识别空壳 | 解析每个 `export function` 体，报 `stub`（只 throw）与 `partial`（声明不支持）；`--stubs` / `--fail-on-stubs` | [audit_pi_ext_exports.py](scripts/audit_pi_ext_exports.py) | `python3 scripts/audit_pi_ext_exports.py` → `0 missing`、`STUBS: 17 (11 hard)`；`--fail-on-stubs` rc=1 |
| `pi-agent-core:streamSimple` | 不再抛 “not available in extensions”：优先 `defaultStreamFn`，否则转发 `pi-ai` 宿主流式 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext`（`agentCoreStreamSimple` → `bridge-reply`）；审计 stub 列表不再包含该导出 |
| `C4` 顶层包命令别名 | `install/remove/uninstall/list` 与 `update <source>` 映射到 `packages` 子命令；`pi-cpp update`（`self|models|packages|all`）保持原义 | [rpc.cpp](src/runtime/src/rpc.cpp)、[packages.md](packages.md) | `rpc_test.test_package_command_aliases`（`list` 与 `packages list` 输出一致；四个别名 `--help` rc=0） |
| `S1` `quietStartup` | 三态生效：`false`（默认）显示头部 + 明细 + 欢迎提示，`"header"` 只保留头部（徽标/欢迎提示），`true` 仅保留运行状态；`--verbose` 覆盖该设置；非法值回退 `false` 并输出 `pi-cpp: settings:` 诊断 | [config.hpp](src/runtime/src/config.hpp)（`QuietStartup` 枚举/`settingsDiagnostics`）、[config.cpp](src/runtime/src/config.cpp)（解析与诊断）、[rpc.cpp](src/runtime/src/rpc.cpp)（`get_ui_settings` 返回 `false\|"header"\|true`、诊断输出）、[tui.cpp](src/runtime/src/tui.cpp)（首帧前同步拉取 + 头部/明细/欢迎提示渲染） | `rpc_test.test_quiet_startup`（三态返回值、非法值诊断与回退、`--verbose` 优先级）；PTY 冒烟确认三种模式的实际渲染 |
| `S2` `hideThinkingBlock` | 默认 `false`；`true` 时完全不渲染 thinking 块；`get_ui_settings` 暴露；`update_settings` 即时生效；`Ctrl+T`（`app.thinking.toggle`）翻转并持久化（与上游一致），`/settings` 增加 `Hide thinking block` 行；非法值回退 `false` + 诊断 | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)（`get_ui_settings`/`settingsSummary`/`update_settings` 校验与应用）、[tui.cpp](src/runtime/src/tui.cpp)（渲染、`Ctrl+T`、`/settings` 行） | `rpc_test.test_hide_thinking_and_skill_commands`（默认值、即时生效、持久化、非法 patch 与 settings 值）；`test_tui_bridge`（`Ctrl+T` 提示与 `settings.json` 写入、`/settings` 行） |
| `S3` `enableSkillCommands` | 默认 `true`；关闭后 `/skill:<name>` 不再出现在命令发现面（`get_commands` → TUI `/help`、Tab 补全、命令列表），手动输入仍展开（上游语义）；支持废弃 `skills.enableSkillCommands` 对象形式；`update_settings`/`/settings` 即时切换；非法值回退 `true` + 诊断 | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)（`get_commands` 过滤、`settingsSummary`/`update_settings`）、[tui.cpp](src/runtime/src/tui.cpp)（`/settings` 行 + 更新后重拉 `get_commands`） | `rpc_test.test_hide_thinking_and_skill_commands`（发现面过滤、手动展开、废弃形式、非法值诊断） |
| `T1` Ctrl+G 外部编辑器 | settings `externalEditor` > `$VISUAL` > `$EDITOR` > `nano`/`notepad`；临时文件编辑后写回输入框（去 BOM/单个尾换行）；启动失败、非零退出、内容未变分别提示且不改输入；`WithRestoredIO` 恢复终端；`externalEditor` 经 `get_ui_settings`/`update_settings` 暴露 | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp)（`openExternalEditor` + `app.editor.external`） | `rpc_test.test_tui_external_editor_and_commands`（成功写回、非零退出、内容未变、`$VISUAL` 回退）；`test_import_session_rpc_and_scoped_models`（设置暴露/持久化） |
| `T3` 4 个内建斜杠命令 | `/scoped-models`（多选写 `enabledModels`，全选=不限定）、`/import <jsonl>`（确认 → RPC `import_session` → `switch_session`，复用 `importSessionFile`）、`/changelog`（解析 `CHANGELOG.md` `## [x.y.z]` 倒序；无文件提示）、`/hotkeys`（生效键位 + 扩展快捷键）；RPC 侧新增 `import_session` 与 `enabledModels`/`externalEditor` 的 `update_settings` | [tui.cpp](src/runtime/src/tui.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[ecosystem_cli.cpp](src/runtime/src/ecosystem_cli.cpp)（`importSessionFile`）、[ecosystem_cli.hpp](src/runtime/src/ecosystem_cli.hpp) | `test_import_session_rpc_and_scoped_models`（导入、重复/缺失、`enabledModels` 过滤）；`test_tui_external_editor_and_commands`（4 个命令的界面行为）；`test_import_and_prompt_history`（CLI 导入回归） |

当前基线：`ctest` **14/14 通过**；`scripts/audit_pi_ext_exports.py` 扫描 209 个虚拟模块、**0 missing**。

---

## 3. 已撤回：`A5` auth 迁移（不做）

- **决定**：不与原版 pi 共用/迁移配置目录。用户换用 pi-cpp 时**重新输入 API key**即可。
- **已移除**：`migrateLegacyAuth()` 及声明、`loadConfig` 调用点、`tests/test_auth_migration.cpp` 与 ctest 注册、
  `rpc_test.test_legacy_auth_migration`、[auth.md](auth.md) 相关章节。
- **现状确认**：`src/` 中 `oauth.json` 与 `'"apiKeys"'` 均 0 命中；启动期不读写 `~/.pi/agent` 等外部配置目录，
  只使用自身 `auth.json`（及既有只读回退路径，属原有行为）。
- 备注（旧 B4 误判更正）：虚拟模型并非缺失，扩展 API 为 `pi.registerVirtualModel`，运行时已实现注册与路由。

---

## 4. 剩余清单

### 4.1 `S` settings 键（`settings.json`）

pi-cpp 按键显式读取，未知键**静默忽略**（[config.cpp](src/runtime/src/config.cpp)），因此下列键现状均为「不报错、不生效」。

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `S4` | `doubleEscapeAction`（`fork\|tree\|none`）未实现 | 上游 `core/settings-schema.ts`（`doubleEscapeAction`） | P2 | S |
| `S5` | `treeFilterMode` 未实现：`/tree` 无过滤档位 | 上游 `core/settings-schema.ts`（`treeFilterMode`） | P2 | S |
| `S6` | `notices`（`cacheWarming`/`compactionCosts`）与 `showCacheMissNotices` 未实现 | 上游 `core/settings-schema.ts`；依赖 `A3` 缓存预热 | P2 | M |
| `S7` | `warnings`（trust/settings 告警开关）未实现 | 上游 `core/settings-schema.ts`（`warnings`） | P2 | S |
| `S8` | `queueMode` 旧键未迁移/未接受（上游已 deprecated → `steeringMode`）；pi-cpp 已有 `steeringMode` | 上游 schema 的 deprecated 段；`grep steeringMode src/` 命中 | P3 | S |
| `S9` | `sessionShareDestination`（`auto\|gist\|radius`）未实现：`/share` 仅 gist | 上游 schema；`share` 仅 `--gist` | P2 | S |
| `S10` | `lastChangelogVersion`/`collapseChangelog`/`radiusIntroShown`/`extensionChangelogVersions` 未实现（与 `T3` 的 `/changelog` 同源） | 上游 schema | P2 | S |
| `S11` | `enableAnalytics`/`trackingId` 未实现（无遥测） | 上游 schema | P3 | — |
| `S12` | 主题/全屏类键静默失效：`theme`、`tuiMode`、`fullscreen*`、`editorPaddingX`、`outputPad`、`autocompleteMaxVisible`、`showHardwareCursor` | 上游 schema；主题/全屏属明确不做 | P3 | S（加诊断） |

### 4.2 `C` CLI 与子命令

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `C1` | `--use-theme <name>`、`--theme <path>` 未解析（`--no-themes` 接受但空转） | 上游 `cli/args.ts` 42 个 flag 与 [config.cpp](src/runtime/src/config.cpp) 解析集做差，仅剩此 2 个 + `--tui-mode` | P2 | S |
| `C2` | `--tui-mode <fullscreen\|regular>` 未解析（旧 `F3`/`T5` 并入此项，键见 `S12`） | 同上 | P2 | S |
| `C3` | 无 `pi config` 子命令（上游为可交互资源开关 TUI，含 `-l/--local`、`--approve/--no-approve`） | 上游 `package-manager-cli.ts` 的 `handleConfigCommand`；[rpc.cpp](src/runtime/src/rpc.cpp) 子命令分派无 `config` | P2 | M |
| `C4` | 已完成（见 §2） | — | — | — |

### 4.3 `T` TUI 与斜杠命令

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `T2` | 剪贴板/终端图片粘贴未实现 | `grep imagePaste src/` = 0 | P2 | M |

### 4.4 `X` 扩展运行时

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `X1`–`X3`、`X9` | 已完成（见 §2） | — | — | — |
| `X4` | `pi-ai/api/*` 子模块大面积未注册（缺 41 个，含真模块 `bedrock-converse-stream`、`cloudflare-workers-ai-system-one`、`google-interactions`、`llama-cpp-classify`、`openai-decisions`、`openrouter-images`、`openrouter-chat-images`、`pi-decision`、`pi-image`、`typesafe-system-one`、`classifier-shared`、`google-shared`、`system-one-shared`、`transform-messages`、`json-request`、`strict-tool-rejections`、`openai-completions-reasoning` 及各 `.lazy` 变体） | 上游 `packages/ai/src/api/*.ts` 与 shim 注册名集合做差（已注册 16 个） | P2 | S–M |
| `X5` | `providers/faux` 的 `createFauxProvider().stream*` 仍抛错；上游还导出 `fauxText/fauxThinking/fauxToolCall/fauxAssistantMessage/createFauxCore` | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp)（审计报 `partial`） | P2 | S |
| `X6` | `InteractiveMode` 构造直接抛错（扩展内嵌 TUI 场景） | 同上 | P2 | L（不建议做） |
| `X7` | `pi-durable` `NodeExecutionEnv.watch()` 返回 `not_supported`；Cloudflare 沙箱 `serveCodemodeRemote`/`loadQuickJSWasm` 抛错 | 同上 | P2 | M / 不做 |
| `X8` | QuickJS Node 内建缺口：`tls.connect`、`crypto.generateKeyPair/createECDH/createDiffieHellman/scrypt`、`child_process.fork`、`http2`/`dgram`/`repl`/`wasi`/`WebAssembly`/`vm` | 同上；`docs/node-compat.md` 已声明，靠系统 Node 兜底 | P2 | L |
| `X10` | `--extension-runtime node` 在 Windows 不可用；需 Node ≥ 22.15 | [node_backend.cpp](src/runtime/src/pi_ext/node_backend.cpp)、[pi-extensions.md](pi-extensions.md) | P2 | M |
| `X11` | ts-strip 不支持 `enum`、运行时 `namespace`、decorator、JSX（显式诊断后回退 Node） | `third_party/ts-strip/ts_strip.cpp` 对应分支 | P1 | M（至少补 `enum`/`namespace`） |
| `X12` | 审计脚本只扫 `export function`，类/对象方法里的空壳（如 `NodeExecutionEnv.watch`）不报 | [audit_pi_ext_exports.py](scripts/audit_pi_ext_exports.py) 的 `stub_report()` | P2 | S |

### 4.5 `A` Agent 与 SDK

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `A1` | 嵌套工具调用无 `parentToolCallId`，子调用 usage 不归属 | 全仓库 `parentToolCallId` = 0；上游 `nested-tool-calls.ts` | P1 | M |
| `A2` | C++ 库 `pi::agent::AgentOptions` 缺 `convertToLlm`/`transformContext`/`prepareRequest`/`finishTurn`/`prepareNextTurn*`/`transport`/`identity`/`maxRetryDelayMs`（仅 JS shim 有） | [types.hpp](src/agent/include/pi/agent/types.hpp) vs 上游；`grep prepareRequest src/` 仅命中 shim | P2 | L |
| `A3` | prompt cache warming 未实现（`cacheWarming` off/streaming/idle、cache-miss 提示、成本提示） | `grep cacheWarm src/` = 0 | P2 | L |
| `A4` | 缺 `usage` 汇总模型（上游 `usage-totals.ts`），现仅 `get_session_stats` 内联累加 | `grep usageTotals src/` = 0；[rpc.cpp](src/runtime/src/rpc.cpp) | P2 | S–M |
| `A5` | **已撤回，不做**（见 §3） | — | — | — |
| `A6` | 缺 provider composer / preferred providers / radius billing（credit pool `(sub)`/`(payg)` 标签） | `grep providerComposer/creditPool/radiusBilling src/` = 0 | P2 | M–L |

### 4.6 `P` 协议与工具长尾

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `P1` | `pi-messages` 的 `debug=1`（rewrite 调试元数据）与请求级 `onPayload` 改写未暴露（`StreamRequest` 无对应字段） | [pi_messages.cpp](src/ai/src/pi_messages.cpp) vs 上游 `api/pi-messages.ts` | P2 | S |
| `P2` | 工具 `details`/`structuredContent` 无机器化对拍（扩展渲染器可能拿到不同字段集） | 无快照用例 | P2 | S |
| `P3` | `grep`/`find` 原生后端仅 Linux（pcre2/lzma/liburing/jemalloc），非 Linux 走内置实现，语义与 ripgrep/fd 有差 | [CMakeLists.txt](CMakeLists.txt)、[search-backends.md](search-backends.md) | P2 | M |

### 4.7 `E` 工程化与验收

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `E1` | `compare_rpc.py` 基线不可复现（本机无 `pi`，`tmp/pi-1.11.0` 无 `node_modules`） | `which pi` 未安装（实测） | P1 | S |
| `E2` | 真实 provider 账号仅 DeepSeek 实测过，其余协议只有 mock | `GAPS.md`；`scripts/real_provider_e2e.py` 需真实 key | P1 | S（外部依赖） |
| `E3` | macOS 已移出 CI；终端实机验收缺（Kitty/iTerm2/macOS/Windows） | [.github/workflows/ci.yml](.github/workflows/ci.yml) 仅 ubuntu + windows | P2 | S |
| `E4` | Release 仅 deb/rpm（无 macOS/Windows 产物、无通用 tar） | 同上 release job | P2 | M |
| `E5` | 无 C++ SDK 头文档/ABI 说明（与 `A2` 绑定） | `docs/` 无 `sdk*.md` | P2 | M |
| `E6` | 真实 MCP server / OAuth 未实机验收（仅 mock） | `GAPS.md`；无真实凭据 | P1 | S（外部依赖） |

---

## 5. 明确不做（不计入差距）

`themes`/主题运行时、ACP、PowerShell、MCPApps UI、真 overlay/坐标焦点、Markdown 表格/链接/斜体、
session-export 组件库、fullscreen TUI（`C2`/`S12` 仅接受参数并保持 no-op）、扩展 sandbox（与上游一致，均为用户权限）、
跨应用配置目录读取与凭据迁移（§3）。

---

## 6. 建议执行顺序

1. 扩展语义收尾：`X4`、`X5`、`X12`（配额小、影响扩展兼容）
2. 行为开关：`C1`/`C2`（`S1`–`S3`、`T1`、`T3` 已完成）
3. 迁移与兼容：`C3`
4. Agent 深层：`A1` → `A3` → `A2`/`A6`
5. 工程化：`E1`/`E2`/`E6` → `E3`/`E4`/`E5`
