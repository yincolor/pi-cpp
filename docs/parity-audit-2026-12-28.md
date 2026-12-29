# pi-cpp 现状与差距分析（2026-12-28）

> **状态提示（2026-12-29）**：本文是历史审计记录。**实施状态与剩余清单以
> [`parity-status-2026-12-29.md`](parity-status-2026-12-29.md) 为准**（其 §1 给出本文旧编号
> A1–G4 / ①–⑫ 到新编号 `S/C/T/X/A/P/E` 的映射）。本文 §4/§6 中的「缺什么/怎么做」保留为
> 当时的分析依据；已完成与已撤回项的状态请查阅新文档，不要以本文为准。

> 对照基准：`tmp/pi-1.11.0`（上游 TypeScript 版 pi 源码，本地已有，无需联网获取；下称「上游」）。
> 本文是**独立复核**：不采信 `GAPS.md` / `ToDo.md` 的自我陈述，而是用代码符号、事件名、
> 设置键、导出表与实测命令重新比对。文中每条差距都带可复现证据（文件/行、grep 结果、实测输出）。
> 与 `GAPS.md`（滚动更新的能力矩阵）互补：`GAPS.md` 记录结论，本文记录**结论的依据**与新的偏差。

## 0. 审计方法与实测基线

| 维度 | 方法 | 结果 |
| --- | --- | --- |
| 规模对照 | 统计两侧源码行数 | pi-cpp 161 文件 / 102,796 行 C++；上游 `agent`2.5k、`ai`31.8k、`coding-agent`82k、`mcp`5.9k TS |
| 构建 | `cmake --build build -j4` | 成功，无新增告警 |
| 测试 | `ctest -E "rpc"` | 12/12 通过 |
| 测试 | `ctest -R "rpc"` | **失败**（Node 后端 `registerHooks`，见 §2.1） |
| 扩展导出 | `scripts/audit_pi_ext_exports.py` 扫上游 10 个包 799 文件 | 0 missing（导入面 parity 很好） |
| 模型目录 | 解析 `builtin_catalog_data.inc` | 44 provider / 1964 模型，与上游 44 个 `*.models.ts` 一致 |
| 协议覆盖 | 目录中 `api` 字段 × `type` 矩阵 | 唯一缺失的 **chat** 协议是 `pi-messages`（41 个 radius 模型） |
| 会话条目 | 上游 `session-manager.ts` 的 `type:` 字面量 vs 本项目 | 13 种条目全部对齐 |
| RPC | 上游 `rpc-mode.ts` 33 个 `case` vs `rpc.cpp` 的 `type ==` 分派 | 33 全覆盖，另有约 30 个扩展命令（UI/渲染/MCP/信任/分享等） |
| 设置键 | 上游 `settings-schema.ts` 61 个顶层键 vs 本项目全源码字符串 | 27 个键在本项目源码中不存在 |
| CLI | 上游 `cli/args.ts` 帮助文本 vs `config.cpp` 解析 | 6 个参数缺失或无效 |

## 1. 结论速览

| 模块 | 状态 | 一句话结论 |
| --- | --- | --- |
| `pi-cpp-ai`（协议/认证/目录） | 基本 parity，单点缺口 | 11 个 chat 协议里 10 个已实现；缺 `pi-messages`（Radius 专属，41 个模型），认证/重试/cache/strict 矩阵齐全 |
| `pi-cpp-agent`（C++ 库） | 可用但接口更薄 | 双队列/并行工具/abort/hook 在；`convertToLlm`/`transformContext`/`prepareRequest`/`finishTurn`/retry 只在 runtime 与 JS shim 层 |
| `pi-cpp-session` | parity | v3 树、13 种条目、压缩、fork/clone、prompt history 均在 |
| `pi-cpp-tools` | 主路径 parity | 7 工具 + codemode + tool_search；powershell 明确不做 |
| `pi-cpp-runtime`（CLI/RPC/TUI/MCP/packages） | 主体 parity | 33 RPC 命令 + TUI 行式交互 + MCP 全链路；差 6 个 CLI 参数、27 个设置键、`config` 子命令 |
| QuickJS/Node 扩展宿主 | 导入面 parity，语义有洞 | 导出审计 0 missing；Node 后端在 Node < 22.15 直接崩，事件名有 3 处不兼容，部分子模块是抛错/空实现 |
| 工程化/验收 | 部分 | CI 双端有；原版 `pi` 未安装导致 `compare_rpc.py` 无法复现，真实账号验收仍缺 |

## 2. 实测发现的问题（先于矩阵，因为影响可信度）

### 2.1 `ctest -R rpc` 实测失败：Node 扩展后端在 Node 20 上直接崩溃

