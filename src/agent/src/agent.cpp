#include "pi/agent/agent.hpp"

#include "pi/ai/tool_schema.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <sstream>
#include <thread>
#include <utility>

#include "pi/ai/stream_client.hpp"

namespace pi::agent {

using pi::ai::Json;

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

int64_t elapsedMs(std::chrono::steady_clock::time_point start) {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now() - start).count();
}

StreamResult defaultStreamFn(const pi::ai::ProviderConfig& provider, const pi::ai::Model& model,
                             const pi::ai::StreamRequest& request, const StreamCallbacks& callbacks) {
  pi::ai::StreamClient client;
  pi::ai::HttpOptions options;
  CancelToken* cancel = callbacks.cancel;
  if (cancel) {
    options.isCancelled = [cancel]() { return cancel->isCancelled(); };
  }
  pi::ai::StreamEventSink sink = [&](const pi::ai::StreamEvent& event) {
    if (cancel && cancel->isCancelled()) {
      throw pi::ai::StreamClient::CancelException{};
    }
    if (callbacks.onEvent) callbacks.onEvent(event);
  };
  auto result = client.stream(provider, model, request, sink, options);
  StreamResult out;
  out.ok = result.ok;
  out.message = result.message;
  out.error = result.error;
  if (cancel && cancel->isCancelled()) {
    out.ok = false;
    out.message.stopReason = pi::ai::StopReason::Aborted;
    if (!out.message.errorMessage) out.message.errorMessage = "Request was aborted";
    if (out.error.empty()) out.error = *out.message.errorMessage;
  }
  return out;
}

std::string finalizeErrorText(const pi::ai::AssistantMessage& message, const std::string& fallback) {
  if (message.errorMessage && !message.errorMessage->empty()) return *message.errorMessage;
  if (!fallback.empty()) return fallback;
  return "Request failed";
}

}  // namespace

Agent::Agent(AgentOptions options) {
  systemPrompt_ = std::move(options.systemPrompt);
  provider_ = std::move(options.provider);
  model_ = std::move(options.model);
  cwd_ = std::move(options.cwd);
  if (model_.provider.empty()) model_.provider = provider_.id;
  thinkingLevel_ = options.thinkingLevel;
  tools_ = std::move(options.tools);
  streamFn_ = options.streamFn ? std::move(options.streamFn) : StreamFn(defaultStreamFn);
  beforeToolCall_ = std::move(options.beforeToolCall);
  afterToolCall_ = std::move(options.afterToolCall);
  externalSchemaResolver_ = std::move(options.externalSchemaResolver);
  messageEndHook_ = std::move(options.messageEndHook);
  toolExecutionMode_ = options.toolExecutionMode;
  steeringMode_ = options.steeringMode;
  followUpMode_ = options.followUpMode;
  sessionId_ = std::move(options.sessionId);
  maxTokens_ = options.maxTokens;
  temperature_ = options.temperature;
  thinkingBudgets_ = options.thinkingBudgets;
  blockImages_ = options.blockImages;
  maxTurns_ = options.maxTurns;
  maxCost_ = options.maxCost;
  queueChanged_ = std::move(options.onQueueChanged);
}

Agent::~Agent() = default;

// ---------------------------------------------------------------------------
// Listeners and state accessors
// ---------------------------------------------------------------------------

void Agent::addEventListener(EventListener listener) {
  if (!listener) return;
  std::lock_guard<std::mutex> lock(mutex_);
  listeners_.push_back(std::move(listener));
}

void Agent::clearEventListeners() {
  std::lock_guard<std::mutex> lock(mutex_);
  listeners_.clear();
}

std::vector<AgentMessage> Agent::messages() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return messages_;
}

size_t Agent::messageCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return messages_.size();
}

std::string Agent::systemPrompt() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return systemPrompt_;
}

void Agent::setSystemPrompt(std::string systemPrompt) {
  std::lock_guard<std::mutex> lock(mutex_);
  systemPrompt_ = std::move(systemPrompt);
}

pi::ai::Model Agent::model() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return model_;
}

std::filesystem::path Agent::cwd() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return cwd_;
}

void Agent::setCwd(std::filesystem::path cwd) {
  std::lock_guard<std::mutex> lock(mutex_);
  cwd_ = std::move(cwd);
}

pi::ai::ProviderConfig Agent::provider() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return provider_;
}

void Agent::setModel(pi::ai::ProviderConfig provider, pi::ai::Model model) {
  std::lock_guard<std::mutex> lock(mutex_);
  provider_ = std::move(provider);
  model_ = std::move(model);
  if (model_.provider.empty()) model_.provider = provider_.id;
  if (provider_.id.empty()) provider_.id = model_.provider;
  if (model_.api.empty()) model_.api = provider_.api;
  if (model_.baseUrl.empty()) model_.baseUrl = provider_.baseUrl;
}

void Agent::setModelId(const std::string& modelId) {
  std::lock_guard<std::mutex> lock(mutex_);
  model_.id = modelId;
}

