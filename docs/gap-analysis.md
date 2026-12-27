# pi-cpp vs 原版 pi-agent 差距审计与补足计划

> 基线：pi-cpp 为 C++17 重实现，行为基准 `tmp/pi-1.11.0`（pi-agent）。当前构建无告警、
> `ctest` 14/14（含 keybindings、rpc_conformance）、`rpc_test.py` 全绿、`compare_rpc.py` 6 records 0 diff、QuickJS 扩展
> examples 70/70 event_errors=0、静态导出审计 0 missing。
>
> 结论概览：核心自动化/协议矩阵/TUI/扩展运行时/MCP/packages 主体已接近 parity；本轮已完成
> P1 行为边缘（OpenAI thinkingFormat 全量、Google/Interactions/Azure/Cloudflare compat 与错误
> 分类、摘要禁用 prompt cache、branchSummary 语义澄清）、原版 packages 复用，以及真实 npm
> registry/GitHub git packages 安装/加载/更新/移除验收（同时补齐扩展 `agent_settled` 事件）。
> 剩余差距集中在 **其他 provider 真实账号验收（用户仅有 DeepSeek key，已实机通过；其余按用户
> 要求仅逻辑复刻不实测）、扩展 SDK 边缘（真实 npm/git 远端临时刷新、marketplace；`runToolCall` 与调度器边缘已补齐）、跨平台实机；
> deb/rpm 打包已接入 Debian 12 CI。**

## 一、AI Provider / 协议 / 认证

| 域 | pi-cpp 现状 | 与原版差距 | 补足计划 |
| --- | --- | --- | --- |
| 协议适配器 | Completions/Responses/Codex(SSE+WS)、Anthropic、Google GenAI/Vertex/Interactions、Bedrock ConverseStream、Azure、Mistral、Cloudflare、llama.cpp、图像 3 API、分类器 5 API；OpenAI thinkingFormat 全量、OpenAI Completions compat 全量字段（tool/thinking/system-message 重放、zaiToolStream、vllmPriority、finish_reason 容错）、Google/Interactions/Azure/Cloudflare compat 与错误分类边界已补 | 协议面基本齐全；除 DeepSeek 外真实 provider 未实机（逻辑已复刻） | 有真实 key 后按 `real_provider_e2e.py` 验证 wire |
| 模型目录 | 内嵌 44 provider / 1964 模型 + overrides + models-store ETag/304 刷新 + Copilot/OpenRouter 账户个性化 | 与原版目录生成器基本对齐；live pi.dev 刷新与真实账户未实机 | 真实网络 `update models` 与账户列表实机验收 |
| Prompt caching / strict | OpenAI 全矩阵、Anthropic cache/strict、Bedrock cachePoint/strict、Cloudflare 矩阵、Google VALIDATED 已补；摘要调用强制 `cacheRetention=none` | 基本对齐；仅 DeepSeek 实机验证 | 其他 provider 有 key 时验证 wire |
| 认证/OAuth | 10 个登录 flow + API key/env/!command + Bedrock 完整凭据链 + Vertex ADC + Azure Entra | flow 数量对齐；DeepSeek API key 已实机通过，其他账号/OAuth 未实机；Radius 动态 gateway 仅 env 入口 | 其余 provider 有账号后实机验收；Radius product/gatewayConfig 动态化 |
| 重试/错误分类 | provider 级重试 + Retry-After + Google 429 final + socket/overflow 边界 + strict-tool 降级诊断；Azure/Google/Cloudflare 错误边界已补 | 基本对齐 | 真实 provider 验证错误分类 |

**计划**：DeepSeek 已实机验收通过；其他 provider 无测试 key，仅复刻逻辑并保留
`scripts/real_provider_e2e.py`，有账号后再实机验证。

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
| SDK parity | pi-agent-core 值导出基本 parity；pi-coding-agent 扩展必需面已覆盖；`DefaultPackageManager` 支持 settings/安装路径/资源发现/install/update/onMissing/update 检查；`agent_settled` 已转发；真实 npm packages 隔离加载正常；缺失 SDK helpers、`appendUsage`、`createMcpExtension` 资源工具与管理器、codemode 执行、`pi-durable` 文件/SQLite 持久化（Harness/transcript/signal、`storage/sqlite`、`storage/memory`、`storage/jsonl`、`node:sqlite` shim）、packages API 已补齐；工具元数据透传与 `tools.execute` 完整校验/hooks 已补齐；`pi-durable` `env`/`env/node`、`images/fit`、`storage/sqlite/cloudflare`、`testing` 与 `AgentSession` reload/extension bindings、`pi-schema`/`pi-telemetry`/`pi-mcp` 扩展导出、`CombinedAutocompleteProvider` 已补齐；阶段1又补 pi-codemode 全导出、`MemoryStorage`/`UsageDoc`/`addUsage`/`recordUsage`/`createSession`、pi-ai `EventStream`/`InMemory*Store`/`ModelsError`/`providers/*`/`compat`/utils、pi-images wasm 与 `InteractiveMode`/`physicalDependency` 等值导出 | 仅剩 type-only 导出（ts-strip 剥离）、`NodeExecutionEnv.watch` 等平台适配细节与上游完整 conformance 套件按需补齐；其余按需 |
| 事件/UI/命令/tool/wrapper | ✅ 已对齐（message_end/turn_end/user_bash custom operations/provider_stream_event 等） | 继续按真实包回归 |
| 第三类 Node 内建（http2/cluster/wasi/WebAssembly/tls.connect/完整 worker/vm 隔离） | 交系统 Node 兜底 | 保持兜底；`node:sqlite` 已提供 DatabaseSync/StatementSync shim；Windows Node 后端仍不做 |
| ts-strip | 自研，支持主流 TS；不支持 enum/runtime namespace/decorator/JSX | 按需补 enum 等高频语法 |

