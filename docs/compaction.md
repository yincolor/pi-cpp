# 上下文压缩与分支摘要

本文件记录 pi-cpp 的 LLM 驱动压缩、overflow/length 恢复与 branch summary 基础设施，
对应 pi 1.11 `packages/coding-agent/src/core/compaction/`。

## 摘要生成

- 摘要请求不经过 Agent 状态/事件，直接使用当前 `ProviderConfig` + `Model` 调用 `StreamClient`：
  - system prompt：`You are a context summarization assistant...`
  - user prompt：`<conversation>...</conversation>`，如有前次摘要附加
    `<previous-summary>...</previous-summary>`
  - 初始摘要使用 `SUMMARIZATION_PROMPT`；已有摘要时使用更新版 `UPDATE_SUMMARIZATION_PROMPT`
  - 自定义指令以 `Additional focus: ...` 追加
  - 推理模型沿用当前 thinking level；继承 `thinkingBudgets`；不发送工具
  - 长 tool result 在序列化时截断到 2000 字符，thinking 块不参与序列化
- 摘要失败处理：Error -> `Summarization failed: <message>`；Length ->
  `Summarization failed: generation hit the token cap and the summary is incomplete`；
  输出含 toolCall -> `Summarization attempted to call a tool`。
- 摘要 usage（input/output/cacheRead/cacheWrite/totalTokens/cost）写入 compaction entry 的
  `usage`，`get_session_stats` 已将其计入总用量与费用。

## 切点、文件追踪与 split turn

- `prepareCompaction` 基于活动上下文投影计算 cut point；支持：
  - 保留最近 `keepRecentTokens`、跳过 tool result 边界
  - recovery omission suffix：当 cut 后仅包含被省略的 assistant attempt/context_edit 时推进
    kept 边界，使 overflow 恢复可以压缩被放弃的输入
  - split turn：cut 落在 assistant 回复时回溯到当前 user turn 起点，分别生成 history summary
    与 turn-prefix summary，并合并为 `**Turn Context (split turn):**` 段落
- 文件追踪：从 `read`/`write`/`edit` 工具调用参数 `path` 累积，继承上一轮 pi 生成的
  compaction `details` 中的 `readFiles`/`modifiedFiles`（`fromHook` 除外）；摘要末尾附加
  `<read-files>` / `<modified-files>`，同时写入 `details`。
- 确定性提取式摘要仍保留为 `defaultCompactionSummary` 回退（无 LLM 时或测试调用）。

## Compaction 流程

- 手动 `compact` RPC：在后台线程执行，发送 `compaction_start` (reason `manual`) -> LLM 摘要 ->
  追加 compaction entry -> 重建上下文 -> 发送 `compaction_end` (reason `manual`, result 含 summary、
  firstKeptEntryId、tokensBefore、estimatedTokensAfter、usage、details) -> 返回 RPC response；
  执行期间可接收 RPC `abort`（取消摘要请求并发出 `aborted=true` 的 `compaction_end` 与
  `session_compact_failed`）。`session_compact_failed` 也在取消/失败/错误路径发出，包含
  `reason`/`errorMessage?`/`aborted`/`willRetry`/`fromExtension`。
- 自动阈值压缩：上下文估算超过 `contextWindow - reserveTokens` 时以 reason `threshold` 执行
  同一流程，`willRetry=false`。
- compaction entry 保留 `systemMessage` checkpoint；`Usage`/`details` 可按需缺省。

## Overflow / Length 恢复

- 使用 `pi::ai::isContextOverflow`（错误消息模式、silent usage 溢出、零输出 length stop）与
  `isRecoverableLength`（length stop 且 output < 模型原始 maxTokens）。
- 恢复顺序与上游一致：
  1. 完成当前 assistant 响应持久化与 `agent_end`
  2. 对错误/length 的未完成 attempt：追加 `context_edit` omission（`replacement: null`）并
     从 agent 内存上下文移除 failed assistant
  3. 以 reason `overflow`、`willRetry=true` 执行 LLM compaction
  4. `agent_->continueRun()` 发起一次 fresh retry
