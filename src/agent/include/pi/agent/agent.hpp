#pragma once

#include <deque>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "pi/agent/cancel.hpp"
#include "pi/agent/nested_tool_calls.hpp"
#include "pi/agent/types.hpp"

namespace pi::agent {

std::string layerVersion();

// Stateful agent: transcript + tool registry + queues + agent loop.
//
// Threading model: prompt()/continueRun() run the loop on the calling thread;
// steer()/followUp()/abort() and the read accessors are safe to call from other
// threads (e.g. the RPC reader thread). Event listeners are invoked on the loop
// thread (or a tool worker thread for parallel tool updates/ends) and are
// serialized by an internal mutex; listeners must not call back into the agent
// while holding their own locks in a way that could deadlock.
class Agent {
 public:
  // The pending messages dropped by `clearQueue()`.
  struct QueueSnapshot {
    std::vector<std::string> steering;
    std::vector<std::string> followUp;
  };

  // The steering messages taken for the initial steering poll of a run.
  struct InitialQueued {
    std::vector<AgentMessage> steering;
  };

  using EventListener = std::function<void(const AgentEvent&)>;

  explicit Agent(AgentOptions options = {});
  ~Agent();

  Agent(const Agent&) = delete;
  Agent& operator=(const Agent&) = delete;

  // --- Event listeners -----------------------------------------------------
  void addEventListener(EventListener listener);
  void clearEventListeners();

  // --- State accessors -----------------------------------------------------
  std::vector<AgentMessage> messages() const;
  size_t messageCount() const;
  std::string systemPrompt() const;
  void setSystemPrompt(std::string systemPrompt);

  pi::ai::Model model() const;
  std::filesystem::path cwd() const;
  void setCwd(std::filesystem::path cwd);
  pi::ai::ProviderConfig provider() const;
  void setModel(pi::ai::ProviderConfig provider, pi::ai::Model model);
  void setModelId(const std::string& modelId);  // updates current model.id only
  std::string sessionId() const;
  void setSessionId(std::string sessionId);

  ThinkingLevel thinkingLevel() const;
  void setThinkingLevel(ThinkingLevel level);
  void setThinkingBudgets(std::map<std::string, int64_t> budgets);
  void setBlockImages(bool blockImages);

  // --- Tools ---------------------------------------------------------------
  void addTool(ToolPtr tool);
  bool removeTool(const std::string& name);
  void setToolHooks(BeforeToolCallHook before, AfterToolCallHook after);
  void setMessageEndHook(MessageEndHook hook);
  // --- Loop hooks ----------------------------------------------------------
  void setConvertToLlm(ConvertToLlmHook hook);
  void setTransformContext(TransformContextHook hook);
  void setPrepareRequest(PrepareRequestHook hook);
  void setFinishTurn(FinishTurnHook hook);
  void setPrepareNextTurn(PrepareNextTurnHook hook);
  void setPrepareNextTurnWithContext(PrepareNextTurnWithContextHook hook);
  // Preferred transport / request identity / retry-delay cap forwarded to the
  // stream function.
  void setTransport(std::string transport);
  void setIdentity(pi::ai::Json identity);
  void setMaxRetryDelayMs(int64_t maxRetryDelayMs);
  // Optional provider of the tools nested calls may resolve against. Defaults to
  // the agent's registered tools; the runtime widens it to its full catalog
  // (including deferred tools) so a nested call can reach tools that are not
  // currently active for the model.
  void setNestedToolsProvider(std::function<std::vector<ToolPtr>()> provider);
  ToolPtr findTool(const std::string& name) const;
  std::vector<ToolPtr> tools() const;
  std::vector<pi::ai::ToolDefinition> toolDefinitions() const;

  // --- Status --------------------------------------------------------------
  bool isStreaming() const;
  std::optional<AgentMessage> streamingMessage() const;
  std::string errorMessage() const;
  bool isAborted() const;

  // --- Queue configuration -------------------------------------------------
  ToolExecutionMode toolExecutionMode() const;
  void setToolExecutionMode(ToolExecutionMode mode);
  QueueMode steeringMode() const;
  void setSteeringMode(QueueMode mode);
  QueueMode followUpMode() const;
  void setFollowUpMode(QueueMode mode);
  size_t pendingMessageCount() const;

