# pi-cpp 对齐状态与剩余清单（2026-12-29）

> **实施记录（2027-01-02，扩展运行时路线定案）**：用户复核 “全部扩展迁移 Node + 每插件 `vm` 上下文
> + 预编译内置 JS 扩展 + 删除 QuickJS” 的评估报告与计划后确认**不实施**，维持现有 QuickJS
> 自包含 + 系统 Node `auto`/显式兜底策略；评估文档仅在被忽略目录 `tmp/`，未采纳、不作为施工计划。
> 源码/测试/运行时行为均无改动；交接顺序见 `ToDo.md` 顶部与 §6 优先级汇总。

> **实施记录（2027-01-01，durable/chord/telemetry 范围定案）**：按用户确认实施 B/A/A：
> `@earendil-works/chord`（含旧别名 `@mariozechner/chord` 及全部公开子路径）注册为 QuickJS
> 占位虚拟模块，导入抛 `ERR_PI_UNSUPPORTED`（带 `api`/`packageName`/`hint` 与
> `--extension-runtime node` 提示），不实现跨进程对象运行时；`pi-durable` 保持现有虚拟导出/存储 shim，
> `pi-telemetry` 保持虚拟导出 shim。`pi:unsupported` 新增 `UNSUPPORTED_PACKAGES`。定向验证：
> `ctest --test-dir build-san -R '^pi_ext$' --output-on-failure -j1` 1/1 通过（2027-01-01）；
> GitHub Actions CI 全绿已由用户确认。详见 §4.4、§5 与 `docs/node-compat.md` §2/§5。

> **复核记录（2026-12-29 晚）**：按当前代码与测试重新核对，不沿用旧清单结论。结论：
> `S1`–`S3`、`T1`、`T3`（主路径）已生效，复核方式见 §2 末尾；剩余 P1/P2 项全部经代码/命令
> 重新确认仍存在；新增 4 项复核发现（`T4`–`T6`、`E7`），见 §4.3、§4.7 与 §4.8。

> **实施记录（2026-12-29 晚，批次 A1/A2/E5）**：按用户确认的范围完成
> `A1`（嵌套工具调用 `parentToolCallId` + `nestedCalls` + usage 归属）、
> `A2`（`AgentOptions` 9 个钩子/选项下沉到 C++ 库）、`E5`（`docs/sdk.md`，覆盖全部五层）。
> 同时按用户决定收窄两处范围并记入本文档：`T4` **不做上传服务**，只做本地导出（§4.3/§5）；
> `X11` **只补 `enum` + 运行时 `namespace`**，decorator/JSX 保持显式诊断（§4.4）。
> 详见 §2 的 `A1`/`A2`/`E5` 行、§4.11 与 §6 批次 C/E/F。
>
> **实施记录（2027-01-01 后续批次）**：①修复 RPC 启动死锁——`project_trust` 事件在启动与 reload 路径均移至同步 `session_start` dispatch 之后（此前 handler 中 `await ctx.ui.*` 会与命令循环互相等待；事件顺序契约见 `docs/extension-events.md`）；②新增崩溃记录（`pi/runtime/crash_log.hpp`：`crashes.json` 最近 5 条/7 天、`std::terminate`+致命信号处理器 async-signal-safe 写入、启动未通知提示、`/bug` 报告打包并 redact）；③C++ SDK 可安装导出（`cmake --install` 五层公开头 + `ai/agent/tools/session` 四库 + vendored 归档 + `find_package(pi-cpp)` config + pkg-config；`CMakePresets.json`），树外消费已验收（`docs/sdk.md` §1）；④模型级 `headers` 的 `null` 删除语义对齐上游（`adapter.cpp`/`mistral.cpp`，含 `x-affinity` 抑制）；⑤测试扩至 23 项：catalog/config 单测、evals 行为套件（工具往返/abort/steering/目录契约）、models_refresh/smoke_pi_examples/audit_pi_ext_exports 接入 CTest、mock-remote-mcp 提取至 tests/ 并接入（协议 22 条 + 端到端 OAuth）；⑥smoke_pi_examples 客户端补 `extension_ui_request` 应答（修复 project-trust 示例挂起）；⑦CI 新增 sanitizer/coverage/benchmark job（已于 2027-01-02 CI 首跑全部成功，见顶部实施记录）；本地容器无 `/dev/pts`（`rpc`）与 SSL 证书环境（`pi_ext`）受限，`-LE pty` 下 21/22。

> **实施记录（2027-01-01 内存与模型目录重构）**：内置目录改为按 provider 分片解析（`builtin_catalog.cpp`），`Model.raw` 改为紧凑兼容字段并由 `modelToFullJson()` 重建完整模型 JSON；`ModelRegistry` 改为共享只读 provider + 写时复制（新增 `addSharedProvider`），活跃 provider 快照使用 `copyProviderMetadata()`；`types.cpp`/`config.cpp`/`rpc.cpp`/`mistral.cpp` 已同步。行为与对外模型 JSON 形状不变（`--list-models` 输出与重构前一致，`core`/`agent`/`session`/`rpc_conformance`/`rpc_upstream_parity` 及非 PTY RPC 集成用例通过）；详见 `docs/sdk.md` §2.5、`docs/auth.md` 内置目录章节与 `tmp/optimization-refactor-plan.md`。本地容器缺少 `/dev/pts` 且证书/WebSocket mock 环境受限，`pi_ext`/`ai_mock_sse`/`rpc` 三个用例需在对应 CI 环境复跑确认。

