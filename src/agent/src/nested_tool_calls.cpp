#include "pi/agent/nested_tool_calls.hpp"

#include <algorithm>
#include <utility>

namespace pi::agent {

namespace {

std::chrono::steady_clock::time_point nowSteady() { return std::chrono::steady_clock::now(); }

int64_t elapsedMsSince(std::chrono::steady_clock::time_point start) {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now() - start).count();
}

// Concatenated text blocks of a tool result, used as the nested call's error
// text (pi's `textOf`).
std::string textOf(const ToolResult& result) {
  std::string out;
  for (const auto& block : result.content) {
    if (block.type != pi::ai::ContentType::Text) continue;
    if (!out.empty()) out += "\n";
    out += block.text;
  }
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// NestedCallRecorder
// ---------------------------------------------------------------------------

NestedToolCallRecord* NestedCallRecorder::start(const std::string& id, const std::string& name,
                                                const pi::ai::Json& arguments) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (calls_.size() >= NestedCallLimits::maxCalls) {
    complete_ = false;
    return nullptr;
  }
  auto record = std::make_unique<NestedToolCallRecord>();
  record->id = id;
  record->name = name;
  record->status = "unfinished";

  const std::string json = arguments.isNull() ? std::string("{}") : arguments.dump();
  const size_t bytes = json.size();
  if (bytes > NestedCallLimits::maxArgumentBytesPerCall ||
      argumentBytes_ + bytes > NestedCallLimits::maxArgumentBytesTotal) {
    record->argumentsBytes = static_cast<int64_t>(bytes);
    complete_ = false;
  } else {
    // Round-trip through the serialized form so the stored arguments match the
    // bytes that were measured (pi does JSON.parse(JSON.stringify(...))).
    std::string error;
    pi::ai::Json parsed = pi::ai::Json::parse(json, &error);
    if (error.empty()) {
      record->arguments = std::move(parsed);
    } else {
      record->argumentsBytes = static_cast<int64_t>(bytes);
      complete_ = false;
    }
    argumentBytes_ += bytes;
  }

  NestedToolCallRecord* raw = record.get();
  calls_.push_back(std::move(record));
  startedAt_.emplace(raw, nowSteady());
  return raw;
}

void NestedCallRecorder::finish(NestedToolCallRecord* record, bool isError,
                                const std::string& errorText) {
  if (!record) return;
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = startedAt_.find(record);
  if (it == startedAt_.end()) return;
  record->status = isError ? "error" : "ok";
  record->durationMs = elapsedMsSince(it->second);
  startedAt_.erase(it);
  if (isError && !errorText.empty()) {
    record->error = errorText.substr(0, NestedCallLimits::maxErrorChars);
  }
}

void NestedCallRecorder::addUsage(const pi::ai::Usage& usage) {
  std::lock_guard<std::mutex> lock(mutex_);
  usage_ = usage_ ? combineUsage(*usage_, usage) : usage;
}

std::optional<NestedToolCalls> NestedCallRecorder::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (calls_.empty() && complete_) return std::nullopt;
  NestedToolCalls out;
  out.calls.reserve(calls_.size());
  bool allFinished = true;
  for (const auto& call : calls_) {
    out.calls.push_back(*call);
    if (call->status == "unfinished") allFinished = false;
  }
  out.complete = complete_ && allFinished;
  return out;
}

// ---------------------------------------------------------------------------
// NestedToolCallRunner
// ---------------------------------------------------------------------------

NestedToolCallRunner::NestedToolCallRunner(NestedToolCallHost host) : host_(std::move(host)) {}

