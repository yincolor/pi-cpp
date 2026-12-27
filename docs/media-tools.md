# 图像生成与分类模型：RPC 与 Agent 工具

对应 `pi::ai::generateImages` / `pi::ai::classify`（见 `docs/auth.md` 的“图像生成与分类模型”），
pi-cpp 在其上提供：

- RPC 命令（`--mode rpc`）：`generate_images`、`classify`
- Agent 工具：`generate_images`、`classify`（仅当配置了对应类型模型时注册）

模型来源与聊天模型一致：`models.json` / `models-store.json` 中 `type` 为 `"image"` 或
`"classifier"` 的条目；provider 的 `apiKey` / `headers` / `env` 走既有凭据与配置解析。
`disabledProviders` 中的 provider 会被跳过。

## 模型选择

RPC 与工具都支持以下参数：

- `provider`（可选）：provider id。
- `model`（可选）：模型 id；当 `provider` 为空时也接受 `provider/id` 形式。
- 两者都省略：选择该类型第一个未禁用模型。
- 只给 `provider`：选择该 provider 下第一个该类型模型。
- 只给 `model`：在全部模型中按 id + 类型查找。

找不到模型、模型类型不匹配（例如把 chat 模型传给 `generate_images`）或未配置该类型模型时，
返回明确错误（RPC `success:false` / 工具 `isError:true`）。

## RPC：`generate_images`

请求字段：

```json
{
  "id": "1",
  "type": "generate_images",
  "provider": "gateway",
  "model": "gateway-image",
  "prompt": "draw a cat",
  "input": [
    {"type": "text", "text": "extra instructions"},
    {"type": "image", "data": "<base64>", "mimeType": "image/png"}
  ],
  "aspectRatio": "1:1",
  "size": "1K",
  "sessionId": "optional",
  "metadata": {"trace": "x"},
  "timeoutMs": 60000
}
```

- `prompt` 会先转换为一个 text 输入块；`input` 是可选内容块数组（顺序拼接在 `prompt` 后）。
  两者至少提供一项。
- `sessionId` 省略时使用当前会话 id（`--no-session` 时使用运行时 session id）。
- 成功响应 `data` 为 `assistantImagesToJson`：`api`、`provider`、`model`、`output`（text/image
  内容块）、`responseId?`、`usage?`、`stopReason`、`errorMessage?`、`timestamp`。
- 失败（模型未找到、请求前校验、HTTP/协议错误、abort）返回 `success:false` 与 `error` 文本。

示例：

```json
{"type":"generate_images","id":"1","prompt":"draw a cat","model":"media-image"}
```

## RPC：`classify`

请求字段：

```json
{
  "id": "2",
  "type": "classify",
  "provider": "gateway",
  "model": "gateway-decision",
  "context": {
    "state": {"message": "great"},
    "images": [{"type": "image", "data": "<base64>", "mimeType": "image/png"}],
    "questions": {
      "cat": {
        "type": "choice",
        "instructions": "Is this approval or correction?",
        "criteria": {"approval": "Positive", "correction": "Negative"}
      },
      "sat": {
        "type": "score",
        "instructions": "Satisfaction",
        "criteria": ["low", "medium", "high"]
      },
      "ok": {
        "type": "bool",
        "instructions": "Acceptable?",
        "criteria": {"true": "Yes", "false": "No"}
      }
    }
  },
  "sessionId": "optional",
  "temperature": 1.0,
  "timeoutMs": 60000
}
```

- 也接受顶层 `state` / `images` / `questions`（等价于放在 `context` 中）。
- `state` 可为任意 JSON（默认 `{}`）；`images` 可选，需模型 `input` 含 `"image"`。
- `questions` 必填且非空；`choice` criteria 为有序对象，`score` criteria 为字符串数组，
  `bool` criteria 为 `{true,false}`（也兼容 `whenTrue`/`whenFalse`）。
