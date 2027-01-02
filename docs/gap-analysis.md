# pi-cpp vs 原版 pi-agent 差距审计与补足计划

> 基线：pi-cpp 为 C++17 重实现，行为基准 `tmp/pi-1.11.0` / `tmp/pi-1.12.0`（pi-agent）。当前构建无告警、
> `ctest` 23 项（2027-01-01 起，含 keybindings、rpc_conformance、rpc_upstream_parity、evals、mock_remote_mcp 等）、`rpc_test.py` 全绿（PTY 环境下）、QuickJS 扩展
> examples 70/70 加载通过（`smoke_pi_examples.py` 报告 1 个预期 `setTheme` 报错——pi-cpp 不支持主题运行时）、静态导出审计 0 missing。阶段1（2026-12-31）已完成 E4 发布物、
> E3 终端协议自动矩阵/验收清单、E2/E6 `--dry-run` 流程（真实凭据与真机验收待外部条件）。
> 阶段3A（2026-12-31）新增 [acceptance-runbook.md](acceptance-runbook.md)：补齐 E2/E3/E4/E6
> 凭据/平台矩阵、执行命令与验收记录模板；`real_provider_e2e.py` 增加 `--agent-dir` 与 OAuth
> `authStoreAvailable`，本地复验 dry-run、TGZ/DEB 解压与 15/15 ctest，真实账号/真机待外部（Windows runner 已在后续最终 CI 通过）。
>
> **2026-12-31 最终进展（阶段3B+ 收口）**：`rpc_conformance` flaky 夹具加固；`pi config` package 资源开关；
> QuickJS `webcrypto.subtle` 非对称/`X509Certificate` 解析/`node:http` chunked+keep-alive；
> TUI md4c Markdown、搜索/树折叠、`sessionDir`、`/share`/`/bug` 引号解析；E6 本地 `pi-mcp-adapter`
> Node 后端通过；本地 `mock-remote-mcp` 远程 MCP/OAuth 验收 8/8 通过并修复 403 challenge 优先级 bug。
> 修复 Windows MSVC 编译/告警与 Debian Node/RPC 测试问题后，GitHub Actions CI 已全部通过
> （Linux/Windows/Debian 12）。真实账号/外部 MCP 服务验收、macOS/Windows Terminal 实机验收、marketplace/远程分发仍延后。
>
> 结论概览：核心自动化/协议矩阵/TUI/扩展运行时/MCP/packages 主体已接近 parity；本轮已完成
> P1 行为边缘（OpenAI thinkingFormat 全量、Google/Interactions/Azure/Cloudflare compat 与错误
> 分类、摘要禁用 prompt cache、branchSummary 语义澄清）、原版 packages 复用，以及真实 npm
> registry/GitHub git packages 安装/加载/更新/移除验收（同时补齐扩展 `agent_settled` 事件）。
> 剩余差距集中在 **其他 provider/MCP/OAuth 真实账号验收（当前仅 DeepSeek 实机通过；其余只做
> mock + `--dry-run` 流程）、扩展 SDK 边缘（真实 npm/git 远端临时刷新、marketplace；`runToolCall` 与调度器边缘已补齐）、
> macOS/Windows Terminal 实机验收；Linux deb/rpm/tar 与 Windows 便携 ZIP 已接入 Release CI 并通过 CI 校验。**

## 一、AI Provider / 协议 / 认证