  // --- Queueing ------------------------------------------------------------
  //
  // Two layers, mirroring upstream pi:
  //  * the delivery queue holds the queued `AgentMessage`s the agent will
  //    pick up at the next turn boundary (upstream `PendingMessageQueue`);
  //  * the pending mirror holds the texts of the messages that are still
  //    waiting (upstream `AgentSession._steeringMessages` / `_followUpMessages`).
  // The mirror is what the UI shows and what `clearQueue()` reports.
  void steer(const std::string& text);
  void steer(AgentMessage message);
  void followUp(const std::string& text);
  void followUp(AgentMessage message);
  // Drops every queued message and reports the pending mirror that was
  // dropped. The read and the clear happen atomically, and a queue update is
  // emitted even when the queues were already empty.
  QueueSnapshot clearQueue();
  // Takes the queued steering messages for the initial steering poll of a run.
  // Callers use this to keep the poll ordered against the next queued input.
  InitialQueued takeInitialSteering();
  std::vector<std::string> steeringQueueTexts() const;
  std::vector<std::string> followUpQueueTexts() const;

  // --- Cancellation --------------------------------------------------------
  void abort();

  // --- Nested tool calls ---------------------------------------------------
  // Run a call that the tool call `parentToolCallId` made through
  // `ctx.executeTool()`. It goes through this agent's tool pipeline with the
  // agent's hooks, against the registered tools, and emits `tool_execution_*`
  // events carrying `parentToolCallId`. The call is recorded on the parent tool
  // result message as `nestedCalls`, and its usage is summed into that
  // message's `usage`.
  //
  // Nested calls get the id `<parentToolCallId>/<n>` and never appear as tool
  // calls or tool results in the transcript. Never throws for tool failures:
  // they come back as `isError = true`.
  NestedToolCallOutcome executeNestedToolCall(const std::string& parentToolCallId,
                                              const std::string& name, const pi::ai::Json& args,
                                              CancelToken* signal = nullptr,
                                              const ToolUpdateCallback& onUpdate = {},
                                              const std::optional<std::filesystem::path>& cwd =
                                                  std::nullopt);

  // --- Runs (blocking) -----------------------------------------------------
  // Appends a user message and runs the loop until no tool calls, steering, or
  // follow-up messages remain, or the run is aborted / errors.
  RunResult prompt(const std::string& text);
  RunResult prompt(AgentMessage message);
  // Runs a prompt with an explicit initial steering poll result, so the
  // caller can order the poll against other queued input.
  RunResult prompt(AgentMessage message, InitialQueued initial);
  // Continues from existing transcript without adding a message. Requires a
  // non-empty transcript whose last message is not an assistant message.
  RunResult continueRun();

  // Convenience for session persistence: replace transcript under lock.
  void setMessages(std::vector<AgentMessage> messages);

 private:
  struct ExecutedToolBatch {
    std::vector<ToolResultMessage> messages;
    bool terminate = false;
  };

  struct PreparedToolCall {
    pi::ai::AssistantMessage assistant;
    pi::ai::ContentBlock call;
    pi::ai::Json args = pi::ai::Json::object();
    ToolPtr tool;
    bool immediate = false;
    ToolResult result;
    bool isError = false;
  };

  struct ExecutedToolCall {
    ToolResult result;
    bool isError = false;
    std::optional<int64_t> durationMs;
  };

  PreparedToolCall prepareToolCall(const pi::ai::AssistantMessage& assistant,
                                   const pi::ai::ContentBlock& call, CancelToken& cancel,
                                   const std::string& parentToolCallId = {},
                                   bool useNestedTools = false);
  ExecutedToolCall executePreparedToolCall(const PreparedToolCall& prepared, CancelToken& cancel,
                                           bool emitUpdates,
                                           const std::string& parentToolCallId = {},
                                           const ToolUpdateCallback& externalOnUpdate = {},
                                           const std::optional<std::filesystem::path>& cwdOverride =
                                               std::nullopt);
  void applyAfterToolCall(const PreparedToolCall& prepared, ExecutedToolCall& executed,
                          CancelToken& cancel, const std::string& parentToolCallId = {});
  void emitToolExecutionEnd(const pi::ai::ContentBlock& call, const ToolResult& result,
                            bool isError, std::optional<int64_t> durationMs,
                            const std::string& parentToolCallId = {});
  ToolResultMessage makeToolResultMessage(const std::string& toolCallId, const std::string& toolName,
                                          const ToolResult& result, bool isError,
                                          std::optional<int64_t> durationMs) const;
  // Attach the nested-call record of `toolCallId` (and its summed usage) to the
  // tool result message, mirroring pi's agent-session `takeRecord` handling.
  void applyNestedCallRecord(ToolResultMessage& message);
  NestedToolCallRunner& nestedRunner();

