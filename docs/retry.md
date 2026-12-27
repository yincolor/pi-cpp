# 自动重试（Agent 级）

pi-cpp 的 Agent 级自动重试对齐原版 pi 1.11 的行为：在低层 agent run 以可重试错误结束后，
由 session/runtime 层决定是否等待退避并再次运行 agent，而不是修改底层 provider 适配器重试。

## 设置

`settings.json`：

```json
{
  "retry": {
    "enabled": true,
    "maxRetries": 3,
    "baseDelayMs": 2000,
    "maxAgentDelayMs": 60000,
    "provider": {
      "timeoutMs": 120000,
      "maxRetries": 0,
      "maxRetryDelayMs": 60000
    }
  }
}
```

- `enabled`：默认 true；RPC `set_auto_retry` 会同步更新该值（仅当前进程）。
- `maxRetries`：默认 3；首次请求不计入重试次数。
- `baseDelayMs`：默认 2000；第 n 次重试延迟为 `baseDelayMs * 2^(n-1)`。
- `maxAgentDelayMs`：默认 60000；单次退避延迟上限。
- `provider.maxRetries`：默认 0（不重试）；`provider.maxRetryDelayMs`：默认 60000（0 关闭上限）；
  `provider.timeoutMs`：大于 0 时作为请求超时。

## Provider 级重试（HTTP 请求内）

`StreamClient` 对尚未向调用方发出任何内容前的 HTTP/传输失败执行 provider 级重试，语义对齐
pi-ai `retryProviderRequest`：

- 可重试状态：`408`、`409`、`429`、`>=500`；无 HTTP 状态的传输错误也可重试。
- `x-should-retry: true/false` 可强制/禁止重试。
- 延迟优先级：`Retry-After-Ms` → `Retry-After`（秒数或 HTTP-date）→ 指数退避
  `min(0.5 * 2^retryIndex, 8) 秒 * (1 - random*0.25)`。
- 服务端要求延迟超过 `provider.maxRetryDelayMs`（默认 60s）时立即失败，错误包含
  `Server requested <N>s retry delay (max: <M>s). <provider error>`；`0` 表示不限制。
- 重试等待可被 abort/cancel 中断；`onResponse` 仍会先收到失败响应的状态/头。
- 流已开始输出后发生的错误不做 provider 级重试，交由 Agent 级重试策略处理。

## 可重试判定

`pi/ai/retry` 使用与 pi-ai `retry.ts` 一致的两阶段分类：

1. 先排除不可重试的配额/账单/订阅上限错误（如 `insufficient_quota`、`billing`、`quota exceeded`、
   `GoUsageLimitError`、Google AI Ultra allowance/plan 错误等）。
2. 再匹配瞬态错误（overloaded、rate limit、429/5xx 状态码、连接重置/超时、stream ended without、
   `provider finish_reason: error`、`schema_enforcement_failed` 等）。

`agent_end` 的 `willRetry` 在可重试错误且仍有预算时为 `true`。

## 事件与流程

发生一次自动重试时：

1. 失败的低层 run 正常发出 `agent_end`（`willRetry: true`）。
2. 发出 `auto_retry_start {attempt, maxAttempts, delayMs, errorMessage}`。
3. 将失败的 assistant 尝试从模型上下文投影中省略：
   - agent 内存消息移除该失败 assistant；
   - 若启用 session 持久化，在 session JSONL 追加
     `context_edit {targetId: <失败 assistant entry id>, replacement: null}`，并发出
     `entry_appended` 事件；原始失败记录仍保留在 session 历史中。
4. 可中止地等待 `delayMs`；随后用 `agent.continue()` 等价的 `continueRun()` 发起下一次低层 run。
5. 后续成功：发出 `auto_retry_end {success: true, attempt}`。
6. 重试耗尽或遇到不可重试错误：
   发出 `auto_retry_end {success: false, attempt, finalError}`。
7. `abort_retry` 取消正在等待的退避：
   发出 `auto_retry_end {success: false, attempt, finalError: "Retry cancelled"}`，
   `agent_settled.aborted` 保持 false；`abort` 会同时取消退避并将本次结束视为 aborted。
8. 全程结束后发出唯一一次 `agent_settled`。

## 覆盖范围

- RPC 模式 `prompt`（含扩展命令返回的 prompt）与一次性 `--mode json` / `--mode text`（`-p`）共享同一重试循环。
- 非 session 模式同样会省略失败尝试并重试；只没有 `context_edit` 持久化记录。

## 摘要/压缩重试

`session_before_compact` 之外的默认摘要 LLM 调用复用同一 `settings.retry` 策略（`baseDelayMs`/
`maxAgentDelayMs` 上限，abort/cancel 可中断退避）：

- 每次待重试前发出 `summarization_retry_scheduled {attempt, maxAttempts, delayMs, errorMessage}`；
- 退避结束后发出 `summarization_retry_attempt_start {source:"compaction", reason}`；
- 最终成功/失败/中止后发出一次 `summarization_retry_finished`。

手动 compact 在后台线程运行，RPC `abort` 会取消摘要请求并等待线程收尾；失败/取消发出
`session_compact_failed`。

## 已知限制

- provider 级重试目前仅覆盖流式聊天请求（图像/分类器等一次性 API 仍走各自简化实现）；
  摘要请求使用 provider 级重试 + 摘要级重试两层。
- LLM 驱动的 compaction 与 overflow recovery 已接入（自动压缩/恢复会发送对应 compaction 事件），
  摘要 retry 细粒度事件已实现。
- 当前失败错误路径不执行工具，因此省略逻辑只处理失败 assistant 消息；若未来在工具结果后发生可重试错误，
  需要同步省略其 tool results（上游已处理）。
- 重试期间不会重新解析配置或切换 provider 凭据。
