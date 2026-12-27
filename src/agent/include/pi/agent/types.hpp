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

// Agent turn transcript message. Maps to the four pi roles.
struct ToolResultMessage {
  std::string toolCallId;
  std::string toolName;
  std::vector<pi::ai::ContentBlock> content;
  pi::ai::Json details;
  std::optional<pi::ai::Usage> usage;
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
};

struct AfterToolCallResult {
  std::optional<std::vector<pi::ai::ContentBlock>> content;
  std::optional<pi::ai::Json> details;
  std::optional<bool> isError;
  std::optional<pi::ai::Usage> usage;
  std::optional<bool> terminate;
};
using AfterToolCallHook = std::function<AfterToolCallResult(const AfterToolCallContext&, CancelToken&)>;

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

  pi::ai::Json toJson() const;
};

std::string agentEventTypeName(AgentEvent::Type type);

// Serialization helpers (pi camelCase field names) shared with the runtime layer.
pi::ai::Json contentBlockToJson(const pi::ai::ContentBlock& block);
pi::ai::Json assistantMessageToJson(const pi::ai::AssistantMessage& message);
pi::ai::Json toolResultToJson(const ToolResult& result);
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
};

struct RunResult {
  bool ok = false;
  std::string error;
  pi::ai::StopReason stopReason = pi::ai::StopReason::Pending;
  std::vector<AgentMessage> newMessages;
};

}  // namespace pi::agent