## 五、MCP

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| stdio / Streamable HTTP / OAuth（DCR/预注册/CIMD/refresh/step-up） | ✅ 已对齐（P0-7 补齐 CIMD/step-up/外部登录重连/removeServer 清理/结构化 list） | — |
| resources/prompts/sampling/elicitation | ✅ 已对齐 | — |
| MCPApps UI 渲染 | 🚫 不做（明确） | 保持不做 |
| 真实 OAuth/MCP 服务 | 仅 mock 验收 | 真实服务实机 |

## 六、TUI

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| 行式对话/面板/编辑器/选择器/图片/斜杠命令 | ✅ 已对齐（含 /share /bug /trust、Ctrl+R、半块图片） | — |
| Markdown 表格/链接/斜体、选择器搜索 | 🚫 按用户决定不做 | 保持不做 |
| Keybindings 运行时 | ✅ 平台默认 + legacy 迁移 + 冲突诊断 + `/settings` 与 `/reload` 热更新（阶段3） | — |
| 主题运行时子系统 | 🚫 明确不做；插件/扩展修改主题直接抛错崩溃（用户 m08786） | 保持不做 |
| 真 overlay/坐标焦点/完整主题组件库/富编辑器 | 🚫 明确不做 | 保持不做 |
| 粘贴图片 / 终端实机（Kitty/iTerm2/macOS/Windows） | 未实机 | 真实验收 |

## 七、生态 CLI / Packages / 工程化

| 域 | 差距 | 补足计划 |
| --- | --- | --- |
| CLI 子命令 | ✅ auth/mcp/sessions/stats/doctor/completion/extensions/import/usage/run limits/export | 对齐线上订阅额度、Radius 上传 |
| Packages | ✅ 复用原版 pi-agent 扩展 package 包：settings `packages`（user/project）解析、npm/git/本地目录 source、`packages install/remove|uninstall/update/list` CLI、config 资源注入、`DefaultPackageManager` 最小语义；旧 `pi-package.json` CLI 保留兼容；真实 npm registry（pi-squeeze/billion-context-pi/pi-caveman 安装、pi-caveman 1.0.11→1.0.12 更新、remove）与 GitHub git 远端（clone/update/load/remove）已隔离验收 | 保持本地自动化回归覆盖；远端安装为手动验收 |
| 预编译发布/安装器/远程自更新 | 🚫 暂不做预编译发布/通用安装器/公共 SDK 发布物（用户 m01357：只做 CMake 构建，后续仅需 deb/rpm 分发） | 等上传 GitHub 仓库后，用 CI Debian 12 容器构建、打包 deb/rpm、测试并提交 Release |
| 跨平台 CI | ✅ GitHub Actions 双端已通过（Linux 全量 + Debian 12 打包、Windows MSVC portable）；macOS CI 已按需求移除 | Windows 实机人工验收与发行版兼容 |
| 公共 C++ SDK / ABI | 可嵌入 API 已有；公共文档暂不作为当前目标（用户明确发布只做 CMake/deb/rpm） | 暂缓，按后续需求 |

## 八、补足优先级（建议顺序）

1. **已有测试基线**：Linux 构建无告警、`ctest` 14/14（含 keybindings、6 组 RPC conformance fixtures 覆盖错误路径/扩展 UI 取消全量与异步队列取消恢复、HTTP(S) ExternalSchemaResolver 与 provider 重试边界测试）、`rpc_test.py` 全绿；`compare_rpc.py` 需
   修采样窗口（真实 HOME 下 0.2s grace 未收齐 agent events）。
2. **真实验收（按可用账号）**：DeepSeek key 已通过 `real_provider_e2e.py`；其他 provider 暂按用户
   条件只复刻逻辑不实测，待有 key/账号后补真实 OAuth/MCP/`update models`。
3. **扩展 SDK 与工具边界**：核心扩展项已补齐（packages API、MCP 资源/管理器与默认 codemode exposure、核心内置 codemode 工具、pi-durable 文件/SQLite/memory/jsonl 持久化与完整 Storage/IndexedDB/store 适配、任务调度 phases/signal/waiting/abort/重试、`node:sqlite` shim、工具元数据/`tools.execute` 管线、复杂 package 依赖解析增强）；已补齐 packages 临时刷新/离线/autoload delta/pinned 更新与 `runToolCall`/pi-durable 调度器边缘；仍余 marketplace 与真实 npm/git 远端实机验收，Node 后端嵌套扩展工具已通过异步宿主桥支持。
4. **跨平台/分发**：GitHub Actions Linux/Windows/Debian 12 已通过（macOS CI 已移除），
   Windows 实机与 tag Release 流程待最终确认；Windows/macOS 安装包不在当前范围。

## 九、明确不做（不变）

> 已移出明确不做：RPC 模式 SDK 兼容（`rpc-entry`/`RpcClient`）与全量 RPC conformance fixtures、
> 扩展 UI 协议细节补齐（2026-12-31）。

主题运行时子系统（插件/扩展修改主题直接抛错崩溃，用户 m08786）、ACP、PowerShell、MCPApps UI、pi-rust native 扩展协议、
TUI 真 overlay/坐标焦点/完整主题组件库/富编辑器、TUI Markdown 表格/链接/斜体与选择器搜索、
自研 pi-package 资源包格式与自研远程市场（改为复用原版）。
