# pi-cpp C++ SDK — 公开头与 ABI 约定

本文档面向把 pi-cpp 当作库嵌入的 C++ 使用者，覆盖公开头、依赖方向、线程模型与 ABI 约定。
实现细节与内部头（`src/*/src/internal.hpp` 等）不在承诺范围内；整体模块架构见
[`architecture.md`](architecture.md)。

- 语言标准：**C++17**（不使用 C++20、`std::stop_source`）
- 编译器：GCC 8+ / Clang 7+ / MSVC 2019+
- 命名空间：`pi::ai` / `pi::agent` / `pi::tools` / `pi::session` / `pi::runtime`

---

## 1. 分层与依赖方向

```
runtime → session → agent → ai
runtime → tools   → agent → ai
runtime → js      → ai
```

依赖只能单向向下，**禁止反向包含**。除 `runtime` 应用层外，每层产出一个静态库与一个 include 根
（`pi-cpp-js` 位于 `src/runtime/src/js`，是 runtime 内部使用的运行时层，不进入 SDK 导出）：

| 层 | 静态库 | include 根 | 命名空间 | `layerVersion()` |
| --- | --- | --- | --- | --- |
| ai | `pi-cpp-ai` | `src/ai/include` | `pi::ai` | — |
| agent | `pi-cpp-agent` | `src/agent/include` | `pi::agent` | `pi-cpp-agent/p0-3` |
| tools | `pi-cpp-tools` | `src/tools/include` | `pi::tools` | `pi-cpp-tools/p0-4` |
| session | `pi-cpp-session` | `src/session/include` | `pi::session` | `pi-cpp-session/phase-1` |
| js（内部） | `pi-cpp-js` | `src/runtime/src/js` | `pi::runtime::js` | — |
| runtime（应用面） | `pi-cpp-runtime` | `src/runtime/include` | `pi::runtime` | `pi-cpp-runtime/phase-3` |

CMake 目标名与库名一致（`pi-cpp-ai` 等），`target_include_directories` 为 `PUBLIC`，
因此链接上层目标会自动获得下层的 include 路径。

```cmake
target_link_libraries(my_app PRIVATE pi-cpp-agent pi-cpp-tools pi-cpp-session)
```

**树外消费**：`cmake --install` 导出五套公开头（`ai`/`agent`/`tools`/`session`/`runtime`）、
`ai/agent/tools/session` 四个静态库（runtime 层是应用面，静态库随应用分发、不进入导出集）、CMake
package config（`find_package(pi-cpp)` → `pi-cpp::pi-cpp-ai/agent/tools/session`）与 pkg-config
（`lib/pkgconfig/pi-cpp.pc`）。`pi-cpp-js` 不安装。被 SDK 归档符号引用的 vendored 静态库
（`libpi_simdjson.a`、`libpi_asio.a`、`libreproc.a`、`libreproc++.a`）随之安装，
由 package config 以 `pi_cpp_extern::*` imported target 解析；系统依赖
（CURL/OpenSSL/PNG/JPEG/Threads/zstd/webp）在 config 内解析。

```cmake
find_package(pi-cpp REQUIRED)
target_link_libraries(my_app PRIVATE pi-cpp::pi-cpp-session pi-cpp::pi-cpp-agent)
```

---

## 2. `pi::ai` — 模型、协议与流式

公开头位于 `pi/ai/`。入口聚合头为 `pi/ai/pi_ai.hpp`。

### 2.1 核心类型（`pi/ai/types.hpp`）

| 符号 | 说明 |
| --- | --- |
| `ContentBlock` | text / thinking / image / toolCall 统一块；`makeText`/`makeThinking`/`makeToolCall`/`makeImage` 工厂 |
| `AssistantMessage` | 一次模型响应：content、usage、stopReason、errorMessage、responseId、thinkingLevel、durationMs、diagnostics |
| `ChatMessage` | 面向 provider 的消息（system/user/assistant/toolResult） |
| `Usage` / `Cost` | token 与成本；`usageToJson()` 序列化 |
| `Model` / `ProviderConfig` | 模型目录项与 provider 连接配置；`Model.raw` 保存紧凑兼容扩展字段（见 §2.5） |
| `StreamRequest` | 请求参数：messages、tools、systemPrompt、maxTokens、temperature、reasoningEffort、sessionId、extraHeaders、thinkingBudgets、samplingParams、cacheRetention、metadata、timeoutMs、toolChoice、**transport**、websocketConnectTimeoutMs、disableContinuation、**identity**、maxRetries、**maxRetryDelayMs**、disablePreferredStrictTools |
| `StreamEvent` | 流式事件（start/text_*/thinking_*/toolCall_*/done/error） |

