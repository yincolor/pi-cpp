#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

// Optional Node.js backend for pi extensions (M5): runs extension code inside a
// `node` worker_threads Worker and bridges synchronous host calls over a JSONL
// stdin/stdout protocol. Used by PiExtHost when --extension-runtime node|auto
// selects Node.
class NodeBackend {
 public:
  using HostCallHandler = std::function<std::optional<pi::ai::Json>(
      const std::string& op, const std::vector<pi::ai::Json>& args)>;

  NodeBackend();
  ~NodeBackend();

  NodeBackend(const NodeBackend&) = delete;
  NodeBackend& operator=(const NodeBackend&) = delete;

  bool start(const std::string& cwd, const std::string& cacheDir,
             const pi::ai::Json& config, HostCallHandler handler, std::string* error);
  void stop();
  bool isRunning() const;
  size_t loadedCount() const;

  pi::ai::Json callGlobal(const std::string& name, const pi::ai::Json& args,
                          int timeoutMs = 30000);
  pi::ai::Json callGlobalStrict(const std::string& name, const pi::ai::Json& args,
                                int timeoutMs = 30000);
  pi::ai::Json callTool(int handle, const std::string& toolCallId,
                        const pi::ai::Json& params, const pi::ai::Json& context,
                        int timeoutMs = 30000);
  pi::ai::Json callCommand(int handle, const std::string& args,
                           const std::string& rawInput, const pi::ai::Json& context,
                           int timeoutMs = 30000);
  pi::ai::Json dispatchHook(const std::string& eventName, const pi::ai::Json& event);
  pi::ai::Json dispatchHookStrict(const std::string& eventName, const pi::ai::Json& event);
  void dispatchEvent(const std::string& eventName, const pi::ai::Json& payload);

  static std::string findNodeExecutable();

 private:
  struct Pending;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace pi::runtime::detail
