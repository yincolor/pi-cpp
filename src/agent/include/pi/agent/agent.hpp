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

  ThinkingLevel thinkingLevel() const;
  void setThinkingLevel(ThinkingLevel level);
  void setThinkingBudgets(std::map<std::string, int64_t> budgets);
  void setBlockImages(bool blockImages);

  // --- Tools ---------------------------------------------------------------
  void addTool(ToolPtr tool);
  bool removeTool(const std::string& name);
  void setToolHooks(BeforeToolCallHook before, AfterToolCallHook after);
  void setMessageEndHook(MessageEndHook hook);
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
  void steer(const std::string& text);
  void steer(AgentMessage message);
  void followUp(const std::string& text);
  void followUp(AgentMessage message);
  void clearQueue();
  std::vector<std::string> steeringQueueTexts() const;
  std::vector<std::string> followUpQueueTexts() const;

  // --- Cancellation --------------------------------------------------------
  void abort();

  // --- Runs (blocking) -----------------------------------------------------
  // Appends a user message and runs the loop until no tool calls, steering, or
  // follow-up messages remain, or the run is aborted / errors.
  RunResult prompt(const std::string& text);
  RunResult prompt(AgentMessage message);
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
                                   const pi::ai::ContentBlock& call, CancelToken& cancel);
  ExecutedToolCall executePreparedToolCall(const PreparedToolCall& prepared, CancelToken& cancel,
                                           bool emitUpdates);
  void applyAfterToolCall(const PreparedToolCall& prepared, ExecutedToolCall& executed,
                          CancelToken& cancel);
  void emitToolExecutionEnd(const pi::ai::ContentBlock& call, const ToolResult& result,
                            bool isError, std::optional<int64_t> durationMs);
  ToolResultMessage makeToolResultMessage(const std::string& toolCallId, const std::string& toolName,
                                          const ToolResult& result, bool isError,
                                          std::optional<int64_t> durationMs) const;

  RunResult runLoop(std::vector<AgentMessage> newMessages, std::vector<AgentMessage> pending, bool inTurn);
  void emit(AgentEvent event);
  void emitMessageEvents(const AgentMessage& message);
  AgentMessage applyMessageEndHook(const AgentMessage& message) const;

  std::vector<AgentMessage> drainQueue(std::deque<AgentMessage>& queue, QueueMode mode);
  std::vector<AgentMessage> drainSteering();
  std::vector<AgentMessage> drainFollowUp();

  pi::ai::StreamRequest buildRequest() const;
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
  std::deque<AgentMessage> steeringQueue_;
  std::deque<AgentMessage> followUpQueue_;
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

};

}  // namespace pi::agent