`StreamRequest` 中与 agent 层钩子对应的三个字段：

- `transport` — `"sse"` | `"websocket"` | `"websocket-cached"` | `"auto"`；空表示使用调用方/运行时默认值。
- `identity` — `ClientIdentity` JSON（User-Agent + 可选 provider 归因）；null 表示使用 pi-ai 默认值。
- `maxRetryDelayMs` — 接受的服务端 `Retry-After` 上限（ms）；`<= 0` 关闭上限，`-1` 使用 60s 默认值。

### 2.2 流式客户端（`pi/ai/stream_client.hpp`）

```cpp
pi::ai::StreamClient client;
pi::ai::HttpOptions http;
pi::ai::StreamEventSink sink = [](const pi::ai::StreamEvent& event) { /* ... */ };
auto result = client.stream(provider, model, request, sink, http);
if (!result.ok) { /* result.error */ }
```

- 事件在**调用线程**上、在消费 SSE 流的过程中同步投递。
- 取消：sink 抛 `StreamClient::CancelException` 即中止传输；也可通过 `HttpOptions::isCancelled` 轮询。
- `RequestHooks::beforeSend` / `onHeaders` 可改写请求体/头/URL 或在响应头到达时介入；抛异常即中止请求。

### 2.3 协议适配器

`anthropic_messages.hpp`、`openai_completions.hpp`、`openai_responses.hpp`、`google.hpp`、
`google_interactions.hpp`、`azure.hpp`、`bedrock.hpp`、`mistral.hpp`、`cloudflare.hpp`、
`llama_cpp.hpp`、`pi_messages.hpp`。`pi_messages.hpp` 实现 pi 原生 `POST <baseUrl>/messages` 协议
（`{model, context:{messages}, options}`，解码 `text/thinking/toolcall/done/error`）。

### 2.4 其他

| 头 | 内容 |
| --- | --- |
| `json.hpp` | `pi::ai::Json`（插入序对象；simdjson 解析 + 手写序列化，输出确定） |
| `http.hpp` | `HttpOptions`、取消回调 |
| `sse.hpp` / `websocket.hpp` | SSE 解析；`webSocketSupported()` 探测 libcurl 能力 |
| `tool_schema.hpp` | `validateToolArguments()`、`validateJsonSchema()` |
| `schema_resolver.hpp` | `ExternalSchemaResolver`：仅 http/https 的远程 `$ref` 抓取（3s 连接/5s 总超时/1MiB 上限/成功失败缓存） |
| `retry.hpp` / `overflow.hpp` | provider 重试策略；上下文溢出判定 |
| `model_registry.hpp` / `identity.hpp` / `oauth.hpp` | 模型目录、客户端身份、OAuth |
| `image.hpp` / `image_generation.hpp` / `classifier.hpp` | 图像解码/EXIF/缩放/编码、图像生成、分类 |

### 2.5 `Model` / `ModelRegistry` / `ProviderConfig` 约定

- **`Model.raw` 与 `modelToFullJson()`**：`modelFromJsonEntry()` 及内部解析路径生成的模型默认
  `rawCompact = true`，`Model.raw` 仅保存类型化字段之外的兼容扩展（`compat`、`thinkingLevelMap`、
  `promptCache`、`inputLimits`、`samplingParams`、`samplingParamsByThinkingLevel`、`headers`、
  `baseUrl`、非标准 `cost` 字段及未知键）；`id`/`name`/`api`/`provider`/`type`/`reasoning`/
  `contextWindow`/`maxTokens`/`input` 与标准 cost 字段以类型化字段为准。需要完整模型 JSON（RPC、
  扩展快照、models.json override 合并等）时调用 `pi::ai::modelToFullJson(model)`。手工构造并填充
  完整 `raw` 的模型可保持 `rawCompact = false`（默认值），序列化时按完整 raw 处理。
- **`ModelRegistry` 共享与写时复制**：`providers_` 保存 `std::shared_ptr<const ProviderConfig>`，
  复制 `ModelRegistry` 仅复制共享指针；`addProvider(ProviderConfig)` 创建新共享条目，
  `addSharedProvider(std::shared_ptr<const ProviderConfig>)` 可零拷贝注册只读 provider（内置目录使用此
  路径）；`applyModelsJsonProvider()` / `addProvider()` 通过替换条目实现写时复制，不原地修改共享对象。
  `findProvider()` / `findModel()` 返回的裸指针在对应 provider 被替换前保持有效，调用方不应在
  registry 修改后继续持有旧指针。