- 成功响应 `data` 为 `ClassifierResult::toJson()`：`api`、`provider`、`model`、`answers`
  （choice/score/bool 答案）、`usage?`、`responseId?`、`stopReason`、`errorMessage?`、`timestamp`。
- 失败返回 `success:false` 与 `error` 文本。

## Agent 工具

仅当模型目录中存在可用的对应类型模型（且 provider 未被禁用）时注册，工具名在扩展宿主加载前保留
（扩展不能覆盖同名工具）：

- `generate_images`：参数 `prompt?`、`input?`、`provider?`、`model?`、`aspectRatio?`、`size?`、
  `timeoutMs?`。成功时工具 `content` 为生成的输出内容块（文本/图片），`details` 与
  `structuredContent` 为 `assistantImagesToJson`，`usage` 为图像用量；失败 `isError:true`，
  `details` 仍带结果 JSON，`usage` 保留（若有）。
- `classify`：参数 `provider?`、`model?`、`context?` 或顶层 `state`/`images`/`questions`、
  `sessionId?`、`temperature?`、`timeoutMs?`。成功时 `content` 为结果 JSON 文本，`details` 与
  `structuredContent` 为同一 JSON，`usage` 为分类用量；失败 `isError:true`。

这两个工具按“非内置自定义工具”处理：默认启用，可通过 `--no-tools` 全部禁用，或
`--tools -generate_images` / settings `defaultTools: ["-generate_images"]` 单独排除；
`+generate_images` 可显式启用（模型存在时）。没有配置任何图像/分类模型时不会注册，也不影响
既有工具集合。

工具执行使用当前请求的取消标记；RPC 命令为同步处理，不写入会话 transcript（纯请求/响应），
会话成本统计仅通过工具结果 `usage` 进入 Agent 流程。

## 已知限制

- 未提供扩展宿主高层 API（`models/generateImages`、`models/classify`）或核心 codemode 脚本入口
  （上游 pi 1.11 通过 codemode `models.*` 与扩展 `ctx.modelRegistry` 暴露；pi-cpp 不实现核心
  codemode JS 脚本运行时）。
- RPC 命令为同步调用，长耗时图像生成期间会阻塞 RPC 事件循环，且无 RPC 级取消/进度事件。
- TUI 专用展示已接入：`generate_images` 工具结果中的图片块（有效 PNG/JPEG/WebP/GIF/BMP）在
  `terminal.showImages` 开启时以 truecolor Unicode 半块字符缩略图展示（宽度
  `terminal.imageWidthCells`，默认 60），文本 caption + `[image: <mime> WxH]` 占位保留；
  `classify` 工具结果格式化为 `Classification (provider/model):` 与逐题 `choice/score/bool`
  摘要。限制：图片展示遵循 TUI 终端协议自动探测（Kitty/iTerm2 原生，否则 Unicode 半块；可用
  `PI_TUI_IMAGE_PROTOCOL` 覆盖），无效/超大数据回退占位文本；缩略图缓存 32 项；RPC 侧
  `get_ui_settings` 提供 `showImages`/`imageWidthCells` 给 TUI。
- 继承库层限制：无完整内置图像/分类目录回退、`openrouter-chat-images` 无请求级 hooks/重试、
  `!command` apiKey 按静态解析结果使用等，见 `docs/auth.md`。

## 测试

- `tests/rpc_test.py::test_media_rpc_and_tools`：mock `/media/image`（pi-image）与
  `/media/decision`（pi-decision）端点，覆盖 RPC `generate_images`/`classify`（含请求体参数、
  顶层与 `context` 两种写法、错误路径）、`get_ui_settings` 默认值以及 Agent 工具
  `generate_images` + `classify` 的工具调用与结果传递。
- `tests/rpc_test.py::test_tui_bridge` 的 `TUI_MEDIA` 分支覆盖 TUI 图片缩略图（有效 2x2 PNG
  → `▀`）、caption、classifier 格式化答案（choice/score/bool）展示。
