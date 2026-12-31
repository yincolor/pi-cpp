#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pi/agent/cancel.hpp"
#include "pi/ai/adapter.hpp"
#include "pi/ai/types.hpp"
#include "pi/ai/tool_schema.hpp"

namespace pi::agent {

enum class ThinkingLevel { Off, Minimal, Low, Medium, High, Xhigh, Max };
std::string toString(ThinkingLevel level);
bool parseThinkingLevel(std::string_view value, ThinkingLevel& out);
// Maps to pi's reasoning effort string; "off" maps to "" (unset).
std::string thinkingLevelToEffort(ThinkingLevel level);

enum class ToolExecutionMode { Parallel, Sequential };
enum class QueueMode { All, OneAtATime };
std::string toString(QueueMode mode);
std::string toString(ToolExecutionMode mode);

// Result of one tool execution.
struct ToolResult {
  std::vector<pi::ai::ContentBlock> content;
  pi::ai::Json details;  // null => omitted (matches pi's undefined details)
  std::optional<pi::ai::Json> structuredContent;
  std::optional<pi::ai::Usage> usage;
  bool isError = false;
  // When every finalized result in a batch sets this, the loop ends after the batch.
  bool terminate = false;

  static ToolResult text(std::string value);
  static ToolResult error(std::string message);
};

using ToolUpdateCallback = std::function<void(const ToolResult&)>;

// Per-call execution context. `cwd` is empty when the caller has no override
// (tools use their construction cwd); `model` is null when no model is active.
struct ToolExecutionContext {
  std::filesystem::path cwd;
  const pi::ai::Model* model = nullptr;
};

// A tool the agent can call. execute() may throw on failure; the agent turns
// exceptions into an error ToolResult for the model.
class Tool {
 public:
  virtual ~Tool() = default;
  virtual std::string name() const = 0;
  virtual std::string label() const { return name(); }
  virtual std::string description() const = 0;
  // JSON Schema object for the arguments.
  virtual pi::ai::Json parameters() const = 0;
  // Per-tool override; nullopt uses the agent's default mode.
  virtual std::optional<ToolExecutionMode> executionMode() const { return std::nullopt; }
  // Optional metadata surfaced to extensions via snapshots/tool search.
  virtual std::string promptSnippet() const { return {}; }
  virtual std::vector<std::string> promptGuidelines() const { return {}; }
  virtual pi::ai::Json outputSchema() const { return pi::ai::Json(); }
  virtual std::string namespaceName() const { return {}; }
  virtual std::string exposure() const { return {}; }
  virtual std::optional<bool> defaultActive() const { return std::nullopt; }
  virtual pi::ai::Json reachesTools() const { return pi::ai::Json(); }
  virtual ToolResult execute(const std::string& toolCallId, const pi::ai::Json& args,
                             CancelToken& cancel, const ToolUpdateCallback& onUpdate) = 0;
  virtual ToolResult execute(const std::string& toolCallId, const pi::ai::Json& args,
                             CancelToken& cancel, const ToolUpdateCallback& onUpdate,
                             const ToolExecutionContext&) {
    return execute(toolCallId, args, cancel, onUpdate);
  }
};
using ToolPtr = std::shared_ptr<Tool>;

// One call a tool made through `ctx.executeTool()`. Mirrors pi's
// `NestedToolCallRecord`; results are not recorded, only the call metadata.
struct NestedToolCallRecord {
  std::string id;
  std::string name;
  // Omitted when over the size limits; `argumentsBytes` then gives their size.
  std::optional<pi::ai::Json> arguments;
  // UTF-8 size of the arguments as JSON, set when `arguments` is omitted.
  std::optional<int64_t> argumentsBytes;
  // "ok" | "error" | "unfinished" (still running when the calling tool finished).
  std::string status = "unfinished";
  std::optional<int64_t> durationMs;
  // Error text, truncated to NestedCallLimits::maxErrorChars.
  std::optional<std::string> error;
};

// Bounded record of the nested calls a tool made.
struct NestedToolCalls {
  std::vector<NestedToolCallRecord> calls;
  // False when calls were dropped, arguments omitted, or calls had not finished.
  bool complete = true;
};

// Limits of the nested-call record on a tool result (pi's NESTED_CALL_LIMITS).
struct NestedCallLimits {
  static constexpr size_t maxCalls = 256;
  static constexpr size_t maxArgumentBytesPerCall = 8 * 1024;
  static constexpr size_t maxArgumentBytesTotal = 32 * 1024;
  static constexpr size_t maxErrorChars = 500;
};

// Agent turn transcript message. Maps to the four pi roles.
struct ToolResultMessage {
  std::string toolCallId;
  std::string toolName;
  std::vector<pi::ai::ContentBlock> content;
  pi::ai::Json details;
  std::optional<pi::ai::Usage> usage;
  // Calls this tool made to other tools. Kept for the session record; not sent
  // to the model.
  std::optional<NestedToolCalls> nestedCalls;
  bool isError = false;
  int64_t timestamp = 0;
  std::optional<int64_t> durationMs;
};

struct AgentMessage {
  enum class Role { System, User, Assistant, ToolResult };
  Role role = Role::User;

