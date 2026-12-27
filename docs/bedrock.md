# Amazon Bedrock 适配器（Phase 2C）

`api: "bedrock-converse-stream"` 实现 AWS Bedrock ConverseStream：
`POST {baseUrl}/model/{urlencoded modelId}/converse-stream`。

## 认证

优先级：

1. `AWS_BEDROCK_SKIP_AUTH=1`：不签名/不发送 Authorization（用于免认证代理）
2. Bearer token：`provider.apiKey`（来自 auth.json/models.json）或环境变量 `AWS_BEARER_TOKEN_BEDROCK`
3. SigV4：`AWS_ACCESS_KEY_ID` + `AWS_SECRET_ACCESS_KEY`（可选 `AWS_SESSION_TOKEN`）

Region 解析顺序：modelId 为 ARN 时的内嵌 region → `AWS_REGION` → `AWS_DEFAULT_REGION` →
baseUrl 标准 endpoint 中的 region → `us-east-1`。

当 `baseUrl` 为空或为标准 `bedrock-runtime*.amazonaws.com` 且显式配置了 region 时，使用
`https://bedrock-runtime.<region>.amazonaws.com`；自定义 `baseUrl` 原样使用。

未找到凭据时返回明确错误；runtime 的 `prompt` 预检也会对 Bedrock 检查 AWS 环境变量/凭据。

## 请求转换

- system prompt 与 system 消息合并为 `system: [{text}]`；Claude 且开启缓存时追加 cachePoint
- 消息：user（text/image）、assistant（text/toolUse/reasoningContent）、连续 toolResult 合并为一个 user 消息
- 图片 `source.bytes` 直接使用 base64 字符串，format 支持 jpeg/png/gif/webp
- tools → `toolConfig.tools[].toolSpec.{name,description,inputSchema.json}`
- `inferenceConfig.{maxTokens,temperature}`
- reasoning → `additionalModelRequestFields`：
  - Claude：adaptive/thinking budget（display=summarized，interleaved-thinking beta）
  - gpt-oss：扁平 `reasoning_effort`
  - OpenAI GPT：嵌套 `reasoning.effort`
  - 其他：按 `thinkingLevelMap`
- 工具调用 ID 按 `[A-Za-z0-9_-]` 清洗并截断到 64；JSON 对象递归删除空 key
- SigV4：AWS4-HMAC-SHA256，签名 host/content-type/accept/自定义头/x-amz-date/x-amz-security-token，
  自定义头中 `authorization`/`host`/`x-amz-*` 被忽略

## 响应解析

- 二进制 `application/vnd.amazon.eventstream` 帧：
  - 校验 total/headers 长度、prelude CRC32、message CRC32
  - 解析 header（类型 0-9），读取 `:message-type`、`:event-type`、`:event-exception-type`
  - 支持事件：`messageStart`、`contentBlockStart`、`contentBlockDelta`、`contentBlockStop`、
    `messageStop`、`metadata`；同时兼容没有 `:event-type` 时 payload 顶层包装键的回退解析
- 流式事件：
  - 文本/推理/工具参数 delta → 对应 StreamEvent，contentBlockStop 结束时触发 `*_end`
  - thinking signature 累加；redactedContent 解码累积字节并在结束时 base64 编码回 signature
  - messageStop stopReason：end_turn/stop_sequence→stop，max_tokens/model_context_window_exceeded→length，
    tool_use→toolUse，其他→error（errorMessage `Provider stopped with: <reason>`）
  - metadata usage：input/output/cacheRead/cacheWrite/cacheWrite1h（cacheDetails ttl=ONE_HOUR）/totalTokens；计算 cost
- 异常帧（exception/error）按类型给出可读前缀：Internal server error / Model stream error /
  Validation error / Throttling error / Service unavailable
- HTTP 错误优先解析 JSON `error.message` / `message` / `Message` / `__type`

## Phase 2C 已知限制（后续 Phase 4 可补）

- 不支持 AWS profile / `~/.aws/credentials` / ECS/IRSA/Web Identity 等完整 SDK 凭据链，仅环境变量与 Bearer
- 不支持自定义 requestMetadata、guardrails、performance config、strict tool schema 降级重试
- Claude error tool result 中的图片拆分后置暂未实现
- Redacted content 按 base64 字符串处理；若未来 Bedrock 返回其它二进制编码需再适配