> **实施记录（2026-12-31 最终收口）**：GitHub Actions CI 已全部通过（Linux 全量、Windows MSVC portable + 便携 ZIP、Debian 12 全量与 deb/rpm/tar）；修复 Windows MSVC 编译/告警、Debian CI Node 依赖与 RPC 测试时序竞态。新增本地 `mock-remote-mcp` OAuth 实服务验收 8/8 通过，并修复 403 `insufficient_scope` challenge 被 JSON-RPC error 提前返回吞掉的客户端优先级 bug；详细记录见 §4.21。远程自更新与 Homebrew/npm 分发按用户要求暂不做，macOS/Windows Terminal 实机验收暂缓。
>
> **实施记录（2026-12-31 阶段 3B+）**：完成 flaky `rpc_conformance` 夹具加固、`pi config` package 资源开关、
> `emitResourcesDiscover` themePaths、QuickJS `webcrypto.subtle` 非对称/`X509Certificate` 实际解析/
> `node:http` chunked+keep-alive、TUI md4c Markdown 与搜索/树折叠/`sessionDir`/参数引号解析；
> E6 本地 `pi-mcp-adapter` Node 后端冒烟已记录。Windows 扩展后端边界已写入文档（后续最终收口 CI 已全绿，见顶部/§4.21）；
> 真实账号验收与远程自更新/分发按用户当前条件延后。
>
> **实施记录（2026-12-31 阶段 3B）**：完成 `T6`+`S10`（构建时嵌入 `CHANGELOG.md`、`/changelog` 数据源、
> 升级后首次启动「What's New」提示与 `lastChangelogVersion`/`collapseChangelog` 持久化、扩展更新提示）；
> 完成 `X8` 剩余三项（TLS ALPN 协商、`diffieHellman(serialized KeyObject)`、`worker_threads`
> `MessagePort` 转移与 host-backed `MessageChannel`）；真实 Kitty 0.26.5 与 xterm 379 各 31/31 验收
> 并修复真实终端键盘协议/Shift+Enter，记录见 §4.18；macOS/Windows Terminal 按用户要求暂缓。
>
> **实施记录（2026-12-31 阶段 3A）**：完成批次 F 验收执行收尾：新增 [acceptance-runbook.md](acceptance-runbook.md)
> （E2 凭据矩阵/命令、E6 MCP 冒烟步骤、E3 终端验收、E4 发布物验证与记录模板）；`real_provider_e2e.py`
> 增加 `--agent-dir`（OAuth `auth.json` 源目录）与 dry-run `authStoreAvailable`，补充 dry-run 断言；
> 本地复验 13 provider dry-run、E6 dry-run、TGZ/DEB 解包可执行与 15/15 ctest；真实凭据/真实终端/Windows runner 待外部条件。
>
> **实施记录（2026-12-31 阶段 2）**：完成 `P1`（`pi-messages` `debug=1` 与请求级 `onPayload`）、
> `P2`（工具 `details`/`structuredContent` 修复与机器化断言、扩展 `afterToolCall` 透传 `structuredContent`/`usage`）、
> `X7`（`NodeExecutionEnv.watch()` 轮询实现；Cloudflare 沙箱保持不做）、
> `X8` 可行子集（`crypto.scrypt`/密钥生成/ECDH/DH、`tls.connect`、`child_process.fork` 非 IPC、
> `moveMessagePortToContext` 基础兼容；完整 IPC/worker 语义仍由 Node 后端兜底）。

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
| ⑧ | 7 个有行为含义的设置键 | `S1`–`S5`/`S7`/`S8`/`S12` 已完成；`S6` 已完成（批次 J，见 §4.15） |
| ⑨ | 外部编辑器 Ctrl+G | 已完成（`T1`，见 §2） |
| ⑩ | 嵌套工具调用 `parentToolCallId` | 已完成（`A1`，见 §2/§4.11） |
| ⑪ | auth 迁移 `oauth.json`→`auth.json` | **已撤回** → §3 / `A5` |
| ⑫ | C++ 库 AgentOptions 钩子下沉 | 已完成（`A2`，见 §2/§4.11） |
| A1（旧） | `pi-messages` 协议缺失 | 已完成（⑦） |
| A2（旧） | `providers/all` 空对象/缺查询函数 | 已完成（④） |
| A3（旧） | 44 个 provider 工厂模块 | 已完成（④ + `X3`） |
| A4（旧） | `bedrock` / 两个 lazy `classify` 空壳 | 已完成（`X2`） |
| A5（旧） | `pi-images` / `pi-durable/images*` 空壳 | 已完成（⑤） |
| A6（旧） | `createModels().stream*` 抛错 | 已完成（`X1`） |
| B1（旧） | 扩展事件名/payload | 已完成（③） |
| B2（旧） | `parentToolCallId` | 已完成（`A1`，见 §2/§4.11） |
| B3（旧） | `AgentOptions` 钩子 | 已完成（`A2`，见 §2/§4.11） |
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
| G3（旧） | 预编译发布物 | 已完成（`E4`，阶段1：deb/rpm/tar/Windows ZIP + release CI） |
| G4（旧） | C++ SDK 文档 | 已完成（`E5`，见 §2/§4.11） |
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
| `X5` `providers/faux` 可流式 | 根 `@earendil-works/pi-ai` 实现完整 faux（`fauxText/fauxThinking/fauxToolCall/fauxAssistantMessage/createFauxCore/fauxProvider`，含 token 分片、thinking/text/toolCall 事件、usage 估算、deferred/abort 语义）；`providers/faux` re-export 并让 `createFauxProvider().stream/streamSimple` 走同一实现；`compat` 的 `anthropicMessagesApi`/`openAIResponsesApi` 转发宿主、`registerFauxProvider` 返回 `createFauxCore` 句柄 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext`：`createFauxProvider().stream` 产出 thinking/text/toolCall 事件与最终消息；`fauxProvider`/`createFauxCore` 形状断言；审计不再报 faux 空壳 |
| `X12` 审计方法级空壳 | 审计脚本可解析类/对象字面量成员方法（含 `static {}`、getter/setter/async/`*`），报告区分 `function` 与 `method`（含 `owner`/`export: Owner.method`），`--stubs` 汇总 functions/methods/hard | [audit_pi_ext_exports.py](scripts/audit_pi_ext_exports.py) | `python3 scripts/audit_pi_ext_exports.py --stubs` 输出 `STUBS: 30 (functions: 16, methods: 14, hard: 21)`；覆盖 `NodeExecutionEnv.watch`、`CodemodeSandbox*.execute`、`McpClient.*` 等方法 |
| `X4` 41 个 `pi-ai/api/*` 模块 | 上游 57 个 `.ts` 模块全部注册（新增 41）：10 个真模块（流/分类/图像按协议转发宿主 `stream*`/`models.classify`/`models.generateImages`，`llama-cpp-classify` 含 5 个 helper）、14 个共享工具模块、17 个 `.lazy`（导出名与上游一致，bedrock lazy 含 `setBedrockProviderModule/Loader`）；同步 `@mariozechner/pi-ai/api/*` 别名；补充 `constrained-sampling` 缺失导出 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | `ctest -R pi_ext` 导入全部新模块并断言关键导出；对上游 `packages/ai/src/api` 跑审计 **0 missing** |
| `E7` TUI `/mcp` 通知与输入竞态 | 设置选择器更新改为同步 `update_settings`（不再异步响应重开已按 Esc 关闭的选择器）；`/session`/`/tree`/`/mcp`/`/fork` 先写 loading 通知再发请求，避免快响应被 loading 覆盖；测试对响应后等待 footer `idle`，并在 `wait_for` 失败时打印等待历史/通知序列/关键状态/屏幕尾部 | [tui.cpp](src/runtime/src/tui.cpp)、[rpc_test.py](tests/rpc_test.py) | `test_tui_bridge` 连续 6 轮通过；全量 `ctest` 14/14 |
| `S4` `doubleEscapeAction` | 解析 `fork\|tree\|none`（非法回退 `tree` + 诊断）；空编辑器双击 Esc（500ms 内）按值打开 `/tree` 或 `/fork`，`none` 无动作；`/settings` 可循环切换；`get_ui_settings`/`update_settings` 同步 | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `test_batch_b_settings`、`test_tui_settings_batch_b` |
| `S5` `treeFilterMode` | 解析 `default\|no-tools\|user-only\|labeled-only\|all`（非法回退 `default` + 诊断）；`/tree` 按上游隐藏设置类条目/空 assistant/工具结果，并用 `app.tree.filter.*` 键切换、标题显示 `[no-tools]` 等、保留选中与标签 | 同上 | `test_tui_settings_batch_b`（`[user]` 过滤与 `ctrl+l` 空结果）；`/settings` 行 |
| `S7` `warnings` | 部分完成：解析 `warnings` 对象（非法类型/非布尔值回退默认 + 诊断）；`trust`/`settings`/`packages`/`extensions`/`themes`/`tui` 开关控制对应 `pi-cpp: <cat>:` 启动诊断与 TUI 启动信任提示；`/settings` 可逐项切换；`get_ui_settings`/`update_settings` 同步；`anthropicExtraUsage` 仅存储/暴露（无对应告警） | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `test_batch_b_settings`（`warnings.settings/trust/tui=false` 抑制诊断，`get_ui_settings` 仍暴露 `settingsDiagnostics`） |
| `S8` `queueMode` | 旧键 `queueMode` 按 `all\|one-at-a-time` 校验；无 `steeringMode` 时迁移并诊断 `queueMode is deprecated; migrated...`，同时设置时忽略 `queueMode`；RPC 更新同样迁移且持久化不再保留 `queueMode` | [config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp) | `test_batch_b_settings`（文件加载与实时 `update_settings`、持久化校验） |
| `S12` 布局/全屏键诊断 | `fullscreenExitOutput`/`fullscreenScrollbar`/`fullscreenCopyOnSelect`/`fullscreenWheelScrollLines`/`editorPaddingX`/`outputPad`/`autocompleteMaxVisible`/`showHardwareCursor` 解析并校验取值（非法回退默认 + 诊断），每个键输出一次性 `not supported ... no effect`，`get_ui_settings`/`/settings` 暴露值与 `settingsDiagnostics`，更新响应带 `updateDiagnostics`；视觉保持 no-op | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `test_batch_b_settings`（有效/非法/实时更新）、`test_tui_settings_batch_b`（`/settings` 行与诊断） |
| `C1`/`C2` CLI 主题与 TUI 模式 | `--theme <path>`（可重复，相对 cwd 解析并校验存在/JSON 文件）、`--use-theme <name>`、`--no-themes`（禁用配置主题发现、保留显式 `--theme`）、`--tui-mode regular\|fullscreen`（取值校验，CLI > settings `tuiMode`）；缺失/非法值打印 `pi-cpp: ...` 诊断并退出 2；主题运行时未实现与 `fullscreen` 回退均输出明确 `pi-cpp: themes:`/`pi-cpp: tui:` 提示；同步 `--help`、补全与 `get_ui_settings` 字段（`theme/noThemes/themes/tuiMode/tuiModeEffective`） | [config.hpp](src/runtime/src/config.hpp)、[config.cpp](src/runtime/src/config.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp)、[ecosystem_cli.cpp](src/runtime/src/ecosystem_cli.cpp) | `rpc_test.test_theme_and_tui_mode_cli`（help、非法/缺值、`=` 形式、CLI > settings、`--no-themes` 关系、缺失/非 JSON 路径诊断、fullscreen 回退诊断；测试进程打印解析结果/TUI 模式/主题取值） |

| `A1` 嵌套工具调用 | C++ agent 层新增 `NestedCallRecorder` / `NestedToolCallRunner`（`src/agent/{include/pi/agent,src}/nested_tool_calls.{hpp,cpp}`）：子调用走**完整工具管道**（参数校验 + `beforeToolCall`/`afterToolCall`，钩子上下文带 `parentToolCallId`）、id 为 `<parent>/<n>`、发射带 `parentToolCallId` 的 `tool_execution_start/update/end`、按上游 `NESTED_CALL_LIMITS`（256 调用 / 8KiB 单调用 / 32KiB 总量 / 500 错误字符）截断并标记 `complete=false`、子调用 usage 经 `combineUsage()` 汇总到父 tool result；`ToolResultMessage.nestedCalls` 序列化进 session（读取端向后兼容旧会话）；`parentToolCallId` 全链路透出（C++ 事件 → RPC 事件流 → 扩展 `tool_call`/`tool_result`/`tool_execution_*` 事件 → TUI 缩进渲染）；`tools.execute` 宿主桥改为走 `Agent::executeNestedToolCall()`（删除原内联管道），并用 `setNestedToolsProvider()` 保留对 catalog/deferred 工具的可达性；run 结束清理残留 scope | [nested_tool_calls.hpp](src/agent/include/pi/agent/nested_tool_calls.hpp)、[nested_tool_calls.cpp](src/agent/src/nested_tool_calls.cpp)、[types.hpp](src/agent/include/pi/agent/types.hpp)、[types.cpp](src/agent/src/types.cpp)、[agent.hpp](src/agent/include/pi/agent/agent.hpp)、[agent.cpp](src/agent/src/agent.cpp)、[session.cpp](src/session/src/session.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[pi_ext_host.cpp](src/runtime/src/pi_ext/pi_ext_host.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `tests/test_agent.cpp`：`testNestedToolCallsRecordAndUsage`（父 id、`<parent>/<n>` id、记录与 usage 汇总、transcript 不泄漏、序列化）、`testNestedToolCallErrorsAndLimits`（失败不抛、错误文本截断）、`testNestedRecorderLimits`（超限/未完成/空记录）、`testCombineUsage`、`testNestedHooksSeeParentId`；`tests/rpc_test.py::test_nested_tool_calls`（端到端：事件 `parentToolCallId`、父结果 `nestedCalls`、transcript 不含嵌套消息） |
| `A2` `AgentOptions` 钩子下沉 | `pi::agent::AgentOptions` 补 `convertToLlm` / `transformContext` / `prepareRequest` / `finishTurn` / `prepareNextTurn` / `prepareNextTurnWithContext` / `transport` / `identity` / `maxRetryDelayMs`，**全部可选**，缺省走内置 `toChatMessage()`（不破坏现有调用方）；`prepareNextTurnWithContext` 与 `prepareNextTurn` 同时设置时前者优先；循环按上游语义编排（`prepareNextTurn` 在 `turn_end` 之后、下一轮 `turn_start` 之前；`prepareRequest` 在每次会话式请求之前含第一次；`finishTurn` 在 assistant + 全部 tool-result 发射之后、`turn_end` 之前，`End` 结束 run、`Continue` 保证一次后续请求、error/aborted 仍是硬退出但 `finishTurn` 仍被调用）；钩子契约「不得抛异常」，实现捕获并回退默认行为；配套 `setConvertToLlm`/`setTransformContext`/`setPrepareRequest`/`setFinishTurn`/`setPrepareNextTurn`/`setPrepareNextTurnWithContext`/`setTransport`/`setIdentity`/`setMaxRetryDelayMs` setter | [types.hpp](src/agent/include/pi/agent/types.hpp)、[agent.hpp](src/agent/include/pi/agent/agent.hpp)、[agent.cpp](src/agent/src/agent.cpp) | `tests/test_agent.cpp`：`testConvertToLlmAndTransformContext`（请求用变换后上下文、transcript 不被改写）、`testHooksMustNotThrow`（5 个钩子抛异常时循环仍正常收敛）、`testPrepareRequestAndFinishTurnEnd`（模型替换、`End` 不再发请求）、`testFinishTurnContinueAddsOneRequest`（`Continue` 恰好多一次请求）、`testPrepareNextTurnVariants`（双变体优先级与 prepared messages 追加）、`testTransportIdentityAndRetryDelay`（请求选项与 setter 生效） |
| `S9` `sessionShareDestination` 与 `/share` 分支 | 新增设置 `sessionShareDestination`（`auto`/`gist`/`radius`，默认 `auto`；非法值回退 `auto` 并给出行级诊断）；经 `get_ui_settings`/`update_settings` 暴露，`/settings` 增加可循环切换的行。`/share` 按该设置分支：`auto` 先试 Radius → 再退 gist → 无 `gh` 时退本地导出并提示；`gist` 只走 gist（缺 `gh` 时报错）；`radius` 只走 Radius，未登录时提示 `Radius authentication is not configured. Run '/login radius' first.`。Radius 上传复用 `resolveProviderCredential("radius")` 取令牌，`POST <gateway>/v1/artifacts?visibility=organization`（`application/x-ndjson`，会话 JSONL），解析 `artifact.canonical_url` | [config.cpp](src/runtime/src/config.cpp)、[config.hpp](src/runtime/src/config.hpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp)、[auth.hpp](src/runtime/include/pi/runtime/auth.hpp)、[oauth_flows.cpp](src/runtime/src/oauth_flows.cpp)、[session.hpp](src/session/include/pi/session/session.hpp) | `tests/rpc_test.py::test_session_share_destination`（默认值/非法值拒绝/合法值落盘；`radius` 未登录报错；`auto` 退本地导出且文件存在） |
| `C3` `pi config` 资源开关 | 新增 `pi config [-l/--local] [-a/--approve] [-na/--no-approve] [--json]` 子命令（`src/runtime/src/config_cli.{hpp,cpp}`）：列出当前作用域（user/project）的 extensions/skills/prompts/themes 资源及启用状态（配置项 + 标准目录发现），交互式按编号切换，写入对应 settings 数组的 `+path`/`-path` 模式（保留其他字段）；`--json` 输出机器可读列表；项目未信任时 `-l` 报 `Project is not trusted. Use --approve to modify local resource config.`；非 TTY 时打印列表而不阻塞 | [config_cli.cpp](src/runtime/src/config_cli.cpp)、[config_cli.hpp](src/runtime/src/config_cli.hpp)、[rpc.cpp](src/runtime/src/rpc.cpp) | `tests/rpc_test.py::test_pi_config_cli`（help / json 列表 / 交互切换写 `-path` / 状态回读 / `-l` 作用域 / 非法选项） |
| `A4` `usage` 汇总模型 | 新增 `src/session/{include/pi/session,src}/usage_totals.{hpp,cpp}`：`UsageTotals`（input/output/cacheRead/cacheWrite/cost）、`createUsageTotals()`、`addUsageToTotals()`、`getUsageCostBreakdown()`（按 `provider/model` 分组，工具与摘要用量归入 `Tools/summaries`，按 cost 倒序）；`get_session_stats` 改用该模型并新增 `costBreakdown` 字段，TUI 的 Session Info 同步展示 | [usage_totals.hpp](src/session/include/pi/session/usage_totals.hpp)、[usage_totals.cpp](src/session/src/usage_totals.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[tui.cpp](src/runtime/src/tui.cpp) | `tests/test_session.cpp::testUsageTotals`（累加、按模型分组、工具桶、排序） |
| `T5` `/scoped-models` 交互子集 | 选择器补齐上游交互：导出集合为「全选（null）/ 有序列表」双态（顺序即 Ctrl+P 轮询顺序）；搜索过滤（大小写不敏感子序列，命中 `provider/id` 与模型名，Backspace 删除、Ctrl+C 先清搜索）；`app.models.enableAll`/`clearAll`/`toggleProvider`/`reorderUp`/`reorderDown`/`save` 全部接线；scope pattern 支持 `provider/id`、`provider/*` 与 thinking 后缀，未匹配 pattern 保留；新增 `alt+↑/↓` 键位识别（xterm `ESC [ 1 ; 3 A/B`） | [tui.cpp](src/runtime/src/tui.cpp) | `tests/rpc_test.py::test_tui_scoped_models_actions`（搜索过滤 / 全选 / 清空 / 按 provider 切换 / 重排 / 保存；断言 `settings.json` 的 `enabledModels == ["alpha/a2","alpha/a1"]`） |
| `T2` 剪贴板/终端图片粘贴 | 新增 `src/runtime/src/clipboard.{hpp,cpp}`：按 Wayland → X11 → macOS → Windows/WSL 顺序读取剪贴板的文件路径 / 图片 / 文本（`reproc` + deadline，避免无响应时挂住 TUI）；图片经 `pi::ai` 图像管线（与 `images.fit` 同一套 probe/detect/convert）校验归一化后写入 `pi-clipboard-<ts>.<ext>` 临时文件并插入路径；终端内联图片支持 iTerm2 `OSC 1337 ; File=`，并为 pi-cpp 的 ftxui overlay 补上 **BEL 终止的 OSC** 解析 | [clipboard.cpp](src/runtime/src/clipboard.cpp)、[clipboard.hpp](src/runtime/src/clipboard.hpp)、[tui.cpp](src/runtime/src/tui.cpp)、[terminal_input_parser.cpp](cmake/patches/ftxui/src/ftxui/component/terminal_input_parser.cpp) | `tests/rpc_test.py::test_tui_clipboard_image_paste`（假 `xclip` 提供剪贴板图片 → 断言临时文件写入且字节一致；OSC 1337 终端图片粘贴） |
| `T4` `/bug` 交互流程 | TUI 侧：consent（免责声明 + 「仅本地导出、不上传」）→ 是否带 transcript → （不带时）是否由当前模型生成摘要 → 交付方式（只保留「导出为 zip」/「取消」并明确提示上传服务不可用）；新增 RPC 命令 `create_bug_report`（复用 `callSummarizationModel()` 生成摘要、按当前分支序列化 transcript）；新增 `src/runtime/src/zip_writer.{hpp,cpp}`（存储方式 ZIP + 自带 CRC-32）与 `buildBugReportArchive()`，zip 含 `bug-report.json` / 可选 `summary.md` / 可选 `session.jsonl`；`--json` 保留旧的单文件报告路径 | [tui.cpp](src/runtime/src/tui.cpp)、[rpc.cpp](src/runtime/src/rpc.cpp)、[zip_writer.cpp](src/runtime/src/zip_writer.cpp)、[ecosystem_cli.cpp](src/runtime/src/ecosystem_cli.cpp) | `tests/rpc_test.py::test_tui_bug_report_flow`（consent → 不带 transcript → 生成摘要 → 导出 zip；断言 zip 内含 `bug-report.json` 与 `summary.md`、不含 `session.jsonl`） |
| `X11` ts-strip `enum` / 运行时 `namespace` | `third_party/ts-strip/ts_strip.cpp` 新增 `parseEnumDecl()` / `parseNamespaceDecl()` / `parseNamespaceExport()` / `rewriteNamespaceReferences()`：按 `tsc` 形状生成 `enum` 运行时对象（数值/字符串/混合成员、`const enum`、常量折叠）与 `namespace` IIFE（嵌套、点号 `A.B.C`、`module Foo {}`），导出成员上提为 `N.x` 并重写命名空间体内的引用（含对象简写属性 `{ x }` → `{ x: N.x }`）；类型位置/属性访问/对象键/类成员名不误改写；`export {}`/`export default`（命名空间内）、计算成员名枚举、无法折叠的初值、解构导出、导出变量被遮蔽 → 明确诊断；decorator/JSX 仍显式诊断后回退 Node | [ts_strip.cpp](third_party/ts-strip/ts_strip.cpp)、[ts_strip.hpp](third_party/ts-strip/ts_strip.hpp)、[test_ts_strip.cpp](tests/test_ts_strip.cpp)、[fixtures/ts-strip-codegen](tests/fixtures/ts-strip-codegen) | `tests/test_ts_strip.cpp` 9 个新用例 + 10 个 codegen 夹具与 `tsc 5.9` 输出 compact 差分全通过；`tests/test_js_module.cpp` QuickJS 端到端（`enum`+`namespace` 生成代码实际执行，运行时值正确）；Node 22 行为对拍 10/10 一致 |
| `E1` `compare_rpc.py` 基线可复现 | 仓库内提交上游 pi 1.11.0 录制基线 `tests/fixtures/rpc-baseline/default.json`；`scripts/compare_rpc.py` 新增 `--baseline` 模式（只跑 pi-cpp 与基线做结构形状对拍，离线可复现）；`scripts/install_pi_baseline.sh` 为可选刷新脚本（`--record` / `--print-path`）；`CMakeLists.txt` 注册 `rpc_upstream_parity` ctest | [compare_rpc.py](scripts/compare_rpc.py)、[install_pi_baseline.sh](scripts/install_pi_baseline.sh)、[fixtures/rpc-baseline](tests/fixtures/rpc-baseline)、[CMakeLists.txt](CMakeLists.txt) | `ctest -R rpc_upstream_parity` 通过（20.5s，本机无 `pi` 亦可跑）；基线多次录制稳定 |
| `E5` C++ SDK 文档 | 新增 [sdk.md](sdk.md)，覆盖全部五层（`pi::ai` / `pi::agent` / `pi::tools` / `pi::session` / `pi::runtime`）的公开头、依赖方向、线程模型、嵌套工具调用语义、循环钩子语义与 ABI/稳定性约定（静态库交付、公开头即契约、异常边界、UTF-8、无遥测） | [sdk.md](sdk.md) | 文档与实现一致：`A1`/`A2` 的公开符号与语义均已在文中描述 |

当前基线：`ctest` **15/15 通过**（`E7` 的 TUI 通知/steer 时序竞态已修复；`test_tui_bridge` 连续 6 轮通过；批次 B 用例 `test_batch_b_settings`/`test_tui_settings_batch_b` 通过；批次 A1/A2/E5 与批次 G（`X11`/`E1`）新增用例通过）；
`scripts/audit_pi_ext_exports.py` 扫描 250 个虚拟模块、**0 missing**、`STUBS: 30 (functions: 16, methods: 14, hard: 21)`。

> **测试环境注记（2026-12-29 晚）**：在无 `/dev/pts` 的容器中直接跑 `ctest` 会得到 12/14 ——
> `ai_mock_sse` 因 `HTTP_PROXY` 破坏 WebSocket Upgrade 头失败（`env -u http_proxy...` 后通过），
> `rpc` 因 `out of pty devices` 失败；此外 `test_run_limits_and_output_schema` 在子进程**继承**未关闭
> stdin 时会阻塞于 print 模式的 `readAllStdin()`（`ctest ... < /dev/null` 即通过，该行为与上游一致，
> 且在 HEAD 已存在，非本轮改动引入）。用
> `unshare --user --map-root-user --mount` 挂载 devpts + 禁用代理 + `< /dev/null` 可复现 15/15
> （命名空间内需先 `mkdir -p /dev/pts` 再 `mount -t devpts devpts /dev/pts`）。

**完成项复核（2026-12-29 晚，不改 `src/`）**

| 复核对象 | 方式 | 结论 |
| --- | --- | --- |
| `S1` `quietStartup` | 代码定位 [config.cpp](src/runtime/src/config.cpp#L1708-L1724)、[rpc.cpp](src/runtime/src/rpc.cpp#L5264-L5276)、[tui.cpp](src/runtime/src/tui.cpp) 渲染门控；定向测试 `rpc_test.test_quiet_startup` | 生效（三态、`--verbose` 覆盖、非法值诊断） |
| `S2` `hideThinkingBlock` | `get_ui_settings`/`update_settings`/TUI 渲染/`Ctrl+T`/`/settings` 行逐处确认；定向测试 `rpc_test.test_hide_thinking_and_skill_commands` | 生效；纯渲染层隐藏，thinking 仍保留在消息与会话中 |
| `S3` `enableSkillCommands` | `get_commands` 过滤 [rpc.cpp](src/runtime/src/rpc.cpp#L8085-L8088)、废弃 `skills.enableSkillCommands` 读取 [config.cpp](src/runtime/src/config.cpp#L1681-L1698)；定向测试同上 | 生效；只影响命令发现面，手动 `/skill:<name>` 仍展开 |
| `T1` Ctrl+G | [tui.cpp](src/runtime/src/tui.cpp#L3130-L3205) 命令优先级/临时文件/错误分支；定向测试 `rpc_test.test_tui_external_editor_and_commands` | 生效；信号终止仅显示退出码（与上游文案略有差异） |
| `T3` 4 个内建命令 | TUI 本地命令与 RPC `import_session`/`enabledModels` 路径；定向测试 `test_import_session_rpc_and_scoped_models` + 上述 TUI 测试 | 主路径生效；**交互子集/资源来源仍有缺口**：`/scoped-models` 搜索/全选/清空/按 provider 切换/重排未实现（`T5`），`/changelog` 无内置 `CHANGELOG.md`（`T6`） |
| ①–⑦、`X1`–`X3`、`X9`、`C4`、`pi-agent-core:streamSimple` | 审计脚本、快速 ctest 子集、关键符号 grep（`--extension/-e`、`model_select`/`thinking_level_select`、`images.fit`、`PI_OFFLINE`/`startup:`、`sdk.streamSimple`/`models.classify`、`getBuiltin*`、包命令别名） | 仍在位且测试通过（`pi_ext`、`ai_mock_sse`、`rpc_conformance` 等 13/13） |

未改代码，仅复核与文档更新。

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
2026-12-29 复核：上游 `settings-schema.ts` 顶层 **62** 键，复核时命中 38 键；随后已补 `S4`/`S5`/`S7`/`S8`/`S12`（12 键）。下表保留原差距行并标记完成状态；阶段3B 后 `S6`/`S9`/`S10` 已完成，仍未实现/静默忽略的键仅 `S11`（明确不做遥测）。

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `S4` | 已完成（见 §2）：`doubleEscapeAction`（`fork\|tree\|none`）解析、诊断、`/settings` 与 TUI 双击 Esc 行为 | — | — | — |
| `S5` | 已完成（见 §2；边界见 §5）：`treeFilterMode` 五档过滤、`/tree` 过滤键与选择器标题同步；树选择器搜索/折叠未做（保持现状） | — | — | — |
| `S6` | **已完成（见 §4.15）**：`notices` 四键（`cacheMisses`/`cacheWarming`/`compactionCosts`/`reasoningDrops`）默认/校验/暴露与 TUI 行；旧 `showCacheMissNotices` 迁移到 `notices.*` 并在写入时删除旧键；cache-warming/cache-miss/compaction-cost/reasoning-drop 通知事件与 TUI 展示；扩展 shim 的 cache-warming 函数恢复上游同步契约 | — | — | — |
| `S7` | **部分完成，保持现状**（见 §2/§4.10/§5）：`warnings` 对象解析、开关校验，控制 trust/settings/packages/extensions/themes/tui 启动诊断与 TUI 信任提示；`anthropicExtraUsage` 仅存储并暴露，pi-cpp 尚无 Anthropic extra-usage 告警可抑制（用户确认不再补齐） | — | — | — |
| `S8` | 已完成（见 §2）：旧键 `queueMode` 接受并迁移到 `steeringMode`（`steeringMode` 优先，不再保留独立语义） | — | — | — |
| `S9` | **已完成（见 §2/§4.14）**：新增 `sessionShareDestination` 设置（`auto`/`gist`/`radius`，默认 `auto`，非法值回退并诊断）；`/share` 按该设置分支：`auto` 先试 Radius 再退 gist（无 `gh` 时退本地导出）、`gist` 只走 gist、`radius` 只走 Radius（未登录时给出上游同款提示）；Radius 上传用 `POST <gateway>/v1/artifacts`（`application/x-ndjson`） | — | — | — |
| `S10` | **已完成（2026-12-31 阶段3B，见 §4.18）**：`lastChangelogVersion`/`collapseChangelog` 解析校验与读写、升级后首次启动「What's New」自动提示/折叠、`extensionChangelogVersions` 扩展更新提示已实现；`radiusIntroShown` 保留解析/暴露（pi-cpp 无 Radius 引导 UI） | 上游 `core/settings-manager.ts`；[changelog.ts](tmp/pi-1.11.0/packages/coding-agent/src/utils/changelog.ts) | — | — |
| `S11` | `enableAnalytics`/`trackingId` 未实现（无遥测；pi-cpp 不做遥测） | 上游 `core/settings-schema.ts` | P3 | — |
| `S12` | **已完成（诊断范围）**（见 §2/§4.10）：`fullscreenExitOutput`/`fullscreenScrollbar`/`fullscreenCopyOnSelect`/`fullscreenWheelScrollLines`/`editorPaddingX`/`outputPad`/`autocompleteMaxVisible`/`showHardwareCursor` 校验、回退、一次性 `not supported` 诊断与 `/settings` 只读行；视觉保持 no-op（明确提示，不再静默吞掉） | — | — | — |

### 4.2 `C` CLI 与子命令

2026-12-29 复核：上游 `cli/args.ts` 42 个 flag 与 [config.cpp](src/runtime/src/config.cpp)/[rpc.cpp](src/runtime/src/rpc.cpp) 解析集做差，仍缺 `--theme`、`--tui-mode`、`--use-theme` 3 个；已由下表 `C1`/`C2` 补齐。

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `C1` | 已完成（见 §2）：`--theme`/`--use-theme`/`--no-themes` 解析、校验、诊断与优先级 | — | — | — |
| `C2` | 已完成（见 §2）：`--tui-mode regular\|fullscreen` 解析、校验与回退诊断 | — | — | — |
| `C3` | **已完成（见 §2/§4.14）**：新增 `pi config [-l/--local] [-a/--approve] [-na/--no-approve] [--json]`，列出并切换 extensions/skills/prompts/themes 资源（写入 `+path`/`-path` 模式到对应 settings 数组）；上游的全屏 TUI 在 pi-cpp 用行式交互实现 | — | — | — |
| `C4` | 已完成（见 §2） | — | — | — |

### 4.3 `T` TUI 与斜杠命令

现状说明：TUI 内建命令列表已覆盖上游 `BUILTIN_SLASH_COMMANDS` 全部 24 条（另含 `help`/`status`/`mcp`）；
`/settings` 仍是平铺可编辑行（`S4`/`S5`/`S7` 可编辑，`S12` 与诊断只读展示），未覆盖上游分类子菜单。

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `T2` | **已完成（见 §2/§4.13）**：`app.clipboard.pasteImage`（Ctrl+V）现按「文件路径 → 图片 → 文本」顺序读取系统剪贴板（Wayland `wl-paste` / X11 `xclip` / macOS `pngpaste`+`pbpaste` / Windows PowerShell），图片经 `images.fit` 同一条图像管线校验并落盘为临时文件；另支持终端内联图片粘贴（iTerm2 OSC 1337 `File=`，含 BEL 终止符补丁） | — | — | — |
| `T4`（新） | **已完成（见 §2/§4.13）**：`/bug` 现为交互式流程（consent 提示 → 是否带会话 transcript → 可选 LLM 摘要 → **本地 zip 导出**）；**上传服务按范围决定不做**，交付方式只保留「导出为 zip」并给出明确离线提示；`--json` 仍保留旧的单文件报告路径 | — | — | — |
| `T5`（新） | **已完成（见 §2/§4.13）**：`/scoped-models` 选择器补齐搜索过滤、`app.models.enableAll`/`clearAll`/`toggleProvider`/`reorderUp`/`reorderDown` 与 `app.models.save`；导出集合改为「全选（null 态）/ 有序列表」双态，顺序语义与上游一致 | — | — | — |
| `T6`（新） | **已完成（2026-12-31 阶段3B，见 §4.18）**：根 `CHANGELOG.md` 经生成器嵌入二进制（`pi_changelog.hpp`），`/changelog` 与启动「What's New」统一使用内置数据；仓库/安装包不再依赖外部 `CHANGELOG.md` | [tui.cpp](src/runtime/src/tui.cpp)、[generate_changelog_header.cmake](cmake/generate_changelog_header.cmake) | — | — |

### 4.4 `X` 扩展运行时

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `X1`–`X3`、`X9` | 已完成（见 §2） | — | — | — |
| `X4`、`X5`、`X12` | 已完成（见 §2）：`api/*` 57/57 注册；faux 可流式；审计覆盖方法级空壳 | — | — | — |
| `X6` | `InteractiveMode` 构造直接抛错（扩展内嵌 TUI 场景） | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L12282) | P2 | L（不建议做） |
| `X7` | **已完成（2026-12-31，见顶部实施记录）**：`pi-durable` `NodeExecutionEnv.watch()` 改为 JS 轮询实现（200ms、快照 diff、`paths/created/deleted/updated` 事件）；Cloudflare 沙箱 `serveCodemodeRemote`/`loadQuickJSWasm` 按范围保持不做 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) | — | — |
| `X8` | **已完成可行范围（2026-12-31 阶段3B，见 §4.18）**：QuickJS 补齐 `tls.connect` + 客户端/服务端 ALPN、`crypto.generateKeyPairSync/async`、`createECDH`、`createDiffieHellman`、`diffieHellman(serialized KeyObject)`、`scryptSync/scrypt`、`child_process.fork`（非 IPC，`send` 仍不支持）、`worker_threads` 的 host-backed `MessageChannel`/`MessagePort` 转移与 `workerData`/`transferList`、`moveMessagePortToContext`（直接返回 port）；`cluster`/`dgram`/`http2`/`repl`/`wasi`/WebAssembly/共享内存与完整 transferable、fork 真 IPC 仍不做，由系统 Node 兜底 | [pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp)、[pi_ext_host.cpp](src/runtime/src/pi_ext/pi_ext_host.cpp)、[node-compat.md](node-compat.md) | — | — |
| `X10` | `--extension-runtime node` 在 Windows 构建不可用（各入口直接抛 `Node extension backend is not supported on Windows builds`）；需 Node ≥ 22.15 | [node_backend.cpp](src/runtime/src/pi_ext/node_backend.cpp#L774)（及 L919/L985/L1035） | P2 | M |
| `X11` | **已完成（见 §2/§4.12）**：`enum`（数值/字符串/混合成员、`const enum`、常量折叠）与运行时 `namespace`（嵌套、点号形式、导出成员上提与引用重写）已按 `tsc` 形状生成代码；decorator 与 JSX **仍保持显式诊断后回退 Node**（范围决定：不做） | — | — | — |
| `X12` | 已完成（见 §2） | — | — | — |

**Chord 占位（2027-01-01，已完成）**：`@earendil-works/chord`（含 `@mariozechner/chord` 别名）的全部公开子路径注册为 QuickJS 占位虚拟模块，导入即抛 `ERR_PI_UNSUPPORTED`（携带 `api`/`packageName`/`hint`，提示 `--extension-runtime node`）；`pi:unsupported` 新增 `UNSUPPORTED_PACKAGES`。`pi-durable` 维持现有虚拟导出/存储 shim，`pi-telemetry` 维持虚拟导出 shim；不新增原生持久化/遥测引擎。见 `docs/node-compat.md` §2/§5。

### 4.5 `A` Agent 与 SDK

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `A1` | 已完成（见 §2/§4.11）：`parentToolCallId` 全链路、`nestedCalls` 记录与截断、子调用 usage 归属、session 持久化（向后兼容） | — | — | — |
| `A2` | 已完成（见 §2/§4.11）：9 个钩子/选项全部下沉到 C++ 库，均为可选，双 `prepareNextTurn` 变体齐备；JS shim 保持既有实现（`pi-agent-core` 兼容面），宿主路径以 C++ 为准 | — | — | — |
| `A3` | **已完成（见 §4.15）**：`cacheWarming` off/streaming/idle 调度、TTL/安全期限/上下文校验、idle/streaming 阶段、`cache_warming_decision` 扩展覆写、warm 请求（`maxTokens=1`/`disableContinuation`/`maxRetries=0`）与 `cache_warm` usage 持久化；cache-miss/成本通知；扩展 shim 的纯同步函数与常量对齐上游 | — | — | — |
| `A4` | **已完成（见 §2/§4.14）**：新增独立 usage 汇总模型（`pi::session::UsageTotals` / `createUsageTotals` / `addUsageToTotals` / `getUsageCostBreakdown`），`get_session_stats` 改用该模型并输出按模型分组的 `costBreakdown` | — | — | — |
| `A5` | **已撤回，不做**（见 §3） | — | — | — |
| `A6` | **已完成（见 §4.15）**：按上游实际范围实现 `core/billing.ts` + `core/radius.ts` 语义——仅 HTTP 2xx 处理、仅 `api=="pi-messages"` 读取 `x-radius-credit-pool`（严格 `plan`/`payg`）、`plan→payg` 警告、`(sub)`/`(payg)` 标签（含 `kimi-coding` 与 OAuth+订阅 provider）、TUI footer/状态展示；上游不存在 provider composer，未凭空实现 | — | — | — |

### 4.6 `P` 协议与工具长尾

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `P1` | **已完成（2026-12-31）**：`StreamRequest` 新增 `debug`/`onPayload`；`pi-messages` 请求在 `debug=true` 时追加 `?debug=1`，请求前把组装 payload/model 交给 `onPayload` 并采用返回值（`nullopt` 保持原 payload）；`tests/mock_http_test.py` 断言 query 与改写结果 | [adapter.hpp](src/ai/include/pi/ai/adapter.hpp)、[pi_messages.cpp](src/ai/src/pi_messages.cpp)、[stream_client.cpp](src/ai/src/stream_client.cpp) | — | — |
| `P2` | **已完成（2026-12-31）**：修复工具结果差异（错误结果 `details={}`、bash `wall_time_seconds` 0.1s 舍入、扩展 `afterToolCall` 透传 `structuredContent`/`usage`，内容改写且未返回 `structuredContent` 时清除旧值）；新增 `test_tools` 逐工具 details/structuredContent 断言与扩展钩子断言 | [tools 源码](src/tools/src/)、[pi_ext_host.cpp](src/runtime/src/pi_ext/pi_ext_host.cpp)、[test_tools.cpp](tests/test_tools.cpp)、[test_pi_ext_host.cpp](tests/test_pi_ext_host.cpp) | — | — |
| `P3` | **已完成（2026-12-30）**：`grep`/`find` 改为直接调用 `ripgrep`（`rg`）与 `fd`（兼容 `fdfind`），参数、limit/context 截断、JSON/路径语义与上游对齐；移除 mtgrep/fnd 构建、安装与测试依赖；随仓库集成 Linux/Windows x86_64/aarch64 预编译 `fd`/`rg`，构建测试优先使用并随 deb/rpm/安装包分发到 `libexec/pi-cpp/bin/`（见 [search-backends.md](search-backends.md)） | — | — | — |

### 4.7 `E` 工程化与验收

| 编号 | 具体差距 | 依据 | 优先级 | 规模 |
| --- | --- | --- | --- | --- |
| `E1` | **已完成（见 §2/§4.12）**：仓库内提交录制基线 `tests/fixtures/rpc-baseline/default.json`（上游 pi 1.11.0），`compare_rpc.py --baseline` 可离线复现对拍；另附可选刷新脚本 `scripts/install_pi_baseline.sh` | — | — | — |
| `E2` | **dry-run 流程与验收手册已完成（2026-12-31 阶段1/3A）**：`real_provider_e2e.py --dry-run` 在凭据检查前输出全部选中 provider 的 `would-run` 计划（模型/鉴权/凭据与必需 env 状态）；阶段3A 增加 `--agent-dir` 与 OAuth `authStoreAvailable`、[acceptance-runbook.md](acceptance-runbook.md) 凭据矩阵/实跑命令/记录模板；本地 13 provider dry-run 复验通过。真实账号仅 DeepSeek 实测过，其余协议仍只有 mock | [acceptance-runbook.md](acceptance-runbook.md)；`scripts/real_provider_e2e.py`；[auth.md](auth.md) | P1 | S（真实账号为外部依赖） |
| `E3` | **Linux 真实验收完成（2026-12-31 阶段3B）**：`tests/rpc_test.py::test_tui_bridge` 覆盖强制 Kitty/iTerm2/半块与 auto 环境变量探测（Kitty/WezTerm/Ghostty/iTerm2）、键盘协议启用与 CSI-u 回归；[terminal-acceptance.md](terminal-acceptance.md) 记录真实 Kitty 0.26.5 与 XTerm 379 各 31/31 通过（Linux Debian 12/X11）及执行/记录步骤。macOS 与 Windows Terminal 按用户要求明确暂缓（macOS 已移出 CI） | [acceptance-runbook.md](acceptance-runbook.md)；[.github/workflows/ci.yml](.github/workflows/ci.yml)；[tui.md](tui.md)；[terminal-acceptance.md](terminal-acceptance.md) | P2 | S（macOS/Windows 暂缓） |
| `E4` | **已完成（2026-12-31 阶段1/3A + CI 全绿）**：CPack 生成 Linux deb/rpm/通用 `tar.gz` 与 Windows 便携 ZIP；`package-debian12` 校验 tar 包解压与工具可执行，`windows` job 校验 ZIP 含 `pi-cpp.exe`/`fd.exe`/`rg.exe`，`release` 汇总发布两平台产物；阶段3A 新增 [acceptance-runbook.md](acceptance-runbook.md) 发布物验证步骤，本地复验 TGZ/DEB 解包与可执行（含 fd/rg）；GitHub Actions 上 Windows MSVC portable 与 ZIP 校验已实际通过，Linux/Debian 全量 15/15 通过；不含 macOS 安装包 | [acceptance-runbook.md](acceptance-runbook.md)；[.github/workflows/ci.yml](.github/workflows/ci.yml)；[install.md](install.md) | — | — |
| `E5` | 已完成（见 §2/§4.11）：[sdk.md](sdk.md) 覆盖全部五层公开头、依赖方向、线程模型、嵌套调用与循环钩子语义、ABI/稳定性约定 | — | — | — |
| `E6` | **本地链路全通过（2026-12-31 阶段3B+ / 最终收口）**：`smoke_pi_mcp_runtime.py --dry-run` 无需 package-dir/凭据即可校验并输出计划 JSON；本地安装的 `pi-mcp-adapter@7.0.1`（无账号）+ stdio mock MCP 在 `--runtime node` 跑通（`ok=true`、`tool_result=echo:mcp-hi`、`final_text=mcp done`）；`--runtime quickjs` 报 `Extension JavaScript promise timed out`（已知限制）。另用本地 `mock-remote-mcp` 服务完成 8 项 OAuth/远程 MCP 验收（401 诊断、DCR+PKCE、静态 Bearer、refresh、403 step-up、fail_tool/分页/JSON 协商、revoke 后重登、无需真实账号），期间修复 403 challenge 优先级 bug；外部真实 MCP/OAuth 账号仍待服务条件 | [acceptance-runbook.md](acceptance-runbook.md)；`scripts/smoke_pi_mcp_runtime.py` | P1 | S（真实外部凭据为外部依赖） |
| `E7`（新） | 已完成（见 §2 备注）：根因为 TUI `update_settings` 响应竞态重新打开已关闭的设置选择器，以及命令通知在发送请求之后写入导致慢响应覆盖；已改为同步更新 + 先置 loading 通知，并给 `test_tui_bridge` 增加失败诊断（通知序列/关键状态/等待时长）与 turn 结束同步 | — | — | — |

### 4.8 本次复核变更汇总（2026-12-29 晚）

> 历史快照：以下为 2026-12-29 首轮复核结论；后续批次已消解 `E7`（§2/§4.7）、`X4`/`X5`/`X12`（§4.9）、`C1`/`C2`/`S4`/`S5`/`S7`/`S8`/`S12`（§4.10）。

- **已消解（复核确认代码与测试均生效）**：`S1`、`S2`、`S3`、`T1`、`T3`（主路径；交互/资源子集见 `T5`/`T6`）。
- **仍在（逐项重新确认，证据已更新到 §4）**：
  - P1：`X11`、`A1`、`E1`、`E2`、`E6`
  - P2：`S4`–`S7`、`S9`、`C1`–`C3`、`T2`、`X6`–`X8`、`X10`、`A2`–`A4`、`A6`、`P1`–`P3`、`E3`–`E5`（其中 `S10`/`T6`/`X8` 剩余已完成，见 §4.18）
  - P3：`S8`、`S11`、`S12`
  - 不做/已撤回：`A5`（auth 迁移，§3）、`X6`（`InteractiveMode`）、`X7` 中 Cloudflare 沙箱部分、`S11` 遥测
- **新发现（`T4`–`T6`、`E7`，本轮首次登记）**：
  1. `T4` `/bug` 流程差异（本地报告 vs 上游交互式 consent/transcript/summary/upload-or-zip）
  2. `T5` `/scoped-models` 交互子集缺失（搜索/全选/清空/按 provider 切换/重排；键位已定义未消费）
  3. `T6` `/changelog` 数据源与版本更新提示（无内置 `CHANGELOG.md`，升级「What's New」未做，关联 `S10`）
  4. `E7` `test_tui_bridge` 的 `/mcp` 通知断言时序偶发（本次全量复跑 1 次失败、单跑通过）
- **复核基线**：定向测试 4 项全 PASS（`test_quiet_startup`、`test_hide_thinking_and_skill_commands`、
  `test_import_session_rpc_and_scoped_models`、`test_tui_external_editor_and_commands`）；
  ctest 快速子集 13/13；全量 `ctest` 本次 13/14——唯一失败为 `rpc` 内 `test_tui_bridge` 的
  `TUI /mcp notice` 时序偶发，单跑该用例通过（登记为 `E7`，非代码回归）；
  `audit_pi_ext_exports.py` 0 missing / 17 stubs。

### 4.9 批次 A 实施结果（2026-12-29 晚，X4/X5/X12 已完成）

- **改动点**：
  - `X5`：[pi_ext_virtual_modules.cpp](src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp) 根模块新增完整 faux 与 `lazyStream`/`lazyApi`、`generateImagesViaHost`；`providers/faux` re-export 并让 `createFauxProvider()` 返回可用句柄；`compat` 的 `anthropicMessagesApi`/`openAIResponsesApi` 改为转发宿主、`registerFauxProvider` 返回 `createFauxCore` 句柄；根 `ToolCallArgumentsStream` 补 `append/replace/finish/text` 与容错增量解析。
  - `X12`：[audit_pi_ext_exports.py](scripts/audit_pi_ext_exports.py) 新增类/对象方法级扫描（`symbol: "method"`、`owner`、`export: Owner.method`），报告区分函数与方法。
  - `X4`：注册 41 个 `@earendil-works/pi-ai/api/*` 模块（57/57 全覆盖）并补 `@mariozechner/pi-ai/api/*` 别名；10 个协议真模块转发宿主（`stream/streamSimple`/`models.classify`/`models.generateImages`），14 个共享工具模块按上游导出名实现，17 个 `.lazy` 导出 `*Api`（含 bedrock 两个 setter）；`constrained-sampling` 补齐缺失导出。
- **新增覆盖的空壳类型**：方法级 20 个（`NodeExecutionEnv.watch`、`CodemodeSandboxBase/DurableObject.execute`、`InteractiveMode.constructor`、`formatReadLineRange.execute`、`McpClient.connect/request`、`StdioTransport.constructor`、`StreamableHttpTransport.request`、`createMcpAuthProvider.refresh/signIn`、`Server._handleSocket`、`Session.post`、`ExtensionRunner.emitResourcesDiscover` 及已随本轮消解的 compat/faux 方法）；当前报告 `STUBS: 30 (functions: 16, methods: 14, hard: 21)`。
- **仍为空壳（不在本轮范围，登记于 §4）**：函数 16 个（`pi-codemode` 2、`pi-mcp` 1、`pi-mcp/oauth` 4、`node:child_process.fork`、`node:crypto` 7、`node:tls.connect`、`node:worker_threads.moveMessagePortToContext`）；方法 14 个（`pi-codemode` 2、`pi-coding-agent` 3、`NodeExecutionEnv.watch`、`pi-mcp` 4、`pi-mcp/oauth` 2、`node:http`/`node:inspector` 各 1）。全部 `pi-ai/api/*` 模块已注册，无未注册子模块。
- **验证**：全量 `ctest` **14/14 通过**；`audit_pi_ext_exports.py --stubs` = 250 模块 / 0 missing / 30 stubs（functions 16, methods 14）；对上游 `packages/ai/src/api` 57 个文件审计 **0 missing**。

### 4.10 批次 B 实施结果（2026-12-29 晚，C1/C2 + S4/S5/S7/S8/S12）

- **状态总览**：
  - 已完成：`C1`（`--theme`/`--use-theme`/`--no-themes` 解析校验诊断）、`C2`（`--tui-mode` 解析校验与回退）、`S4`（`doubleEscapeAction` 全行为）、`S5`（`treeFilterMode` 五档过滤与按键/标题同步）、`S8`（`queueMode` 旧键迁移到 `steeringMode`）、`S12`（8 个布局/全屏键校验 + 一次性 `not supported` 诊断 + `/settings` 只读展示；视觉保持 no-op）。
  - 部分完成：`S7`（`warnings` 对象与 trust/settings/packages/extensions/themes/tui 开关生效；`anthropicExtraUsage` 仅存储/暴露，尚无对应 Anthropic 告警）。
  - 未开始（本批范围外）：`S6`（`notices`/`showCacheMissNotices`/`cacheWarming`，后续批次 J 已完成，见 §4.15）、`S9`（`sessionShareDestination`，后续批次 I 已完成，见 §4.14）、`S10`（changelog/radius 引导键）、`S11`（`enableAnalytics`/`trackingId`/`deviceId` 遥测身份键，明确不做）；以及 §6 批次 B 剩余的 `T6`。
- **遗留问题/边界**：
  - `S5` 只实现过滤档位与 `app.tree.filter.*` 按键；树选择器的搜索过滤、折叠/展开（上游 `foldedNodes`/search query）仍未做。
  - `S7` 的 `anthropicExtraUsage` 没有可关闭的告警源；`warnings.*` 目前仅门控启动 stderr 诊断与 TUI 启动信任提示，不门控运行时事件流。
  - `S12`/`C1`/`C2` 主题与 `fullscreen` 视觉运行时仍按 §5 明确不做，只保证参数被接收、校验并输出诊断，不伪装生效。
  - 仍**静默忽略**的 settings 键范围（截至批次 J）：`lastChangelogVersion`/`collapseChangelog`/`radiusIntroShown`/`extensionChangelogVersions`、`enableAnalytics`/`trackingId`/`deviceId`（`notices`/`showCacheMissNotices`/`cacheWarming`/`sessionShareDestination` 已由批次 I/J 完成）。
  - `test_tui_bridge` 的 branch-summary 流程因 `S5` 默认过滤隐藏元数据/纯工具调用 assistant 条目，改为先发一轮 `P03_MSG` 基线 prompt 再在默认过滤下导航（仍覆盖无摘要切换 + 自定义摘要）。
- **测试与诊断日志**：新增 `test_batch_b_settings`（默认/有效/非法配置、`queueMode` 迁移与持久化、`warnings` 门控、trust/tui 诊断抑制、`update_settings` 校验与 `updateDiagnostics`、`/settings` summary）与 `test_tui_settings_batch_b`（双击 Esc tree/fork/none、`[user]` 过滤与 `ctrl+l` 空结果、`/settings` 新行与 S12 诊断行）。两者在测试进程打印解析结果/TUI 模式/主题或设置取值/诊断失败信息，不写入正常 CLI/RPC 输出；`test_tui_bridge` 的失败诊断继续保留。
- **验证**：定向新用例通过；`test_tui_bridge` 单跑通过；全量 `ctest` **14/14 通过**（261.6s）。

### 4.11 批次 A1/A2/E5 实施结果（2026-12-29 晚）

- **范围（用户确认）**：只做 `A1` → `A2` → `E5` + 文档同步；`X11`/`P1`/`T5` 等留到后续批次。
  深度为「C++ 完整嵌套管道 + shim 转发」；`nestedCalls` 写入会话；`parentToolCallId` 全链路透出；
  `A2` 钩子全部可选 + 双 `prepareNextTurn` 变体；`E5` 覆盖全部五层。
- **`A1` 改动点**：
  - 新增 `src/agent/include/pi/agent/nested_tool_calls.hpp` 与 `src/agent/src/nested_tool_calls.cpp`
    （`NestedCallRecorder` / `NestedToolCallRunner` / `NestedCallLimits` / `NestedCallSummary`），
    已在 `CMakeLists.txt` 的 `pi-cpp-agent` 注册。
  - `types.hpp`：`ToolResultMessage` 增 `nestedCalls`；`AgentEvent` 增 `parentToolCallId`；
    `BeforeToolCallContext` / `AfterToolCallContext` 增 `parentToolCallId`；新增
    `combineUsage()` 与 `nestedToolCallsToJson()`。
  - `agent.{hpp,cpp}`：`executeNestedToolCall()`、`setNestedToolsProvider()`、
    `applyNestedCallRecord()`（在三条 tool-result 路径上挂载记录与 usage）、run 结束清理 scope；
    `prepareToolCall` / `executePreparedToolCall` / `applyAfterToolCall` / `emitToolExecutionEnd`
    增加 `parentToolCallId`（与 cwd 覆盖、外部 onUpdate）参数。
  - `session.cpp`：解析 `nestedCalls`（旧会话缺字段即视为无记录，向后兼容）。
  - `rpc.cpp`：`tools.execute` 宿主桥改为 `agent_->executeNestedToolCall()`，删除原内联管道
    （124 行）；新增 `setNestedToolsProvider()` 保留 catalog/deferred 工具可达性。
  - `pi_ext_host.cpp`：扩展 `tool_call` / `tool_result` 事件带 `parentToolCallId`。
  - `tui.cpp`：`TranscriptItem` 增 `parentToolCallId`，嵌套调用缩进渲染（`  ↳ Tool: … (from <parent>)`），
    扩展渲染器 `context.parentToolCallId` 同步透出。
- **`A2` 改动点**：`AgentOptions` 增 6 个钩子 + 3 个请求选项及对应 setter；`buildLlmMessages()`
  串联 `transformContext` → `convertToLlm`（含 `blockImages`），`buildRequest()` 透传
  `transport`/`identity`/`maxRetryDelayMs`；`runLoop()` 按上游语义编排 `prepareNextTurn` /
  `prepareRequest` / `finishTurn`，并实现 `explicitContinuation`（`Continue` 保证一次后续请求）。
  钩子抛异常时捕获并回退默认行为。
- **`E5`**：新增 [sdk.md](sdk.md)（全部五层公开头、依赖方向、线程模型、嵌套调用与钩子语义、ABI 约定）。
- **验证**：全量 `ctest` **14/14 通过**（309.7s）；`tests/test_agent.cpp` 新增 11 个用例
  （A1 6 个 + A2 5 个中的 6 个函数）；`tests/rpc_test.py::test_nested_tool_calls` 端到端通过；
  `audit_pi_ext_exports.py` 仍为 250 模块 / 0 missing / 30 stubs。
- **遗留/边界**：
  - JS shim 的 `pi-agent-core` 循环（`Agent` / `runAgentLoop`）是扩展自建 agent 的兼容面，
    仍保留其既有 JS 实现；**宿主路径以 C++ 实现为准**，两者钩子语义对齐但不是同一份代码。
  - 扩展侧 `ctx.executeTool` 的 `options.signal` / `options.onUpdate` 无法跨越 JSON 桥
    （函数与 AbortSignal 不可序列化）；嵌套调用的部分结果通过 `tool_execution_update` 事件可观测。
  - `AgentOptions.identity` / `maxRetryDelayMs` 在宿主路径上仍由运行时 `piStreamFn` 与
    `config_.transport` 决定，库级选项主要面向直接使用 C++ SDK 的调用方。

### 4.12 批次 G 实施结果（2026-12-29 晚，X11 + E1）

- **范围（用户确认）**：`X11` 只补 `enum` + 运行时 `namespace`（decorator/JSX 保持显式诊断后回退 Node）；
  `E1` 以「(b) 仓库内提交录制基线」为主 +「(a) 可选刷新脚本」为辅。批次顺序 `G → H → I → J`。
- **`X11` 改动点**（全部在 `third_party/ts-strip/ts_strip.cpp`）：
  - `enum`：`parseEnumDecl()` 按 `tsc` 形状生成运行时对象
    （`var E; (function (E) { E[E["A"] = 0] = "A"; })(E || (E = {}));`）。
    支持数值/字符串/混合成员、`const enum`（保留运行时对象，同 swc/esbuild 行为）、
    成员名可为标识符或字符串字面量；初值走常量折叠（数字字面量、`-`/`~`、括号、
    `+ - * / % << >> & | ^` 优先级、引用前序成员），无法折叠时报明确诊断。
  - 运行时 `namespace`：`parseNamespaceDecl()` 生成 IIFE 包装
    （`var N; (function (N) { ... })(N || (N = {}));`），支持嵌套、点号形式
    （`namespace A.B.C`）、`module Foo {}` 旧写法；导出成员按 `tsc` 语义上提到命名空间对象
    （`export const/let/var x` → `N.x = …`；`export function/class` → 追加 `N.f = f;`；
    `export enum` → `E = N.E || (N.E = {})`）。
  - 引用重写：`rewriteNamespaceReferences()` 把命名空间体内对导出变量的引用改写为 `N.<name>`，
    覆盖三元表达式、数组、对象字面量（含简写属性 `{ x }` → `{ x: N.x }`）、函数体内引用；
    类型位置（已擦除区间）、属性访问、对象键、类成员名不会被误改写。
  - 边界与诊断：`export {}` / `export default`（命名空间内，TS 本身报错）、计算成员名的枚举、
    无法折叠的枚举初值、命名空间内解构导出 → 明确诊断并失败（交由 Node 后端兜底）；
    导出变量被内层作用域遮蔽（同名参数/局部声明）→ 报 `shadowed` 诊断，避免生成错误代码。
  - 字节长度/换行不变性在**需要代码生成**的构造上不成立（与既有「参数属性」codegen 一致）；
    纯类型语料仍严格保持长度与换行数（既有 corpus 断言未放宽）。
- **`E1` 改动点**：
  - `tests/fixtures/rpc-baseline/default.json`：上游 pi 1.11.0 的录制基线（6 条命令 / 6 个 `pi` 形状）；
  - `scripts/compare_rpc.py` 新增 `--baseline` 模式：只跑 pi-cpp，与基线做结构形状对拍（离线可复现）；
  - `scripts/install_pi_baseline.sh`：可选刷新脚本（`--record` / `--print-path`），默认装到 `tmp/pi-baseline`；
  - `CMakeLists.txt` 注册 `rpc_upstream_parity` ctest（离线、无需本机安装 `pi`）。
- **验证**：全量 `ctest` **15/15 通过**（301.3s；`rpc` 263.5s、`rpc_upstream_parity` 20.5s）。
  - `tests/test_ts_strip.cpp`：新增 9 个 `enum`/`namespace` 内联用例（含遮蔽诊断），
    并新增第二个语料目录 `tests/fixtures/ts-strip-codegen/`（10 个夹具，与 `tsc 5.9` 输出做 compact 差分）。
  - `tests/test_js_module.cpp`：新增 QuickJS 端到端用例——`enum` + `namespace` 生成的代码在
    QuickJS 中实际执行并校验运行时值（`N.f() + Color.Green == 6`）。
  - 另用 Node 22 对 10 个 codegen 夹具做了运行时行为对拍（我们的输出 vs `tsc` 输出），全部一致。
- **遗留/边界**：
  - 命名空间导出变量的**遮蔽**（内层同名参数/局部变量）当前报诊断而非精确处理；
    真实 pi 生态扩展中 `namespace` 用量为 0（80 个 `.ts` 文件实测），影响面极小。
  - `const enum` 与 `tsc` 不完全一致：`tsc` 会内联并擦除，`pi-cpp` 保留运行时对象
    （与 swc/esbuild/Node `stripTypeScriptTypes` 一致，读取语义等价）。
  - `X11` 原描述中的 decorator/JSX 仍**不做**，保持显式诊断后回退 Node。

---

### 4.13 批次 H 实施结果（2026-12-29 晚，T5 + T2 + T4）

- **范围（用户确认）**：`T5`（`/scoped-models` 交互子集）、`T2`（剪贴板/终端图片粘贴，复用 `images.fit`）、
  `T4`（`/bug`：consent → 是否带 transcript → 可选 LLM 摘要 → **本地 zip 导出**；**不做上传服务**）。
- **`T5` `/scoped-models` 交互子集**（`src/runtime/src/tui.cpp`）：
  - 导出集合改为上游的「`null`（全选）/ 有序列表」双态（`scopedModelsAll` + `scopedModelsEnabled`），
    顺序即 Ctrl+P 轮询顺序；配置里的 scope pattern 会按 `provider/id`、`provider/*`、
    带 thinking 后缀（`provider/id:high`）解析为模型键，未匹配的 pattern 保留不丢。
  - 搜索过滤：选择器内直接输入做大小写不敏感的子序列匹配（命中 `provider/id` 与模型名），
    Backspace 删除、Ctrl+C 先清空搜索再退出；新查询把光标复位到首行。
  - `app.models.enableAll`（Ctrl+A）、`app.models.clearAll`（Ctrl+X）、`app.models.toggleProvider`（Ctrl+P）、
    `app.models.reorderUp`/`reorderDown`（Alt+↑/↓）、`app.models.save`（Ctrl+S）全部接线；
    有搜索时 `enableAll`/`clearAll` 只作用于筛选结果（与上游一致）。
  - 新增 `alt+↑/↓` 键位识别（xterm 的 `ESC [ 1 ; 3 A/B`）。
  - 与上游的差异：上游 Esc 为「取消且不落盘」，pi-cpp 保留既有行为（关闭即写入 `enabledModels`）；
    Ctrl+S 额外提供显式保存并提示 `Model selection saved to settings`。
- **`T2` 剪贴板/终端图片粘贴**：
  - 新增 `src/runtime/src/clipboard.{hpp,cpp}`：按 Wayland（`wl-paste`）→ X11（`xclip`）→ macOS
    （`pngpaste`/`pbpaste`）→ Windows/WSL（PowerShell）顺序读取剪贴板的**文件路径 / 图片 / 文本**；
    子进程用 `reproc` + deadline 执行，避免无响应时挂住 TUI。
  - 图片经 `pi::ai` 的图像管线（与 `images.fit` 同一套 `probeImageSize` / `detectImageMimeType` /
    `convertImageToPng`）校验与归一化，再写入 `pi-clipboard-<ts>.<ext>` 临时文件并把路径插入编辑器。
  - 终端内联图片：支持 iTerm2 的 `OSC 1337 ; File=…` 载荷（base64 图片 → 临时文件 → 插入路径）；
    为此在 pi-cpp 的 ftxui overlay 里补了 **BEL 终止的 OSC** 解析（否则该序列会吞掉后续按键）。
- **`T4` `/bug` 流程**：
  - TUI 侧新增交互流程：consent（附免责声明与「仅本地导出、不上传」说明）→ 是否带会话 transcript →
    （不带 transcript 时）是否由当前模型生成摘要 → 交付方式（只保留「导出为 zip」与「取消」，
    并明确提示上游上传服务在 pi-cpp 不可用）。
  - 新增 RPC 命令 `create_bug_report`（`hint` / `includeTranscript` / `includeSummary` / `outputPath`）：
    复用 `callSummarizationModel()` 生成摘要，按当前会话分支序列化 transcript（JSONL）。
  - 新增 `src/runtime/src/zip_writer.{hpp,cpp}`（存储方式、无压缩、自带 CRC-32）与
    `buildBugReportArchive()`：zip 内含 `bug-report.json`（脱敏元数据）、可选 `summary.md`、
    可选 `session.jsonl`。
  - `--json` 参数保留旧的单文件（md/json）报告路径，便于脚本化使用。
- **验证**：全量 `ctest` **15/15 通过**（333.2s）。
  - `tests/rpc_test.py` 新增 3 个 PTY 用例：`test_tui_scoped_models_actions`（搜索过滤 / 全选 / 清空 /
    按 provider 切换 / 重排 / 保存落盘，断言 `settings.json` 的 `enabledModels == ["alpha/a2","alpha/a1"]`）、
    `test_tui_clipboard_image_paste`（用假 `xclip` 提供剪贴板图片，断言图片被写入临时文件且字节一致；
    另测 OSC 1337 终端图片粘贴）、`test_tui_bug_report_flow`（consent → 不带 transcript → 生成摘要 →
    导出 zip，断言 zip 内含 `bug-report.json` 与 `summary.md`、不含 `session.jsonl`）。
- **已知问题（既有，非本轮引入）**：`rpc_conformance` 的 `06_async_queue_cancel_recovery` 夹具存在时序
  竞争（`clear_queue` 与排队中的 `steer` 的先后），在 HEAD 上同样约 1/5 概率失败。

---

### 4.14 批次 I 实施结果（2026-12-30 上午，S9 + C3 + A4）

- **范围（用户确认）**：`S9`（`sessionShareDestination` 与 `/share` 自动/gist/radius 分支）、
  `C3`（`pi config` 交互式资源开关）、`A4`（独立 `usage` 汇总模型）；
  `T6`+`S10`（CHANGELOG 数据源与版本提示）当时按用户决定暂缓，后续已在阶段3B 完成（§4.18）。
- **`S9` `/share` 目标分支**：
  - 新增设置 `sessionShareDestination`（`auto`/`gist`/`radius`，默认 `auto`）：
    `config.{hpp,cpp}` 解析并校验（非法值回退 `auto` + `pi-cpp: settings:` 诊断），
    经 `get_ui_settings`/`update_settings` 暴露，`/settings` 增加可循环切换的行。
  - `/share` 的目标解析：`--gist` 强制 gist；`--output <file>` 为本地导出；
    否则取设置值。`auto` → 先试 Radius → 再退 gist → 无 `gh` 时退本地导出并提示；
    `gist` → 只走 gist（缺 `gh` 报错）；`radius` → 只走 Radius，未登录时提示
    `Radius authentication is not configured. Run '/login radius' first.`（与上游同款文案）。
  - Radius 上传：复用 `resolveProviderCredential("radius")`（含 OAuth 刷新）取令牌，
    `POST <gateway>/v1/artifacts?visibility=organization&title=Pi%20session`，
    `Content-Type: application/x-ndjson`，请求体为会话 JSONL（新增 `SessionStore::toJsonl()`），
    解析响应 `artifact.canonical_url` 作为分享 URL；失败时按目标给出可读错误。
  - TUI 的分享结果区分 `Radius` / `GitHub gist` / 本地导出，并在退化为本地导出时明确提示。
- **`C3` `pi config`**：新增 `src/runtime/src/config_cli.{hpp,cpp}` 与子命令
  `pi config [-l/--local] [-a/--approve] [-na/--no-approve] [--json]`：
  - 列出所选作用域（user / project）的 extensions/skills/prompts/themes 资源与启用状态
    （settings 中已配置的条目 + 标准目录发现：扩展文件、技能目录（含 `SKILL.md`）、
    prompt 的 `.md`、主题文件）。
  - 交互式按编号切换，写入对应 settings 数组的 `+path`/`-path` 模式（保留其他字段）；
    `--json` 输出机器可读列表；非 TTY 时打印列表而不阻塞（管道输入也可驱动切换）。
  - 项目未信任时 `-l` 报 `Project is not trusted. Use --approve to modify local resource config.`。
  - 与上游差异：上游是全屏 TUI（`Tab` 切换作用域），pi-cpp 用**行式交互**实现
    （与 pi-cpp 的行式 TUI 取向一致）；作用域通过 `-l` 选择而非运行时切换。
- **`A4` `usage` 汇总模型**：新增 `src/session/{include/pi/session,src}/usage_totals.{hpp,cpp}`：
  `UsageTotals`（input/output/cacheRead/cacheWrite/cost）、`createUsageTotals()`、
  `addUsageToTotals()`、`getUsageCostBreakdown()`（按 `provider/model` 分组，
  工具结果与摘要用量归入 `Tools/summaries` 桶，按 cost 倒序，只保留 cost>0 或 tokens>0 的条目）。
  `get_session_stats` 改为使用该模型（不再内联累加），并新增 `costBreakdown` 字段；
  TUI 的 Session Info 同步展示分模型用量。
- **验证**：全量 `ctest` **15/15 通过**（401.1s；`rpc_conformance` 的
  `06_async_queue_cancel_recovery` 夹具存在既有时序竞争，在 HEAD 上同样偶发失败）。
  - `tests/test_session.cpp::testUsageTotals`：累加、按模型分组、`Tools/summaries` 桶、排序。
  - `tests/rpc_test.py::test_session_share_destination`：默认值、非法值被 `update_settings` 拒绝、
    合法值落盘、`radius` 未登录报错、`auto` 退化为本地导出且文件存在。
  - `tests/rpc_test.py::test_pi_config_cli`：`--help`、`--json` 列表、交互切换写入 `-path`、
    状态回读、`-l` 作用域、非法选项拒绝。
- **遗留/边界**：
  - ~~`pi config` 只覆盖**顶层**资源~~：阶段 3B+ 已补 package 内资源列出/开关（写入 settings `packages` filter），见 §4.20。
  - `pi config` 的资源发现规则按 pi-cpp 的目录约定实现（扩展文件后缀、技能目录含 `SKILL.md`、
    prompt 为 `.md`、主题为目录内文件），与上游的 package 资源解析不是同一套。
  - Radius 分享需要有效的 Radius OAuth 凭据；本轮无法实机验收（与 `E2`/`E6` 同因）。

#### 4.14.1 后续修复：RPC 响应与初始 steering 轮询（2026-12-30 下午）

- **问题**：此前进行中的“封存初始 steering 轮询”把 `takeInitialSteering()` 放在命令线程、
  `emitSuccess(prompt)` 之前（保证下一条 RPC 命令不会先于本轮初始轮询），但为了等
  `agent_start` 加的握手在 `handlePrompt()` 内 `wait_for(5s)`，而启动 run 线程的
  `startPendingRun()` 只在 `run()` 的行循环退出后调用，形成自锁：每个 prompt 都固定等满
  5 秒才启动 run，且同批 `prompt+steer` 中 `steer` 会先于 `agent_start` 被处理。
- **修复**：
  - `rpc.cpp`：移除 `PendingRun`/`startPendingRun`/`RunPhase`/`pendingAbort_`，改为
    `handlePrompt()` 封存初始 steering、发出 `started` 响应后直接同步启动
    `startRunThread()`，再等待握手；握手统一命名为 `armRunReady()`/`resolveRunReady()`，
    触发点统一为**首个模型请求**（`options.streamFn` 调 `piStreamFn` 之前），注释同步说明
    与上游单个微任务链的对应关系。未改变 `running_`/`runCv_` 的退出通知（`finishRun()`）。
  - 实测（当前二进制）：普通 prompt 响应 0.54s、`agent_start` 0.55s（不再有 5 秒延迟）。
  - **pipelined abort**：`handleAbort()`/`stopActiveRunAndJoin()`/`shutdown()` 去掉
    `Pending` 提前取消分支；abort 在 run 已启动后统一设置取消标记、请求活动请求取消并等待
    `running_` 结束再 join 线程，再回复 `abort`。pipelined `prompt+abort` 现在必得完整序列：
    `response(prompt)` → `agent_start` → … → `agent_settled(aborted=true)` → `response(abort)`，
    不再出现静默取消或客户端等不到 settled；prompt 仍在 transcript 中。
  - **初始轮询封存顺序**：命令线程在发响应前调用 `takeInitialSteering()`；同一次写入
    `prompt+steer` 时 `steer` 在 `agent_start` 之后才处理，首个模型请求只含 prompt，
    第二个请求才带上 steer。
  - **`queue_update` 对齐上游逐条递减**：`Agent::takeInitialSteering()`/`drainSteering()`/
    `drainFollowUp()` 不再在取队时删除 pending 镜像或统一发一次队列更新；改为在每条 user
    消息的 `message_start` 前按上游语义从镜像删除一条并在事件前发出 `queue_update`
    （`agent.cpp::emitMessageEvents`）。All 模式下两条 steering 会依次发出
    `queue_update([s2])` → `message_start(s1)` → `queue_update([])` → `message_start(s2)`。
    同时移除了仅服务于旧 `RunPhase` 的 `AgentOptions::onRunPrepared` 钩子。
  - **扩展命令触发 prompt 的封存边界（已补）**：`handleExtensionCommandPrompt()` 启动
    worker 时设置命令屏障；handler 返回 `{prompt}` 后把 run 启动回投命令循环，由命令循环
    封存 `takeInitialSteering()` 并走统一的 `armRunReady()`/`awaitRunReady()`。屏障期间
    `extension_ui_response` 仍即时处理（避免 UI 等待死锁），其余 RPC 命令延迟到本轮
    初始轮询封存且首个模型请求发出后再处理。
  - **跨线程 `ctx.sendUserMessage`/`sendMessage` 桥接**：`handlePrompt()` 增加线程归属检查；
    非命令线程调用时在调用线程执行 input/before_agent_start 钩子准备（保持扩展 runtime
    可重入），再通过命令屏障把 run 启动与 steering 封存回投命令循环；`sendMessage`/
    `sendUserMessage` 的虚拟模块桥接在 Node 后端改用 `callHostAsync`（QuickJS 回退同步）。
    命令循环在等待首个模型请求时仍即时处理 `extension_ui_response`，其他命令排队。
  - **移除 5 秒握手超时兜底**：`handlePrompt()` 等待首个模型请求改为无超时等待
    （`awaitRunReady()`，由条件变量驱动），并仍以 `resolveRunReady()` 在 run 提前结束时
    兜底；等待期间由独立 stdin reader 线程喂入输入，命令循环自行排队/处理 UI 响应，
    避免阻塞读取导致扩展 UI 死锁，也不再在慢钩子场景下于 5 秒后提前放行下一条命令。
  - **输入循环改为 reader 线程 + 命令队列**：`run()` 用独立 stdin reader 线程解析行并
    通知条件变量；命令循环按「posted task → deferred commands → stdin lines」调度，
    支持跨线程启动请求与命令屏障。
- **新增/调整测试**：
  - `tests/rpc_test.py::test_prompt_initial_steering_order`：
    - 单次写入 `prompt(ORDER_BASE)+steer(ORDER_STEER)`：断言 `prompt response` 先于
      `agent_start`（且 `agent_start` < 2s）、`agent_start` 先于 steer 的响应与
      `queue_update`、首个模型请求的 user 消息仅为 `["ORDER_BASE"]`、第二个请求为
      `["ORDER_BASE","ORDER_STEER"]`。
    - 单次写入 `prompt(SLOW ORDER_ABORT)+abort`：断言 4s 内收到完整序列，
      `agent_start`、`agent_settled(aborted=true)` 均存在，`abort` 响应成功，且
      transcript 含该 prompt。
    - `test_basic_rpc` 的 pipelined abort 块也改为单次写入并断言 `agent_settled`。
  - `tests/test_agent.cpp::testInitialSteeringQueueUpdates`：All 模式下验证初始封存的
    `queue_update` 逐条递减顺序（`queue:s2` 在 `message_start(s1)` 前，`queue:` 在
    `message_start(s2)` 前）。
- **验证**：针对性运行 `pi-cpp-test-agent`、`test_basic_rpc`、
  `test_streaming_abort_and_queues`、`test_prompt_initial_steering_order`、
  `test_extension_prompt_order`、`test_pi_ext_advanced`、`test_pi_ext_m2c` 全部通过。
  `ctest --test-dir build --output-on-failure -E rpc_upstream_parity`：**14/14 通过**
  （`rpc` 106.0s、`rpc_conformance` 2.8s 等）；`rpc_upstream_parity` 未通过为本机上游 `pi`
  运行环境问题（Node v20.19.2 不支持 `module.registerHooks`、全局扩展
  `@pi-vault/pi-dcp`/`better-sqlite3` 加载失败，导致上游侧记录数为 0），
  失败形态与本轮改动前 `LastTest.log`（12:42）一致，未通过状态如实保留。
- **新增测试**：`tests/rpc_test.py::test_extension_prompt_order`（单写扩展命令
  `/extorder` + `steer`：断言扩展响应成功、`agent_start` 先于 steer 响应与 `queue_update`、
  首个模型请求仅含 `EXT_ORDER_BASE`、第二个请求含 `EXT_ORDER_STEER`）。
- **遗留**：`rpc_upstream_parity` 依赖本机可用上游 `pi` 环境（`E1`/`E2` 环境问题）。

---

---

### 4.15 批次 J 实施结果（2026-12-30，A3 + S6 + A6）

- **范围**：`A3` prompt cache warming、`S6` notices/settings 迁移、`A6` billing 标签与 Radius credit pool。
  范围对齐上游 `packages/ai/src/cache-warming.ts`、`packages/coding-agent/src/core/cache-warmer.ts`、
  `core/cache-stats.ts`、`core/billing.ts`、`core/radius.ts` 与 `core/settings-manager.ts`；
  上游不存在 provider composer，未实现不存在的模块。
- **`A3` cache warming**：
  - 扩展 shim（`pi_ext_virtual_modules.cpp`）：恢复上游同步纯函数/常量契约
    （`CACHE_WARMING_MAX_AGE_MS`、`MAX_IDLE_AGE_MS`、`MINIMUM_EXPECTED_SAVINGS=0.05`、
    `IDLE_CONTINUATION_PROBABILITY`、`evaluateCacheWarming`、`getCacheWarmingDelayMs`、
    `getPromptCacheTtlMs`、`isCacheWarmingReplayable`、`getCacheWarmingRequestOptions`），
    计费按 tier/imageOutput 规则计算；`tests/test_pi_ext_host.cpp` 精确断言。
  - C++ 主机（`rpc.cpp`）：独立 `CacheWarmer` 工作线程与条件变量调度，支持 `off`/`streaming`/`idle`；
    TTL 来自模型 `promptCache` 与 `PI_CACHE_RETENTION`/`cacheRetention`，delay 与最大 30 分钟 idle /
    60 分钟 streaming 安全期限对齐上游；校验会话/模型/消息前缀上下文；模式变更、session 替换、
    reload、agent settled 与 shutdown 均正确取消/重调度。
  - warm 请求复用最近 provider/model/request，设置 `maxTokens=1`、`disableContinuation=true`、
    `maxRetries=0`，直接走 `StreamClient`（不复用会污染 transcript/tool/agent 事件的路径）；
    成功后追加 `cache_warm` usage 条目、持久化、发 `entry_appended` 与 `session_notice`。
  - 支持同步扩展钩子 `cache_warming_decision`（`action: "warm"|"stop"`）覆写，并在 usage note 标注
    `extension override`；`get_cache_warming_status` RPC 提供 mode/status（供 TUI `/session` 展示）。
- **`S6` notices 与设置**：
  - `config.{hpp,cpp}`：`cacheWarming` 全局设置（非法回退 idle + 诊断）；`notices` 四键默认 false；
    旧 `showCacheMissNotices` 先迁移到四键、显式 `notices.*` 覆盖；`rpc.cpp` 的 `update_settings`
    校验/持久化时同样迁移并删除旧键；`get_ui_settings`/`settingsSummary` 暴露。
  - TUI `/settings` 增加 Cache warming 循环行与四个 Notice 开关；TUI 渲染 `session_notice`：
    cache warming 连续同 note 合并累计成本，其余警告样式展示；`cache_miss`、`compaction_cost`、
    `branch_summary_cost`、`reasoning_drop` 事件由 RPC 在对应时机按设置生成（cache warming/miss
    规则、`min(prev, current)-cacheRead`、noise floor 1024、阈值 20k/0.1、token/cost 格式对齐上游）。
  - Reasoning drop 检测已实现诊断解析（`anthropic_input_transformations`/`openai_input_transformations`），
    但 C++ AI provider 当前尚不生成这两类 diagnostic（既有能力边界）。
- **`A6` billing / Radius**：
  - `RpcServer` 保存每会话最近 credit pool（session/provider/model 校验）；`piStreamFn` 通过
    `StreamClient::RequestHooks::onHeaders` 在响应头到达时处理：仅 HTTP 2xx、仅 `model.api=="pi-messages"`
    读取 `x-radius-credit-pool`（严格 `plan`/`payg`）；缺失/非法/非 `pi-messages` 清除状态；
    `plan→payg` 通过 `extension_ui_request` `notify`/`warning` 发出上游同款警告。
  - `billingLabelFor`：Radius pool `plan`→`(sub)`、`payg`→`(payg)`；`kimi-coding`→`(sub)`；
    其他订阅 provider 需凭据为 OAuth 且 provider 有订阅标记（`anthropic`、`openai`、`openai-codex`、
    `github-copilot`、`google-ai-ultra`、`meta`、`xai`）。`get_state`/`get_session_stats` 在有标签时
    附加 `billingLabel`，并发出 `billing_label` 事件；TUI footer 与 Session Info 显示；
    `after_provider_response` 现在携带真实 HTTP status/headers。
- **测试**：
  - `tests/rpc_test.py::test_cache_warming_and_notices`：默认值、settings 更新、idle 模式 mock HTTP
    请求序列（`max_tokens=1`）、`cache_warm` usage/`entry_appended`/`session_notice`、cache miss
    notice 文本、off 后无 warm 请求、streaming settle 后不 warm。
  - `tests/rpc_test.py::test_notices_settings_migration`：旧键迁移与显式覆盖、非法设置拒绝、保存后删除旧键。
  - `tests/rpc_test.py::test_compaction_cost_notice`：手动 compaction 的 `session_notice` 成本提示。
  - `tests/rpc_test.py::test_billing_labels_and_radius_pool`：Radius plan/payg 标签、`plan→payg`
    警告原文、invalid 清除、非 2xx 保持、`kimi-coding` API key `(sub)`。
  - `ctest --test-dir build --output-on-failure -E rpc_upstream_parity`：**14/14 通过**
    （`rpc` 101.45s、`rpc_conformance` 2.52s、`pi_ext` 1.33s 等）；`rpc_upstream_parity` 仍受本机
    上游 `pi` 环境（Node 版本/扩展依赖）限制，未纳入。
- **遗留/边界**：
  - Reasoning drop notice 已实现但上游 Anthropic/OpenAI 两类 input-transformation diagnostic 在本仓库
    provider 适配层尚未生成，因此该通知在真实请求中暂时不会出现。
  - cache-miss 通知依赖 session entries 历史；`--no-session` 仍不创建内存会话条目（既有行为）。
  - Radius 实机凭据验收仍与 `E2`/`E6` 同因不可做。
  - 本轮与此前所有批次的改动均未提交（用户要求直接改、不提交）。

### 4.16 阶段 1 实施结果（2026-12-31，E4 / E3 / E2 / E6 dry-run）

- **E4 发布物**：
  - `CMakeLists.txt` Linux CPack 生成器改为 `DEB;RPM;TGZ`，Windows 生成 `ZIP`，其他平台保留 `TGZ`。
  - `.github/workflows/ci.yml`：Windows job 生成并校验便携 ZIP（包含 `pi-cpp.exe`、`fd.exe`、`rg.exe`）；
    Debian 12 job 生成 deb/rpm/通用 `tar.gz` 并解压校验 `bin/pi-cpp`、`libexec/pi-cpp/bin/{fd,rg}`；
    package artifact 分离包与日志；`release` job 汇总 Linux 包与 Windows ZIP 发布到 GitHub Release。
  - 本地验证：`cpack -G TGZ` 生成 `pi-cpp-0.1.0-Linux.tar.gz`，检查包含 `bin/pi-cpp`、
    `libexec/pi-cpp/bin/{fd,rg}` 与许可证，解压后三个二进制 `--version` 均可执行。Windows ZIP 仅完成 CMake/CI
    配置，需由 Windows CI runner 实际运行验证。
- **E3 终端自动矩阵与验收清单**：
  - `tests/rpc_test.py::test_tui_bridge` 扩展为强制 Kitty/iTerm2/半块与 auto 环境探测 9 组断言
    （`KITTY_WINDOW_ID`、`TERM=xterm-ghostty`、`WEZTERM_EXECUTABLE`、`TERM_PROGRAM=iTerm.app|WezTerm`、
    `LC_TERMINAL=iTerm2`，半块禁止出现原生转义序列）。
  - 新增 [terminal-acceptance.md](terminal-acceptance.md)，记录自动化覆盖范围与 Linux/macOS/Windows 真机清单；
    真实终端/平台实机验收仍未执行。
- **E2/E6 dry-run 流程**：
  - `scripts/real_provider_e2e.py --dry-run` 在凭据检查前对全部选中 provider 输出 `would-run` 计划
    （模型、鉴权方式、凭据 env 是否配置、缺失的必需 env），不回退为 skipped、不发请求；summary 增加
    `dryRun`/`wouldRun`。
  - `scripts/smoke_pi_mcp_runtime.py` 新增 `--dry-run`，无需 package-dir/真实凭据即可输出计划 JSON；
    缺少 package-dir 且非 dry-run 仍返回退出码 2。
  - `.github/workflows/real-provider.yml` 增加 `dry_run` 输入并通过 `--dry-run` 透传；
    `tests/rpc_test.py::test_script_dry_runs` 覆盖两脚本 dry-run、缺 creds 计划与参数错误。
- **验证**：`cmake --build build -j$(nproc)` 成功；`ctest --test-dir build --output-on-failure -j$(nproc)`
  **15/15 通过**（含 `rpc` 138.74s、`rpc_upstream_parity` 20.41s）；本地 TGZ 打包与解压冒烟通过。
- **遗留**：真实 provider/MCP/OAuth 凭据验收（E2/E6）、Windows CI 首次实际运行、Windows/macOS/真实终端
  人工验收（E3）；本轮改动未提交。

### 4.17 阶段 3A 验收执行收尾（2026-12-31）

- **E2 验收手册与脚本**：
  - 新增 [acceptance-runbook.md](acceptance-runbook.md)，覆盖 13 个 provider 的鉴权环境变量/默认模型/必需 env、
    `--dry-run` 与真实运行命令、JSON 报告字段、CI 手动触发与验收记录模板。
  - `scripts/real_provider_e2e.py` 增加 `--agent-dir`（或 `PI_CODING_AGENT_DIR`）指定 OAuth `auth.json`
    来源目录；dry-run 追加 `authStoreAvailable`；无效 `--agent-dir` 返回 2；`tests/rpc_test.py::test_script_dry_runs`
    覆盖 `--agent-dir` 与错误路径。
  - 本地无凭据复验：13/13 provider 输出 `would-run`、`skipped=0`、`failed=0`；`--agent-dir` 指向含
    `auth.json` 目录时 `authStoreAvailable=true` 且 `credentialConfigured=null`。
- **E6 验收手册**：`acceptance-runbook.md` 补齐本地 mock 冒烟与真实 MCP/OAuth 执行步骤；
  本地 dry-run 返回 `ok=true`、4 步计划；缺少 `--package-dir` 非 dry-run 返回 2。
- **E3 验收步骤**：`docs/terminal-acceptance.md` 增加执行/记录入口，明确 Linux PTY 自动化通过但真实
  Kitty/iTerm2/xterm、macOS、Windows Terminal 人工验收仍待外部执行。
- **E4 发布物复验**：`cmake --build build` 成功；`cpack -G TGZ` 与 `cpack -G DEB` 生成
  `pi-cpp-0.1.0-Linux.tar.gz` / `pi-cpp_0.1.0_amd64.deb`，解包后 `pi-cpp --version`、
  `libexec/pi-cpp/bin/{fd,rg} --version` 均可执行（fd 10.5.2、ripgrep 16.0.0）。
  Windows ZIP 与 RPM 本机不可直接复验：RPM 见阶段0 CentOS Stream 9 podman 记录，Windows ZIP 待 Windows CI。
- **验证**：`.github/workflows/*.yml` 经 PyYAML 解析通过；`ctest --test-dir build --output-on-failure -j$(nproc)`
  **15/15 通过**（`rpc` 138.64s、`rpc_upstream_parity` 20.43s）。
- **遗留**：真实 provider 账号（E2）、真实 MCP/OAuth（E6）、真实终端/Windows/macOS（E3）与 Windows runner
  ZIP（E4）需外部条件；本轮改动未提交。

### 4.18 阶段 3B 实施结果（2026-12-31，T6/S10 + X8 剩余 + 本地终端验收）

- **T6/S10**：
  - 新增根 `CHANGELOG.md` 与 `cmake/generate_changelog_header.cmake`，构建时生成并嵌入 `pi_changelog.hpp`，
    CMake 建立依赖并随安装包分发 `CHANGELOG.md`；
  - `/changelog` 改为读取内置数据，仍按 `## [x.y.z]` 解析倒序；
  - 启动时按 `lastChangelogVersion` 与当前版本比较，自动显示「What's New」摘要并持久化版本；
    支持 `collapseChangelog` 折叠与 `extensionChangelogVersions` 扩展更新提示；设置往返/校验覆盖。
- **X8 剩余**：
  - `node:tls` 客户端/服务端 `alpnProtocols` 经 host OpenSSL 协商，`TLSSocket.alpnProtocol` 握手后暴露；
  - `node:crypto.diffieHellman(serialized KeyObject)` 支持 KeyObject/Buffer/string（PEM/DER），
    在 host 用 OpenSSL `EVP_PKEY_derive` 派生；
  - `node:worker_threads` 支持 `MessagePort` 通过 `workerData`/`transferList` 转移、host-backed
    `MessageChannel` 端口对、`receiveMessageOnPort`/`postMessage` 端口编码与 worker parent port 轮询。
  - `tests/test_pi_ext_host.cpp` 断言 ALPN/EC DH；`tests/rpc_test.py::test_pi_ext_net_worker` 断言转移端口双向通信。
- **本地终端验收**：Debian 12 + X11 下真实 Kitty 0.26.5 与 XTerm 379 各 **31/31** 通过并记录于
  `docs/terminal-acceptance.md`（启动/缩放/流式取消/选择器/扩展模态/多行/编辑/剪贴板/媒体协议/OSC 52/`/share`/
  键盘协议/退出）。期间发现并修复真实终端未启用键盘协议导致 Shift+Enter 无效：
  `cmake/patches/ftxui/.../app.cpp` 启用 Kitty keyboard protocol（`CSI >1u`/`CSI <u`）与 xterm
  modifyOtherKeys level 1（`CSI >4;1m`/`CSI >4;0m`）；`terminal_input_parser.cpp` 通用解析 CSI-u
  修饰键（Ctrl+字母、Shift+Enter、Shift+Tab、UTF-8 等）；`tests/rpc_test.py` 增加协议启用与 CSI-u
  Ctrl+J 回归并修正 `/settings` 折叠行断言。Kitty 0.26.5 在 `/copy` OSC 52 后退出 SIGSEGV 经最小复现
  确认是终端外部缺陷，pi-cpp 退出码 0。macOS 与 Windows Terminal 按用户要求明确暂缓，不计入本轮失败。
- **验证**：`cmake --build build -j$(nproc)` 成功；`ctest --test-dir build --output-on-failure -j$(nproc)`
  **15/15 通过**（`rpc` 154.65s、`rpc_upstream_parity` 20.50s）；`cpack -G TGZ`/`-G DEB` 解包后
  `pi-cpp --version`、`fd 10.5.2`、`rg 16.0.0` 可执行，且包内包含 `CHANGELOG.md`。本轮改动未提交。

### 4.19 阶段 3B+ 进展（2026-12-31，md4c / TUI 增强 / E6 本地真实包）

- **TUI Markdown**：内嵌 `tmp/md4c-0.5.3` 提取为项目源码并接入 CMake；assistant/text 消息由 md4c 解析后映射为 FTXUI 元素，覆盖标题、段落、强调、链接、代码/围栏、引用、列表/任务列表、表格等；原始 HTML 按纯文本处理，不执行；测试更新 Markdown 渲染断言，`docs/tui.md` 同步说明。
- **TUI 小步增强**：`get_ui_settings` 增加 `sessionDir`，`/resume` 使用 RPC 解析后的有效会话目录；`/settings` 与 `/tree` 支持 `/` 搜索过滤（保持 `/settings` 默认平铺行兼容现有测试）、扩展 `select` 支持输入搜索过滤与 backspace/Esc 清空；`/share`、`/bug` 改用 shell-like tokenizer 支持带空格引号/转义路径；`/tree` 搜索显示父级匹配路径（无匹配自动关闭并提示）。
- **E6 本地真实包**：用本地 npm 安装的 `pi-mcp-adapter@7.0.1`（40 个依赖，本地安装目录）跑真实 stdio mock MCP：`--runtime node` 全通过；`--runtime quickjs` 报 `Extension JavaScript promise timed out`，已记录在 `acceptance-runbook.md` 与 `terminal-acceptance.md`/本页 E6 行，外部 MCP/OAuth 仍待账号。
- **验证**：`cmake --build build -j$(nproc)` 通过；`python3 tests/rpc_test.py build/pi-cpp` 全量通过（含 `/settings`、扩展 select 搜索、树/扩展 UI 与新增 CSI-u 回归）；`ctest --test-dir build --output-on-failure -j` 15/15 通过；`smoke_pi_npm.py --packages pi-caveman --runtime node --runtime-smoke` 通过（loaded=1）。Windows CI 后续已在 GitHub Actions 实际通过（见 §4.21）；远程自更新/Homebrew/npm 分发本轮不做。

### 4.20 阶段 3B+ 收口（2026-12-31）

- **测试稳定性**：`06_async_queue_cancel_recovery` 夹具等待改为轮询 SLOW 响应并容忍超时；定向单夹具 3 次与 `rpc_conformance` 全套通过。
- **配置与审计**：`pi config` 列出/切换 package 内资源（`source`/`relativePath`，写入 package filter）；`test_pi_config_cli` 增加本地包断言并通过；`emitResourcesDiscover` 收集主题路径不再抛错。
- **QuickJS Node 兼容**：
  - `webcrypto.subtle` 支持 RSA-PSS/RSASSA-PKCS1-v1_5/ECDSA/ECDH 的 generateKey/importKey/exportKey/sign/verify/deriveBits；
  - `X509Certificate` 通过新增宿主 `node.crypto.x509` 做 OpenSSL 解析与 checkHost/checkEmail/checkIP/checkIssued/checkPrivateKey/verify；
  - `node:http` 服务端支持 chunked 请求体与 HTTP/1.1 keep-alive；测试补 keep-alive 连续请求与 raw chunked POST。
- **TUI**：md4c 0.5.3 vendored 接入；`sessionDir` 经 `get_ui_settings` 传递；`/settings`、`/tree`、扩展 select 支持 `/` 或输入搜索；`/tree` 支持 `←`/`→` 折叠/展开；`/share`、`/bug` 支持 shell-like 引号/转义分词。
- **E6 本地真实包**：`pi-mcp-adapter@7.0.1` + stdio mock 在 `--runtime node` 通过，`--runtime quickjs` 超时已记录；真实 provider/OAuth 仍需凭据。
- **验证**：定向 `test_pi_ext_quickjs`、`test_pi_ext_net_worker`、`test_pi_config_cli` 通过；全量 `ctest` **15/15 通过**（`rpc` 151.87s、`rpc_conformance` 1.84s）；`audit_pi_ext_exports.py --stubs` 为 17 个明确的 host/Cloudflare/Interactive/inspector/fork 边界项（无未标注 stub）。远程自更新/Homebrew/npm 分发本轮不做。

### 4.21 最终收口：GitHub Actions 全绿与 mock-remote-mcp OAuth 验收（2026-12-31）

- **GitHub Actions 全部通过**：推送后 CI 三个构建 job 成功——`linux` 全量 `ctest` 15/15、`windows` MSVC portable + 便携 ZIP 校验、`package-debian12` 全量 `ctest` 15/15 + deb/rpm/tar 打包与冒烟；`release` 按 `v*` tag 触发。
- **Windows 编译/告警修复**：修复 `config_cli.cpp` Windows `_fileno(stdin)` 头文件、变量遮蔽/类型收窄/未使用变量/返回类型/隐藏虚函数等 MSVC 警告；OpenSSL 文件顶部抑制 deprecated 告警，FTXUI 加 `/wd4005`，simdjson 改 SYSTEM include，`image.cpp` 局部抑制 C4324/C4611。
- **Debian CI 修复**：Debian job 增加 `nodejs`（`pi_ext` fork 依赖系统 Node、`RpcClient` `.mjs` 启动也依赖 Node）；`test_extension_prompt_order` 的 MockHandler 对 `EXT_ORDER_BASE` 延迟首轮响应，消除慢环境 steer 入队时序竞态；`compare_rpc.py --baseline` 改用隔离临时 profile 并处理 abort 场景，避免 CI 无默认模型导致 parity 形状差异或等待超时。
- **本地 mock-remote-mcp 验收（8/8）**：针对本地 HTTP `127.0.0.1:18080` / HTTPS `127.0.0.1:18081` 的 `mock-remote-mcp` 实服务验证：401 诊断、DCR+PKCE 登录与 tools/resources/prompts、静态 Bearer、expired-token refresh+retry、403 step-up 二次登录与 `write_note`、`fail_tool`/分页/JSON 协商、`revoke_all` 后重登恢复、本地无真实账号约束；验收报告在 `tmp/mcp-accept/acceptance-report.md`。
- **产品 bug 修复**：`src/runtime/src/mcp.cpp` 在 401/403 OAuth challenge 场景先处理 `WWW-Authenticate` / step-up，再返回 JSON-RPC error body；此前 403 + JSON-RPC error 会被提前当作普通 RPC 错误返回，导致 `mcp-auth.json` 未写入 `lastChallenge`、step-up 无法进行。`tests/rpc_test.py` 的 step-up 夹具改为真实 `403 + JSON-RPC body` 回归并通过。mock 服务端实现无问题；`ACCEPTANCE.md` 示例参数顺序已反馈（`pi-cpp mcp list --json --agent-dir <dir>`、`mcp login ... --no-browser --agent-dir <dir>`）。
- **验证**：本地 `cmake --build build` 与 `ctest` **15/15 通过**（`rpc` 157.56s）；Debian 12 容器（含 nodejs）`pi_ext`、`rpc`（159.14s）通过；`git diff --check` 通过；CI 全绿由 GitHub Actions 实际运行确认。

## 5. 明确不做（不计入差距）

`themes`/主题运行时、ACP、PowerShell、MCPApps UI、真 overlay/坐标焦点、Markdown 表格/链接/斜体、
session-export 组件库、fullscreen TUI（`C2`/`S12` 校验参数并明确诊断，视觉保持 no-op）、扩展 sandbox（与上游一致，均为用户权限）、
跨应用配置目录读取与凭据迁移（§3）。

2026-12-29 用户确认追加：

- **`T4` bug 上传服务不做**：`/bug` 只做 consent 提示、是否带 transcript、可选 LLM 摘要与 **zip 本地导出**；
  不接入上游的 bug 上传服务，缺失时给出明确的离线回退提示。
- **`X11` 只补 `enum` + 运行时 `namespace`**：decorator 与 JSX 保持显式诊断后回退 Node，不做。
- **部分完成项保持现状并在此标注**（不再继续补齐）：
  - `S7` `warnings.anthropicExtraUsage` 仅存储/暴露，pi-cpp 无对应 Anthropic extra-usage 告警源可抑制；
    `warnings.*` 目前只门控启动 stderr 诊断与 TUI 启动信任提示，不门控运行时事件流。
  - `S5` 已实现过滤档位、`app.tree.filter.*` 按键、树选择器搜索过滤与左右键折叠/展开（折叠状态为会话内临时状态）。
  - `S12`/`C1`/`C2` 主题与 `fullscreen` 视觉运行时保持 no-op，只保证参数被接收、校验并输出诊断，不伪装生效。
- **`E2`/`E6` 无真实凭据**：用户当前不提供真实 provider key 与 MCP OAuth 凭据，真实账号/服务验收仍待外部条件；
  阶段 1 已完成 `--dry-run` 流程、CI 输入与自动化断言，真实网络请求不在本轮可验收范围。

2027-01-01 用户确认追加：

- **`@earendil-works/chord`（含旧别名 `@mariozechner/chord`）跨进程对象运行时明确不实现**：仅注册占位虚拟模块，导入即抛 `ERR_PI_UNSUPPORTED` 并提示 `--extension-runtime node`；需要它的扩展走系统 Node 后端。
- **`pi-durable`/`pi-telemetry` 不原生化**：前者维持现有虚拟导出/存储 shim（宿主仅 session 文件级恢复），后者维持虚拟导出 shim（会话统计由 `stats`/`usage` 提供），不新增原生持久化引擎或 metrics 存储。

2027-01-02 用户确认追加：

- **不实施“全部扩展迁移 Node + 每插件 `vm` 上下文 + 预编译内置 JS 扩展 + 删除 QuickJS”的整体改造**：维持 QuickJS 自包含 + 系统 Node `auto`/显式兜底；Node 后端继续只作为复杂扩展/原生 addon 兜底；后续扩展工作只按真实需求做最小兼容修复。评估文档位于忽略目录 `tmp/`，不作为施工依据。

---

## 6. 后续分批计划

每批按「目标 → 依赖 → 验收」执行；每批完成后更新本文件 §2/§4 的状态。

### 批次 A：扩展语义收尾（已完成，见 §2 / §4.9）
- **目标**：`X5`（faux provider 可流式）、`X12`（审计覆盖类/对象方法空壳）、`X4` 注册缺失的 `pi-ai/api/*` 模块。
- **结果**：已完成；`providers/faux` 不再标记抛错、审计新增方法级空壳 20 类、`api/*` 57/57 注册，
  全量 `ctest` 14/14、审计 0 missing / 30 stubs。
- **未覆盖项**：其余 stub 保留在 §4（`X6`–`X8`、`X10`、`X11` 等）。

### 批次 B：行为与配置开关（P2，小步快跑）
- **进度**：`C1`/`C2` 与 `S4`/`S5`/`S7`（部分，`anthropicExtraUsage` 无告警源）/`S8`/`S12`（诊断范围，视觉 no-op）已完成（见 §2/§4.10）；剩余
  `S9`（`sessionShareDestination` 与 `/share` 自动/radius 分支）、`T6`（打包 `CHANGELOG.md` 数据源）。
- **依赖**：无；`T6` 与 `S10` 可同批做（`lastChangelogVersion`/`collapseChangelog` 升级提示）。
- **验收**：`update_settings`/`get_ui_settings` 往返；`tests` 新增对应断言；非法值产生 `pi-cpp: settings:` 诊断；
  非 Linux 与 `--no-themes` 行为不变。

### 批次 C：TUI 收尾（P2/P3）
- **目标**：`T4`（`/bug` 交互同意/transcript/摘要/**zip 本地导出**；**上传服务不做**，缺失时明确离线回退提示）、
  `T5`（`/scoped-models` 搜索、全选/清空、按 provider 切换、重排，复用已定义的 `app.models.*` 键位）、
  `T2`（剪贴板/终端图片粘贴，复用 `images.fit`）。
- **依赖**：`T5` 依赖 `enabledModels`（已就绪）；`T2` 依赖图像桥接（⑤ 已就绪）；`T4` 可复用现有 `buildBugReport`。
- **验收**：PTY 用例覆盖 `/bug` 取消与 zip 输出、`/scoped-models` 键盘操作与持久化、粘贴图片生成附件并发送；
  现有 `test_tui_bridge`/`test_tui_external_editor_and_commands` 保持通过。

### 批次 D：会话/配置命令与统计（P2）
- **目标**：`C3`（`pi config` 交互式资源开关，含 `-l`/`--approve`）、`S10`（`What's New` 版本提示）、
  `A4`（`usage` 汇总模型，独立于 `get_session_stats` 内联累加）、`S11`（按明确不做处理，仅补诊断）。
- **依赖**：`S10` 依赖 `T6`；`C3` 依赖 `packages_manager`（已就绪）。
- **验收**：`rpc_test` 增 `pi config` 用例（列出/开关资源、`--json`）；版本变化后首启写
  `lastChangelogVersion` 并显示提示；`usage` 汇总有独立断言。

### 批次 E：Agent 深层能力（P1/P2，长线）
- **进度**：`A1`（嵌套工具调用 `parentToolCallId`、`nestedCalls`、子调用 usage 归属）与
  `A2`（`AgentOptions` 钩子下沉到 C++ 库）**已完成**（见 §2/§4.11）；`A3` + `S6`（cache warming 与 notices）、
  `A6`（按上游实际范围：billing 标签 + Radius credit pool）**已完成**（见 §4.15）。
- **依赖**：`S6` 依赖 `A3`；`A6` 依赖 Radius/计费元数据约定。
- **验收**：cache warming 在 idle/streaming 模式下按设置触发（mock HTTP 断言请求序列）；
  `A6` 有独立断言且无 provider 时行为不变。

### 批次 F：工程化与验收（P1/P2）
- **进度**：`E5`（C++ SDK 文档）与 `E1`（离线基线）已完成；**阶段 1（2026-12-31）完成 `E4`、`E3` 自动矩阵/验收清单、
  `E2`/`E6` dry-run 流程**（见 §2/§4.16）；剩余为真实凭据验收与真实终端/Windows CI 实机验证。
- **依赖**：`E1` 独立；`E2`/`E6` 真实请求依赖用户提供凭据；`E3` 真实终端验收依赖对应平台环境。
- **验收**：离线环境可跑 `compare_rpc.py`（fixtures 或脚本装好 `pi@1.11.0`）；
  `real_provider_e2e.py --dry-run` 与至少一个非 DeepSeek provider 实机记录；CI 产物包含预期格式；
  `docs/sdk.md` 覆盖 `pi::agent`/`pi::ai` 公开头与 ABI 约定。

### 批次 G/H/I/J（2026-12-29 用户确认的剩余批次顺序）

> 用户确认的实施顺序为 **G → H → I → J**；批次 G 已完成（见 §2/§4.12）。

#### 批次 G：`X11` + `E1`（已完成）
- **目标**：`X11` 只补 `enum` + 运行时 `namespace`（decorator/JSX 保持显式诊断后回退 Node）；
  `E1` 让 `compare_rpc.py` 基线可复现（仓库内录制基线为主 + 可选刷新脚本为辅）。
- **结果**：已完成，详见 §4.12。

#### 批次 H：TUI 交互子集与 `/bug`（已完成，见 §2/§4.13）
- **目标**：`T5`（`/scoped-models` 搜索过滤、`app.models.enableAll`/`clearAll`/`toggleProvider`/`reorderUp`/`reorderDown`）、
  `T2`（剪贴板/终端图片粘贴，复用 `images.fit` 桥）、
  `T4`（`/bug`：consent 提示 → 可选 transcript → 可选 LLM 摘要 → **本地 zip 导出**；**不做上传服务**）。
- **结果**：已完成，详见 §4.13。

#### 批次 I：会话/配置命令与统计（已完成，见 §2/§4.14）
- **目标**：`S9`（`sessionShareDestination` 与 `/share` 自动/gist/radius 分支）、
  `C3`（`pi config` 交互式资源开关，含 `-l`/`--local`、`--approve`/`--no-approve`、`--json`）、
  `A4`（独立 `usage` 汇总模型，复用 `combineUsage()`）。
- **结果**：已完成，详见 §4.14。
- **暂缓**：`T6`+`S10`（changelog 数据源与「What's New」版本提示）——用户 2026-12-29 确认**先不需要 CHANGELOG**，
  继续暂缓。

#### 批次 J：Agent 深层能力（已完成，见 §4.15）
- **目标**：`A3`+`S6`（prompt cache warming：off/streaming/idle、cache-miss 与成本提示、扩展 shim 的
  `evaluateCacheWarming()` 不再恒返回 stub）、`A6`（**按实际范围做**：上游只有 `core/billing.ts`
  的 `(sub)`/`(payg)` 标签与 radius credit pool，**不存在 provider composer**；原描述在本文档更正）。
- **依赖**：`S6` 依赖 `A3`；`A6` 依赖 Radius/计费元数据约定。
- **结果**：已完成；mock HTTP 断言覆盖 idle 触发 warm、streaming/off 不触发、notice 事件、
  settings 迁移校验、Radius `plan`→`payg` 警告与标签清除、非 2xx 保持状态等。
- **验收**：cache warming 在 idle/streaming 模式下按设置触发（mock HTTP 断言请求序列）；
  `A6` 有独立断言且无 provider 时行为不变。

### 优先级汇总
0. **已完成**：批次 A（`X4`/`X5`/`X12`）、批次 B 的 `C1`/`C2`/`S4`/`S5`/`S7`/`S8`/`S12`、
   批次 E 的 `A1`/`A2`、批次 F 的 `E5`、**批次 G 的 `X11`/`E1`**、**批次 H 的 `T5`/`T2`/`T4`**、
   **批次 I 的 `S9`/`C3`/`A4`**、**批次 J 的 `A3`/`S6`/`A6`**
   （见 §2/§4.9/§4.10/§4.11/§4.12/§4.13/§4.14/§4.15）
1. 阶段 2/3A/3B 已完成（2026-12-31）：`P1`/`P2`/`X7`/`X8` 可行范围、验收执行手册与本地 dry-run/打包复验、
   `T6`/`S10`、`X8` 剩余 ALPN/`diffieHellman(serialized)`/worker `MessagePort` 转移；`X8` 的 fork 真 IPC、
   共享内存/完整 transferable、Cloudflare 沙箱等明确不做/Node 兜底
2. 批次 F 收尾：`E3` Linux Kitty/xterm 本地实机验收已完成并记录；`E4` Windows CI portable + 便携 ZIP 与 Debian 打包已实际通过；剩余 macOS/Windows Terminal 明确暂缓，`E2`/`E6` 外部真实账号/服务验收待外部条件
3. 下一步（2027-01-02 交接）：维护现有 QuickJS/Node 策略，**不实施**全量 Node+vm/内置 JS 扩展/删除 QuickJS 改造（见顶部与 §5）；当前无未闭环 P1 代码差距；优先按 `docs/acceptance-runbook.md` 完成需外部条件的 E2/E6 真实凭据验收，其次按真实扩展失败做长尾最小兼容；模型目录按需加载、marketplace/自更新、macOS/Windows 原生扩展后端等暂缓项须用户确认后重启
4. 明确不做：§5 列出的项目（含 2026-12-29 追加的 `T4` 上传服务、`X11` decorator/JSX，2027-01-01 chord/durable/telemetry 边界，2027-01-02 全量 Node+vm/内置 JS 扩展改造）；`A6` 的 provider composer 按上游实际不存在；`A5` 保持撤回（§3）
