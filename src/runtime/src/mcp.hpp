#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"
#include "mcp_oauth.hpp"

namespace pi::runtime::detail {

struct McpServerRequestHandlers {
  std::function<pi::ai::Json(const pi::ai::Json& params)> sampling;
  std::function<pi::ai::Json(const pi::ai::Json& params)> elicitation;
};

// MCP stdio client (Phase 2B). Reads user-level mcp.json from the pi-cpp
// config directory with read-through fallback to the pi agent directory,
// connects enabled stdio servers, performs initialize + tools/list, and
// registers their tools as mcp__<server>__<tool>.
//
// Supports stdio and Streamable HTTP transports (legacy SSE is rejected),
// MCP OAuth, project-level mcp.json (trust-gated) and MCP resource tools.
// Tools are exposed through codemode by default; direct/deferred/hidden
// exposures can be selected per server/tool.
// available yet (effective default is direct, unless a server/tool sets exposure
// to hidden).
class McpHost {
 public:
  struct Connection;
  using ProviderAuthResolver = std::function<std::string(const std::string& providerId)>;
  McpHost(std::string cwd, std::string configDir, std::string fallbackAgentDir, bool enabled,
          bool projectTrusted = false, const std::set<std::string>& reservedToolNames = {},
          ProviderAuthResolver providerAuth = {},
          const std::vector<pi::ai::Json>& externalServers = {});
  ~McpHost();

  // Runtime extension MCP registration (pi.registerMcpServer / unregisterMcpServer).
  void addServer(const std::string& name, const pi::ai::Json& entry,
                 const std::set<std::string>& reservedToolNames);
  void removeServer(const std::string& name);
  // Reconnect servers that needed sign-in after credentials were stored by
  // another process (`pi-cpp mcp login`, e.g. a step-up sign-in).
  void reconnectSignedIn();

  McpHost(const McpHost&) = delete;
  McpHost& operator=(const McpHost&) = delete;

  std::vector<pi::agent::ToolPtr> tools() const;
  // Registered tool name -> exposure ("direct", "deferred", "codemode").
  const std::map<std::string, std::string>& toolExposures() const { return toolExposures_; }
  size_t serverCount() const { return serverCount_; }
  size_t toolCount() const { return tools_.size(); }
  // Connected server summary for diagnostics and TUI /mcp.
  pi::ai::Json statusJson() const;

  // Internal helpers used by the built-in MCP resource/prompt tools.
  pi::agent::ToolResult listMcpResources(const pi::ai::Json& args, bool templates,
                                         pi::agent::CancelToken& cancel);
  pi::agent::ToolResult readMcpResource(const pi::ai::Json& args,
                                        pi::agent::CancelToken& cancel);
  pi::agent::ToolResult listMcpPrompts(const pi::ai::Json& args,
                                       pi::agent::CancelToken& cancel);
  pi::agent::ToolResult getMcpPrompt(const pi::ai::Json& args,
                                     pi::agent::CancelToken& cancel);
  // Lazy server lifecycle helpers (config "lazy": true).
  pi::agent::ToolResult listMcpServers(const pi::ai::Json& args,
                                       pi::agent::CancelToken& cancel);
  pi::agent::ToolResult listMcpServerTools(const pi::ai::Json& args,
                                           pi::agent::CancelToken& cancel);
  pi::agent::ToolResult callMcpTool(const pi::ai::Json& args,
                                    pi::agent::CancelToken& cancel);
  Connection* ensureLazyConnected(const std::string& name);

  // Server-initiated sampling/elicitation handlers (optional).
  void setSamplingHandler(std::function<pi::ai::Json(const pi::ai::Json&)> handler);
  void setElicitationHandler(std::function<pi::ai::Json(const pi::ai::Json&)> handler);
  // Re-list tools for servers that sent notifications/tools/list_changed.
  void refreshDirty();

 private:
  void loadConfigFile(const std::filesystem::path& path, std::map<std::string, pi::ai::Json>& entries,
                      bool projectScope = false);
  void connectServer(const std::string& name, const pi::ai::Json& entry,
                     const std::set<std::string>& reservedToolNames);
  void syncMetaTools();
  void recordFailedServer(const std::string& name, const pi::ai::Json& entry,
                          const std::string& error, bool needsAuth,
                          const pi::ai::Json& challenge);
  std::string storedTokensSnapshot(const std::string& name, const std::string& url) const;
  void updateServerStatus(const std::string& name, const pi::ai::Json& status);

  std::string cwd_;
  bool projectTrusted_ = false;
  ProviderAuthResolver providerAuth_;
  McpOAuthStore oauthStore_;
  std::shared_ptr<McpServerRequestHandlers> requestHandlers_ =
      std::make_shared<McpServerRequestHandlers>();
  mutable std::mutex refreshMutex_;
  std::vector<std::shared_ptr<Connection>> connections_;
  mutable std::vector<pi::agent::ToolPtr> tools_;
  std::map<std::string, std::string> toolExposures_;
  std::set<std::string> baseReservedToolNames_;
  std::set<std::string> toolNames_;
  std::set<std::string> registeredMetaTools_;
  std::set<std::string> serverNamespaces_;
  std::map<std::string, pi::ai::Json> serverEntries_;
  std::map<std::string, pi::ai::Json> failedServers_;
  size_t serverCount_ = 0;
  std::vector<pi::ai::Json> serverStatus_;
  std::map<std::string, pi::ai::Json> lazyEntries_;
  std::map<std::string, pi::ai::Json> toolCache_;
  std::string cachePath_;
};

}  // namespace pi::runtime::detail
