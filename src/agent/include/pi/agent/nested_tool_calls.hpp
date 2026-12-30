#pragma once

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "pi/agent/cancel.hpp"
#include "pi/agent/types.hpp"

namespace pi::agent {

// Collects the nested calls of one model-issued tool call, including calls made
// by nested tools. The snapshot becomes `nestedCalls` on the tool result
// message. Mirrors pi's `NestedCallRecorder`.
class NestedCallRecorder {
 public:
  // Record a call as it starts. Returns nullptr when the call is dropped
  // (maxCalls reached); the record is still marked incomplete.
  NestedToolCallRecord* start(const std::string& id, const std::string& name,
                              const pi::ai::Json& arguments);

  // Finish a record previously returned by start(). `record` may be nullptr
  // (dropped call), in which case nothing happens.
  void finish(NestedToolCallRecord* record, bool isError, const std::string& errorText);

  void addUsage(const pi::ai::Usage& usage);

  const std::optional<pi::ai::Usage>& totalUsage() const { return usage_; }

  // Copy of the record so far, or nullopt when no nested call was made.
  std::optional<NestedToolCalls> snapshot() const;

 private:
  mutable std::mutex mutex_;
  // Records are boxed so the pointers handed out by start() stay valid while
  // later calls are appended.
  std::vector<std::unique_ptr<NestedToolCallRecord>> calls_;
  std::map<const NestedToolCallRecord*, std::chrono::steady_clock::time_point> startedAt_;
  bool complete_ = true;
  size_t argumentBytes_ = 0;
  // Summed usage of every nested result, including calls dropped from the record.
  std::optional<pi::ai::Usage> usage_;
};

// Outcome of one nested call, matching pi's `AgentToolCallOutcome` subset that
// the runner needs.
struct NestedToolCallOutcome {
  ToolResult result;
  bool isError = false;
  std::optional<int64_t> durationMs;
};

struct NestedToolCallOptions {
  // Defaults to the calling tool's signal when null.
  CancelToken* signal = nullptr;
  // Receives partial results of the nested tool, in addition to
  // `tool_execution_update` events.
  ToolUpdateCallback onUpdate;
  // Working directory for the nested call; the agent's own cwd when unset.
  std::optional<std::filesystem::path> cwd;
};

// Host services the runner needs; supplied by the agent.
struct NestedToolCallHost {
  // Tools nested calls resolve against.
  std::function<std::vector<ToolPtr>()> getTools;
  // Whether every nested call runs exclusively, as when the agent executes tool
  // calls sequentially.
  std::function<bool()> isSequential;
  // Run the call through the tool pipeline, with hooks that report
  // `parentToolCallId`.
  std::function<NestedToolCallOutcome(const pi::ai::ContentBlock& toolCall,
                                      const std::string& parentToolCallId,
                                      const NestedToolCallOptions& options)>
      runToolCall;
  std::function<void(AgentEvent)> emit;
};

// What the nested calls of one model-issued tool call leave on its tool result
// message.
struct NestedCallSummary {
  // Becomes `nestedCalls`. nullopt when no nested call was made.
  std::optional<NestedToolCalls> calls;
  // Summed usage of the nested results, added to the message's `usage`.
  std::optional<pi::ai::Usage> usage;
};

// Runs calls a tool makes through `ctx.executeTool()`. The agent loop does not
// know about them: each one goes through the agent's tool pipeline with its own
// hooks, emits `tool_execution_*` events with `parentToolCallId`, and is
// recorded on the model-issued call's tool result message.
//
// Mirrors pi's `NestedToolCallRunner`, including the exclusive-queue rule that
// keeps sequential nested calls from running concurrently.
class NestedToolCallRunner {
 public:
  explicit NestedToolCallRunner(NestedToolCallHost host);

  // Run `name` on behalf of the call `callerId`. The nested call gets the id
  // `<callerId>/<n>`. Never throws for tool failures: they come back as
  // `isError = true`.
  NestedToolCallOutcome execute(const std::string& callerId, const std::string& name,
                                const pi::ai::Json& args,
                                const NestedToolCallOptions& options = {});

  // Remove and return the record of the nested calls a model-issued call made.
  std::optional<NestedCallSummary> takeRecord(const std::string& toolCallId);

  void clear();

 private:
  struct CallScope {
    std::shared_ptr<NestedCallRecorder> recorder;
    int nextId = 1;
    // Set inside a call that holds the exclusive queue, so its own nested calls
    // do not wait on it.
    bool holdsQueue = false;
  };

  NestedToolCallHost host_;
  mutable std::mutex mutex_;
  // Scopes by the id of the calling tool call.
  std::map<std::string, CallScope> scopes_;
  // Serializes nested calls that must not run concurrently.
  std::mutex queueMutex_;
  std::condition_variable queueCv_;
  bool queueBusy_ = false;
};

}  // namespace pi::agent