ThinkingLevel Agent::thinkingLevel() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return thinkingLevel_;
}

void Agent::setThinkingLevel(ThinkingLevel level) {
  std::lock_guard<std::mutex> lock(mutex_);
  thinkingLevel_ = level;
}

void Agent::setThinkingBudgets(std::map<std::string, int64_t> budgets) {
  std::lock_guard<std::mutex> lock(mutex_);
  thinkingBudgets_ = std::move(budgets);
}

void Agent::setBlockImages(bool blockImages) {
  std::lock_guard<std::mutex> lock(mutex_);
  blockImages_ = blockImages;
}

void Agent::addTool(ToolPtr tool) {
  if (!tool) return;
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& existing : tools_) {
    if (existing && existing->name() == tool->name()) {
      existing = std::move(tool);
      return;
    }
  }
  tools_.push_back(std::move(tool));
}

void Agent::setToolHooks(BeforeToolCallHook before, AfterToolCallHook after) {
  std::lock_guard<std::mutex> lock(mutex_);
  beforeToolCall_ = std::move(before);
  afterToolCall_ = std::move(after);
}

bool Agent::removeTool(const std::string& name) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto it = tools_.begin(); it != tools_.end(); ++it) {
    if (*it && (*it)->name() == name) {
      tools_.erase(it);
      return true;
    }
  }
  return false;
}

ToolPtr Agent::findTool(const std::string& name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& tool : tools_) {
    if (tool && tool->name() == name) return tool;
  }
  return nullptr;
}

std::vector<ToolPtr> Agent::tools() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return tools_;
}

std::vector<pi::ai::ToolDefinition> Agent::toolDefinitions() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<pi::ai::ToolDefinition> defs;
  for (const auto& tool : tools_) {
    if (!tool) continue;
    pi::ai::ToolDefinition def;
    def.name = tool->name();
    def.description = tool->description();
    def.parameters = tool->parameters();
    defs.push_back(std::move(def));
  }
  return defs;
}

bool Agent::isStreaming() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return isStreaming_;
}

std::optional<AgentMessage> Agent::streamingMessage() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return streamingMessage_;
}

std::string Agent::errorMessage() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return errorMessage_.value_or("");
}

bool Agent::isAborted() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return activeCancel_ && activeCancel_->isCancelled();
}

ToolExecutionMode Agent::toolExecutionMode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return toolExecutionMode_;
}

void Agent::setToolExecutionMode(ToolExecutionMode mode) {
  std::lock_guard<std::mutex> lock(mutex_);
  toolExecutionMode_ = mode;
}

QueueMode Agent::steeringMode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return steeringMode_;
}

void Agent::setSteeringMode(QueueMode mode) {
  std::lock_guard<std::mutex> lock(mutex_);
  steeringMode_ = mode;
}

QueueMode Agent::followUpMode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return followUpMode_;
}

void Agent::setFollowUpMode(QueueMode mode) {
  std::lock_guard<std::mutex> lock(mutex_);
  followUpMode_ = mode;
}

size_t Agent::pendingMessageCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return steeringQueue_.size() + followUpQueue_.size();
}

void Agent::steer(const std::string& text) { steer(AgentMessage::makeUser(text)); }

void Agent::steer(AgentMessage message) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    steeringQueue_.push_back(std::move(message));
  }
  notifyQueueChanged();
}

void Agent::followUp(const std::string& text) { followUp(AgentMessage::makeUser(text)); }

void Agent::followUp(AgentMessage message) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    followUpQueue_.push_back(std::move(message));
  }
  notifyQueueChanged();
}

void Agent::clearQueue() {
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    changed = !steeringQueue_.empty() || !followUpQueue_.empty();
    steeringQueue_.clear();
    followUpQueue_.clear();
  }
  if (changed) notifyQueueChanged();
}

namespace {

std::string queuedMessageText(const AgentMessage& message) {
  std::string text;
  for (const auto& block : message.content) {
    if (block.type == pi::ai::ContentType::Text) {
      if (!text.empty()) text += " ";
      text += block.text;
    }
  }
  return text;
}

}  // namespace

std::vector<std::string> Agent::steeringQueueTexts() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::string> texts;
  for (const auto& message : steeringQueue_) texts.push_back(queuedMessageText(message));
  return texts;
}

std::vector<std::string> Agent::followUpQueueTexts() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::string> texts;
  for (const auto& message : followUpQueue_) texts.push_back(queuedMessageText(message));
  return texts;
}

void Agent::notifyQueueChanged() {
  std::vector<std::string> steering;
  std::vector<std::string> followUp;
  std::function<void(const std::vector<std::string>&, const std::vector<std::string>&)> callback;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    callback = queueChanged_;
    for (const auto& message : steeringQueue_) steering.push_back(queuedMessageText(message));
    for (const auto& message : followUpQueue_) followUp.push_back(queuedMessageText(message));
  }
  if (!callback) return;
  try {
    callback(steering, followUp);
  } catch (...) {
  }
}

