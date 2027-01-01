# 扩展事件与拦截钩子

QuickJS 扩展通过 `pi.on(event, handler)` 订阅事件；宿主机按事件逐个 `await` 处理器。
事件对象 `event.type` 由宿主设置。处理器抛错会记录诊断（`[extName] event handler error`）
并继续执行其他扩展。

## 已接入事件

### 观察型（异步投递，不阻塞 Agent/RPC）

- `session_start`（payload：`reason`、`sessionId`、`cwd`、`sessionFile?`、`sessionName?`）
- `session_shutdown`（同上）
- Agent 事件：`agent_start`/`agent_end`、`turn_start`、
  `message_start`/`message_update`、
  `tool_execution_start`/`tool_execution_update`/`tool_execution_end`
- `message_end` 与 `turn_end` 为同步钩子（见下），不再走异步观察投递
- `tool_execution_*` 等 payload 与 RPC 事件同构
- `model_select`（`model`/`previousModel` 为完整模型对象，`source` 为 `set`/`cycle`/`restore`；
  与上游同名同形状）与 `thinking_level_select`（`level`/`previousLevel`）；
  `model_changed`/`thinking_level_changed` 保留为 RPC/兼容别名
- `project_trust`（`cwd`；启动/reload 时在 `session_start` 之后异步投递一次；handler 可调用
  `ctx.ui.*`，未应答的对话框由 shutdown 解除。此前在 `session_start` 前投递，与同步 hook 及后续
  同步 dispatch 死锁——扩展 handler 中任何 `await ctx.ui.*` 都会卡死 RPC 命令循环）。
  注意：pi-cpp 在加载扩展前已解析项目信任，该事件的返回值不会回溯放行本轮资源，
  仅作观察用途
- `provider_stream_event`（`provider`/`api`/`model`/`data`；data 为归一化后的流事件 JSON）
- `after_provider_response`（`status`；当前 status 为 200/0 近似值，headers 为空）
- 任意自定义事件（`PiExtHost::emitEvent`）

### 拦截/变换钩子（同步往返，可修改结果）

- `input`：`{type:"input", text, source}`，返回 `{action:"continue"|"transform", text?, images?}`
  或 `{action:"handled"}`；RPC prompt 在展开前调用。
- `tool_call`：`{type:"tool_call", toolCallId, toolName, input}`；处理器可原地修改
  `event.input`（变更会被应用），或返回 `{block:true, reason, terminate?}` 阻止执行。
- `tool_result`：`{type:"tool_result", toolCallId, toolName, input, content, details?,
  structuredContent?, isError}`；返回 `{content?, details?, isError?, terminate?}` 修改结果
  （替换 `content` 且未返回 `structuredContent` 时丢弃结构化内容；`details`/`isError` 支持）。
- `before_provider_request`：`{type, payload}`；`payload` 为请求描述
  （provider/model/api/systemPrompt/maxTokens/temperature/reasoningEffort/sessionId/
  tools/messages）；处理器直接返回替换后的 payload（C++ 侧回写 `systemPrompt`、`maxTokens`、
  `temperature`、`reasoningEffort`（支持 null 清除）、`messages`、`tools`）。
- `before_provider_headers`：处理器原地修改 `event.headers`（字符串值，删除键置 `null`），
  修改后的 headers 应用于本次 provider 请求。
- `context` / `context_with_system`：返回 `{messages}` 可替换本轮上下文消息。
- `before_agent_start`：`{type, prompt}`，返回 `{systemPrompt}` 覆盖本轮 system prompt
  （RPC prompt 与 one-shot 均触发）。
- `message_end`：`{type, message}`；可按相同 role 返回 `{message: replacement}`，替换后的消息进入
  Agent 状态、后续请求、RPC `message_end` 与 session 持久化。
- `turn_end`：boundary 事件（`turnIndex`/`message`/`toolResults`/`outcome`/`messageEntryId`/
  `toolResultEntryIds`/`entries`/`continue`/`context`）；可返回 `{entries?: SessionBoundaryDraft[],
  continue?: boolean}`。草稿支持 `custom`/`custom_message`/`context_edit`/`compaction`，提交时
  持久化并发出 `entry_appended`；`continue:true` 且上下文可继续时会自动发起下一轮 agent run。
- `agent_before_settle`：boundary 事件（`outcome`/`entries`/`continue`/`context`）；可提交草稿或
  请求继续一轮。
- `user_bash`：`{type, command, cwd, excludeFromContext}`；返回 `{result:{output, exitCode?,
  cancelled?, truncated?, fullOutputPath?, fullOutputError?}}` 替换执行结果；返回 `{operations}`
  自定义执行器目前会报错（仅支持 `{result}`）。
- `resources_discover`：`{type, cwd, reason}`；返回 `{skillPaths?, promptPaths?, themePaths?}`，
  宿主在 startup/reload 时同步调用并重新加载 skills/prompt templates。
- `ui_prompt_start` / `ui_prompt_end`：阻塞式 `ctx.ui.select/confirm/input/editor` 前后异步发出，
  含 `reason:"ui_prompt"`、`kind`、可选 `title`。
- `session_before_switch`：`new_session`（reason=`new`）与 `switch_session`（reason=`resume`）
  前触发；返回 `{cancel:true}` 取消；`new_session` 还可返回 `disposition`。
- `session_before_fork`：`fork`（position=`before`）与 `clone`（position=`at`）前触发；
  返回 `{cancel:true}` 取消。
- `session_before_tree`：`switch_leaf` 前触发，preparation 含 `targetId`/`oldLeafId`/
  `commonAncestorId`/`entriesToSummarize`（原始会话 entries）/`userWantsSummary`/
  `customInstructions`/`replaceInstructions`/可选 `label`；返回 `{cancel:true}` 取消，
  可覆盖 `customInstructions`/`replaceInstructions`/`label`，或在 `userWantsSummary` 时返回
  `{summary:{summary, details?, usage?}}` 使用扩展摘要（标记 `fromExtension`/`fromHook`）。
- `session_tree`：tree 切换完成后发出，含 `newLeafId`/`oldLeafId`、可选 `summaryEntry` 与
  `fromExtension`。
- `session_before_compact`：手动 `/compact` 与自动压缩前触发，含 `preparation`、`branchEntries`、
  `customInstructions`、`reason`、`willRetry`；可返回 `{cancel:true}`，或返回
  `{compaction:{summary, firstKeptEntryId?, tokensBefore?, details?, usage?}}` 使用扩展生成的摘要
  与 compaction 切点（`fromExtension` 标记）。
- `session_compact`：压缩完成后发出。
- `session_compact_failed`：压缩取消/中止/失败时发出，含 `reason`、`aborted`、`willRetry`、
  `fromExtension`、可选 `errorMessage`。
- 通用事件：返回最后一个非 undefined 结果（观察用）。

## 尚未接入（后续）

`user_bash` 自定义 `operations` 执行（当前明确报错，仅支持 `{result}`）、`tool_execution_*` 的额外
嵌套事件、tree label/rename UI、extension storage/packages API，以及 `provider_stream_event` 的真实
provider 原始 wire payload（当前为归一化流事件）。`session_start(reason=reload)` /
`session_shutdown(reason=reload)`、`session_before_switch/fork/tree/compact`、`session_compact`、
`session_compact_failed` 与 `session_tree` 均已接入。

UI 交互（`ctx.ui.*`）不属于事件，仍通过 RPC `extension_ui_request` /
`extension_ui_response` 往返，详见 [`pi-extensions.md`](pi-extensions.md)。