NestedToolCallOutcome NestedToolCallRunner::execute(const std::string& callerId,
                                                    const std::string& name,
                                                    const pi::ai::Json& args,
                                                    const NestedToolCallOptions& options) {
  // A nested call always belongs to a model-issued call. The bridge can be
  // reached without one (a generic extension context rather than a tool), in
  // which case the calls share a synthetic scope and carry no parent id.
  const std::string scopeId = callerId.empty() ? std::string("nested") : callerId;
  std::shared_ptr<NestedCallRecorder> recorder;
  int nextId = 1;
  bool holdsQueue = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = scopes_.find(scopeId);
    if (it == scopes_.end()) {
      CallScope scope;
      scope.recorder = std::make_shared<NestedCallRecorder>();
      it = scopes_.emplace(scopeId, std::move(scope)).first;
    }
    recorder = it->second.recorder;
    nextId = it->second.nextId++;
    holdsQueue = it->second.holdsQueue;
  }

  const std::string nestedId = scopeId + "/" + std::to_string(nextId);
  pi::ai::ContentBlock toolCall =
      pi::ai::ContentBlock::makeToolCall(nestedId, name, args.isNull() ? pi::ai::Json::object() : args);
  NestedToolCallRecord* record = recorder->start(nestedId, name, toolCall.arguments);

  if (host_.emit) {
    AgentEvent start;
    start.type = AgentEvent::Type::ToolExecutionStart;
    start.toolCallId = nestedId;
    start.toolName = name;
    start.args = toolCall.arguments;
    start.parentToolCallId = callerId;
    host_.emit(std::move(start));
  }

  // A nested call runs exclusively when the agent is sequential or the target
  // tool asks for it, unless this call already holds the queue (its own nested
  // calls must not wait on it).
  bool exclusive = false;
  if (!holdsQueue) {
    if (host_.isSequential && host_.isSequential()) {
      exclusive = true;
    } else if (host_.getTools) {
      for (const auto& tool : host_.getTools()) {
        if (tool && tool->name() == name &&
            tool->executionMode() == ToolExecutionMode::Sequential) {
          exclusive = true;
          break;
        }
      }
    }
  }

  std::unique_lock<std::mutex> queueLock;
  if (exclusive) {
    queueLock = std::unique_lock<std::mutex>(queueMutex_);
    queueCv_.wait(queueLock, [this] { return !queueBusy_; });
    queueBusy_ = true;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    CallScope nestedScope;
    nestedScope.recorder = recorder;
    nestedScope.nextId = 1;
    nestedScope.holdsQueue = holdsQueue || exclusive;
    scopes_[nestedId] = std::move(nestedScope);
  }

  NestedToolCallOutcome outcome;
  bool ran = false;
  try {
    if (host_.runToolCall) {
      NestedToolCallOptions runOptions;
      runOptions.signal = options.signal;
      runOptions.cwd = options.cwd;
      runOptions.onUpdate = [&](const ToolResult& partial) {
        if (options.onUpdate) options.onUpdate(partial);
        if (!host_.emit) return;
        AgentEvent update;
        update.type = AgentEvent::Type::ToolExecutionUpdate;
        update.toolCallId = nestedId;
        update.toolName = name;
        update.args = toolCall.arguments;
        update.result = partial;
        update.parentToolCallId = callerId;
        host_.emit(std::move(update));
      };
      outcome = host_.runToolCall(toolCall, callerId, runOptions);
      ran = true;
    } else {
      outcome.result = ToolResult::error("Nested tool execution is unavailable");
      outcome.isError = true;
    }
  } catch (const std::exception& error) {
    outcome.result = ToolResult::error(error.what());
    outcome.isError = true;
    ran = true;
  } catch (...) {
    outcome.result = ToolResult::error("Nested tool execution failed");
    outcome.isError = true;
    ran = true;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    scopes_.erase(nestedId);
  }
  if (exclusive) {
    queueBusy_ = false;
    queueLock.unlock();
    queueCv_.notify_all();
  }

  recorder->finish(record, outcome.isError, textOf(outcome.result));
  // Nested results are not persisted, so their usage is only counted through
  // the recorder.
  if (outcome.result.usage) recorder->addUsage(*outcome.result.usage);

  if (host_.emit) {
    AgentEvent end;
    end.type = AgentEvent::Type::ToolExecutionEnd;
    end.toolCallId = nestedId;
    end.toolName = name;
    end.result = outcome.result;
    end.isError = outcome.isError;
    if (ran && outcome.durationMs) end.durationMs = outcome.durationMs;
    end.parentToolCallId = callerId;
    host_.emit(std::move(end));
  }
  return outcome;
}

std::optional<NestedCallSummary> NestedToolCallRunner::takeRecord(const std::string& toolCallId) {
  std::shared_ptr<NestedCallRecorder> recorder;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = scopes_.find(toolCallId);
    if (it == scopes_.end()) return std::nullopt;
    recorder = it->second.recorder;
    scopes_.erase(it);
  }
  NestedCallSummary summary;
  summary.calls = recorder->snapshot();
  summary.usage = recorder->totalUsage();
  return summary;
}

void NestedToolCallRunner::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  scopes_.clear();
}

}  // namespace pi::agent