| 域 | pi-cpp 现状 | 与原版差距 | 补足计划 |
| --- | --- | --- | --- |
| 协议适配器 | Completions/Responses/Codex(SSE+WS)、Anthropic、Google GenAI/Vertex/Interactions、Bedrock ConverseStream、Azure、Mistral、Cloudflare、llama.cpp、图像 3 API、分类器 5 API；OpenAI thinkingFormat 全量、OpenAI Completions compat 全量字段（tool/thinking/system-message 重放、zaiToolStream、vllmPriority、finish_reason 容错）、Google/Interactions/Azure/Cloudflare compat 与错误分类边界已补 | 协议面基本齐全；除 DeepSeek 外真实 provider 未实机（逻辑已复刻） | 有真实 key 后按 `real_provider_e2e.py` 验证 wire |
| 模型目录 | 内嵌 44 provider / 1964 模型（按 provider 分批解析、紧凑 `Model.raw` + `modelToFullJson()` 重建、`ModelRegistry` 共享只读 provider/写时复制）+ overrides + models-store ETag/304 刷新 + Copilot/OpenRouter 账户个性化 | 与原版目录生成器基本对齐；live pi.dev 刷新与真实账户未实机 | 真实网络 `update models` 与账户列表实机验收 |
| Prompt caching / strict | OpenAI 全矩阵、Anthropic cache/strict、Bedrock cachePoint/strict、Cloudflare 矩阵、Google VALIDATED 已补；摘要调用强制 `cacheRetention=none` | 基本对齐；仅 DeepSeek 实机验证 | 其他 provider 有 key 时验证 wire |
| 认证/OAuth | 10 个登录 flow + API key/env/!command + Bedrock 完整凭据链 + Vertex ADC + Azure Entra | flow 数量对齐；DeepSeek API key 已实机通过，其他账号/OAuth 未实机；Radius 动态 gateway 仅 env 入口 | 其余 provider 有账号后实机验收；Radius product/gatewayConfig 动态化 |
| 重试/错误分类 | provider 级重试 + Retry-After + Google 429 final + socket/overflow 边界 + strict-tool 降级诊断；Azure/Google/Cloudflare 错误边界已补 | 基本对齐 | 真实 provider 验证错误分类 |

**计划**：DeepSeek 已实机验收通过；其他 provider 无测试 key，仅复刻逻辑并保留
`scripts/real_provider_e2e.py`，有账号后按 [acceptance-runbook.md](acceptance-runbook.md) 实机验证。

## 二、Agent 核心 / 会话 / 压缩

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| 双循环/并行工具/steering/abort/重试 | ✅ 已对齐 | — |
| 压缩/摘要 | ✅ 摘要请求强制 `cacheRetention=none` + 独立 fresh sessionId；上游无 branchSummary 模型覆盖设置，固定使用当前 active model（已在 docs/compaction.md 澄清）；摘要 retry 已补，provider 重试补充 HTTP-date/x-should-retry/409 与 Azure/Google/Cloudflare 错误分类测试 | — |
| 会话树/投影/fork/clone/import | ✅ 已对齐（含 v1/v2 迁移） | — |
| prompt history | ✅ 持久化 + Ctrl+R | — |
| 工具校验/schema | JSON Schema 常用关键字 + dependent* + contains/propertyNames + prefixItems；支持预加载外部 schema 的 URI/#fragment `$ref`、`$dynamicRef`/`$dynamicAnchor`（动态作用域与外部动态锚点）、`unevaluatedProperties`/`unevaluatedItems`；不自动联网抓取远程 schema | — |

## 三、工具系统

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| read/write/edit/bash/grep/find/ls | ✅ 已对齐（含截断/取消/hook） | — |
| PowerShell 工具 | 🚫 按用户决定不做（Windows 走 WSL/Git Bash） | 保持不做 |
| codemode JS | ✅ 核心内置 `codemode` 工具（独立 worker 线程/QuickJS 运行时、硬超时、内存上限、工具/模型/搜索/store API、settings 与提示词段）；扩展 shim 复用同一 worker | — |
| MCP 默认 exposure | ✅ 已改为 codemode，支持 direct/deferred/hidden/toolExposure 覆盖并自动激活 codemode | — |

