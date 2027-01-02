# 能力与已知限制

本页汇总 pi-cpp 当前已实现的能力范围与明确限制，作为 [`README.md`](../README.md) 与各模块文档的
单一汇总页。模块架构见 [`architecture.md`](architecture.md)，范围决策见 [`scope.md`](scope.md)。

## 1. 已具备能力

| 域 | 现状 | 自动化覆盖 |
| --- | --- | --- |
| Agent 内核 | steering/follow-up 双循环、并行工具、取消、自动重试、压缩/分支摘要、run limits、工具/消息/上下文/Provider 钩子、输出 schema 校验与重试、嵌套工具调用 | `agent`、`evals`、`rpc` |
| 会话 | Session v3 树/投影、fork/clone/import/export、compact/stats、标签、prompt history、上下文文件、skills/prompts、`@file` 附件 | `session`、`core`、`rpc` |
| 工具 | `read`/`write`/`edit`/`bash`/`grep`/`find`/`ls`、随包分发的 `rg`/`fd`、跨平台 bash、截断/取消、codemode（独立 QuickJS worker）、tool_search/exposure、媒体工具 | `tools`、`rpc` |
| Provider/AI | 内嵌模型目录（44 provider）、`models.json` 覆盖与刷新、OpenAI Completions/Responses、Codex、Anthropic、Google GenAI/Interactions/Vertex、Azure、Bedrock、Mistral、Cloudflare、llama.cpp、pi-messages、OAuth/API key/环境/命令凭据、图像与分类模型 | `catalog`、`config`、`ai_mock_sse`、`models_refresh`、`rpc` |
| MCP | stdio + Streamable HTTP、OAuth、resources/prompts/sampling/elicitation、动态刷新、lazy、缓存、exposure、项目信任门控、CLI | `rpc`、`mock_remote_mcp*` |
| 插件 | 内嵌 QuickJS 唯一运行时；`pi-cpp` 模块 v0.2（`definePlugin`、`schema`、`createAbortController`、工具/命令/快捷键/flag/MCP/provider/事件注册与查询、消息注入）；`ctx.fs/env/exec/http/models/executeTool/ui/session`；异步宿主调用（`callAsync` + `plugin.cancel` + 进度事件）；看门狗；TS 类型剥离与内容寻址缓存；发现与诊断（`plugins` CLI、`get_plugins`、`doctor`） | `plugins`、`js_*`、`ts_strip`、`rpc_conformance`、`rpc` |
| Packages | settings `packages`（本地目录 + git，`package.json` `"pi-cpp"` 清单，`plugins/skills/prompts` 过滤）；原生包 CLI（`pi-cpp-package.json`、目录/归档） | `rpc`（`test_pi_config_cli`、`test_example_plugin_packages` 等） |
| 接口 | RPC（JSONL 命令/事件流）、print/JSON、TUI（RPC 子进程）、CLI 子命令（`auth`/`mcp`/`sessions`/`stats`/`doctor`/`completion`/`packages`/`plugins`/`config`/`import`/`share`/`bug`/`usage`/`update`）、C++ SDK 安装导出 | `rpc`、`rpc_conformance`、`api_docs`、`sse`、`keybindings` |

## 2. 已知限制

- **真实外部服务验收**：除本地 mock/部分实机记录外，其余 Provider 与外部 MCP/OAuth 的真实账号验收
  需要外部凭据；macOS/Windows 终端实机验收未自动化。执行方式见
  [`acceptance-runbook.md`](acceptance-runbook.md)。
- **平台**：CI 覆盖 Linux 全量与 Windows MSVC portable；macOS 保留可移植代码与内置 arm64 `fd`/`rg`，
  但已移出 CI 且无安装包。Windows 不运行依赖 POSIX shell 的 `tools`/`plugins`/`rpc` 集成测试；
  Windows 上 `ctx.exec` 走 `_popen`（无进度/取消/超时中断）。
- **测试环境**：`rpc` 需要 PTY（无 `/dev/pts` 时用 `ctest -LE pty` 排除）；`mock_remote_mcp*` 夹具
  脚本由 Node 运行（仅测试依赖，不是运行时依赖）。
- **插件 API**：不提供 Node 内置模块或 `node_modules` 依赖安装、pi SDK/旧扩展 API 兼容、自定义渲染
  组件/编辑器协议、虚拟模型路由、交互式子进程句柄（`ctx.exec` stdin 仅启动时写入一次）、worker
  线程、插件间通信（评估与设计草案见 [`plugin-protocol-extensions.md`](plugin-protocol-extensions.md)）。
  插件以用户权限运行，无安全沙箱；项目插件受项目信任门控。详见
  [`plugin-api.md`](plugin-api.md) 与 [`plugins.md`](plugins.md) §7。
- **插件宿主内部**：`resources/plugins/host_bootstrap.js` 已裁剪为自有 API 所需的扩展注册表、工具/
  命令/快捷键调用、事件/钩子分发与 `user_bash` 操作句柄；标准全局由 `resources/plugins/runtime_prelude.js`
  提供（无 `Buffer`/`process`/`require`/`fetch`/`global` 等 Node/旧兼容全局）。旧渲染/补全/编辑器/
  虚拟模型桥接已移除，对应 RPC 命令返回确定性默认值。公共契约仍仅限 `pi-cpp` 模块、`api` 与 `ctx`。
- **Packages**：仅本地目录与 git；npm 源已移除；无 marketplace、远程分发或自更新。
- **TUI**：行式渲染；不提供主题/键位运行时、全屏 overlay/坐标焦点、鼠标富交互；`/settings` 为行式
  列表；`/resume` 选择器为基础编号列表。
- **模型目录**：全量内嵌（约 5.8 MB，`--list-models` 峰值约 24 MB），暂不按需裁剪加载。
- **媒体工具**：RPC `generate_images`/`classify` 由后台 worker 执行，支持 `async` 任务、事件、
  `get_media_task`/`cancel_media` 与默认兼容响应；provider 无增量进度回调（事件仅状态/耗时），
  任务结果仅保存在内存，插件 `ctx.models` 桥仍为同步调用；图像/分类模型需通过 `models.json` 或
  内置目录配置。详见 [`media-tools.md`](media-tools.md)。
- **文档/工具链**：不做 PowerShell 工具（Windows `bash` 走 WSL/Git Bash）、clang 格式化/静态检查
  工具、bug 上传、遥测、远程自更新。

## 3. 明确不做（L3）

见 [`scope.md`](scope.md) §2 L3：pi 兼容层与 Node 扩展后端、durable/chord/telemetry 引擎、
parity 对拍、远程 marketplace/上传服务等。
