# pi-cpp

pi-cpp 是 [pi coding agent](https://github.com/badlogic/pi-mono) 的 **C++17 重实现**。项目以 `pi-agent` 的行为为基准，在保持现代 C++ 代码组织和独立二进制分发的同时，尽可能对齐原版 pi 的 CLI、TUI、RPC、AI provider、工具系统、会话、扩展 SDK、MCP 与 packages 生态。

它不是包装脚本或简单 CLI 前端：AI 适配器、Agent 循环、工具执行、会话持久化、QuickJS 扩展运行时、MCP 客户端和 TUI 均以 C++ 实现，核心库也可以单独嵌入其他 C++ 项目。

当前状态（2027-01-02）：本地 `ctest` 注册 **23 项**（CI 21 项）；GitHub Actions CI 已全部成功（Linux 全量、Windows MSVC portable + 便携 ZIP、Debian 12 全量与 deb/rpm/tar 打包；包含新增测试与 sanitizer/coverage/benchmark 三个 job，用户确认）。QuickJS 扩展兼容边界按 2027-01-01 定案保持：`@earendil-works/chord` 全部公开子路径注册为显式 `ERR_PI_UNSUPPORTED` 占位模块，durable/telemetry 维持现有 shim。2027-01-02 复核后决定维持 QuickJS 自包含 + 系统 Node `auto`/显式兜底策略，不实施全量 Node+vm 改造或预编译内置 JS 扩展。Linux 真实 Kitty/xterm 终端验收通过，本地远程 MCP/OAuth 验收通过。仍待外部条件或明确暂缓的项目见[已知限制](#已知限制与边界)。

## 核心特性

### 执行模式

- **交互式 TUI**：基于 FTXUI 的终端界面，支持流式输出、Markdown 渲染、多行输入、模型/推理级别/会话/树/设置/模型范围/MCP 等选择器、图片显示与粘贴、`/share`、`/bug` 等命令。
- **Print/Text**：`-p` / `--print` 单次运行并输出最终 assistant 文本。
- **JSON 模式**：`--mode json` 输出结构化事件流。
- **RPC 模式**：`--mode rpc` 使用严格 JSONL 输入/输出，覆盖 prompt、steer、abort、会话、设置、扩展 UI、模型/统计等命令，适合编辑器、自动化脚本和其他前端集成。
- **子进程桥接 TUI**：交互式 TUI 通过 RPC 子进程复用同一套会话、扩展、MCP 和工具逻辑，避免两套状态机分叉。

### AI 与 Provider

- 多协议适配器：OpenAI Completions/Responses、Codex、Anthropic、Google GenAI/Vertex/Interactions、Azure Responses、Amazon Bedrock ConverseStream、Mistral、Cloudflare、llama.cpp 等。
- 流式解码、thinking/reasoning、tool calls、usage/cost 统计、prompt caching、strict tools、自动重试与错误分类。
- 内嵌模型目录（44 provider / 1964 模型，按 provider 分批解析、紧凑兼容字段存储，`ModelRegistry` 共享只读 provider 并在修改时写时复制）、模型刷新（`update models`）、`models.json` 覆盖与账户个性化目录。
- 凭据：API key、环境变量、`!command`、`auth.json`、OAuth 登录/刷新（10 个内置 flow）与 `auth` CLI。
- 请求级 `onPayload` 与 `debug=1` 调试能力（用于 `pi-messages` 等集成）。

### Agent 与工具

- 双循环 steering/follow-up 消息、并行工具调用、取消、自动重试、上下文压缩与分支摘要。
- 工具：`read`、`write`、`edit`、`bash`、`grep`、`find`、`ls`，以及模型图像、codemode、deferred/tool search 等。
- `grep`/`find` 直接使用随包分发的 `ripgrep` 与 `fd`（Linux/Windows/macOS arm64 预编译内置），不依赖系统安装或运行时下载。
- 工具参数校验、结构化 `details`/`structuredContent`、扩展 `beforeToolCall`/`afterToolCall` 钩子、工具结果截断与取消语义。

### 会话

- pi session v3 兼容，支持读取迁移 v1/v2。
- fork、clone、compact、tree/leaf 分支切换、session stats、HTML/Markdown/JSONL 导出、导入。
- 会话搜索/恢复、continue/resume、`--no-session`、自定义 session 目录、prompt history。
- Context files、`SYSTEM.md`/`APPEND_SYSTEM.md`、skills、prompt templates、项目信任与设置。

### 扩展运行时

- 内嵌 **quickjs-ng** 的 pi-agent 扩展运行时，兼容 pi 1.11/1.12 的 TS/JS 扩展：虚拟模块、工具/wrapper、命令、事件、UI、session API、provider 钩子等。
- **js-strip/TS 类型剥离**：支持 `enum`、运行时 `namespace`、参数属性等代码生成；decorator 与 JSX 显式诊断后回退 Node。
- `--extension-runtime quickjs|node|auto`：默认 QuickJS 优先，复杂扩展可按需回退系统 Node（Node ≥ 22.15，用于完整 Node 内建/worker/fork 语义）。
- 扩展发现、显式 `-e/--extension`、内置扩展、扩展 UI 与扩展更新提示。

### MCP

- MCP **stdio** 与 **Streamable HTTP**。
- OAuth：discovery、DCR/预注册/CIMD、PKCE、refresh、401 重试、403 `insufficient_scope` step-up、`lastChallenge`、外部登录重连与 logout 清理。
- 动态工具列表、`tools/list_changed` 刷新、resources/prompts、sampling/elicitation、lazy 生命周期、缓存与自动重连。
- `pi-cpp mcp` CLI 与 RPC/TUI 内 MCP 状态、项目级 trusted `mcp.json`。

### Packages、配置与 CLI

- 直接复用原版 pi-agent 的 settings `packages` 约定：支持本地目录、npm registry 与 git 包，发现 `package.json` 中的 `pi.extensions`/skills/prompts/themes。
- `pi-cpp packages add|remove|list|info|enable|disable|update|validate`，`pi-cpp config` 可列出并开关包内资源（extensions/skills/prompts/themes）。
- 独立配置目录：Linux `~/.config/.pi-cpp/`、Windows `%APPDATA%/.pi-cpp/`、macOS `~/Library/Application Support/pi-cpp/`；可用 `PI_CPP_AGENT_DIR` 或 `--agent-dir` 覆盖。默认只读回退 `~/.pi/agent/`，但不会迁移原版凭据。
- 常用子命令：`auth`、`mcp`、`packages`、`config`、`extensions`、`sessions`、`stats`、`doctor`、`completion`、`import`、`share`、`bug`、`usage`、`update`。
- 启动时支持 CHANGELOG 内置数据、`/changelog`、版本更新「What's New」提示与扩展更新提示。

### TUI 细节

- md4c 0.5.3 Markdown 渲染：标题、段落、强调、链接、引用、列表/任务列表、表格、代码块。
- 真实终端键盘协议：Kitty keyboard protocol / xterm modifyOtherKeys，支持 `Shift+Enter` 换行与通用 CSI-u 解析。
- 终端图片协议自动探测（Kitty graphics / iTerm2 OSC 1337 / Unicode 半块回退），支持剪贴板图片粘贴。
- `/settings`、`/tree`、扩展 select 搜索；`/tree` 左右键折叠/展开；`/share`、`/bug` 参数引号与转义解析。
- 设置热更新、项目信任提示、扩展 status/widget、流式取消与成本显示。

## 构建

### 环境要求

- CMake 3.20+，C++17 编译器（GCC 8+ / Clang 7+ / MSVC 2019+）。
- 必需开发库：libcurl、OpenSSL、zlib、zstd、libpng、libjpeg（缺少时配置阶段直接报错）。
- 可选：libwebp（缺少时仅 WebP 图像转换/预览降级）、系统 Node.js ≥ 22.15（仅 Node 扩展后端需要）。
- 首次配置需访问 `codeload.github.com` 下载固定版本依赖：`simdjson`、Asio、FTXUI、quickjs-ng；首次配置后可使用缓存离线构建。
- `reproc`、`ts-strip`、`node-js` 与预编译 `fd`/`rg` 已 vendored 在 `third_party/`；`md4c` vendored 在 `third_party/md4c/`。

Debian/Ubuntu 示例：

```bash
sudo apt-get install -y cmake ninja-build g++ pkg-config \
  libcurl4-openssl-dev libssl-dev zlib1g-dev libzstd-dev \
  libpng-dev libjpeg-dev libwebp-dev nodejs dpkg-dev rpm file
```

### 编译与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure -j$(nproc)
```

> `CMakeLists.txt` 未指定 `CMAKE_BUILD_TYPE` 时默认使用 Debug（包含完整调试信息）；发布/分发请显式使用 Release，必要时 `strip` 调试符号以减小二进制体积。

首次配置完成后可离线复用：

```bash
cmake -S . -B build -DFETCHCONTENT_FULLY_DISCONNECTED=ON
```

更完整的平台依赖、打包、安装与更新说明见 [`docs/install.md`](docs/install.md)。

### 安装与打包

```bash
scripts/install.sh --prefix "$HOME/.local"
# 或
cmake --install build --prefix "$HOME/.local"
```

发布产物通过 CPack 生成：Linux `deb`/`rpm`/通用 `tar.gz`，Windows 便携 `ZIP`。推送 `vX.Y.Z` tag 时 CI 会创建 GitHub Release 并附加 Linux 与 Windows 产物。安装包内置 `libexec/pi-cpp/bin/{fd,rg}` 与第三方许可证。详细说明见 [`docs/install.md`](docs/install.md)。

## 快速使用

```bash
# 交互式 TUI
./build/pi-cpp

# 单次运行
./build/pi-cpp -p "解释当前仓库并列出待办"

# JSON 事件流
./build/pi-cpp --mode json -p "hello"

# RPC 模式（JSONL stdin/stdout）
./build/pi-cpp --mode rpc

# 指定模型与配置目录
./build/pi-cpp --provider openai --model gpt-4.1-mini --agent-dir ~/.config/.pi-cpp

# 加载扩展
./build/pi-cpp -e ./my-extension.ts

# 查看模型、诊断、会话与统计
./build/pi-cpp --list-models
./build/pi-cpp doctor
./build/pi-cpp sessions list
./build/pi-cpp stats --all
```

> Windows 上 `bash` 工具按 `bash.path` / `PI_CPP_BASH` 使用 WSL 或 Git Bash，不会回退到 cmd/PowerShell。原生 Windows 下部分 QuickJS socket/server/spawn 与 Node 扩展后端不可用，复杂扩展建议使用 WSL/Git Bash 或 Linux 环境。

## 项目结构

```text
src/
  ai/       pi-cpp-ai        Provider 适配器、HTTP/SSE/WebSocket、模型与凭据
  agent/    pi-cpp-agent     Agent 循环、消息、压缩、钩子与会话模型
  tools/    pi-cpp-tools     文件/Shell/搜索/图像/codemode 等工具
  session/  pi-cpp-session   Session v3 持久化、投影、导入导出与 usage
  runtime/  pi-cpp-runtime   CLI、RPC、TUI、扩展运行时、MCP、配置与 packages
third_party/                 第三方源码与内置 fd/rg、md4c、ts-strip 等
cmake/                       FetchContent、FTXUI overlay 与构建辅助脚本
tests/                       单元测试、RPC/PTY 集成测试、夹具与 Mock HTTP/SSE
scripts/                     对比/验收/打包等辅助脚本
docs/                        各模块行为、协议与验收文档
```

分层依赖方向：`runtime → session → agent → ai`，`tools → agent`；禁止反向包含。公开 C++ SDK 与嵌入方式见 [`docs/sdk.md`](docs/sdk.md)。

## 测试与验收

- 完整回归：`ctest --test-dir build --output-on-failure -j$(nproc)`，共 **23 项**（core/catalog/config/agent/tools/session/sse/js_*/keybindings/ts_strip/pi_ext/js_runtime/ai_mock_sse/evals/models_refresh/smoke_pi_examples/audit_pi_ext_exports/rpc/rpc_conformance/rpc_upstream_parity/mock_remote_mcp_protocol/mock_remote_mcp）；其中 `smoke_pi_examples`/`audit_pi_ext_exports` 依赖本地 `tmp/` 上游源码条件注册，CI 环境注册 21 项。
- 开发构建可直接使用 `CMakePresets.json`（`cmake --preset dev|release|ci|sanitizer|coverage`；`ci` 为本地 Release 基线，CI job 不使用 preset）。
- RPC/PTY 集成：`python3 tests/rpc_test.py build/pi-cpp`。
- 离线 RPC 基线对比：`python3 scripts/compare_rpc.py --baseline tests/fixtures/rpc-baseline/default.json --pi-cpp-bin ./build/pi-cpp`。
- CI 矩阵与跨平台说明：[`docs/ci.md`](docs/ci.md)。
- 真实验收手册（E2/E3/E4/E6）：[`docs/acceptance-runbook.md`](docs/acceptance-runbook.md)。
- 对齐状态与逐项差距：[`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md)。
- 完成历史、交接与差距快照：[`Done.md`](Done.md)、[`ToDo.md`](ToDo.md)、[`GAPS.md`](GAPS.md)、[`Goal.md`](Goal.md)。

## 已知限制与边界

- **真实外部账号**：真实 provider 与外部 MCP/OAuth 账号验收仍待可用凭据；当前协议以 mock/本地服务验证为主（DeepSeek 曾实机通过，本地 `mock-remote-mcp` OAuth 8/8 通过）。
- **macOS**：保留可移植代码与 macOS arm64 内置 `fd`/`rg`，但 macOS CI 已按需求移除，也暂不提供 macOS 安装包。
- **终端**：Linux 真实 Kitty 0.26.5 / XTerm 379 已各 31/31 验收；macOS Terminal/iTerm2 与 Windows Terminal 实机验收暂缓。
- **Windows**：CI 运行 MSVC portable 测试与便携 ZIP 校验；不运行 POSIX `tools`/`pi_ext`/`rpc` 集成测试；Windows 无原生 Node 扩展后端，QuickJS socket/server/spawn 不完整。
- **QuickJS Node 长尾**：fork 真 IPC、worker SharedArrayBuffer/完整 transferable、`cluster`/`dgram`/`http2`/`repl`/`wasi` 等继续由系统 Node 后端兜底或不做。
- **扩展兼容边界（2027-01-01 定案）**：`@earendil-works/chord`（含旧别名 `@mariozechner/chord` 及全部子路径）是跨进程对象运行时，QuickJS 不实现；导入会抛 `ERR_PI_UNSUPPORTED` 并提示使用 `--extension-runtime node`。`pi-durable` 维持现有虚拟导出/存储 shim（不做原生持久化引擎），`pi-telemetry` 维持虚拟导出 shim（会话统计由 `stats`/`usage` 提供）。
- **扩展运行时路线（2027-01-02 定案）**：维持 QuickJS 自包含 + 系统 Node `auto`/显式兜底；不实施“全部扩展迁移 Node + 每插件 `vm` 白名单 + 预编译内置 JS 扩展 + 删除 QuickJS”的整体改造，相关 `tmp/` 评估文档未采纳、不作为施工计划。
- **明确不做/延后**：远程自更新与 Homebrew/npm 分发（项目尚未正式发布，本轮不做）；远程 packages 市场；themes 视觉运行时、真正 overlay/坐标焦点、fullscreen 视觉运行时（只接参数/诊断）；ACP 模式；PowerShell 工具；遥测；bug 上传服务；凭据从原版 pi 迁移。
- **分发**：Linux deb/rpm/tar 与 Windows ZIP 已接入 CI/Release 流程；正式 tag 发布待发版。

## 文档索引

| 文档 | 内容 |
| --- | --- |
| [`docs/parity-status-2026-12-29.md`](docs/parity-status-2026-12-29.md) | 当前实施状态与剩余差距的唯一现行来源 |
| [`docs/acceptance-runbook.md`](docs/acceptance-runbook.md) | E2/E3/E4/E6 验收步骤与记录模板 |
| [`docs/tui.md`](docs/tui.md) | TUI 架构、快捷键、Markdown、选择器与终端协议 |
| [`docs/terminal-acceptance.md`](docs/terminal-acceptance.md) | 终端自动矩阵与真实终端验收记录 |
| [`docs/rpc-conformance.md`](docs/rpc-conformance.md) | RPC JSONL 协议与一致性测试 |
| [`docs/node-compat.md`](docs/node-compat.md) | QuickJS Node 兼容范围与边界 |
| [`docs/pi-extensions.md`](docs/pi-extensions.md)、[`docs/extensions.md`](docs/extensions.md) | 扩展运行时与扩展开发 |
| [`docs/mcp.md`](docs/mcp.md) | MCP stdio/HTTP/OAuth 与生命周期 |
| [`docs/packages.md`](docs/packages.md) | packages 发现、安装与资源配置 |
| [`docs/auth.md`](docs/auth.md)、[`docs/ci.md`](docs/ci.md)、[`docs/install.md`](docs/install.md) | 认证、CI 与构建分发 |
| [`docs/sdk.md`](docs/sdk.md) | C++ 分层库与嵌入 SDK |
| [`docs/search-backends.md`](docs/search-backends.md) | 内置 fd/rg 搜索后端 |

## 许可证

本项目采用 GNU Affero General Public License v3.0（AGPL-3.0），详见 [`LICENSE`](LICENSE)。第三方依赖及其许可证信息见 `third_party/` 与安装包内的 `share/doc/pi-cpp/licenses/`。