- **`ProviderConfig` 元数据快照**：运行时 active provider 不需要模型列表；`copyProviderMetadata()`
  复制连接/认证元数据但保持 `models` 为空，用于 `Agent`、RPC 刷新等活跃 provider 快照，避免复制
  整个模型目录。需要模型数据时通过 `ModelRegistry` 查询。

---

## 3. `pi::agent` — Agent 循环与工具

公开头：`pi/agent/agent.hpp`、`pi/agent/types.hpp`、`pi/agent/cancel.hpp`、
`pi/agent/nested_tool_calls.hpp`。

### 3.1 `AgentOptions`

```cpp
struct AgentOptions {
  std::string systemPrompt;
  std::filesystem::path cwd;
  pi::ai::ProviderConfig provider;
  pi::ai::Model model;
  ThinkingLevel thinkingLevel = ThinkingLevel::Off;
  std::vector<ToolPtr> tools;
  StreamFn streamFn;                       // 空 => 默认 pi::ai::StreamClient 包装
  BeforeToolCallHook beforeToolCall;
  AfterToolCallHook afterToolCall;
  pi::ai::ExternalSchemaResolver externalSchemaResolver;
  MessageEndHook messageEndHook;
  ToolExecutionMode toolExecutionMode = ToolExecutionMode::Parallel;
  QueueMode steeringMode = QueueMode::OneAtATime;
  QueueMode followUpMode = QueueMode::OneAtATime;
  std::string sessionId;
  int64_t maxTokens = 0;
  std::optional<double> temperature;
  std::map<std::string, int64_t> thinkingBudgets;
  bool blockImages = false;
  std::function<void(const std::vector<std::string>&, const std::vector<std::string>&)> onQueueChanged;
  std::optional<int64_t> maxTurns;
  std::optional<double> maxCost;

  // 循环钩子（对齐 pi 的 AgentOptions）
  ConvertToLlmHook convertToLlm;
  TransformContextHook transformContext;
  PrepareRequestHook prepareRequest;
  FinishTurnHook finishTurn;
  PrepareNextTurnHook prepareNextTurn;
  PrepareNextTurnWithContextHook prepareNextTurnWithContext;

  // 转发给 stream function 的请求选项
  std::string transport;
  pi::ai::Json identity;
  int64_t maxRetryDelayMs = -1;
};
```

### 3.2 循环钩子语义

**所有钩子都是可选的，且契约与 pi 一致：钩子不得抛异常。** 抛出的异常会被 agent 捕获并
回退到默认行为，因此有缺陷的钩子不会在没有正常事件序列的情况下中断循环。

| 钩子 | 调用时机 | 返回值效果 |
| --- | --- | --- |
| `transformContext` | 每次 LLM 调用前，`convertToLlm` 之前（AgentMessage 层） | 返回替换后的上下文；抛异常则使用原上下文 |
| `convertToLlm` | 每次 LLM 调用前（AgentMessage[] → ChatMessage[]） | 返回面向 provider 的消息；空则使用内置 `toChatMessage()` |
| `prepareRequest` | **每次**会话式 provider 请求之前（含第一次）；pending 消息已追加并已发射 | `context`/`model`/`thinkingLevel` 替换本次及后续请求的运行时值；不轮询队列 |
| `finishTurn` | assistant 消息与全部 tool-result 消息发射之后、`turn_end` 之前 | `End` 结束 run（不再轮询队列或准备下一次请求）；`Continue` 保证再多一次 provider 请求；`nullopt` 保持正常调度。error/aborted 响应仍是硬退出 |
| `prepareNextTurn` | `turn_end` 之后、下一轮开始之前（仅当循环会继续） | 返回替换的 context/model/thinkingLevel 或要追加的 `messages`；`nullopt` 保持现状 |
| `prepareNextTurnWithContext` | 同上，额外接收 agent 的 abort signal | **两者同时设置时本变体优先** |

`Continue` 的精确语义：正常轮次上 `Continue` 保证一次后续 provider 请求；tool-result、
steering 或 follow-up 调度可以满足这次请求且不额外增加请求，否则循环以当前上下文再跑一轮。

### 3.3 运行与状态

```cpp
pi::agent::Agent agent(options);
agent.addEventListener([](const pi::agent::AgentEvent& event) { /* ... */ });

pi::agent::RunResult result = agent.prompt("hello");   // 或 agent.continueRun()
```