void Agent::abort() {
  std::shared_ptr<CancelToken> token;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    token = activeCancel_;
  }
  if (token) token->cancel();
}

void Agent::setMessages(std::vector<AgentMessage> messages) {
  std::lock_guard<std::mutex> lock(mutex_);
  messages_ = std::move(messages);
}

void Agent::appendMessage(const AgentMessage& message) {
  std::lock_guard<std::mutex> lock(mutex_);
  messages_.push_back(message);
}

void Agent::appendToolResultMessage(const ToolResultMessage& toolResult) {
  AgentMessage message = AgentMessage::makeToolResult(toolResult);
  appendMessage(message);
}

// ---------------------------------------------------------------------------
// Queue draining
// ---------------------------------------------------------------------------

std::vector<AgentMessage> Agent::drainQueue(std::deque<AgentMessage>& queue, QueueMode mode) {
  std::vector<AgentMessage> drained;
  if (queue.empty()) return drained;
  if (mode == QueueMode::All) {
    while (!queue.empty()) {
      drained.push_back(std::move(queue.front()));
      queue.pop_front();
    }
  } else {
    drained.push_back(std::move(queue.front()));
    queue.pop_front();
  }
  return drained;
}

std::vector<AgentMessage> Agent::drainSteering() {
  std::vector<AgentMessage> drained;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    drained = drainQueue(steeringQueue_, steeringMode_);
  }
  if (!drained.empty()) notifyQueueChanged();
  return drained;
}

std::vector<AgentMessage> Agent::drainFollowUp() {
  std::vector<AgentMessage> drained;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    drained = drainQueue(followUpQueue_, followUpMode_);
  }
  if (!drained.empty()) notifyQueueChanged();
  return drained;
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

void Agent::emit(AgentEvent event) {
  std::vector<EventListener> listeners;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners = listeners_;
  }
  std::lock_guard<std::mutex> emitLock(emitMutex_);
  for (const auto& listener : listeners) {
    if (!listener) continue;
    try {
      listener(event);
    } catch (...) {
      // Listener failures must not break the agent loop.
    }
  }
}

void Agent::setMessageEndHook(MessageEndHook hook) {
  std::lock_guard<std::mutex> lock(mutex_);
  messageEndHook_ = std::move(hook);
}

AgentMessage Agent::applyMessageEndHook(const AgentMessage& message) const {
  MessageEndHook hook;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    hook = messageEndHook_;
  }
  if (!hook) return message;
  try {
    return hook(message);
  } catch (...) {
    return message;
  }
}

void Agent::emitMessageEvents(const AgentMessage& message) {
  AgentEvent start;
  start.type = AgentEvent::Type::MessageStart;
  start.message = message;
  emit(std::move(start));
  AgentEvent end;
  end.type = AgentEvent::Type::MessageEnd;
  end.message = message;
  emit(std::move(end));
}

// ---------------------------------------------------------------------------
// Request construction
// ---------------------------------------------------------------------------

pi::ai::StreamRequest Agent::buildRequest() const {
  pi::ai::StreamRequest request;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    request.systemPrompt = systemPrompt_;
    request.tools.reserve(tools_.size());
    for (const auto& tool : tools_) {
      if (!tool) continue;
      pi::ai::ToolDefinition def;
      def.name = tool->name();
      def.description = tool->description();
      def.parameters = tool->parameters();
      request.tools.push_back(std::move(def));
    }
    request.messages.reserve(messages_.size());
    for (const auto& message : messages_) {
      pi::ai::ChatMessage chat = message.toChatMessage();
      if (blockImages_) {
        bool changed = false;
        for (auto& block : chat.content) {
          if (block.type == pi::ai::ContentType::Image) {
            block = pi::ai::ContentBlock::makeText("Image reading is disabled.");
            changed = true;
          }
        }
        if (changed && chat.role == "user") {
          // Keep a single placeholder per image; matches pi behavior closely.
        }
      }
      request.messages.push_back(std::move(chat));
    }
    request.reasoningEffort = thinkingLevelToEffort(thinkingLevel_);
    request.sessionId = sessionId_;
    request.maxTokens = maxTokens_;
    request.temperature = temperature_;
    request.thinkingBudgets = thinkingBudgets_;
  }
  return request;
}

// ---------------------------------------------------------------------------
// Tool execution
// ---------------------------------------------------------------------------