## 四、扩展运行时（QuickJS / Node）

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| 扩展加载（pi.extensions / 目录 / 显式路径 / 排除） | ✅ 已对齐；真实 npm 包（pi-squeeze/billion-context-pi/pi-caveman）隔离加载与命令注册通过 | 持续用真实包回归 |
| SDK parity | pi-agent-core 值导出基本 parity；pi-coding-agent 扩展必需面已覆盖；阶段2补齐 pi-messages `debug`/`onPayload`、工具 `details`/`structuredContent` 对齐与扩展 `afterToolCall` 透传；`DefaultPackageManager` 支持 settings/安装路径/资源发现/install/update/onMissing/update 检查；`agent_settled` 已转发；真实 npm packages 隔离加载正常；缺失 SDK helpers、`appendUsage`、`createMcpExtension` 资源工具与管理器、codemode 执行、`pi-durable` 文件/SQLite 持久化（Harness/transcript/signal、`storage/sqlite`、`storage/memory`、`storage/jsonl`、`node:sqlite` shim）、packages API 已补齐；工具元数据透传与 `tools.execute` 完整校验/hooks 已补齐；`pi-durable` `env`/`env/node`、`images/fit`、`storage/sqlite/cloudflare`、`testing` 与 `AgentSession` reload/extension bindings、`pi-schema`/`pi-telemetry`/`pi-mcp` 扩展导出、`CombinedAutocompleteProvider` 已补齐；阶段1又补 pi-codemode 全导出、`MemoryStorage`/`UsageDoc`/`addUsage`/`recordUsage`/`createSession`、pi-ai `EventStream`/`InMemory*Store`/`ModelsError`/`providers/*`/`compat`/utils、pi-images wasm 与 `InteractiveMode`/`physicalDependency` 等值导出；阶段2补齐 `NodeExecutionEnv.watch` 轮询实现 | 仅剩 type-only 导出（ts-strip 剥离）、`X8` 完整 IPC/worker 语义与上游完整 conformance 套件按需补齐；其余按需 |
| 事件/UI/命令/tool/wrapper | ✅ 已对齐（message_end/turn_end/user_bash custom operations/provider_stream_event 等） | 继续按真实包回归 |
| 第三类 Node 内建（http2/cluster/wasi/WebAssembly/完整 worker IPC/vm 隔离） | 阶段2/3B补齐 `tls.connect` + ALPN、`crypto.scrypt`/密钥生成/ECDH/DH/`diffieHellman(serialized)`、非 IPC `fork`、worker `MessagePort` 转移/`MessageChannel`、`moveMessagePortToContext` 基础兼容；其余交系统 Node 兜底 | 保持兜底；`node:sqlite` 已提供 DatabaseSync/StatementSync shim；Windows Node 后端仍不做 |
| ts-strip | 自研，支持主流 TS；不支持 enum/runtime namespace/decorator/JSX | 按需补 enum 等高频语法 |

## 五、MCP

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| stdio / Streamable HTTP / OAuth（DCR/预注册/CIMD/refresh/step-up） | ✅ 已对齐（P0-7 补齐 CIMD/step-up/外部登录重连/removeServer 清理/结构化 list） | — |
| resources/prompts/sampling/elicitation | ✅ 已对齐 | — |
| MCPApps UI 渲染 | 🚫 不做（明确） | 保持不做 |
| 真实 OAuth/MCP 服务 | 本地 `mock-remote-mcp` 完整 OAuth 验收 8/8（DCR/PKCE/refresh/403 step-up/revoke/重连），并修复 403 challenge 优先级 bug | 外部真实账号/服务实机 |

## 六、TUI

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| 行式对话/面板/编辑器/选择器/图片/斜杠命令 | ✅ 已对齐（含 /share /bug /trust、Ctrl+R、半块图片） | — |
| Markdown 渲染与选择器搜索 | ✅ 已接入内嵌 md4c 0.5.3（标题/段落/强调/链接/代码/引用/列表/任务列表/表格/围栏等）；`/settings`、扩展 select、`/tree` 支持 `/` 搜索过滤；`/tree` 支持左右键折叠/展开；`/share`、`/bug` 支持引号/转义路径 tokenizer；`sessionDir` 使用 RPC 解析的有效目录 | — |
| Keybindings 运行时 | ✅ 平台默认 + legacy 迁移 + 冲突诊断 + `/settings` 与 `/reload` 热更新（阶段3） | — |
| 主题运行时子系统 | 🚫 明确不做；插件/扩展修改主题直接抛错崩溃（用户 m08786） | 保持不做 |
| 真 overlay/坐标焦点/完整主题组件库/富编辑器 | 🚫 明确不做 | 保持不做 |
| 粘贴图片 / 终端实机（Kitty/iTerm2/macOS/Windows） | 未实机 | 真实验收 |

