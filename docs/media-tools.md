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

## RPC 异步执行、任务轮询与取消

RPC `generate_images`/`classify` 均在后台 worker 线程执行，不再阻塞 RPC 命令循环；同步/异步两种
形态共用同一参数校验与结果结构。

- **默认（兼容）模式**：请求不带 `async` 时，响应的 `id`/`type`/`command`/`success`/`data`/`error`
  形状与旧版完全一致，但在后台完成后才发出；等待期间其他 RPC 命令正常处理。默认不发送
  `media_task_update` 事件，除非请求带 `"progress": true`。
- **任务模式**（`"async": true`）：参数/模型等校验仍立即返回 `success:false`（不创建任务）；校验通过
  立即返回 `data: {"taskId", "command", "status":"queued", "async":true, "createdAt", "requestId"?}`。
  后续进度和最终结果通过 `media_task_update` 事件推送，并可用 `get_media_task` 轮询。
- **状态机**：`queued` → `running` → `completed` | `failed` | `cancelled`。任务注册表最多保留 32 个
  终态任务（超出淘汰最旧），运行中任务不淘汰；宿主关闭时取消全部活动任务并等待 worker 退出。
- **取消**：`cancel_media` 接受 `taskId` 或原请求的 `requestId`，合作式取消运行中的请求（HTTP
  层通过 `HttpOptions::isCancelled` 中止）。活动任务被取消时返回
  `{"taskId", "cancelled": true, "status": "cancelling"}`，随后任务进入 `cancelled` 终态
  （`error: "Request cancelled"`）；已终态任务返回 `cancelled:false` 与当前状态。默认兼容模式下被取消
  的请求会收到原始 `id` 的 `success:false, error:"Request cancelled"`。
- **进度事件**：`{"type":"media_task_update","taskId","command","status","async","requestId"?,
  "createdAt","startedAt"?,"finishedAt"?,"durationMs"?,"result"?,"error"?}`。`result` 仅在
  `completed` 出现（结构同成功响应 `data`）；仅在 `async:true` 或 `"progress": true` 时发出。
  Provider API 没有增量生成进度回调，事件表示任务状态流转与耗时。
- **`get_media_task`**：`{"taskId"}` 或 `{"requestId"}` 返回任务快照（字段同上）；未知任务返回
  `success:false, error:"Media task not found"`。
- 限制：每个任务一个 detached worker 线程（无并发上限，由宿主 shutdown 取消并回收）；任务结果保存在
  内存中，进程重启后不保留；不支持 provider 级进度百分比。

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
  "timeoutMs": 60000,
  "async": false,
  "progress": false
}
```

- `prompt` 会先转换为一个 text 输入块；`input` 是可选内容块数组（顺序拼接在 `prompt` 后）。
  两者至少提供一项。
- `async?`（boolean，默认 `false`）：`true` 时立即返回 `taskId`，结果经 `media_task_update`
  事件与 `get_media_task` 提供；`progress?`（boolean，默认 `false`）：默认模式下也发送任务
  生命周期事件。`async`/`progress` 非布尔值立即报参数错误。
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
  "timeoutMs": 60000,
  "async": false,
  "progress": false
}
```

- 也接受顶层 `state` / `images` / `questions`（等价于放在 `context` 中）。
- `state` 可为任意 JSON（默认 `{}`）；`images` 可选，需模型 `input` 含 `"image"`。
- `questions` 必填且非空；`choice` criteria 为有序对象，`score` criteria 为字符串数组，
  `bool` criteria 为 `{true,false}`（也兼容 `whenTrue`/`whenFalse`）。
- 成功响应 `data` 为 `ClassifierResult::toJson()`：`api`、`provider`、`model`、`answers`
  （choice/score/bool 答案）、`usage?`、`responseId?`、`stopReason`、`errorMessage?`、`timestamp`。
- 失败返回 `success:false` 与 `error` 文本。
- 与 `generate_images` 相同，支持 `async`/`progress` 以及 `get_media_task`/`cancel_media`；异步任务
  的 `result` 结构与同步响应的 `data` 相同。

示例（异步任务）：

```json
{"type":"generate_images","id":"1","prompt":"draw a cat","model":"media-image","async":true}
```

立即返回 `{"type":"response","command":"generate_images","success":true,"data":{"taskId":"media-1",
"command":"generate_images","status":"queued","async":true,"createdAt":...}}`，随后收到
`media_task_update`（`running`/`completed`），可用
`{"type":"get_media_task","id":"2","taskId":"media-1"}` 或
`{"type":"cancel_media","id":"3","taskId":"media-1"}` 查询/取消。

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

- 插件可通过 `ctx.models`、codemode 脚本可通过 `models` 对象调用图像生成/分类；插件桥仍为宿主
  主线程同步调用（`Promise` 在桥接返回后结算），无取消参数；RPC 命令则走独立媒体 worker（见上）。
- RPC 命令提供 `async` 任务模式、`get_media_task` 轮询、`cancel_media` 取消与 `media_task_update`
  生命周期事件；但 provider 层不支持增量进度回调/百分比，取消基于合作式 HTTP 中断。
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

- 工具层与图像/分类适配由 `tests/test_tools.cpp`、`tests/test_agent.cpp` 等单元测试覆盖。
- `tests/rpc_test.py::test_media_rpc_and_tools`：mock `/media/image`、`/media/decision`，覆盖 RPC
  `generate_images`/`classify`（含请求参数、错误路径）、`get_ui_settings`、`ctx.models` 插件 API
  （`list/get/generateImages/classify`）以及 Agent 工具调用链。
- `tests/rpc_test.py::test_media_rpc_async`：mock 媒体延迟/失败标记，覆盖默认兼容模式的非阻塞行为、
  `async` 任务事件与 `get_media_task`、成功/失败/取消（含按 `requestId` 取消与进度事件）、
  参数立即校验失败及取消延迟上限。
- `tests/rpc_test.py::test_tui_bridge` 的 `TUI_MEDIA` 分支覆盖 TUI 图片缩略图与分类器格式化展示
  （需 PTY，CI 覆盖）。