Agent::PreparedToolCall Agent::prepareToolCall(const pi::ai::AssistantMessage& assistant,
                                               const pi::ai::ContentBlock& call, CancelToken& cancel) {
  PreparedToolCall prepared;
  prepared.assistant = assistant;
  prepared.call = call;
  prepared.args = call.arguments;

  if (cancel.isCancelled()) {
    prepared.immediate = true;
    prepared.result = ToolResult::error("Operation aborted");
    prepared.isError = true;
    return prepared;
  }
  prepared.tool = findTool(call.toolName);
  if (!prepared.tool) {
    prepared.immediate = true;
    prepared.result = ToolResult::error("Tool " + call.toolName + " not found");
    prepared.isError = true;
    return prepared;
  }
  if (!call.argumentsError.empty()) {
    prepared.immediate = true;
    prepared.result = ToolResult::error("Invalid arguments for tool \"" + call.toolName +
                                        "\": " + call.argumentsError);
    prepared.isError = true;
    return prepared;
  }
  {
    pi::ai::Json validatedArgs;
    std::string validationError;
    try {
      if (!pi::ai::validateToolArguments(call.toolName, prepared.tool->parameters(), call.arguments,
                                         &validatedArgs, &validationError, nullptr,
                                         externalSchemaResolver_)) {
        prepared.immediate = true;
        prepared.result = ToolResult::error(validationError);
        prepared.isError = true;
        return prepared;
      }
    } catch (const std::exception& error) {
      prepared.immediate = true;
      prepared.result = ToolResult::error(
          "Invalid arguments for tool \"" + call.toolName + "\": " + error.what());
      prepared.isError = true;
      return prepared;
    }
    prepared.args = std::move(validatedArgs);
  }
  if (beforeToolCall_) {
    try {
      BeforeToolCallContext context{&assistant, &call, &prepared.args};
      BeforeToolCallResult result = beforeToolCall_(context, cancel);
      if (result.block) {
        prepared.immediate = true;
        prepared.result = ToolResult::error(
            result.reason.empty() ? ("Tool call blocked: " + call.toolName) : result.reason);
        prepared.result.terminate = result.terminate;
        prepared.isError = true;
        return prepared;
      }
      if (result.args) {
        if (!result.args->isObject()) {
          prepared.immediate = true;
          prepared.result = ToolResult::error("Invalid tool arguments override");
          prepared.isError = true;
          return prepared;
        }
        prepared.args = *result.args;
      }
    } catch (const std::exception& error) {
      prepared.immediate = true;
      prepared.result = ToolResult::error(error.what());
      prepared.isError = true;
      return prepared;
    } catch (...) {
      prepared.immediate = true;
      prepared.result = ToolResult::error("Tool hook failed");
      prepared.isError = true;
      return prepared;
    }
  }
  return prepared;
}

Agent::ExecutedToolCall Agent::executePreparedToolCall(const PreparedToolCall& prepared,
                                                       CancelToken& cancel, bool emitUpdates) {
  ExecutedToolCall executed;
  const auto startedAt = std::chrono::steady_clock::now();
  ToolUpdateCallback onUpdate;
  if (emitUpdates) {
    onUpdate = [&](const ToolResult& partial) {
      AgentEvent event;
      event.type = AgentEvent::Type::ToolExecutionUpdate;
      event.toolCallId = prepared.call.toolCallId;
      event.toolName = prepared.call.toolName;
      event.args = prepared.call.arguments;
      event.result = partial;
      emit(std::move(event));
    };
  }
  try {
    pi::ai::Model model;
    std::filesystem::path cwd;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      model = model_;
      cwd = cwd_;
    }
    pi::agent::ToolExecutionContext context;
    context.cwd = cwd;
    context.model = &model;
    executed.result = prepared.tool->execute(prepared.call.toolCallId, prepared.args, cancel,
                                             onUpdate, context);
    executed.isError = executed.result.isError;
  } catch (const std::exception& error) {
    executed.result = ToolResult::error(error.what());
    executed.isError = true;
  } catch (...) {
    executed.result = ToolResult::error("Tool execution failed");
    executed.isError = true;
  }
  executed.durationMs = elapsedMs(startedAt);
  executed.result.isError = executed.isError;
  return executed;
}

void Agent::applyAfterToolCall(const PreparedToolCall& prepared, ExecutedToolCall& executed,
                               CancelToken& cancel) {
  if (!afterToolCall_) return;
  try {
    AfterToolCallContext context{&prepared.assistant, &prepared.call, &prepared.args,
                                 &executed.result, executed.isError};
    AfterToolCallResult overrideResult = afterToolCall_(context, cancel);
    if (overrideResult.content) executed.result.content = *overrideResult.content;
    if (overrideResult.details) executed.result.details = *overrideResult.details;
    if (overrideResult.usage) executed.result.usage = *overrideResult.usage;
    if (overrideResult.isError) executed.isError = *overrideResult.isError;
    if (overrideResult.terminate) executed.result.terminate = *overrideResult.terminate;
    executed.result.isError = executed.isError;
  } catch (const std::exception& error) {
    executed.result = ToolResult::error(error.what());
    executed.isError = true;
  } catch (...) {
    executed.result = ToolResult::error("Tool result hook failed");
    executed.isError = true;
  }
}

