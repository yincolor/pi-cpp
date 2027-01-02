# 范围与边界

> 定案：2027-01-02，已完成执行。本文件是 pi-cpp 范围与变更规则的唯一现行来源；
> 实现进度记录在 [`../CHANGELOG.md`](../CHANGELOG.md)，具体行为以各模块文档与代码为准。

## 1. 定位

pi-cpp 是**自有的 C++17 coding harness**：以 **RPC 模式为主要对外入口**供编辑器、自动化脚本和
其他程序调用，同时保留 CLI 与交互式 TUI。它最初源自对 pi coding agent 的 C++ 重实现；自冻结起
以**自身契约**演进，上游 pi 仅作为历史行为参考，不再追求版本对齐或 parity 验收。实现结构见
[`architecture.md`](architecture.md)，能力与限制见 [`capabilities.md`](capabilities.md)。

## 2. 分层边界

### L0 核心（自有契约，对外稳定）

- **RPC 模式**：JSONL 命令与事件流，是其他程序集成的一等接口（见 [`rpc-conformance.md`](rpc-conformance.md)）；
  协议变更按项目内协议变更处理（文档 + 测试 + 必要时版本标记），不随意删除已有命令。
- Agent 双循环（steering/follow-up）、并行工具调用、取消、重试、上下文压缩与分支摘要、prompt caching、
  run limits。
- 7 个内置工具：`read`、`write`、`edit`、`bash`、`grep`、`find`、`ls`；以及截断/快照/校验行为。
- 全部内置 Provider 与 OAuth 流程（细节见 [`auth.md`](auth.md)）；模型目录、`models.json` 覆盖与
  `update models` 刷新。
- Session v3 持久化/恢复/树/fork/压缩/导出，配置与凭据，崩溃记录，TUI，RPC 错误模型。

### L1 可选内置（保留，边界清晰）

- **MCP**：stdio、Streamable HTTP、OAuth、resources/prompts、sampling/elicitation、exposure 策略。
- **上下文资源**：`AGENTS.md`/`AGENTS.override.md`/`CLAUDE.md`、`SYSTEM.md`/`APPEND_SYSTEM.md`、skills、
  prompt templates、prompt history。
- **QuickJS 插件宿主**：唯一插件运行时，公开 pi-cpp 自有插件 API v0.2（[`plugins.md`](plugins.md)、
  [`plugin-api.md`](plugin-api.md)）；系统 Node 扩展后端与旧 pi 兼容层已移除。
- **packages**（本地目录与 git）、**codemode**（独立 QuickJS worker）、**tool_search** 延迟工具发现。

### L2 冻结兼容（只修 bug，不扩展）

- RPC 线协议中已有命令/事件字段（重命名或删除需评审；脚本与测试同步）。
- 内嵌模型目录快照与各 Provider 适配：上游更新默认不跟进，按需手动引入。
- 兼容读取与迁移：旧 config 键/旧清单键/旧参数保留明确迁移诊断（不静默兼容，不新增兼容层）。
- 历史版本会话（v1/v2）读取迁移继续维护。

### L3 明确不做 / 按需再议

- pi 兼容：旧 pi 扩展 API、虚拟模块表、pi SDK 模块、Node 内置 shim、系统 Node 后端、`packages` npm 源。
- 原生 durable 引擎、chord 跨进程运行时、telemetry 原生引擎、遥测（`enableAnalytics` 等）。
- 与上游 pi 的 parity 对拍门禁、上游更新自动跟进。
- PowerShell 工具（Windows 上 `bash` 通过 WSL/Git Bash 执行）、themes 视觉运行时、ACP 模式、
  远程自更新、远程 packages 市场、bug 上传服务、凭据自动迁移。
- 插件层面的自定义渲染组件/编辑器协议、虚拟模型路由、交互式子进程句柄、worker 线程、插件间通信
  （有真实需求后再以自有协议设计；当前评估与设计草案见
  [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)）。

## 3. 身份与配置

- **User-Agent**：默认 `pi-cpp/<version>`（`pi::ai::identity`）；Provider 强制指定的专用 UA 保持不变。
- **配置根**：Linux/macOS `$XDG_CONFIG_HOME/pi-cpp`（默认 `~/.config/pi-cpp`），Windows
  `%APPDATA%\pi-cpp`；`PI_CPP_AGENT_DIR` 或 `--agent-dir` 覆盖。
- **项目目录**：只识别 `<cwd>/.pi-cpp/`；不读取 `~/.pi/agent`、`~/.config/.pi-cpp` 或项目 `.pi/`，
  不做自动迁移（由用户自行拷贝需要的内容）。
- **项目信任**：`.pi-cpp/` 下的配置与资源（settings、mcp、plugins、skills、prompts、packages、
  `SYSTEM.md`/`APPEND_SYSTEM.md`、`.agents/skills`）受 trust 门控；上下文文件（`AGENTS.md` 等）
  不受门控。规则见 [`project-settings.md`](project-settings.md)。

## 4. 变更规则

1. 新需求先归层：L0 需评审；L1 按需扩展且保持可选；L2 只修 bug；L3 需先更新本文件。
2. 不以“上游有”为理由新增功能；不新增 parity 脚本/门禁。
3. 删除只针对明确不用的项，先列出清单并同步清理测试、夹具、文档与引用。
4. 插件公共契约变更须同步 [`plugins.md`](plugins.md)、[`plugin-api.md`](plugin-api.md) 与
   `tests/test_plugins.cpp`、`tests/rpc_test.py`；旧字段/旧 API 不静默破坏。
5. 文档以当前代码为准：过期说明直接删除或改写，不在用户文档保留历史过程记录（历史见
   [`../CHANGELOG.md`](../CHANGELOG.md)）。

## 5. 已归档的决策

- **2027-01-02**：放弃系统 Node 扩展后端与 pi 兼容；插件只使用内嵌 QuickJS 与 pi-cpp 自有插件 API；
  `packages` 移除 npm 源与 node_modules 安装，仅保留本地目录与 git。
- **2027-01-02**：自有插件 API v0.1 → v0.2（补齐 fs/流式 HTTP/exec 进度与取消/models/executeTool、
  诊断与看门狗收尾）。
- **2027-01-02**：CLI/settings/packages 术语统一为 `plugins`（旧 `extensions` 名称返回迁移错误/诊断）。
- **2027-01-02**：P2 按需演进——RPC `generate_images`/`classify` 异步任务化（`async`/`progress`、
  `media_task_update`、`get_media_task`、`cancel_media`，默认响应形状兼容）；插件协议扩展六方向
  评估后无明确需求，暂不进入 L1（设计草案归档）；建立性能与体积基线（见
  [`performance-baseline.md`](performance-baseline.md)）。
- 具体变更条目见 [`../CHANGELOG.md`](../CHANGELOG.md)。
