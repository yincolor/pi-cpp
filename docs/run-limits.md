# 运行限制与输出 Schema

## `--max-turns <n>`

- 仅接受正整数；非法值在配置加载阶段报错（exit 2）。
- 限制单次 Agent run 内的**模型调用次数**（每次向 provider 发起流式请求计 1 次，包括工具调用后的续轮）。
- 超过限制时不会再发起模型请求，返回合成错误消息：
  `Run limit exceeded: maximum turns (<n>) reached`，run `ok=false`、finish_reason=error。
- 在 RPC/print/json 模式均通过 `AgentOptions.maxTurns` 生效。

## `--max-cost <usd>`

- 仅接受非负数字；非法值配置加载报错（exit 2）。
- 累计每次 assistant 响应的 `usage.cost.total`（provider 报告或模型价格计算）。
- 在下一次模型请求前若累计成本 `>= limit`，停止并返回错误：
  `Run limit exceeded: maximum cost ($<limit>) reached`。
- `--max-cost 0` 会在首次请求前立即触发。
- 注意：单次响应可能使累计成本超过限制；限制是“下一轮前检查”，不做中途中断。

## `--output-schema <json|file>`

- 参数可以是 JSON 字符串（对象）或指向 JSON schema 文件的路径（相对当前 cwd 解析，存在且为普通文件时按文件读取）。
- 非法/非对象 schema 在配置加载阶段报错（exit 2）。
- 适用于一次性 text/json 模式（`-p` / `--mode text` / `--mode json`）；不作用于 RPC/server 持续对话。
- 行为：
  1. 收集最终 assistant 文本块拼接结果；
  2. 必须是合法 JSON，且通过内置 JSON Schema 子集校验（`pi::ai::validateJsonSchema`，支持类型/required/properties/items/enum/anyOf 等）；
  3. 失败时自动发送纠正 user 消息（包含错误说明，要求只返回合法 JSON），最多重试 **2 次**（总计最多 3 次模型调用）；
  4. 最终成功：text 模式按正常逻辑输出最终 JSON 文本；
  5. 最终失败：向 stderr 输出 `Output schema validation failed: <detail>`，text 模式不输出最终答案，退出码 **4**；json 模式事件流已发出，退出码 4。
- 与 `--max-turns`/`--max-cost` 同时使用时，重试轮同样计入模型调用次数与成本。
- 纠正消息不会写入 prompt history 文件（由 runtime 直接调用 agent）。

## 测试

`tests/rpc_test.py::test_run_limits_and_output_schema` 覆盖：
- max-turns=2 触发前限制（2 次模型请求、stderr 错误、exit 1）；
- max-cost=0 首次请求前触发（0 次请求）；
- 非法 `--max-turns`/`--max-cost` exit 2；
- inline/file schema 校验成功并输出 JSON；
- schema 不匹配重试 2 次后 exit 4 且 stdout 为空（共 3 次请求）；
- 非 JSON 响应重试后 exit 4；
- 非法 schema JSON exit 2。

## 已知限制

- 不实现 provider 请求中途成本/ token 中断。
- `--output-schema` 仅校验最终文本，不约束工具调用或以 JSON 模式输出的中间事件；
- 不实现 pi-rust 的完整结构化输出模式（例如自动在 schema 上附加 instruction、限制 agent 工具或 tool_choice），也不把纠正消息持久化到 session。
- max-turns/max-cost 为 CLI 参数，未提供 settings.json 配置项。