void Agent::emitToolExecutionEnd(const pi::ai::ContentBlock& call, const ToolResult& result,
                                 bool isError, std::optional<int64_t> durationMs) {
  AgentEvent event;
  event.type = AgentEvent::Type::ToolExecutionEnd;
  event.toolCallId = call.toolCallId;
  event.toolName = call.toolName;
  event.result = result;
  event.isError = isError;
  event.durationMs = durationMs;
  emit(std::move(event));
}

ToolResultMessage Agent::makeToolResultMessage(const std::string& toolCallId,
                                               const std::string& toolName, const ToolResult& result,
                                               bool isError, std::optional<int64_t> durationMs) const {
  ToolResultMessage message;
  message.toolCallId = toolCallId;
  message.toolName = toolName;
  message.content = result.content;
  message.details = result.details;
  message.usage = result.usage;
  message.isError = isError;
  message.timestamp = nowMs();
  message.durationMs = durationMs;
  return message;
}

ToolResultMessage Agent::executeSingleTool(const pi::ai::AssistantMessage& assistant,
                                           const pi::ai::ContentBlock& call, CancelToken& cancel,
                                           bool* terminatedOut) {
  AgentEvent start;
  start.type = AgentEvent::Type::ToolExecutionStart;
  start.toolCallId = call.toolCallId;
  start.toolName = call.toolName;
  start.args = call.arguments;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pendingToolCalls_.insert(call.toolCallId);
  }
  emit(std::move(start));

  ExecutedToolCall executed;
  PreparedToolCall prepared = prepareToolCall(assistant, call, cancel);
  if (prepared.immediate) {
    executed.result = prepared.result;
    executed.isError = prepared.isError;
  } else {
    executed = executePreparedToolCall(prepared, cancel, true);
    applyAfterToolCall(prepared, executed, cancel);
  }
  if (terminatedOut && executed.result.terminate) *terminatedOut = true;

  emitToolExecutionEnd(call, executed.result, executed.isError, executed.durationMs);
  ToolResultMessage message =
      makeToolResultMessage(call.toolCallId, call.toolName, executed.result, executed.isError,
                            executed.durationMs);
  AgentMessage agentMessage = AgentMessage::makeToolResult(message);
  agentMessage = applyMessageEndHook(agentMessage);
  if (agentMessage.toolResult) message = *agentMessage.toolResult;
  emitMessageEvents(agentMessage);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pendingToolCalls_.erase(call.toolCallId);
  }
  return message;
}

std::vector<ToolResultMessage> Agent::failTruncatedToolCalls(
    const std::vector<pi::ai::ContentBlock>& toolCalls) {
  std::vector<ToolResultMessage> messages;
  for (const auto& call : toolCalls) {
    AgentEvent start;
    start.type = AgentEvent::Type::ToolExecutionStart;
    start.toolCallId = call.toolCallId;
    start.toolName = call.toolName;
    start.args = call.arguments;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pendingToolCalls_.insert(call.toolCallId);
    }
    emit(std::move(start));

    ToolResult result = ToolResult::error(
        "Tool call \"" + call.toolName +
        "\" was not executed: the response hit the output token limit, so its arguments may be "
        "truncated. Re-issue the tool call with complete arguments.");
    emitToolExecutionEnd(call, result, true, std::nullopt);
    ToolResultMessage message =
        makeToolResultMessage(call.toolCallId, call.toolName, result, true, std::nullopt);
    AgentMessage toolMessage = AgentMessage::makeToolResult(message);
    toolMessage = applyMessageEndHook(toolMessage);
    if (toolMessage.toolResult) message = *toolMessage.toolResult;
    emitMessageEvents(toolMessage);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pendingToolCalls_.erase(call.toolCallId);
    }
    messages.push_back(std::move(message));
  }
  return messages;
}