- `prompt()` / `continueRun()` 在**调用线程**上跑循环。
- `steer()` / `followUp()` / `abort()` 与只读访问器可从其他线程调用。
- 事件监听器在循环线程（并行工具的 update/end 在工具工作线程）上被调用，由内部互斥量串行化；
  **监听器不得在持有自身锁的情况下回调 agent**，否则可能死锁。
- `RunResult{ ok, error, stopReason, newMessages }`。

### 3.4 事件

`AgentEvent::Type`：`AgentStart` / `AgentEnd` / `TurnStart` / `TurnEnd` / `MessageStart` /
`MessageUpdate` / `MessageEnd` / `ToolExecutionStart` / `ToolExecutionUpdate` / `ToolExecutionEnd`。
`agentEventTypeName()` 给出 pi 的事件名；`toJson()` 给出 pi 兼容的 camelCase 载荷。

`ToolExecution*` 事件携带 `parentToolCallId`（仅当该调用由另一个工具发起时非空）。

### 3.5 嵌套工具调用（`ctx.executeTool()`）

工具在执行中调用其他工具时，agent loop 本身并不知情：每次嵌套调用都走**同一个工具管道**
（参数校验 + `beforeToolCall` / `afterToolCall` 钩子），发射带 `parentToolCallId` 的
`tool_execution_*` 事件，并把记录写到发起方 tool result 消息上。

```cpp
pi::agent::NestedToolCallOutcome outcome =
    agent.executeNestedToolCall(parentToolCallId, name, args, &cancel, onUpdate, cwd);
```

- 嵌套调用 id 为 `<parentToolCallId>/<n>`；这类 id **不会**作为 tool call / tool result 出现在
  transcript 中，只出现在父结果的 `nestedCalls` 记录里。
- **工具失败不抛异常**：未知工具、校验错误、被拦截的调用、抛出的错误都以 `isError = true` 返回。
- 记录上限（`NestedCallLimits`，与 pi 的 `NESTED_CALL_LIMITS` 一致）：
  `maxCalls = 256`、`maxArgumentBytesPerCall = 8 KiB`、`maxArgumentBytesTotal = 32 KiB`、
  `maxErrorChars = 500`。超限时参数被省略（保留 `argumentsBytes`）或调用被丢弃，
  并把 `complete` 置为 `false`。
- 子调用的 usage 汇总后**加到父 tool result 消息的 `usage` 上**（`combineUsage()`；
  `cost.totalFromProvider` 仅当每一部分都是 provider 上报时才为 true）。
- 独占队列：agent 为 sequential，或目标工具的 `executionMode()` 为 `Sequential` 时，
  嵌套调用串行执行；已持有队列的调用其自身的嵌套调用不再等待它。
- 嵌套调用解析工具时，除 agent 已注册工具外还会查询
  `setNestedToolsProvider()` 提供的集合（运行时用它暴露完整目录，含 deferred 工具）。
- run 结束时（`agent_end`）残留的 scope 被清空。

`ToolResultMessage::nestedCalls`（`std::optional<NestedToolCalls>`）随消息序列化进会话，
旧会话没有该字段时读取端按缺失处理（向后兼容）。

### 3.6 工具接口

```cpp
class Tool {
 public:
  virtual std::string name() const = 0;
  virtual std::string description() const = 0;
  virtual pi::ai::Json parameters() const = 0;
  virtual std::optional<ToolExecutionMode> executionMode() const;
  virtual ToolResult execute(const std::string& toolCallId, const pi::ai::Json& args,
                             CancelToken& cancel, const ToolUpdateCallback& onUpdate) = 0;
  virtual ToolResult execute(..., const ToolExecutionContext&);  // 可选重载
};
```

`execute()` 失败可抛异常，agent 会转成给模型的错误 `ToolResult`。
`ToolResult{ content, details, structuredContent, usage, isError, terminate }`。

---

## 4. `pi::tools` — 内置工具

公开头：`pi/tools/tools.hpp`。

| 工厂 | 说明 |
| --- | --- |
| `createReadTool(cwd, options)` | 读文件（含图像） |
| `createWriteTool(cwd)` | 写文件 |
| `createEditTool(cwd)` | 定点替换编辑 |
| `createBashTool(BashOptions)` | shell 执行（Windows 走 `bash.path` / `PI_CPP_BASH`，找不到时明确报错，不回退 cmd/PowerShell） |
| `createGrepTool(cwd)` / `createFindTool(cwd)` / `createLsTool(cwd)` | 搜索与列目录 |
| `createDefaultTools(cwd, ...)` | 一次性构造默认工具集 |

