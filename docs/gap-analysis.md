# pi-cpp 当前能力与已知限制（2027-01-02）

> 本页替代旧的「对比原版 pi-agent 差距审计」：自 2027-01-02 范围冻结起，pi-cpp 定位为**自有精简
> C++ coding harness**（RPC 为主入口，内嵌 QuickJS + 自有插件 API），上游 pi 仅作历史参考。
> 范围与决策记录见 [`scope.md`](scope.md)；插件契约见 [`plugins.md`](plugins.md)。

## 已具备（自动化覆盖）

| 域 | 现状 | 自动化 |
| --- | --- | --- |
| Agent 内核 | 双循环 steering/follow-up、并行工具、取消、重试、压缩/摘要、run limits、钩子、输出 schema 校验与重试 | `agent`、`evals`、`rpc` |
| 会话 | v3 会话树/投影、fork/clone/import/export、compact/stats、prompt history、上下文文件、skills/prompts | `session`、`core`、`rpc` |
| 工具 | read/write/edit/bash/grep/find/ls、内置 fd/rg、bash 跨平台与截断/取消、codemode（独立 worker）、tool_search/exposure、MCP 工具 | `tools`、`rpc` |
| Provider/AI | 44 provider 模型目录、Overrides/刷新、Completions/Responses/Anthropic/Google/Bedrock/Azure/Cloudflare/llama.cpp/图像/分类器、OAuth/API key/Bedrock/Vertex | `catalog`、`config`、`ai_mock_sse`、`models_refresh`、`rpc` |
| MCP | stdio + Streamable HTTP/SSE、OAuth、resources/prompts、exposure 覆盖、项目信任门控 | `rpc`、`mock_remote_mcp*` |
| 插件 | 内嵌 QuickJS 唯一运行时；`pi-cpp` 模块 v0.2（`definePlugin`、`schema`、`createAbortController`、工具/命令/快捷键/flag/事件/UI/会话/provider/MCP 注册与注销）；显式 `ctx.fs/env/exec/http/models/executeTool/ui/session`（fs 字节/stat/目录操作、http 流式/二进制/取消、exec 取消/输出进度、模型生成/分类、嵌套工具调用）；异步宿主调用（`callAsync` + `plugin.cancel` + 进度事件）；看门狗；TS 剥离与内容寻址缓存；`PI_CPP_PLUGIN_PROFILE` + RPC `get_plugins` + `doctor` `plugins` 检查；`.pi-cpp/plugins` 与 `<agentDir>/plugins` 发现 | `plugins`、`js_*`、`ts_strip`、`rpc_conformance`、`rpc` |
| Packages | settings `packages`（本地目录 + git，`package.json` `"pi-cpp"` 清单，仅支持 `plugins/skills/prompts` 过滤）；原生包 CLI（`pi-cpp-package.json`、目录/归档）；npm 源已移除 | `rpc`（`test_pi_config_cli`、`test_example_plugin_packages`） |
| 接口 | RPC（JSONL 命令/事件流）、print/JSON、TUI（子进程桥接 RPC）、CLI（auth/mcp/sessions/stats/doctor/completion/packages/plugins/import/share/bug/usage/update）、C++ SDK 安装导出 | `rpc`、`rpc_conformance`、`sse`、`keybindings` |

## 已知限制 / 按需后续

- **插件 API（v0.2）**：当前不支持交互式子进程句柄（`ctx.exec` 仅支持启动时一次写入 stdin 与输出
  进度/取消）、worker 线程、自定义渲染组件/编辑器协议、虚拟模型路由、插件间通信与依赖管理；
  这些能力待真实需求出现后以自有协议设计。CLI/settings 已统一为 `plugins` 术语
  （`--plugin`/`--no-plugins`、settings `plugins`、`plugins list|info|validate`、`pi config` 资源类型
  `plugins`；旧 `extensions` 名称返回迁移错误/诊断）。
- **插件实现结构**：`resources/plugins/host_bootstrap.js` 仍为统一宿主 bootstrap（内含部分历史
  通用桥接逻辑），后续可按插件协议裁剪。
- **Packages**：仅本地目录与 git；无 npm registry、无 marketplace/远程分发/自更新；清单与过滤对象
  资源类型统一为 `plugins`/`skills`/`prompts`。
- **真实环境验收**：其余 provider/外部 MCP 的真实账号验收、macOS/Windows 终端实机验收未自动化，
  需要外部凭据/机器时按 [`acceptance-runbook.md`](acceptance-runbook.md) 执行。
- **测试环境**：`rpc` 需要 PTY（无 `/dev/pts` 环境用 `ctest -LE pty` 排除）；`mock_remote_mcp`
  夹具脚本由 Node 运行（仅测试夹具）。
- **明确不做**：`@earendil-works/chord`/durable/telemetry 等 pi 兼容引擎、Node 扩展后端、npm 源、
  PowerShell 工具、目录按需加载、clang-format/clang-tidy 工具链。