Agent::ExecutedToolBatch Agent::executeToolCalls(
    const pi::ai::AssistantMessage& assistant, const std::vector<pi::ai::ContentBlock>& toolCalls,
    CancelToken& cancel) {
  ExecutedToolBatch batch;
  bool hasSequential = toolExecutionMode_ == ToolExecutionMode::Sequential;
  if (!hasSequential) {
    for (const auto& call : toolCalls) {
      ToolPtr tool = findTool(call.toolName);
      if (tool && tool->executionMode() == ToolExecutionMode::Sequential) {
        hasSequential = true;
        break;
      }
    }
  }

  if (hasSequential) {
    bool allTerminate = !toolCalls.empty();
    for (const auto& call : toolCalls) {
      bool callTerminated = false;
      ToolResultMessage message = executeSingleTool(assistant, call, cancel, &callTerminated);
      if (!callTerminated) allTerminate = false;
      batch.messages.push_back(std::move(message));
    }
    batch.terminate = allTerminate;
    return batch;
  }

  // Parallel path: preflight sequentially, then run allowed tools concurrently.
  std::vector<PreparedToolCall> preparedCalls;
  preparedCalls.reserve(toolCalls.size());
  for (const auto& call : toolCalls) {
    AgentEvent start;
    start.type = AgentEvent::Type::ToolExecutionStart;
    start.toolCallId = call.toolCallId;
    start.toolName = call.toolName;
    start.args = call.arguments;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pendingToolCalls_.insert(call.toolCallId);
    }
    emit(std::move(start));

    PreparedToolCall prepared = prepareToolCall(assistant, call, cancel);
    if (prepared.immediate) {
      emitToolExecutionEnd(call, prepared.result, prepared.isError, std::nullopt);
      std::lock_guard<std::mutex> lock(mutex_);
      pendingToolCalls_.erase(call.toolCallId);
    }
    preparedCalls.push_back(std::move(prepared));
  }

  const size_t count = preparedCalls.size();
  std::vector<ExecutedToolCall> results(count);
  for (size_t i = 0; i < count; ++i) {
    if (preparedCalls[i].immediate) {
      results[i].result = preparedCalls[i].result;
      results[i].isError = preparedCalls[i].isError;
    }
  }

  std::vector<std::thread> threads;
  threads.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (preparedCalls[i].immediate) continue;
    threads.emplace_back([this, &preparedCalls, &results, i, &cancel]() {
      ExecutedToolCall executed;
      if (cancel.isCancelled()) {
        executed.result = ToolResult::error("Operation aborted");
        executed.isError = true;
      } else {
        executed = executePreparedToolCall(preparedCalls[i], cancel, true);
        applyAfterToolCall(preparedCalls[i], executed, cancel);
      }
      emitToolExecutionEnd(preparedCalls[i].call, executed.result, executed.isError,
                           executed.durationMs);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        pendingToolCalls_.erase(preparedCalls[i].call.toolCallId);
      }
      results[i] = std::move(executed);
    });
  }
  for (auto& thread : threads) {
    if (thread.joinable()) thread.join();
  }

  bool allTerminate = !preparedCalls.empty();
  std::vector<ToolResultMessage> messages;
  messages.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (!results[i].result.terminate) allTerminate = false;
    ToolResultMessage message = makeToolResultMessage(
        preparedCalls[i].call.toolCallId, preparedCalls[i].call.toolName, results[i].result,
        results[i].isError, results[i].durationMs);
    emitMessageEvents(AgentMessage::makeToolResult(message));
    messages.push_back(std::move(message));
  }
  batch.messages = std::move(messages);
  batch.terminate = allTerminate;
  return batch;
}

// ---------------------------------------------------------------------------
// Run loop
// ---------------------------------------------------------------------------

RunResult Agent::prompt(const std::string& text) { return prompt(AgentMessage::makeUser(text)); }

RunResult Agent::prompt(AgentMessage message) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (isStreaming_) {
      return RunResult{false, "Agent is already processing", pi::ai::StopReason::Pending, {}};
    }
    isStreaming_ = true;
    errorMessage_.reset();
    activeCancel_ = std::make_shared<CancelToken>();
  }
  appendMessage(message);
  std::vector<AgentMessage> newMessages{message};

  AgentEvent start;
  start.type = AgentEvent::Type::AgentStart;
  emit(std::move(start));
  AgentEvent turnStart;
  turnStart.type = AgentEvent::Type::TurnStart;
  emit(std::move(turnStart));
  emitMessageEvents(message);

  std::vector<AgentMessage> pending = drainSteering();
  return runLoop(std::move(newMessages), std::move(pending), true);
}

RunResult Agent::continueRun() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (isStreaming_) {
      return RunResult{false, "Agent is already processing", pi::ai::StopReason::Pending, {}};
    }
    if (messages_.empty()) {
      return RunResult{false, "Cannot continue: no messages in context", pi::ai::StopReason::Pending, {}};
    }
    const auto& last = messages_.back();
    if (last.role == AgentMessage::Role::Assistant) {
      return RunResult{false, "Cannot continue from message role: assistant",
                       pi::ai::StopReason::Pending, {}};
    }
    isStreaming_ = true;
    errorMessage_.reset();
    activeCancel_ = std::make_shared<CancelToken>();
  }

  AgentEvent start;
  start.type = AgentEvent::Type::AgentStart;
  emit(std::move(start));
  AgentEvent turnStart;
  turnStart.type = AgentEvent::Type::TurnStart;
  emit(std::move(turnStart));
  std::vector<AgentMessage> pending = drainSteering();
  return runLoop({}, std::move(pending), true);
}

