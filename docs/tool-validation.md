# 工具参数校验与工具选择（Agent 核心）

对应上游 `pi-schema` `validateToolArguments` 与 `--tools` / `--exclude-tools` / `defaultTools` 行为。

## 参数 JSON Schema 校验

`src/ai/src/tool_schema.cpp` 提供 `validateToolArguments` / `validateJsonSchema`：

- 支持 JSON Schema 常用子集：`type`（string 或数组）、`properties`、`required`、
  `additionalProperties`（bool 或 schema）、`patternProperties`、`items`（对象或元组）、`enum`、`const`、
  `anyOf` / `oneOf` / `allOf` / `not`、`if` / `then` / `else`、本地 `$ref`
  （`#/$defs/...`、`#/definitions/...`）、`default`（对象缺失属性时按 coercion 模式填充并校验）、
  `minimum` / `maximum` / `exclusiveMinimum` / `exclusiveMaximum`、`minLength` / `maxLength`、
  `pattern`、`format`（`date-time`/`date`/`time`/`email`/`uri`/`url`/`uuid`/`ipv4`/`hostname`，
  未知格式按宽松校验忽略）、`minItems` / `maxItems` / `uniqueItems`、
  `minProperties` / `maxProperties`、`nullable`。
- 与 pi-schema `coerce: true` 对齐的宽松转换：
  - `"42"` → integer/number，整数值 `42.0` → integer
  - 单值 → 单元素数组
  - `"true"` / `"false"` 与 0/1 → boolean
  - 数字/布尔 → string；可解析的 JSON 字符串 → object
  - 未 required 的 `null` 可选属性视为省略
- 校验在 agent 查找工具之后、`beforeToolCall` hook 之前执行；通过校验并转换后的参数才是工具执行与 hook 看到的参数。
- 失败时工具不会执行，agent 向模型返回 `ToolResult.error`：
  ```
  Validation failed for tool "<name>":
    - edits.0.oldText: Expected string, received integer
    - path: Missing required property

  Received arguments:
  { ... }
  ```
- 解码阶段已存在的 `argumentsError` 会包装为 `Invalid arguments for tool "<name>": ...`。
- 未知属性在 `additionalProperties: false` 时报 `Unexpected property`；未解析的本地 `$ref` 只拒绝该路径上的值。
- 已支持 `propertyNames`、`dependentRequired`、`dependentSchemas`、旧 `dependencies`、`contains`/
  `minContains`/`maxContains`、`if/then/else`、`not`、`allOf`/`anyOf`/`oneOf`、`patternProperties`、
  `default`、`format` 及本地 `$ref`。
- 限制：remote `$ref`（未提供预加载外部 schema map）报 `Unresolved reference`；`default` 只在对象
  属性缺失时应用，不递归补全数组元素默认值；未知 `format` 忽略；`unevaluatedProperties/Items` 等
  边缘关键字未实现。

## 工具选择

默认启用内建工具：`read`、`bash`、`edit`、`write`（`grep`、`find`、`ls` 可通过设置或 `--tools` 启用）。
扩展工具与 MCP 工具在未被限制时直接启用（隐藏工具仍由各自 host 跳过）。

- settings `defaultTools`（字符串数组）：
  - 普通名称列表替换默认内建选择（可包含 `grep`/`find`/`ls` 等）。
  - 仅 `+name` / `-name` 列表在默认选择上增删工具；也可增删自定义工具。
  - 空数组关闭所有内建工具；混合普通名与 `+/-` 时先取普通名再按顺序应用修改符。
- CLI：
  - `--tools, -t <list>`：逗号分隔的普通名称/通配模式（`*`）允许列表会替换整个选择
    （包括扩展与 MCP 工具）；仅 `+name,-name` 则从 `defaultTools` 解析结果上增删。
    普通名与 `+/-` 混合、或 `+/-` 项携带 `*` 会报错退出（exit 2）。
  - `--exclude-tools, -xt <list>`：最后应用的拒绝模式列表，可过滤内建、扩展和 MCP 工具。
  - `--no-builtin-tools, -nbt`：移除内建工具，保留扩展与 MCP 工具。
  - `--no-tools, -nt`：移除所有工具；之后的 `--tools` 可覆盖它。
- 工具选择在 `RpcServer` 构建 `AgentOptions.tools` 前应用；`get_available_tools` 不存在，模型请求只收到过滤后的工具定义。
- `bash` 结果现在同时提供与上游对齐的 `structuredContent`：`output`（上限 1 MiB）、`truncated`、
  可选 `full_output_path`/`full_output_error`、`exit_code`、`wall_time_seconds`；其他工具已有
  `details`（read/edit/bash/grep/find/ls）与 read/MCP/扩展的 `structuredContent` 支持；read 按当前模型
  `input` 输出 `imageUnsupportedByModel`，工具执行 cwd 跟随当前会话/上下文。
- `tool_search` / deferred / codemode exposure 已实现（MCP lazy 与动态 `tools/list_changed` 刷新、
  扩展工具动态激活已接入）；核心已内置独立 `codemode` JS 工具（worker、store、settings），MCP 默认
  exposure 为 `codemode`；`defaultTools` 中 `+name` 启用当前不存在的扩展工具不会延后生效；`tool_search`
  加载状态持久化到 session custom entry。
