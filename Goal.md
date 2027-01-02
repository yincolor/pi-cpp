# Goal — pi-cpp

> 注（2027-01-02）：项目已冻结为自有精简 harness，现行范围见 [`docs/scope.md`](docs/scope.md)；本文件保留为历史目标记录，其中提到的 `Done.md`/`GAPS.md`/parity 文档、上游对拍/真实接口脚本、pi 兼容虚拟模块/Node 扩展后端/`pi.extensions` 清单字段与 npm 源均已删除或替换为 pi-cpp 自有插件 API 与 `pi-cpp` 清单。


> 任务合约：定义方向、范围、约束与完成标准。本文件不记录进度；进度见 `ToDo.md`，
> 完成证据见 `Done.md`。除非项目目标变更，本文件不随日常开发修改。

## 1. 目标

在 `/home/sinan/.code/pi-cpp` 用 **C++17** 重实现 pi coding agent（pi-cpp），以
`tmp/pi-1.11.0` 为行为基准，逐步接近功能 parity，最终能够替代 `pi-rust` 作为日常与自动化使用的
pi agent 实现。

## 2. 范围

必须覆盖的核心与扩展能力：

- **分层库**：`pi-cpp-ai`、`pi-cpp-agent`、`pi-cpp-tools`、`pi-cpp-session`、`pi-cpp-runtime`
  及可执行文件 `pi-cpp`；分层依赖方向为 `runtime → session → agent → ai`、`tools → agent`，禁止反向包含。
- **执行模式**：interactive（TUI）、print/text、`--mode json`、`--mode rpc`；RPC 严格 JSONL，
  覆盖 pi 1.11 文档化命令与事件流。
- **AI 能力**：模型/provider 配置、流式解码、工具调用、reasoning/thinking、usage/cost、
  协议适配器（OpenAI Completions/Responses/Codex、Anthropic、Google GenAI/Vertex/Interactions、
  Azure Responses、Bedrock ConverseStream、Mistral Conversations、Cloudflare、llama.cpp 等）、
  完整模型目录与 OAuth/API key/环境/配置文件认证。
- **Agent 核心**：双循环 steering/follow-up、并行工具、取消、before/after 工具钩子、自动重试、
  上下文压缩与摘要、工具参数校验、会话树与投影、prompt history。
- **工具系统**：read/write/edit/bash/grep/find/ls，以及平台工具（PowerShell）、codemode、
  tool_search/deferred 暴露，行为与截断/取消/hook 语义对齐 pi。
- **会话与资源**：pi session v3 兼容（含 v1/v2 读取迁移）、fork/clone/compact/stats/export、
  context files、SYSTEM.md/APPEND_SYSTEM.md、prompt templates、skills、prompt history。
- **扩展与 MCP**：内嵌 QuickJS 的 pi-agent 扩展运行时（直接兼容 pi 1.11 TS/JS 扩展：
  虚拟模块/工具/wrapper/命令/事件/UI/session API；方案见 `docs/plan-quickjs-extensions.md`）、
  MCP stdio 与 Streamable HTTP（OAuth、resources/prompts、生命周期）、扩展信任/项目配置。
- **扩展 SDK parity 边界（2026-12-26 差距审计明确）**：
  - `@earendil-works/pi-agent`（pi-agent-core）：`Agent` 及全部**值导出**（agentLoop/runAgentLoop/
    runToolCall/streamProxy/setDefaultStreamFn 等）目标为运行语义 parity；`types.ts` 的纯类型导出
    由 ts-strip 剥离，不作为运行时目标。
  - `@earendil-works/pi-coding-agent`（SDK）：以「扩展实际运行必需面」为 parity 目标——工具工厂、
    `ModelRuntime`/`SessionManager`/`AgentSession`/`createAgentSession`/`SettingsManager`/
    `DefaultResourceLoader`、消息/投影/压缩辅助、type guard、图片工具；TUI 深度组件库与主题、
    modes（`RpcClient`/`InteractiveMode`/`main`）、session-export/clipboard 属明确不做（见 §3）。
  - 空实现/占位类导出（`createMcpExtension`/`createCodemodeExtension`/`createToolSearchExtension`/
    `loadSkills`/compaction 系列/`DefaultPackageManager` 等）不得静默空转：优先补最小可运行语义，
    否则须在调用时明确抛「不支持」并在文档标注。
- **生态与工程**：CLI 子命令（auth/mcp/packages/sessions/stats/doctor/completion 等）、
  复用原版 pi-agent 插件扩展 package 包（settings `packages` 数组 + npm/git/本地目录 +
  `package.json` `pi.extensions` 发现，见 `docs/packages.md`）、跨平台构建与 CI、
  可嵌入 C++ API/SDK、验收 harness（`scripts/compare_rpc.py` 等）与完整测试。
- **文档**：模块协议/配置参考文档（`docs/`）与三级状态文件（`Goal.md` / `ToDo.md` / `Done.md`）。

## 3. 约束与非目标