  // System/User content; assistant content lives in `assistant->content`,
  // tool result content lives in `toolResult->content`.
  std::vector<pi::ai::ContentBlock> content;
  std::string systemText;
  int64_t timestamp = 0;

  std::optional<pi::ai::AssistantMessage> assistant;
  std::optional<ToolResultMessage> toolResult;

  static AgentMessage makeSystem(std::string text);
  static AgentMessage makeUser(std::string text);
  static AgentMessage makeUser(std::vector<pi::ai::ContentBlock> blocks);
  static AgentMessage makeAssistant(pi::ai::AssistantMessage message);
  static AgentMessage makeToolResult(ToolResultMessage message);

  std::string roleName() const;
  const std::vector<pi::ai::ContentBlock>& assistantContent() const;
  // Provider-facing conversion used for the next model request.
  pi::ai::ChatMessage toChatMessage() const;
};

// ---------------------------------------------------------------------------
// Tool call hooks (interception and result mutation)
// ---------------------------------------------------------------------------

struct BeforeToolCallContext {
  const pi::ai::AssistantMessage* assistantMessage = nullptr;
  const pi::ai::ContentBlock* toolCall = nullptr;
  const pi::ai::Json* args = nullptr;
  // Set when another tool (for example a codemode script) made this call.
  std::string parentToolCallId;
};

struct BeforeToolCallResult {
  bool block = false;
  std::string reason;
  // Optional argument override applied before execution.
  std::optional<pi::ai::Json> args;
  bool terminate = false;
};
using BeforeToolCallHook = std::function<BeforeToolCallResult(const BeforeToolCallContext&, CancelToken&)>;
// Transform a finalized transcript message before it enters agent state/events
// (extension `message_end` handlers).
using MessageEndHook = std::function<AgentMessage(const AgentMessage&)>;

struct AfterToolCallContext {
  const pi::ai::AssistantMessage* assistantMessage = nullptr;
  const pi::ai::ContentBlock* toolCall = nullptr;
  const pi::ai::Json* args = nullptr;
  const ToolResult* result = nullptr;
  bool isError = false;
  // Set when another tool (for example a codemode script) made this call.
  std::string parentToolCallId;
};

struct AfterToolCallResult {
  std::optional<std::vector<pi::ai::ContentBlock>> content;
  std::optional<pi::ai::Json> details;
  // Overrides the structured value returned to callers. When content is
  // overridden without a replacement structured value, pi clears the old
  // structured value because it may no longer match the new content.
  std::optional<pi::ai::Json> structuredContent;
  std::optional<bool> isError;
  std::optional<pi::ai::Usage> usage;
  std::optional<bool> terminate;
};
using AfterToolCallHook = std::function<AfterToolCallResult(const AfterToolCallContext&, CancelToken&)>;

// ---------------------------------------------------------------------------
// Agent loop hooks (pi's AgentLoopConfig / AgentOptions)
//
// Every hook is optional. The contracts mirror pi: a hook must not throw or
// reject — the agent catches exceptions and falls back to the default behavior
// so a faulty hook cannot interrupt the loop without a normal event sequence.
// ---------------------------------------------------------------------------

// Converts AgentMessage[] to LLM-compatible Message[] before each LLM call.
// AgentMessages that cannot be converted (UI-only notifications, status
// messages) should be filtered out. Empty => the built-in `toChatMessage()`
// conversion of every message.
using ConvertToLlmHook =
    std::function<std::vector<pi::ai::ChatMessage>(const std::vector<AgentMessage>&)>;

// Optional transform applied to the context before `convertToLlm`, for
// operations that work at the AgentMessage level (context-window pruning,
// injecting external context). Empty => the transcript is used as-is.
using TransformContextHook =
    std::function<std::vector<AgentMessage>(const std::vector<AgentMessage>&, CancelToken&)>;

// Runtime state available immediately before a conversational provider request.
struct PrepareRequestContext {
  std::vector<AgentMessage> context;
  pi::ai::Model model;
  ThinkingLevel thinkingLevel = ThinkingLevel::Off;
};

// Replacement runtime state for the provider request being prepared.
struct AgentRequestUpdate {
  std::optional<std::vector<AgentMessage>> context;
  std::optional<pi::ai::Model> model;
  std::optional<ThinkingLevel> thinkingLevel;
};

// Called immediately before every conversational provider request, including
// the first. Pending messages have already been appended and emitted. The
// returned state replaces the runtime values for this and later requests in
// the run. This hook does not poll queues.
using PrepareRequestHook =
    std::function<AgentRequestUpdate(const PrepareRequestContext&, CancelToken&)>;

// Context passed to completed-turn callbacks.
struct AgentTurnContext {
  // The assistant message that completed the turn.
  pi::ai::AssistantMessage message;
  // Tool result messages emitted for the completed turn.
  std::vector<ToolResultMessage> toolResults;
  // Current agent context after the turn's assistant message and tool results
  // have been appended.
  std::vector<AgentMessage> context;
  // Messages this loop invocation returns if it exits at this point. Prompt
  // runs include the initial prompt messages; continuation runs do not include
  // pre-existing context messages.
  std::vector<AgentMessage> newMessages;
};

// Decision returned by FinishTurnHook. Returning nullopt preserves normal
// scheduling.
struct AgentTurnDecision {
  enum class Action { Continue, End };
  Action action = Action::Continue;
};

// Called after the assistant message and all tool-result messages have been
// emitted, immediately before `turn_end`. `End` ends the run without polling
// queues or preparing another request. On a normal turn, `Continue` ensures one
// next provider request; tool-result, steering, or follow-up scheduling can
// satisfy that request and adds no extra request, otherwise the loop continues
// once with the current context. Error and aborted responses remain hard exits.
using FinishTurnHook =
    std::function<std::optional<AgentTurnDecision>(const AgentTurnContext&, CancelToken&)>;

// Replacement runtime state used by the agent loop before starting another
// provider request.
struct AgentLoopTurnUpdate {
  // Context for the next provider request.
  std::optional<std::vector<AgentMessage>> context;
  // Messages to append before the next provider request, with normal lifecycle
  // events.
  std::optional<std::vector<AgentMessage>> messages;
  // Model for the next provider request.
  std::optional<pi::ai::Model> model;
  // Thinking level for the next provider request.
  std::optional<ThinkingLevel> thinkingLevel;
};

// Called after `turn_end` when the loop will continue, immediately before the
// next turn starts. Return replacement context/model/thinking state or messages
// to append to affect that turn. Return nullopt to keep the current state.
using PrepareNextTurnHook =
    std::function<std::optional<AgentLoopTurnUpdate>(const AgentTurnContext&)>;

// Same as PrepareNextTurnHook, additionally receiving the agent abort signal.
using PrepareNextTurnWithContextHook =
    std::function<std::optional<AgentLoopTurnUpdate>(const AgentTurnContext&, CancelToken&)>;

// ---------------------------------------------------------------------------
// Streaming injection (the default implementation wraps pi::ai::StreamClient)
// ---------------------------------------------------------------------------

struct StreamResult {
  bool ok = false;
  pi::ai::AssistantMessage message;
  std::string error;
};

struct StreamCallbacks {
  std::function<void(const pi::ai::StreamEvent&)> onEvent;
  CancelToken* cancel = nullptr;
};

using StreamFn = std::function<StreamResult(const pi::ai::ProviderConfig&, const pi::ai::Model&,
                                            const pi::ai::StreamRequest&, const StreamCallbacks&)>;

// ---------------------------------------------------------------------------
// Events (pi-compatible 10 AgentEvent shapes; tool call interception and result
// mutation are hooks, matching pi 1.11)
// ---------------------------------------------------------------------------

struct AgentEvent {
  enum class Type {
    AgentStart,
    AgentEnd,
    TurnStart,
    TurnEnd,
    MessageStart,
    MessageUpdate,
    MessageEnd,
    ToolExecutionStart,
    ToolExecutionUpdate,
    ToolExecutionEnd,
  };
  Type type = Type::AgentStart;