RunResult Agent::runLoop(std::vector<AgentMessage> newMessages, std::vector<AgentMessage> pending,
                         bool inTurn) {
  std::shared_ptr<CancelToken> cancel;
  StreamFn streamFn;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cancel = activeCancel_;
    streamFn = streamFn_;
  }
  if (!cancel) cancel = std::make_shared<CancelToken>();
  if (!streamFn) streamFn = StreamFn(defaultStreamFn);

  auto finishRun = [&](RunResult result) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      isStreaming_ = false;
      streamingMessage_.reset();
      pendingToolCalls_.clear();
      activeCancel_.reset();
    }
    return result;
  };

  bool hasMoreToolCalls = true;
  pi::ai::StopReason lastStopReason = pi::ai::StopReason::Stop;
  int64_t modelCallCount = 0;
  double accumulatedCost = 0.0;
  while (true) {
    while (hasMoreToolCalls || !pending.empty()) {
      if (!inTurn) {
        AgentEvent turnStart;
        turnStart.type = AgentEvent::Type::TurnStart;
        emit(std::move(turnStart));
        inTurn = true;
      }
      for (auto& message : pending) {
        AgentMessage transformed = applyMessageEndHook(message);
        appendMessage(transformed);
        newMessages.push_back(transformed);
        emitMessageEvents(transformed);
      }
      pending.clear();

      pi::ai::StreamRequest request = buildRequest();
      pi::ai::ProviderConfig provider;
      pi::ai::Model model;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        provider = provider_;
        model = model_;
      }

      std::string requestedThinkingLevel;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        requestedThinkingLevel = thinkingLevelToEffort(thinkingLevel_);
        if (requestedThinkingLevel.empty()) requestedThinkingLevel = "off";
      }
      const auto streamStartedAt = std::chrono::steady_clock::now();
      pi::ai::AssistantMessage assistantMessage;
      bool started = false;
      std::string limitError;
      if (maxTurns_ && modelCallCount >= *maxTurns_) {
        limitError = "Run limit exceeded: maximum turns (" + std::to_string(*maxTurns_) +
                     ") reached";
      } else if (maxCost_ && accumulatedCost >= *maxCost_ - 1e-12) {
        std::ostringstream costText;
        costText << *maxCost_;
        limitError = "Run limit exceeded: maximum cost ($" + costText.str() + ") reached";
      }
      if (!limitError.empty()) {
        assistantMessage.api = model.api;
        assistantMessage.provider = model.provider;
        assistantMessage.model = model.id;
        assistantMessage.stopReason = pi::ai::StopReason::Error;
        assistantMessage.errorMessage = limitError;
        assistantMessage.timestamp = nowMs();
        assistantMessage.thinkingLevel = requestedThinkingLevel;
        assistantMessage.durationMs = elapsedMs(streamStartedAt);
        AgentEvent startEvent;
        startEvent.type = AgentEvent::Type::MessageStart;
        startEvent.message = AgentMessage::makeAssistant(assistantMessage);
        emit(std::move(startEvent));
      } else if (cancel->isCancelled()) {
        assistantMessage.api = model.api;
        assistantMessage.provider = model.provider;
        assistantMessage.model = model.id;
        assistantMessage.stopReason = pi::ai::StopReason::Aborted;
        assistantMessage.errorMessage = "Request was aborted";
        assistantMessage.timestamp = nowMs();
        assistantMessage.thinkingLevel = requestedThinkingLevel;
        assistantMessage.durationMs = elapsedMs(streamStartedAt);
      } else {
        ++modelCallCount;
        StreamCallbacks callbacks;
        callbacks.cancel = cancel.get();
        callbacks.onEvent = [&](const pi::ai::StreamEvent& event) {
          if (event.type == pi::ai::StreamEvent::Type::Done ||
              event.type == pi::ai::StreamEvent::Type::Error) {
            return;
          }
          if (!event.partial) return;
          AgentMessage snapshot = AgentMessage::makeAssistant(*event.partial);
          {
            std::lock_guard<std::mutex> lock(mutex_);
            streamingMessage_ = snapshot;
          }
          if (event.type == pi::ai::StreamEvent::Type::Start) {
            started = true;
            AgentEvent startEvent;
            startEvent.type = AgentEvent::Type::MessageStart;
            startEvent.message = snapshot;
            emit(std::move(startEvent));
          } else {
            AgentEvent update;
            update.type = AgentEvent::Type::MessageUpdate;
            update.message = snapshot;
            update.streamEvent = event;
            emit(std::move(update));
          }
        };
        StreamResult streamResult;
        try {
          streamResult = streamFn(provider, model, request, callbacks);
        } catch (const std::exception& error) {
          streamResult.ok = false;
          streamResult.error = error.what();
          streamResult.message.api = model.api;
          streamResult.message.provider = model.provider;
          streamResult.message.model = model.id;
          streamResult.message.stopReason = pi::ai::StopReason::Error;
          streamResult.message.errorMessage = streamResult.error;
          streamResult.message.timestamp = nowMs();
        } catch (...) {
          streamResult.ok = false;
          streamResult.error = "Stream function threw";
          streamResult.message.api = model.api;
          streamResult.message.provider = model.provider;
          streamResult.message.model = model.id;
          streamResult.message.stopReason = pi::ai::StopReason::Error;
          streamResult.message.errorMessage = streamResult.error;
          streamResult.message.timestamp = nowMs();
        }
        assistantMessage = std::move(streamResult.message);
        if (assistantMessage.api.empty()) assistantMessage.api = model.api;
        if (assistantMessage.provider.empty()) assistantMessage.provider = model.provider;
        if (assistantMessage.model.empty()) assistantMessage.model = model.id;
        if (assistantMessage.timestamp == 0) assistantMessage.timestamp = nowMs();
        if (!assistantMessage.thinkingLevel) {
          assistantMessage.thinkingLevel = requestedThinkingLevel;
        }
        if (!assistantMessage.durationMs) {
          assistantMessage.durationMs = elapsedMs(streamStartedAt);
        }
        if (!streamResult.ok) {
          if (assistantMessage.stopReason != pi::ai::StopReason::Aborted &&
              assistantMessage.stopReason != pi::ai::StopReason::Error) {
            assistantMessage.stopReason = cancel->isCancelled() ? pi::ai::StopReason::Aborted
                                                                : pi::ai::StopReason::Error;
          }
          if (!assistantMessage.errorMessage) {
            assistantMessage.errorMessage = finalizeErrorText(assistantMessage, streamResult.error);
          }
        }
        if (!started) {
          AgentEvent startEvent;
          startEvent.type = AgentEvent::Type::MessageStart;
          startEvent.message = AgentMessage::makeAssistant(assistantMessage);
          emit(std::move(startEvent));
        }
      }

      accumulatedCost += assistantMessage.usage.cost.total;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        streamingMessage_.reset();
      }
      AgentMessage assistantAgentMessage = AgentMessage::makeAssistant(assistantMessage);
      assistantAgentMessage = applyMessageEndHook(assistantAgentMessage);
      if (assistantAgentMessage.assistant) assistantMessage = *assistantAgentMessage.assistant;
      appendMessage(assistantAgentMessage);
      newMessages.push_back(assistantAgentMessage);
      {
        AgentEvent endEvent;
        endEvent.type = AgentEvent::Type::MessageEnd;
        endEvent.message = assistantAgentMessage;
        emit(std::move(endEvent));
      }
      lastStopReason = assistantMessage.stopReason;

      if (assistantMessage.stopReason == pi::ai::StopReason::Error ||
          assistantMessage.stopReason == pi::ai::StopReason::Aborted) {
        std::string errorText = finalizeErrorText(assistantMessage, "");
        {
          std::lock_guard<std::mutex> lock(mutex_);
          errorMessage_ = errorText;
        }
        AgentEvent turnEnd;
        turnEnd.type = AgentEvent::Type::TurnEnd;
        turnEnd.message = assistantAgentMessage;
        emit(std::move(turnEnd));
        AgentEvent agentEnd;
        agentEnd.type = AgentEvent::Type::AgentEnd;
        agentEnd.messages = newMessages;
        emit(std::move(agentEnd));
        RunResult result;
        result.ok = false;
        result.error = errorText;
        result.stopReason = assistantMessage.stopReason;
        result.newMessages = std::move(newMessages);
        return finishRun(std::move(result));
      }

      std::vector<pi::ai::ContentBlock> toolCalls;
      for (const auto& block : assistantMessage.content) {
        if (block.type == pi::ai::ContentType::ToolCall) toolCalls.push_back(block);
      }

      std::vector<ToolResultMessage> toolResults;
      bool terminate = false;
      if (!toolCalls.empty()) {
        if (assistantMessage.stopReason == pi::ai::StopReason::Length) {
          toolResults = failTruncatedToolCalls(toolCalls);
          hasMoreToolCalls = true;
        } else {
          ExecutedToolBatch batch = executeToolCalls(assistantMessage, toolCalls, *cancel);
          terminate = batch.terminate;
          toolResults = std::move(batch.messages);
          hasMoreToolCalls = !terminate;
        }
        for (const auto& toolResult : toolResults) {
          AgentMessage toolResultMessage = AgentMessage::makeToolResult(toolResult);
          appendMessage(toolResultMessage);
          newMessages.push_back(toolResultMessage);
        }
      } else {
        hasMoreToolCalls = false;
      }
      {
        AgentEvent turnEnd;
        turnEnd.type = AgentEvent::Type::TurnEnd;
        turnEnd.message = assistantAgentMessage;
        turnEnd.toolResults = toolResults;
        emit(std::move(turnEnd));
      }
      inTurn = false;
      pending = drainSteering();
    }

    std::vector<AgentMessage> followUp = drainFollowUp();
    if (!followUp.empty()) {
      pending = std::move(followUp);
      hasMoreToolCalls = false;
      continue;
    }
    break;
  }

  AgentEvent agentEnd;
  agentEnd.type = AgentEvent::Type::AgentEnd;
  agentEnd.messages = newMessages;
  emit(std::move(agentEnd));

  RunResult result;
  result.ok = true;
  result.stopReason = lastStopReason;
  result.newMessages = std::move(newMessages);
  return finishRun(std::move(result));
}

std::string layerVersion() { return "pi-cpp-agent/p0-3"; }

}  // namespace pi::agent
