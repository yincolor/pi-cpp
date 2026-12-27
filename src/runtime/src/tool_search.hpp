#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "pi/agent/types.hpp"

namespace pi::runtime::detail {

// Registry of tools that are not declared to the model until loaded through
// tool_search (MCP/extension tools with `deferred` or `codemode` exposure).
class DeferredToolRegistry {
 public:
  struct Entry {
    pi::agent::ToolPtr tool;
    std::string exposure;
    std::string namespaceName;
  };

  void add(const pi::agent::ToolPtr& tool, const std::string& exposure,
           const std::string& namespaceName);
  std::vector<Entry> entries() const;
  bool isLoaded(const std::string& name) const;
  void markLoaded(const std::string& name);
  void resetLoaded();

 private:
  mutable std::mutex mutex_;
  std::map<std::string, Entry> entries_;
  std::set<std::string> loaded_;
};

// Build the built-in `tool_search` tool. `activate` is called for every newly
// loaded tool so the host can add it to the active agent.
pi::agent::ToolPtr createToolSearchTool(std::shared_ptr<DeferredToolRegistry> registry,
                                       std::function<void(const pi::agent::ToolPtr&)> activate);

}  // namespace pi::runtime::detail