- **语言/依赖**：仅 C++17（不使用 C++20、`std::stop_source`）；兼容 GCC 8+ / Clang 7+ / MSVC 2019+；
  依赖从 `tmp/libs` 复制到 `third_party/`（asio、reproc、simdjson、ftxui、quickjs-ng），
  TS 类型剥离库 `ts-strip` 自研置于 `third_party/ts-strip/`；构建不联网。
- **参考目录**：`tmp/` 为只读参考，不修改；`.gitignore` 排除 `tmp/`、`build/`、`.venv/`；
  不执行 `git init`（由用户手动建仓上传）。
- **平台行为**：Windows `bash` 通过 `bash.path` / `PI_CPP_BASH` 指向 WSL/Git Bash；找不到时明确报错，
  不回退 cmd/PowerShell；Linux/macOS/Windows 行为需一致并有验证。
- **配置目录**（2027-01-02 更新）：统一到 `$XDG_CONFIG_HOME/pi-cpp/`（默认 `~/.config/pi-cpp/`；Windows
  `%APPDATA%\pi-cpp\`），`PI_CPP_AGENT_DIR` 可覆盖；不再读取 `~/.pi/agent/`，`--agent-dir` 可显式指定目录。
- **明确永不做**：themes、ACP 模式、自研 pi-package 资源包格式与自研远程市场
  （2026-12-27 起改为直接复用原版 pi-agent 插件扩展 package 包，见 §2 与 `docs/packages.md`）；
  native 扩展协议（pi-rust native-protocol.md，`pi.native` 仅输出不支持诊断）。
- **TUI 深度功能明确不做（2026-12-25 用户确认）**：真悬浮 overlay/坐标焦点系统、完整 pi-tui
  主题与组件库、富自定义编辑器完整交互、鼠标/富视觉组件。仅保留行式渲染/自定义面板/行式编辑器
  与 pi-tui / pi-coding-agent 常用导出的低成本兼容 shim（避免扩展因 import 缺符号加载失败）。
- **扩展运行时变更（2026-12-25）**：原「永不做 TS/JS 扩展运行时」撤销；改为引入内嵌
  QuickJS（quickjs-ng）直接兼容 pi-agent 扩展，废弃自研可执行扩展协议（旧协议文档与代码
  归档到 `tmp/废弃自研协议/`，不删除）。方案与分阶段计划见
  `docs/plan-quickjs-extensions.md`，实施由独立批次按 M0–M5 里程碑进行。
- **替代方案**：扩展能力通过内嵌 QuickJS 的 pi-agent 兼容运行时实现（架构参考
  `tmp/pi-rust-0.13.9` 的 pi-js crate 与 extensions 桥接，许可为 MIT）；同一协议行为以
  `tmp/pi-1.11.0` 文档和源码为准，`tmp/pi-rust-0.13.9` 作实现参考。
- **工作方式**：分批增量交付，每个里程碑需有可复现测试、文档/记录更新并经用户验收；
  验收 harness（`scripts/compare_rpc.py` 等）先于实现或同步补齐；本地用 mock HTTP/SSE 做端到端测试，
  真实供应商 key 与跨平台实机由用户验收；不静默跳过失败测试。
- **记录维护**：Goal 定义合约不改进度；ToDo 使用 `todo / doing / done / blocked` 四态并记录
  Observation；Done 只追加不删改，保存验证命令、结果与遗留风险；三者不互相自动生成。

- **对齐状态来源（2026-12-29）**：`docs/parity-status-2026-12-29.md` 是「实施状态 + 剩余差距」的
  唯一现行来源，取代 `docs/parity-audit-2026-12-28.md` 的状态性结论；`ToDo.md` 只是会话交接快照，
  可能滞后于该文档。§1/§2/§4 的合约条款不随日常开发修改。
- **范围约定（2026-12-29 用户确认，追加至 §3）**：
  - **不做 bug 上传服务**（`T4`）：`/bug` 只做 consent 提示、是否带 transcript、可选 LLM 摘要与
    **zip 本地导出**；不接入上游的 bug 上传服务，缺失时给出明确的离线回退提示，不静默失败。
  - **ts-strip 只补 `enum` + 运行时 `namespace`**（`X11`）：decorator 与 JSX 保持显式诊断后回退 Node，不做。
  - **部分完成项保持现状并标注，不再补齐**：`warnings.anthropicExtraUsage`（无对应告警源可抑制）、
    树选择器的搜索过滤与折叠/展开（`S5`）、主题与 fullscreen 的视觉运行时（`S12`/`C1`/`C2`，
    只接收/校验参数并输出诊断，不伪装生效）。
  - **真实凭据暂不提供**：`E2`（真实 provider）与 `E6`（真实 MCP/OAuth）只能 `--dry-run`，
    不计入可验收范围；真实验收仍由用户按 §4.4 执行。
  - **不做遥测**：不实现 `enableAnalytics` / `trackingId` / `deviceId`（`S11`）。
  - **不与原版 pi 共用/迁移凭据目录**：换用 pi-cpp 时重新输入 API key（`A5` 已撤回）。
- **范围约定（2026-12-29 用户确认，批次 G 追加至 §3）**：
  - **ts-strip 的代码生成范围**（`X11`）：只做 `enum` 与运行时 `namespace`（含嵌套、点号形式与
    导出成员上提/引用重写）；decorator 与 JSX 仍显式诊断后回退 Node。**需要代码生成的构造不再保证
    字节长度/换行数不变**（与既有「参数属性」codegen 一致）；纯类型语料仍保持该不变性。
  - **`const enum` 保留运行时对象**：与 `tsc` 的「内联并擦除」不同，与 swc/esbuild/Node
    `stripTypeScriptTypes` 一致（读取语义等价）；如需与 `tsc` 逐字节一致需另行约定。
  - **对拍基线以仓库内录制件为准**（`E1`）：`tests/fixtures/rpc-baseline/default.json`（上游 pi 1.11.0）
    为对拍事实来源，`scripts/install_pi_baseline.sh` 只是可选刷新手段；离线即可复现对拍。
  - **批次顺序**：`G → H → I → J`；`T6`+`S10`（CHANGELOG 数据源与版本提示）**暂不纳入**，
    `A6` 按上游实际范围做（上游只有 `core/billing.ts` 的 `(sub)`/`(payg)` 标签与 radius credit pool，
    **不存在 provider composer**）。
- **范围约定（2026-12-29 用户确认，批次 H 追加至 §3）**：
  - **`/bug` 只做本地导出**（`T4`）：consent → 是否带 transcript → 可选 LLM 摘要 → **zip 本地导出**；
    **不接入上游的 bug 上传服务**，交付方式只保留「导出为 zip」，并给出明确的离线提示，不静默失败。
  - **图片粘贴的边界**（`T2`）：Ctrl+V 读取系统剪贴板（文件/图片/文本），图片复用 `images.fit`
    同一条图像管线校验后落盘为临时文件；终端内联图片支持 iTerm2 的 `OSC 1337`。
  - **`/scoped-models` 的 Esc 语义**（`T5`）：pi-cpp 保留「关闭即写入 `enabledModels`」的既有行为，
    与上游「Esc 取消且不落盘」不同；上游的 `app.models.save`（Ctrl+S）另提供显式保存入口。
- **范围约定（2026-12-30 用户确认，批次 I 追加至 §3）**：
  - **`pi config` 用行式交互实现**（`C3`）：上游是全屏 TUI，pi-cpp 以行式列表 + 编号切换实现，
    作用域通过 `-l/--local` 选择而非运行时切换；只覆盖**顶层**资源，不做包内资源切换。
  - **`/share` 的目标由设置驱动**（`S9`）：`sessionShareDestination`（`auto`/`gist`/`radius`）为唯一入口，
    `--gist`/`--output` 为显式覆盖；`auto` 在缺少 `gh` 时退化为本地导出并明确提示，不静默失败。
  - **usage 汇总独立成模型**（`A4`）：会话统计不再内联累加，按模型分组的成本分解作为
    `costBreakdown` 一并输出。

## 4. 完成标准（可验证）

项目整体收口需同时满足：

1. **构建通过**：`cmake -S . -B build && cmake --build build -j` 在干净环境成功，且无编译告警。
2. **测试全绿**：`ctest --test-dir build --output-on-failure` 全部通过；新增功能必须随带自动化测试，
   不得以“已知失败”收口。
3. **RPC 兼容达标**：`python3 scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp --timeout 15`
   在默认场景及扩展验收场景结构 diff 为 0；允许的有意差异必须记录在 Goal/ToDo/Done 与文档中。
4. **真实验收通过**：用户使用真实供应商 key 完成至少一次端到端会话/工具调用/会话恢复验证；
   Linux、Windows、macOS 构建与关键平台行为（尤其 Windows D1 bash）有实机或 CI 证据。
5. **功能范围闭环**：Goal 第 2 节范围内的能力均有实现或在 ToDo 中作为明确延后项；明确永不做项
   （themes、ACP、原版 packages、native 扩展协议）在所有相关文档中一致声明，无隐性实现或依赖。
6. **文档与状态一致**：`docs/` 中模块协议/配置参考与实现一致；`Done.md` 记录每阶段完成项、
   验证命令/结果、遗留风险；`ToDo.md` 的 Observation 反映实际检查结果，未完成项不标记 done。
7. **可交付形态**：可执行文件与原版 pi-agent 插件扩展 package 包加载可用，`--help`/子命令可用，
   跨平台构建/发布流程明确；所有校验命令的结果可复现。

### 单里程碑收口标准

- 改动完成并通过 `cmake` 构建与 `ctest` 全绿（含新增测试），无告警。
- 涉及 RPC 的改动通过 `compare_rpc.py`（0 diff 或记录并获接受的有意差异）。
- 涉及协议/配置的改动更新 `docs/` 对应参考文档。
- 在 `ToDo.md` 将完成项移出，并在 `Done.md` **追加**一条含日期、完成项、验证命令与结果、
  遗留风险的记录；`Goal.md` 保持不变。