  std::vector<AgentMessage> messages;  // AgentEnd
  std::optional<AgentMessage> message; // TurnEnd / Message*
  std::vector<ToolResultMessage> toolResults;  // TurnEnd

  // Only for MessageUpdate. Pointers inside `streamEvent` are null; partial
  // content is carried by `message` (an AssistantMessage snapshot).
  std::optional<pi::ai::StreamEvent> streamEvent;

  // ToolExecution*
  std::string toolCallId;
  std::string toolName;
  pi::ai::Json args = pi::ai::Json::object();
  ToolResult result;         // ToolExecutionEnd / ToolExecutionUpdate
  bool isError = false;      // ToolExecutionEnd
  std::optional<int64_t> durationMs;
  // Set when another tool (for example a codemode script) made this call.
  std::string parentToolCallId;

  pi::ai::Json toJson() const;
};

std::string agentEventTypeName(AgentEvent::Type type);

// Sum of two usages, keeping the optional token splits when either side reports
// them (pi's `combineUsage`). `cost.totalFromProvider` stays true only when
// every part is provider-reported.
pi::ai::Usage combineUsage(const pi::ai::Usage& first, const pi::ai::Usage& second);

// Serialization helpers (pi camelCase field names) shared with the runtime layer.
pi::ai::Json contentBlockToJson(const pi::ai::ContentBlock& block);
pi::ai::Json assistantMessageToJson(const pi::ai::AssistantMessage& message);
pi::ai::Json toolResultToJson(const ToolResult& result);
pi::ai::Json nestedToolCallsToJson(const NestedToolCalls& nested);
pi::ai::Json agentMessageToJson(const AgentMessage& message);
pi::ai::Json assistantStreamEventToJson(const pi::ai::StreamEvent& event,
                                        const AgentMessage* partialMessage);

// ---------------------------------------------------------------------------
// Agent options / results
// ---------------------------------------------------------------------------

struct AgentOptions {
  std::string systemPrompt;
  std::filesystem::path cwd;
  pi::ai::ProviderConfig provider;
  pi::ai::Model model;
  ThinkingLevel thinkingLevel = ThinkingLevel::Off;
  std::vector<ToolPtr> tools;
  StreamFn streamFn;  // empty => default pi::ai::StreamClient wrapper
  BeforeToolCallHook beforeToolCall;
  AfterToolCallHook afterToolCall;
  // Optional lazy loader for external JSON Schema $ref documents.
  pi::ai::ExternalSchemaResolver externalSchemaResolver;
  MessageEndHook messageEndHook;
  ToolExecutionMode toolExecutionMode = ToolExecutionMode::Parallel;
  QueueMode steeringMode = QueueMode::OneAtATime;
  QueueMode followUpMode = QueueMode::OneAtATime;
  std::string sessionId;
  int64_t maxTokens = 0;
  std::optional<double> temperature;
  std::map<std::string, int64_t> thinkingBudgets;
  // Replace images with a text placeholder before sending to the model.
  bool blockImages = false;
  // Called whenever the steering/follow-up queues change (used by RPC queue_update).
  std::function<void(const std::vector<std::string>& steering,
                     const std::vector<std::string>& followUp)>
      onQueueChanged;
  // Optional per-run resource limits.
  std::optional<int64_t> maxTurns;
  std::optional<double> maxCost;

  // --- Loop hooks (pi's AgentOptions) --------------------------------------
  ConvertToLlmHook convertToLlm;
  TransformContextHook transformContext;
  PrepareRequestHook prepareRequest;
  FinishTurnHook finishTurn;
  PrepareNextTurnHook prepareNextTurn;
  PrepareNextTurnWithContextHook prepareNextTurnWithContext;

  // --- Provider request options forwarded to the stream function -----------
  // "sse" | "websocket" | "websocket-cached" | "auto"; empty uses the runtime
  // default.
  std::string transport;
  // ClientIdentity JSON (User-Agent + optional provider attribution); null
  // means pi-ai defaults.
  pi::ai::Json identity;
  // Maximum accepted server Retry-After delay in ms; <= 0 disables the cap and
  // -1 uses the 60s default.
  int64_t maxRetryDelayMs = -1;
};

struct RunResult {
  bool ok = false;
  std::string error;
  pi::ai::StopReason stopReason = pi::ai::StopReason::Pending;
  std::vector<AgentMessage> newMessages;
};

}  // namespace pi::agent