- 复现：`ctest --test-dir build -R "^rpc$"` → `tests/test_pi_ext_m2c` 在 `--extension-runtime node`
  阶段拿不到响应，`rpc_test.py` 报 `'NoneType' object has no attribute 'get'`。
- 根因：Node worker 无条件解构 `require("node:module").registerHooks` 并调用，
  见 [node_backend.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/node_backend.cpp#L103-L160)。
  `registerHooks` 是 Node **22.15+** 才有的同步钩子；本机 Node 为 `v20.19.2`，值为 `undefined`。
- 手工复现输出：

```
pi-cpp: extension: TypeError: registerHooks is not a function
    at Object.<anonymous> (…/node-extensions/worker.cjs:65:1)
pi-cpp: extension: Cannot run extensions on Node: TypeError: registerHooks is not a function
```

- 次生问题：测试只判断 `shutil.which("node")`，不判断版本，
  见 [rpc_test.py](file:///home/sinan/.code/pi-cpp/tests/rpc_test.py#L13178-L13187)，
  于是「Node 存在但太旧」被当成实现缺陷。
- 影响：`--extension-runtime node` 与 `auto`（声明 `pi.runtime="node"` 的扩展）在 Node 20 环境全不可用；
  `docs/gap-analysis.md`、`docs/ci.md` 声称的「ctest 14/14」在当前环境不成立。

### 2.2 `--extension/-e` 参数完全未实现（与文档冲突）

- 实测：`pi-cpp --mode rpc --extension /path` → `pi-cpp: extension flags: Unknown option(s): --extension`。
- 代码：`config.cpp` 的 CLI 分支只有 `--extension-runtime` / `--no-extensions`，
  见 [config.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/config.cpp#L519-L523)；
  未知参数落入「扩展自定义 flag」通道（[config.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/config.cpp#L607-L628)），
  最终被判为未知参数报错。
- 冲突文档：[docs/extensions.md](file:///home/sinan/.code/pi-cpp/docs/extensions.md#L16)、
  [docs/pi-extensions.md](file:///home/sinan/.code/pi-cpp/docs/pi-extensions.md#L23) 均写「显式路径：`--extension`」。
- 影响：上游脚本/文档里的 `pi -e ./ext.ts` 迁移过来直接失败；`-e builtin:<name>` 这种内置扩展开关也无法用。

### 2.3 `compare_rpc.py` 在当前环境不可复现

- `which pi` → 未安装；`tmp/pi-1.11.0` 无 `node_modules`。
- 因此 `GAPS.md`「6 records 0 diff」只能作为历史结论，无法在当前环境重跑。
  这是 `Goal.md` §4.3 的验收项，属于**验收可复现性**缺口，而非功能缺口。

## 3. 已实现部分（复核通过）

1. **协议与认证**：`anthropic-messages`、`openai-completions`、`openai-responses`、
   `openai-codex-responses`（SSE+WS）、`azure-openai-responses`、`google-generative-ai`、
   `google-vertex`、`google-interactions`、`bedrock-converse-stream`、`mistral-conversations`
   均有独立适配器（[adapter.cpp](file:///home/sinan/.code/pi-cpp/src/ai/src/adapter.cpp#L168-L200)）；
   分类器覆盖 `typesafe-system-one`/`pi-decision`/`openai-decisions`/`cloudflare-workers-ai-system-one`；
   图像覆盖 `pi-image`/`openrouter-images`/`openrouter-chat-images`（`classifier.cpp`、`image_generation.cpp`）。
   44 provider / 1964 模型目录、OAuth 10 flow、Bedrock/Azure/Vertex 凭据链、Retry-After/x-should-retry、
   strict-tool 降级诊断均在。
2. **Agent/会话**：双队列 steering/follow-up（`all`/`one-at-a-time`）、并行/顺序工具、
   before/afterToolCall、abort、message_end/turn_end boundary、auto-retry 与 overflow 恢复在
   runtime 层实现（`rpc.cpp` 的 `auto_retry_start`、`runAutoCompaction`）；session v3 树/13 种条目/
   fork/clone/import/export、prompt history 持久化对齐。
3. **工具**：read/write/edit/bash/grep/find/ls + `codemode`（独立 worker）+ `tool_search`
   （BM25 defer/activate，加载态持久化）；`grep/find` 优先调用 vendored `mtgrep`/`fnd`，
   缺失时回退内置实现（[search.cpp](file:///home/sinan/.code/pi-cpp/src/tools/src/search.cpp#L325-L342)）。
4. **扩展宿主导入面**：`audit_pi_ext_exports.py` 对上游 10 个包 799 个文件 **0 missing**；
   上游 SDK 的 `Agent`（含 `prepareRequest`/`finishTurn`/`prepareNextTurnWithContext`/
   `onProviderStreamEvent`）在 shim 中实现（[pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L4506-L4542)）。
5. **MCP**：stdio/Streamable HTTP、OAuth（DCR/CIMD/step-up）、resources/templates、prompts、
   sampling、elicitation、`tools/list_changed` 刷新、lazy + 缓存、自动重连。
6. **CLI/RPC**：33 个上游 RPC 命令全覆盖 + 约 30 个扩展命令；`sessions`/`stats`/`doctor`/`completion`/
   `packages`/`extensions`/`import`/`share`/`bug`/`usage`/`update` 子命令；deb/rpm 打包与双端 CI 脚本。

## 4. 差距清单（按模块，含证据）

标记：**P0** 影响可用性/验收，**P1** 影响兼容深度，**P2** 长尾/明确延后。
说明：`themes`、ACP、PowerShell、MCPApps UI、真 overlay/坐标焦点、Markdown 表格/链接/斜体、
session-export 组件库等已在 `Goal.md` §3 列为「明确不做」，本文不重复计入差距。

### 4.1 构建/测试基线

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| T1 | Node 后端无版本守卫，Node < 22.15 直接 TypeError | §2.1 | `node`/`auto` 运行时不可用，ctest 红 | 启动时探测 `module.registerHooks`；不可用时给出「需 Node ≥ 22.15」诊断并回退/停止；测试改为版本探测后再跑 node 分支 | P0 |
| T2 | 测试基线与文档不一致（声称 14/14） | §2.1、`docs/gap-analysis.md#L4` | 验收结论失真 | 修 T1 后重跑，并把「Node 版本前置条件」写进 `docs/ci.md` | P0 |
| T3 | `compare_rpc.py` 依赖本机 `pi`，当前无法运行 | §2.3 | Goal §4.3 不可复现 | 提供 `scripts/install_pi_baseline.sh`（npm 安装固定 1.11.0）或提交基线录制 fixtures | P0 |

### 4.2 AI 协议与目录

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| A1 | 缺 `pi-messages` chat 协议（radius 41 个模型，及 `models.json` 自定义 `"api":"pi-messages"` 的 provider） | `createProtocolAdapter` 无该分支 → 运行时 `Unsupported api type: pi-messages`（[adapter.cpp](file:///home/sinan/.code/pi-cpp/src/ai/src/adapter.cpp#L196-L199)）；目录中该 api 全部为 chat 类型 | Radius 订阅链路与所有自建 pi-messages 网关不可用 | 新建 `pi_messages.cpp`：POST `<baseUrl>/messages`、SSE 事件（start/text_*/thinking_*/toolcall_*/done/error）→ 现有 `StreamEvent`；支持 `toolChoice`/`debug`/rewrite-impact 诊断；加 mock SSE 测试 | P1 |
| A2 | 扩展侧 `providers/all` 的 `builtinModels` 是空对象（上游是函数），且缺 9 个值导出：`getBuiltinProviders`/`getBuiltinModels`/`getBuiltinImageModels`/`getBuiltinClassifierModels`/`getAllBuiltinModels`/`getBuiltinImageModel`/`getBuiltinClassifierModel`/`getBuiltinModelDataGeneratedAt`/`builtinProviders()` | `kPiAiProvidersAll` 只有 `builtinModels = {}`（[pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L3995-L4000)）；上游 `providers/all.ts` 导出这 9 个 | 扩展枚举内置目录得到空数组，`getBuiltinModels("openai")` 直接 TypeError | 用 `builtin_catalog_data.inc` 在宿主生成一份 JS 目录表，shim 从 `piHost.call` 取 | P1 |
| A3 | 44 个 provider 工厂模块只注册了 `anthropic`/`openai`/`openrouter` 三个（另有 `radius-config`/`faux` 辅助模块） | 模块注册表（[pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L21300-L21306)） | 扩展 `import { groqProvider } from "@earendil-works/pi-ai/providers/groq"` 直接模块不存在 | 与 A2 同一生成器批量产出 `providers/<id>`（工厂 + `*_MODELS` 常量） | P1 |
| A4 | `providers/bedrock`、`api/typesafe-system-one.lazy`、`api/llama-cpp-classify.lazy` 是抛错空壳，尽管 C++ 已实现对应能力 | [pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L20158-L20168) | 扩展直接调用这些 API 时崩溃，与其「已支持」文档矛盾 | 改为走宿主 `sdk.stream*`（与其它协议别名同样处理），或明确文档标注不支持 | P1 |
| A5 | `@earendil-works/pi-images`（wasm）与 `pi-durable/images*` 是抛错/恒等实现 | [pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L20243-L20244)、[同文件](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L20529-L20541)（`fitImage` 原样返回） | 依赖该包做缩放/裁剪的扩展静默失效（不报错，只是没缩） | 增加宿主桥 `images.fit`/`resize`，复用 `src/ai/src/image.cpp` 的 C++ 实现 | P1 |
| A6 | `Models`（`createModels()`）的 `stream/streamSimple/complete` 抛「Model runtime is not attached」 | `kPiAiModels`（[pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L19949-L19960)） | 扩展自建模型注册表后无法真正发起请求 | 把 `stream*` 转发到宿主 `sdk.streamSimple` | P1 |

### 4.3 Agent 核心 / 会话 / 上下文

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| B1 | 扩展事件名与 payload 都不兼容：上游 `model_select`（`{model, previousModel, source}`，model 是对象）/`thinking_level_select`（`{level, previousLevel}`）；本项目发 `model_changed`（`{provider, model, previousProvider, previousModel}`，且只在 id 变化时发）/`thinking_level_changed`；`project_trust` 完全未发 | 上游 `agent-session.ts#L2751/L2909`；本项目 [rpc.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/rpc.cpp#L6356-L6390) | `pi.on("model_select", …)` 的真实扩展永远不触发（模型切换相关扩展行为静默丢失） | 在 set_model/cycle_model/thinking 变更处按上游 payload 追加发射 `model_select`/`thinking_level_select`；`model`/`previousModel` 传模型对象；保留旧名做别名 | P0 |
| B2 | 嵌套工具调用无 `parentToolCallId` 与用量归属 | 全仓库 grep `parentToolCallId` = 0；上游 `nested-tool-calls.ts` | codemode/`ctx.executeTool()` 产生的调用在事件与 session 中无法区分父子 | `ToolResultMessage`/`tool_execution_*` 事件加 `parentToolCallId`，并统计子调用 usage | P1 |
| B3 | C++ 库 `pi::agent::Agent` 缺 `convertToLlm`/`transformContext`/`prepareRequest`/`finishTurn`/`prepareNextTurn*`/`transport`/`identity`/`maxRetryDelayMs` | [types.hpp](file:///home/sinan/.code/pi-cpp/src/agent/include/pi/agent/types.hpp#L231-L260) vs 上游 `AgentOptions` | 嵌入方（C++ SDK 使用方）拿不到上游同款钩子；目前只有 JS shim 与 runtime 有 | 把 runtime 里的这些钩子下沉到 agent 层（一次性重构，约 400–700 行） | P2 |
| B4 | 缺「虚拟模型」（catalog 中路由型模型条目） | grep `withVirtualModels` = 0，仅 shim 有字符串 | 上游 `settings` / 模型列表里的 virtual model 无法选择 | 在 `ModelRegistry` 层实现 virtual→physical 路由 | P2 |
| B5 | 缺 provider composer / preferred providers / radius billing（credit pool 标签 `(sub)`/`(payg)`） | grep `providerComposer`/`creditPool` = 0；上游 `provider-composer.ts`、`billing.ts`、`radius.ts` | Radius 订阅额度提示、多凭据组合不可用 | 先做 billing 响应头解析与状态栏标签；composer 视需求 | P2 |
| B6 | ~~缺启动期一次性迁移：`oauth.json`/`settings.apiKeys` → `auth.json`~~ **已撤回（不做）**：产品不与原版 pi 配置目录兼容，用户重新输入 key | 上游 `migrations.ts`；本项目不读取这两处旧格式 | — | — | — |
| B7 | prompt cache warming 未实现（`cacheWarming` off/streaming/idle、cache miss 提示、成本提示） | grep `cacheWarm` = 0（仅 shim 有 `evaluateCacheWarming` 函数名） | 长会话重复前缀成本无法自动压降；`showCacheMissNotices` 无效 | `CacheWarmer`：agent 空闲/流式结束用最近一次请求重放预热；设置项 + 成本提示 | P2 |
| B8 | 缺 `usage` 汇总模型（上游 `usage-totals.ts`）：现在只有 `get_session_stats` 内的 cost 字段 | grep `usageTotals` = 0；[rpc.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/rpc.cpp) 内自算 totalCost | 扩展/SDK 侧统计口径不一致 | 抽 `UsageTotals` 累加器供 RPC/TUI/SDK 共用 | P2 |

### 4.4 工具系统

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| C1 | `grep`/`find` 原生后端依赖系统 pcre2/lzma/liburing/jemalloc，非 Linux 走内置实现 | `CMakeLists.txt#L58-L90`；`docs/search-backends.md` | Windows/macOS 搜索语义与上游（ripgrep/fd）有差异 | 保持现状；补一份「后端差异」对照表并覆盖语义测试用例 | P2 |
| C2 | 工具 details/structuredContent 未做机器化对拍 | 无自动化用例比较字段集 | 扩展渲染器可能拿到不同字段 | 加一个「两侧 details 键集」快照测试（可用上游 JSON fixture） | P2 |

### 4.5 扩展运行时（QuickJS / Node / SDK shim）

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| D1 | `--extension/-e` 缺失（含 `builtin:<name>`） | §2.2 | 显式加载扩展的唯一通道只有 settings/包发现 | `CliOptions.extensionPaths` + 解析 `builtin:` 前缀 | P0 |
| D2 | Node 后端破坏性缺陷 | §2.1 | 见 T1 | 见 T1 | P0 |
| D3 | QuickJS Node 内建缺口：`tls.connect`、`crypto.generateKeyPair/createECDH`、`child_process.fork`、`http2`/`dgram`/`repl`/`wasi`/`WebAssembly`、`vm` 隔离 | [pi_ext_virtual_modules.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp#L19100-L19342) | 少数扩展只能靠系统 Node；Node 不可用时功能缺失 | 保持「交 Node 兜底」策略，补启动期诊断（哪个模块导致回退） | P2 |
| D4 | ts-strip 不支持 `enum`/运行时 `namespace`/decorator/JSX | 文档自述；`js_ts_transpile.cpp` 仅 126 行 | 少量扩展解析失败后回退 Node | 补 `enum` 与 `namespace`（最常用），decorator 视需求 | P1 |
| D5 | Node 后端 Windows 不可用 | `docs/pi-extensions.md#L480` | Windows 用户扩展只能用 QuickJS | 与 T1 一起做（worker 启动参数与路径分隔符） | P2 |
| D6 | 静态导出审计只在名称层，语义层无对拍 | 审计脚本仅比对 import 名 | 「导出存在但行为是空壳」（A5/A6）无法被发现 | 审计脚本增加「抛错/空实现标记」扫描，输出 risk 列表 | P1 |

### 4.6 MCP

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| E1 | 真实 OAuth / 真实 MCP server 未实机验收（仅 mock） | `GAPS.md` 自述 + 无真实凭据 | 线上服务兼容性未知 | 用公开 MCP server（如 filesystem/github）做一次 CI 外验收 | P1 |
| E2 | `ui://` 资源识别有了但 MCPApps UI 不渲染 | `mcp.cpp#L1326` | 上游该能力缺失（明确不做） | 保持不做，文档已声明 | — |

### 4.7 TUI

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| F1 | 外部编辑器（Ctrl+G / `externalEditor` 设置）只有键位映射，无实现 | grep `externalEditor` 仅命中 `keybindings.cpp#L193` | 长 prompt 编辑体验缺失 | tui 中输入动作调用 `$VISUAL/$EDITOR` 临时文件往返（约 60 行） | P1 |
| F2 | 粘贴图片（剪贴板/终端图片粘贴）未实现 | grep `imagePaste` = 0 | 上游可粘贴截图给模型 | 识别 bracketed paste 中的图片转义/`PI_TUI_IMAGE_PASTE` 路径 | P2 |
| F3 | `tuiMode`（fullscreen/regular）与 fullscreen* 系列设置无效 | 27 键清单（§4.8） | 上游全屏 TUI 相关配置无意义 | 保持不做（行式 TUI），但在读取时输出一次性诊断而非静默 | P2 |
| F4 | 终端实机验收缺（Kitty/iTerm2/macOS/Windows） | `docs/tui.md` 自述 | 图片协议/键位真实行为未验证 | 真机 checklist + 截图 | P2 |

### 4.8 CLI 与设置

**缺失 CLI 参数**（对照 `cli/args.ts` 帮助文本）：

| 参数 | 现状 | 语义 | 优先级 |
| --- | --- | --- | --- |
| `--extension/-e <path>` | 未实现，报 Unknown option | 显式加载扩展 / `builtin:<name>` | P0 |
| `--offline` | 仅支持 `PI_OFFLINE` 环境变量 | 关闭启动期网络操作 | P1 |
| `--verbose` | 未实现 | 覆盖 `quietStartup` | P1 |
| `--use-theme <name>` / `--theme <path>` | 未实现（`--no-themes` 接受但空转） | 主题（明确不做运行时主题） | P2 |
| `--tui-mode <fullscreen\|regular>` | 未实现 | 行式 TUI 无 fullscreen | P2 |

**未识别的 27 个设置键**（本项目全源码 grep 不到）：
`lastChangelogVersion`、`radiusIntroShown`、`extensionChangelogVersions`、`sessionShareDestination`、
`theme`、`hideThinkingBlock`、`quietStartup`、`collapseChangelog`、`enableAnalytics`、`trackingId`、
`enableSkillCommands`、`doubleEscapeAction`、`treeFilterMode`、`editorPaddingX`、`outputPad`、
`autocompleteMaxVisible`、`showHardwareCursor`、`warnings`、`notices`、`cacheWarming`、`tuiMode`、
`fullscreenExitOutput`、`fullscreenScrollbar`、`fullscreenCopyOnSelect`、`fullscreenWheelScrollLines`、
`queueMode`、`showCacheMissNotices`。

按影响分三档：

- **有行为含义、建议实现**：`hideThinkingBlock`、`quietStartup`、`treeFilterMode`、
  `doubleEscapeAction`、`queueMode`、`notices`（`cacheWarming`/`compactionCosts`）、`enableSkillCommands`。
- **产品/账号相关、可延后**：`sessionShareDestination`、`enableAnalytics`/`trackingId`、`cacheWarming`（依赖 B7）。
- **随主题/全屏自然消失**：`theme`、`tuiMode`、`fullscreen*`、`editorPaddingX`、`outputPad`、
  `autocompleteMaxVisible`、`showHardwareCursor`、`warnings`（若保留默认值可只做解析不报错）。

**其他 CLI 缺口**：`pi config`（上游资源开关 TUI）无对应子命令；顶层 `pi install/remove <source>`
别名缺失（需写成 `pi-cpp packages install`）；`pi update` 仅做 models/packages，无自更新。

### 4.9 工程化 / 发布 / 验收

| 编号 | 差距 | 证据 | 影响 | 补足思路 | 优先级 |
| --- | --- | --- | --- | --- | --- |
| G1 | 真实 provider 账号仅 DeepSeek 实测过 | `GAPS.md` 自述 | 其余协议只有 mock | 按 `scripts/real_provider_e2e.py` 在有 key 时跑 | P1 |
| G2 | macOS 已移出 CI | `docs/ci.md` | 可移植性回归无门禁 | 恢复一个 macos job 或明确「不支持」 | P2 |
| G3 | 无预编译发布物（仅 deb/rpm 构建脚本） | `docs/install.md` | 用户需自行编译 | tag 触发 Release + 三平台产物 | P2 |
| G4 | 无公共 C++ SDK 头文档/ABI 说明 | 无 `docs/sdk*.md` | 嵌入方（B3）无据可依 | 与 B3 一起写 | P2 |

## 5. 文档与实现不一致（需要一并修正）

| 文档 | 声明 | 实际 |
| --- | --- | --- |
| [docs/extensions.md](file:///home/sinan/.code/pi-cpp/docs/extensions.md#L16)、[docs/pi-extensions.md](file:///home/sinan/.code/pi-cpp/docs/pi-extensions.md#L23) | `--extension` 可加载显式路径 | 参数不存在，报 Unknown option（§2.2） |
| [docs/gap-analysis.md](file:///home/sinan/.code/pi-cpp/docs/gap-analysis.md#L4) | `ctest` 14/14 全绿 | 当前 13/14，`rpc` 因 Node 版本失败（§2.1） |
| `ToDo.md` 阶段1 | 「pi-images wasm 导出」已补 | shim 直接 `throw "pi-images is not supported"`（A5） |
| `ToDo.md` 阶段1 / `docs/gap-analysis.md` | 「pi-ai `providers/*` 已补」 | 仅 3 个 provider 工厂模块（+`radius-config`/`faux` 辅助），`providers/all` 目录为空（A2/A3） |
| `docs/extension-events.md` | 有 `model_changed`/`thinking_level_changed` | 上游真实事件是 `model_select`/`thinking_level_select`（B1） |

## 6. 目前最优先可以实现的项（按可落地 × 收益排序）

> 工作量用代码量级表示：**S** ≈ 50–150 行 + 1 个测试；**M** ≈ 300–800 行；**L** > 1000 行或需重构。
> 每项都给出「缺什么 / 怎么做 / 验证」，下面按建议实施顺序排列。

### ① Node 后端版本守卫与降级（S，收益最大）→ **已完成**（见新文档 §2）

- **缺什么**：`registerHooks` 可用性探测；`node` 运行时最低版本诊断；测试的版本前置。
- **怎么做**：`node_backend.cpp` 启动前 `typeof nodeModule.registerHooks === "function"`，
  否则写一条 `extension: Node runtime requires Node >= 22.15 (current X)` 诊断并让 `auto` 回退 QuickJS、
  `node` 严格模式返回明确错误；`rpc_test.py` 增加 `node_version >= (22,15)` 判断。
- **验证**：`ctest -R rpc` 在 Node 20 与 Node 22 各跑一次；当前机器应恢复 14/14。
- **风险**：低。回退路径已存在（`auto` 已有 QuickJS 优先逻辑）。

### ② 补 `-e/--extension`（含 `builtin:`）（S，文档/脚本兼容）→ **已完成**（见新文档 §2）

- **缺什么**：CLI 参数解析 + 注入 `config.extensionPaths`。
- **怎么做**：`parseCli` 增加分支（可多次）；`builtin:` 前缀复用 `config.cpp#L1622` 的既有识别；
  帮助文本同步。
- **验证**：新增 RPC 用例：`-e <dir>` 能注册命令；`-e builtin:mcp` 生效；`-ne` 仍能配合显式 `-e` 加载。
- **风险**：低。需确认与 `--no-extensions` 的语义（上游：`-e` 显式路径仍生效）。

### ③ 扩展事件名对齐：`model_select` / `thinking_level_select`（S，真实扩展兼容）→ **已完成**（见新文档 §2）

- **缺什么**：按上游 payload 发射两个事件。
- **怎么做**：在 `set_model`/`cycle_model`/`set_thinking_level`/`cycle_thinking_level` 的生效点
  （[rpc.cpp](file:///home/sinan/.code/pi-cpp/src/runtime/src/rpc.cpp#L6363-L6389)）追加发射，
  payload 用 `{model, previousModel, source}` / `{level, previousLevel}`；保留旧名一次性过渡。
- **验证**：`test_pi_ext_host` 注册 handler 断言触发与字段。
- **风险**：低（重复事件对纯观察型扩展无副作用，但要避免 TUI 重复渲染）。

### ④ `providers/all` 目录与 44 个 provider 模块（S–M，扩展读目录正确）→ **已完成**（`X1`–`X3`，见新文档 §2）

- **缺什么**：`builtinModels` 的正确形态（上游是函数）、9 个查询函数、41 个缺失的 `providers/<id>` 工厂模块。
- **怎么做**：写一个生成脚本，从 `builtin_catalog_data.inc` 产出 JS 片段
  （`<ID>_MODELS` / `<id>Provider()` / 索引），由 `pi_ext_virtual_modules.cpp` 引用；
  `builtinModels()` 走宿主快照。
- **验证**：扩展内 `getBuiltinModels("openai")` 返回非空且与 `--list-models` 一致；`providers/groq` 可导入。
- **风险**：低（纯数据 + 生成，易回归）。

### ⑤ `pi-images` / `pi-durable/images*` 桥接真实缩放（S–M，消除静默失效）→ **已完成**（见新文档 §2）

- **缺什么**：宿主桥 + shim 实现。
- **怎么做**：新增 `ext.sync` 动作 `images.fit`（参数 maxWidth/maxHeight/maxBytes/format），
  内部调 `src/ai/src/image.cpp`；`pi-images` 的 `compileImages/openImageJob` 与 durable 的
  `fitImage/fitImages` 转发到该动作。
- **验证**：扩展内对 2000×2000 PNG 调 `fitImage`，断言输出尺寸/字节数下降；无图像库构建时返回明确错误。
- **风险**：低。

### ⑥ 缺失 CLI 开关 `--offline` / `--verbose`（S）→ **已完成**（见新文档 §2）

- **怎么做**：`--offline` 映射到既有 `PI_OFFLINE` 判定路径（`model_refresh.cpp#L385`、
  `packages_manager.cpp#L1326` 已就绪）；`--verbose` 覆盖启动静默级别。
- **验证**：`--offline` 下 `update models` 不发请求；`--verbose` 恢复启动横幅。
- **风险**：低。

### ⑦ `pi-messages` 适配器（M，解锁 Radius 与自建网关）→ **已完成**（见新文档 §2）

- **缺什么**：一个 chat 协议实现。
- **怎么做**：`src/ai/src/pi_messages.cpp` 实现 `POST {baseUrl}/messages`、
  SSE 事件映射（`text_*`/`thinking_*`/`toolcall_*`/`done`/`error`）、`toolChoice`、
  `debug`/rewrite-impact 诊断字段；`createProtocolAdapter` 注册；`docs/` 补协议说明。
- **验证**：mock SSE 用例（正常流、工具调用、错误、abort）；`--provider radius` 走通 mock 端到端。
- **风险**：中（事件字段多，需与上游 `pi-messages.ts` 逐事件比对）。

### ⑧ 补齐「有行为含义」的 7 个设置键（M）→ 现行编号 `S1`–`S7`（`S1`–`S3` 已完成）

- **进展（2026-12-29）**：`S1` `quietStartup`、`S2` `hideThinkingBlock`、`S3` `enableSkillCommands`
  已实现（含 `--verbose` 覆盖、`Ctrl+T` 持久化、命令发现面过滤与非法值诊断），详见新文档 §2；
  本批次剩余 `S4`–`S7`。

- **缺什么**：`hideThinkingBlock`、`quietStartup`、`treeFilterMode`、`doubleEscapeAction`、
  `queueMode`、`notices.*`、`enableSkillCommands`。
- **怎么做**：`config.cpp` 解析 + `tui.cpp` 消费；`queueMode` 作为 steering/follow-up 默认值；
  `treeFilterMode` 作用于 `/tree` 过滤。
- **验证**：每个键一组 TUI/RPC 断言。
- **风险**：低–中（TUI 行为面，容易漏测）。

### ⑨ 外部编辑器 Ctrl+G（S）→ 现行编号 `T1`（已完成）

- **进展（2026-12-29）**：`T1` 已实现（settings `externalEditor` > `$VISUAL` > `$EDITOR`，含异常/未变更处理），
  同时补齐 `T3` 的 4 个内建斜杠命令；详见新文档 §2。

- **怎么做**：`tui.cpp` 在 `app.editor.external` 动作里写临时文件 → 启动 `$VISUAL/$EDITOR` →
  回读替换输入；`externalEditor` 设置优先。
- **验证**：PTY 用例（编辑器为 `sed -i` 脚本）断言回填。
- **风险**：低（需处理终端恢复）。

### ⑩ 嵌套工具调用 `parentToolCallId` + usage（M）→ 现行编号 `A1`（usage 汇总另见 `A4`）

- **怎么做**：`ctx.executeTool` 桥与 `runToolCall` 结果带上父 `toolCallId`；
  `tool_execution_*` 与 `tool_result` 消息透传；session 中记录子调用 usage。
- **验证**：codemode 脚本内调两个工具，断言事件的父子关系与 usage 归属。
- **风险**：中（触及 session 条目结构，需保持 v3 兼容）。

### ⑪ auth 迁移 `oauth.json`→`auth.json`（已撤回，不做）→ 现行编号 `A5`（撤回）

- **决定**：产品选择不兼容原版 pi 的配置目录，也不做任何凭据迁移；换用 pi-cpp 时重新输入 key。
- **现状**：`src/` 不读取 `oauth.json`，也不支持 `settings.apiKeys`；启动期不会触碰 agent 配置目录以外的文件。

### ⑫ C++ 库 AgentOptions 钩子下沉（L，长线）→ 现行编号 `A2`

- **缺什么**：`convertToLlm`/`transformContext`/`prepareRequest`/`finishTurn`/`prepareNextTurn*`/
  retry/`identity` 在 `pi::agent` 层缺失。
- **怎么做**：先定 C++ 回调签名（可参考现有 `BeforeToolCallHook` 风格），把 runtime 的对应逻辑
  移入 agent loop，runtime 只保留 RPC 事件映射。
- **验证**：`test_agent` 增加钩子顺序/失败/取消用例；RPC 事件 payload 不变。
- **风险**：高（核心重构），建议在 ①–⑪ 稳定后单独一批。

## 7. 附：本次复现命令

```bash
cmake --build build -j4
ctest --test-dir build --output-on-failure -E "rpc|rpc_conformance"   # 12/12 通过
ctest --test-dir build --output-on-failure -R "^rpc$"                 # 失败：Node 20 无 registerHooks
python3 scripts/audit_pi_ext_exports.py tmp/pi-1.11.0/packages/{agent,ai/src,coding-agent/src,tui/src,mcp/src,codemode/src,schema/src,durable/src,telemetry/src,env/src}
                                                                      # 799 files, 0 missing
# 设置键差异
python3 - <<'PY'
import re,glob
up=open('tmp/pi-1.11.0/packages/coding-agent/src/core/settings-schema.ts').read()
keys=[k for k in dict.fromkeys(re.findall(r'^\t\t([a-zA-Z][a-zA-Z0-9_]*):', up, re.M)) if k!='description']
ours=set()
for f in glob.glob('src/**/*.cpp',recursive=True)+glob.glob('src/**/*.hpp',recursive=True):
    ours|=set(re.findall(r'"([a-zA-Z][a-zA-Z0-9_]*)"', open(f,errors='ignore').read()))
print([k for k in keys if k not in ours])
PY
```

手工复现 Node 后端崩溃（需要一个声明 `pi.runtime="node"` 的扩展）：

```bash
mkdir -p /tmp/x/extensions/e && cat >/tmp/x/extensions/e/index.ts <<'EOF'
export default function (pi) {
  pi.registerMessageRenderer("x", () => ["X"]);
}
EOF
echo '{"name":"e","pi":{"extensions":["index.ts"],"runtime":"node"}}' >/tmp/x/extensions/e/package.json

printf '%s\n' '{"id":"1","type":"render_message","customType":"x","message":{},"options":{},"width":80}' \
  | ./build/pi-cpp --mode rpc --approve --extension-runtime node --agent-dir /tmp/x --no-session
# → pi-cpp: extension: TypeError: registerHooks is not a function
```