截断常量与 `TruncationResult`（对齐 pi 的 `truncate.ts` 默认值）：
`kDefaultMaxLines = 2000`、`kDefaultMaxBytes = 50 KiB`、`kGrepMaxLineLength = 500`。
`grep` / `find` 与上游一致，直接调用 `ripgrep`（`rg`）和 `fd`（兼容 `fdfind`），
跨平台不再区分 Linux 原生后端与内置 C++ 回退；优先使用随 pi-cpp 分发的内置可执行文件
（`libexec/pi-cpp/bin/`），查找顺序与参数语义见 `docs/search-backends.md`。

---

## 5. `pi::session` — 会话与压缩

公开头：`pi/session/session.hpp`、`prompt_history.hpp`、`prompt_templates.hpp`、`skills.hpp`。

### 5.1 JSONL 与存储

- `splitJsonlStrict()` / `readJsonlFile()` / `serializeJsonLine()` / `writeJsonlFile()` /
  `appendJsonlLine()`：严格 LF JSONL（仅 LF；容忍 CR-before-LF；U+2028/U+2029 不切行）。
- `SessionStore`：`create()` / `loadFromFile()` / `loadFromString()` / `saveToFile()` /
  `appendToFile()`；`entries()`、`pathTo()`、`childrenOf()`、`leafId()` / `setLeaf()`。
- 会话格式为 **pi session v3**（含 v1/v2 读取迁移）。tool result 消息上的 `nestedCalls`
  为可选字段，读取旧会话时缺失即视为无嵌套记录。

### 5.2 压缩与分支摘要

`shouldCompact()`、`prepareCompaction()`、`compactSession()` / `compactSessionWithSummarizer()`、
`buildBranchSummaryPrompt()` 等。压缩的 `fileOps` 提取会读取 tool result 上的 `nestedCalls`。

---

## 6. `pi::runtime` — CLI / RPC 入口

公开头：`pi/runtime/runtime.hpp`、`auth.hpp`、`trust.hpp`、`crash_log.hpp`。

```cpp
int pi::runtime::runCli(int argc, char** argv);

pi::runtime::RpcRunOptions options;
options.agentDir = "/path/to/agent-dir";
int pi::runtime::runRpcMode(options);
```

`auth.hpp` 提供凭据读写；`trust.hpp` 提供项目信任判定
（`canonicalizeTrustPath()`、`hasTrustRequiringProjectResources()`）；`crash_log.hpp`
提供崩溃记录（`agentDir/crashes.json`，保留最近 5 条、7 天过期）、
`takeUnnotifiedCrash()` 启动提示与 `installCrashHandlers()`（`std::terminate` +
SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT；信号路径 async-signal-safe，记录由 `/bug` 与
`pi bug` 报告打包并经 redact 过滤）。

运行时的配置目录：Linux/macOS `$XDG_CONFIG_HOME/pi-cpp/`（默认 `~/.config/pi-cpp/`）、
Windows `%APPDATA%\pi-cpp\`；`PI_CPP_AGENT_DIR` 可覆盖，`--agent-dir` 可显式指定目录。
不再读取 `~/.pi/agent` 或项目 `.pi/`，不做旧目录的凭据迁移。

---

## 7. ABI 与稳定性约定

1. **源码兼容优先，ABI 不做跨版本承诺。** pi-cpp 以静态库形式交付（`libpi-cpp-*.a`），
   嵌入方应与 pi-cpp 一同编译，不要跨版本链接预编译产物。
2. **公开头即契约。** 只有 `src/*/include/` 下的头文件属于公开 API；
   `src/*/src/internal.hpp` 等内部头随时可能变化。
3. **异常边界。** 库代码在工具执行、流式、钩子等边界处捕获异常并转为错误结果/错误消息；
   钩子契约要求「不得抛异常」，实现会兜底，但嵌入方不应依赖这一兜底。
4. **线程模型。** 见 §3.3；跨线程只保证 `steer`/`followUp`/`abort` 与只读访问器。
5. **无全局初始化要求。** 除 libcurl/QuickJS 等第三方库自身的初始化外，pi-cpp 不要求调用方
   做全局初始化；`SessionStore`、`Agent`、`StreamClient` 均可直接构造。
6. **字符串编码。** 所有 `std::string` 接口按 UTF-8 处理；路径使用 `std::filesystem::path`。
7. **错误报告。** 库层不向 stderr 打印诊断（运行时的 `pi-cpp: <category>:` 启动诊断属 CLI 行为，
   且受 `warnings.*` 设置门控）。
8. **不做遥测。** 不实现 `enableAnalytics` / `trackingId` / `deviceId`。