## 七、生态 CLI / Packages / 工程化

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| CLI 子命令 | ✅ auth/mcp/sessions/stats/doctor/completion/extensions/import/usage/run limits/export | 对齐线上订阅额度、Radius 上传 |
| Packages | ✅ 复用原版 pi-agent 扩展 package 包：settings `packages`（user/project）解析、npm/git/本地目录 source、`packages install/remove|uninstall/update/list` CLI、config 资源注入、`DefaultPackageManager` 最小语义；旧 `pi-package.json` CLI 保留兼容；真实 npm registry（pi-squeeze/billion-context-pi/pi-caveman 安装、pi-caveman 1.0.11→1.0.12 更新、remove）与 GitHub git 远端（clone/update/load/remove）已隔离验收 | 保持本地自动化回归覆盖；远端安装为手动验收 |
| 预编译发布/安装器/远程自更新 | ✅ 阶段1 已完成（2026-12-31）：CPack 生成 Linux deb/rpm/通用 tar.gz 与 Windows 便携 ZIP；Linux 包由 Debian 12 容器构建/解压校验，Windows ZIP 已在 Windows CI 实际校验通过并随 Release 发布；不做远程自更新，macOS 安装包不在当前范围 | 正式 tag Release 发布待发版 |
| 跨平台 CI | ✅ GitHub Actions 双端已通过（Linux 全量 + Debian 12 打包、Windows MSVC portable）；阶段1 新增 Windows 便携 ZIP 与 Linux tar 产物校验；macOS CI 已按需求移除 | Windows 实机人工验收与发行版兼容 |
| 公共 C++ SDK / ABI | ✅ [sdk.md](sdk.md) 已完成五层公开头、依赖方向、线程模型、嵌套调用与 ABI 约定 | 随 API 变更维护 |

## 八、补足优先级（建议顺序）

1. **已有测试基线**：Linux 构建无告警、`ctest` **23 项**（2027-01-01：新增 catalog/config/evals 单测、mock-remote-mcp 协议+集成、audit_pi_ext_exports、smoke_pi_examples 与 models_refresh 接入 CTest；6 组 RPC conformance fixtures 覆盖错误路径/扩展 UI 取消全量与异步队列取消恢复、HTTP(S) ExternalSchemaResolver 与 provider 重试边界测试、上游 baseline parity）、`rpc_test.py` 全绿（PTY 环境）；`compare_rpc.py --baseline` 已离线 0 diff（`E1` 完成）。
2. **真实验收（按可用账号）**：DeepSeek key 已通过 `real_provider_e2e.py`；其他 provider 暂按用户
   条件只复刻逻辑不实测，待有 key/账号后补真实 OAuth/MCP/`update models`。
3. **扩展 SDK 与工具边界**：核心扩展项已补齐（packages API、MCP 资源/管理器与默认 codemode exposure、核心内置 codemode 工具、pi-durable 文件/SQLite/memory/jsonl 持久化与完整 Storage/IndexedDB/store 适配、任务调度 phases/signal/waiting/abort/重试、`node:sqlite` shim、工具元数据/`tools.execute` 管线、复杂 package 依赖解析增强）；已补齐 packages 临时刷新/离线/autoload delta/pinned 更新与 `runToolCall`/pi-durable 调度器边缘；仍余 marketplace 与真实 npm/git 远端实机验收，Node 后端嵌套扩展工具已通过异步宿主桥支持。
4. **跨平台/分发**：阶段1 已完成 Linux deb/rpm/tar 与 Windows 便携 ZIP、Release 产物汇总和
   E3 终端协议自动矩阵（9 组）；真实终端/Windows 实机验收与首次 tag Release 待环境确认，macOS 安装包不在当前范围。

## 九、明确不做（不变）

> 已移出明确不做：RPC 模式 SDK 兼容（`rpc-entry`/`RpcClient`）与全量 RPC conformance fixtures、
> 扩展 UI 协议细节补齐（2026-12-31）。

主题运行时子系统（插件/扩展修改主题直接抛错崩溃，用户 m08786）、ACP、PowerShell、MCPApps UI、pi-rust native 扩展协议、
TUI 真 overlay/坐标焦点/完整主题组件库/富编辑器、
自研 pi-package 资源包格式与自研远程市场（改为复用原版）；
`@earendil-works/chord` 跨进程对象运行时（仅占位抛 `ERR_PI_UNSUPPORTED`）、`pi-durable` 原生持久化引擎与
`pi-telemetry` 原生 metrics 引擎（维持虚拟导出/存储 shim）（2027-01-01 定案）；全量迁移 Node + 每插件 `vm` +
预编译内置 JS 扩展 + 删除 QuickJS 的整体改造（2027-01-02 定案）。