  RunResult runLoop(std::vector<AgentMessage> newMessages, std::vector<AgentMessage> pending, bool inTurn);
  void emit(AgentEvent event);
  void emitMessageEvents(const AgentMessage& message);
  AgentMessage applyMessageEndHook(const AgentMessage& message) const;

  std::vector<AgentMessage> drainQueue(std::deque<AgentMessage>& queue, QueueMode mode);
  std::vector<AgentMessage> drainSteering();
  std::vector<AgentMessage> drainFollowUp();

  pi::ai::StreamRequest buildRequest() const;
  // Apply transformContext + convertToLlm to the transcript. Hooks must not
  // throw; on failure the built-in conversion is used.
  std::vector<pi::ai::ChatMessage> buildLlmMessages(const std::vector<AgentMessage>& messages,
                                                    CancelToken& cancel) const;
  std::vector<AgentMessage> snapshotMessages() const;
  // Invoke finishTurn, swallowing hook failures (the contract forbids throwing).
  std::optional<AgentTurnDecision> runFinishTurn(const AgentTurnContext& turn, CancelToken& cancel);
  ExecutedToolBatch executeToolCalls(const pi::ai::AssistantMessage& assistant,
                                     const std::vector<pi::ai::ContentBlock>& toolCalls,
                                     CancelToken& cancel);
  std::vector<ToolResultMessage> failTruncatedToolCalls(
      const std::vector<pi::ai::ContentBlock>& toolCalls);
  ToolResultMessage executeSingleTool(const pi::ai::AssistantMessage& assistant,
                                      const pi::ai::ContentBlock& call,
                                      CancelToken& cancel, bool* terminatedOut);
  void notifyQueueChanged();
  void appendMessage(const AgentMessage& message);
  void appendToolResultMessage(const ToolResultMessage& toolResult);

  mutable std::mutex mutex_;
  std::string systemPrompt_;
  pi::ai::ProviderConfig provider_;
  pi::ai::Model model_;
  std::filesystem::path cwd_;
  ThinkingLevel thinkingLevel_ = ThinkingLevel::Off;
  std::vector<ToolPtr> tools_;
  std::vector<AgentMessage> messages_;
  bool isStreaming_ = false;
  std::optional<AgentMessage> streamingMessage_;
  std::set<std::string> pendingToolCalls_;
  std::optional<std::string> errorMessage_;
  ToolExecutionMode toolExecutionMode_ = ToolExecutionMode::Parallel;
  QueueMode steeringMode_ = QueueMode::OneAtATime;
  QueueMode followUpMode_ = QueueMode::OneAtATime;
  // Delivery queues (upstream `PendingMessageQueue`).
  std::deque<AgentMessage> steeringQueue_;
  std::deque<AgentMessage> followUpQueue_;
  // Pending mirror (upstream `AgentSession._steeringMessages` / `_followUpMessages`).
  std::vector<std::string> pendingSteering_;
  std::vector<std::string> pendingFollowUp_;
  std::shared_ptr<CancelToken> activeCancel_;
  StreamFn streamFn_;
  bool blockImages_ = false;
  std::optional<int64_t> maxTurns_;
  std::optional<double> maxCost_;
  BeforeToolCallHook beforeToolCall_;
  pi::ai::ExternalSchemaResolver externalSchemaResolver_;
  MessageEndHook messageEndHook_;
  AfterToolCallHook afterToolCall_;
  std::string sessionId_;
  int64_t maxTokens_ = 0;
  std::optional<double> temperature_;
  std::map<std::string, int64_t> thinkingBudgets_;
  std::function<void(const std::vector<std::string>&, const std::vector<std::string>&)>
      queueChanged_;

  std::mutex emitMutex_;
  std::vector<EventListener> listeners_;

  // Lazily created on the first nested call; guarded by nestedMutex_.
  std::mutex nestedMutex_;
  std::unique_ptr<NestedToolCallRunner> nestedRunner_;
  std::function<std::vector<ToolPtr>()> nestedToolsProvider_;

  // Loop hooks and provider request options.
  ConvertToLlmHook convertToLlm_;
  TransformContextHook transformContext_;
  PrepareRequestHook prepareRequest_;
  FinishTurnHook finishTurn_;
  PrepareNextTurnHook prepareNextTurn_;
  PrepareNextTurnWithContextHook prepareNextTurnWithContext_;
  std::string transport_;
  pi::ai::Json identity_;
  int64_t maxRetryDelayMs_ = -1;
};

}  // namespace pi::agent