- 已完成的响应（stopReason `stop` 但 usage 溢出）执行 overflow compaction 但保留响应、不重试。
- 最多恢复一次；再次溢出时发送 `compaction_end` errorMessage：
  - `Context overflow recovery failed after one compact-and-retry attempt. Try reducing context or switching to a larger-context model.`
  - `Truncated response recovery failed after one compact-and-retry attempt.`
- 压缩失败输出 `Context overflow recovery failed: <message>` / `Auto-compaction failed: <message>`；
  请求 abort 时 `aborted=true` 且无 errorMessage。
- 自动重试不会接管被识别为 context overflow/recoverable length 的错误。

## Branch summary

- `prepareBranchSummary(store, oldLeafId, newLeafId, tokenBudget)`：查找最深公共祖先，收集被
  放弃分支上的 entries（不停止在 compaction 边界），从新到旧按 token budget 选取消息；
  继承 `branch_summary.details` 文件列表并处理 `context_edit`。
- `buildBranchSummaryPrompt(prep, customInstructions, replaceInstructions)`：序列化分支对话，
  支持追加或替换指令。
- `SessionStore::appendBranchSummary(fromId, summary, details, usage, fromHook)` 持久化
  `details`/`usage`/`fromHook`；`buildContext` 会投影为 branch summary user 消息（带 preamble）。
- RPC `switch_leaf` 已接入完整 branch summary 流程：按上游规则解析目标 leaf（选中 user/custom
  message 时移到 parent 并返回 `editorText`），准备公共祖先与被放弃分支 entries，触发
  `session_before_tree`（可取消、自定义 `customInstructions`/`replaceInstructions`/`label`，或返回
  `summary` 对象），随后用当前模型生成摘要（token budget = `contextWindow - branchSummary.reserveTokens`），
  将 `branch_summary` 挂在目标位置并发出 `session_tree` 事件。
- TUI `/tree` 选择条目后显示「Summarize branch?」选择器（`No summary` / `Summarize` /
  `Summarize with custom prompt`），支持自定义摘要指令输入；`branchSummary.skipPrompt=true` 时
  直接切换不询问。切换完成后应用返回的 `editorText`（若有）到输入框。
- 限制：RPC `switch_leaf` 的摘要 LLM 调用在主循环同步执行，生成期间不能即时处理 `abort`
  （与手动 `/compact` 相同）。

## Extension compact 与摘要重试

- `session_before_compact` 返回 `{compaction:{summary, firstKeptEntryId?, tokensBefore?, details?, usage?}}`
  时优先使用 `firstKeptEntryId`/`tokensBefore`（缺省沿用 preparation 值），并标记 `fromExtension`；
  返回 `{cancel:true}` 时发出 abort 的 `compaction_end` 与 `session_compact_failed`。
- 摘要 LLM 调用复用 `settings.retry` 的 `enabled/maxRetries/baseDelayMs/maxAgentDelayMs`：可重试
  错误会发出 `summarization_retry_scheduled`、`summarization_retry_attempt_start`
  （`source:"compaction"` + `reason`）与 `summarization_retry_finished`；退避可被 cancel/abort 中断。

## 已知限制

- 手动 `compact` 已后台化，可被 `abort` 取消并 join；shutdown 会取消并等待压缩线程结束。
- 摘要 LLM 调用（手动/自动压缩与 branch summary）已强制 per-request `cacheRetention=none`
  并使用独立 fresh sessionId，避免写入/复用 prompt cache。
- `compaction.modelOverrides` 已解析并作用于 token 阈值；上游没有 branchSummary 模型覆盖
  设置，branch summary 固定使用当前 active model（不使用 `compaction.modelOverrides`）。
- overflow 时更多 `<per-model>` 特化细节按需补充。
- Branch summary 已接入 RPC `switch_leaf` 与 TUI `/tree` 交互式导航（摘要/自定义指令/跳过提示）。
