# `/reload` 热重载

在会话空闲时重新加载 settings、system prompt/context files、skills、prompt templates、plugins 与
MCP servers，并刷新当前模型/provider 的认证信息。

## 触发方式

- RPC 命令：`{"id":"1","type":"reload"}`，成功返回 `{"type":"response","command":"reload","success":true}`
- Prompt 内建斜杠命令：`/reload`（精确匹配，前后不带参数），本地处理并返回
  `{"type":"response","command":"prompt","success":true,"data":{"disposition":"handled"}}`；
  不会发送给模型。扩展同名命令不覆盖内建 `/reload`。

忙碌时拒绝重载：

- Agent 运行时：`Wait for the current response to finish before reloading.`
- 压缩中：`Wait for compaction to finish before reloading.`
- 扩展命令执行中：`Wait for active extension commands to finish before reloading.`

## 重载内容

1. **Settings**
   - 保留当前 `projectTrusted`（`reload` 不重新判定 trust）；重新读取用户 settings
     （配置目录）与受信任项目的 `.pi-cpp/settings.json`、
     `.pi-cpp/settings.json`，保持当前 `projectTrusted` 不变。
   - 重新应用 settings 键：`systemPrompt` 相关文件、context files、`defaultTools`、`shellPath`/`shellCommandPrefix`、
     `images.autoResize`/`images.blockImages`、`compaction`/`compaction.modelOverrides`、
     `branchSummary.*`、`retry`/`autoRetry`、`enabledModels`/`disabledProviders`、
     `modelThinkingLevels`/`patternThinking`/`thinkingBudgets`、`httpProxy`/`httpIdleTimeoutMs`、
     `transport`、资源数组（`plugins`/`skills`/`prompts` 及排除项，`plugins` 对应 `plugins/` 目录发现）、
     `steeringMode`/`followUpMode`。
   - 重新加载认证与模型注册表；当前 provider/model 的 API key、headers、baseUrl、OAuth token 刷新，
     但**不切换当前模型选择**。

2. **Resources**
   - 重新发现 skills 与 prompt templates（含 CLI 路径与排除模式），`get_commands` 立即生效。
   - 重新计算 system prompt sections，并更新/持久化新的 system message；下一次模型请求使用新内容。

3. **Plugins**
   - 向旧插件宿主派发 `session_shutdown`（`reason: "reload"`），销毁旧 `PluginHost`，重新扫描插件目录、
     包资源与显式路径并加载新插件（TS 转译/字节码缓存命中时复用）。
   - 新插件工具/命令/快捷键/flag 立即生效；更新 Agent 钩子与工具集合；新宿主就绪后派发
     `session_start`（`reason: "reload"`），并重新执行 `resources.discover`。

4. **MCP**
   - 重建 `McpHost`，重新读取 `mcp.json`（含受信任项目配置）并连接服务器；
     新增/移除 MCP 工具及 deferred/tool_search 暴露随之刷新。

## 工具刷新语义

- `/reload` 启用 `defaultTools` 新加入的工具；从 `defaultTools` 删除的工具不会停用（保持 active）。
- 当前 active 工具在重载后继续保留（只要仍然存在且未被排除）。
- 已移除/不再存在的工具会从 Agent 移除；新注册扩展/MCP direct 工具自动启用。
- CLI 覆盖在重载后继续生效：
  - `--tools` 纯名称/通配符 allowlist：按 allowlist 重新过滤，不保留 allowlist 之外的旧工具；
  - `--tools +name/-name` modifiers：应用到重载后的设置，`-name` 保持移除；
  - `--exclude-tools/-xt`：始终最后应用；
  - `--no-tools`：清空全部工具；
  - `--no-builtin-tools`：移除内建工具。
- `tool_search` 仍在存在 deferred/codemode 工具时自动启用，除非被显式排除。

## 测试

`tests/rpc_test.py::test_reload_hot_reload` 覆盖：

- 初始 SYSTEM.md、skill/prompt 命令与工具集合；
- 修改 settings `defaultTools`（新增 `grep`、移除 `read`，验证 `read` 保留且 `grep` 启用）、
  `steeringMode`、新增 skill/prompt/plugin 后 `reload`；
- 下一轮模型请求包含新 system prompt、新 skill index、新工具；
- 调用重载后的扩展工具 `ext_echo`；
- 修改 SYSTEM.md 后通过 prompt `/reload` 本地重载，不触发模型请求，下一轮请求包含新内容。

## 已知限制

- `reload` 现在重新读取 packages、builtin 扩展开关、themes 路径/排除与 keybindings.json（含诊断），并应用于后续工具/资源；TUI 主题与键位运行时子系统仍缺（明确不做 themes 渲染）。
- 内建工具执行 cwd 跟随当前会话/上下文 cwd；切换会话后无需重启进程。
- 不重新执行 CLI session 参数解析；会话、cwd、sessionId 保持不变。
- `transport`/`websocketConnectTimeoutMs` 会重新读取并应用到后续请求（Codex Responses 支持 WebSocket；
  其他协议仍走 SSE）。
- 重载 settings 解析失败沿用加载期的 stderr 诊断与默认回退；不提供结构化诊断事件。
- 插件事件 `session.end` / `session.start`（宿主 `session_shutdown` / `session_start`）在 reload 时
  分别带 `reason: "reload"`；旧插件实例不会收到重载后的新事件。
