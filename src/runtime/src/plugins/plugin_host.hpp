#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"

namespace pi::runtime::js {
class JsLoop;
class JsRuntime;
}  // namespace pi::runtime::js

namespace pi::runtime::detail {

// QuickJS pi-cpp plugin host. Loads TypeScript/JavaScript plugins using the
// pi-cpp plugin API from <cwd>/.pi-cpp/plugins, <agentDir>/plugins, explicit
// paths and packages using package.json "pi-cpp".plugins / index.{ts,js}.
class PluginHost {
 public:
  struct Core;
  using UiHandler = std::function<pi::ai::Json(const std::string& method,
                                               const pi::ai::Json& params)>;
  using HostBridge = std::function<pi::ai::Json(const std::string& op,
                                                const pi::ai::Json& params)>;

  struct CommandInfo {
    std::string name;
    std::string baseName;
    std::string description;
    std::string argumentHint;
    std::string extensionName;
    std::string manifestPath;
    std::string scope;
  };

  PluginHost(std::string cwd, std::string agentDir, bool enabled,
            const std::set<std::string>& reservedToolNames = {},
            const std::vector<std::string>& extraPaths = {},
            const std::vector<std::string>& excludedPaths = {},
            const std::vector<std::string>& excludePatterns = {},
            bool projectTrusted = true,
            const std::vector<std::string>& cliPaths = {});
  ~PluginHost();

  PluginHost(const PluginHost&) = delete;
  PluginHost& operator=(const PluginHost&) = delete;

  std::vector<pi::agent::ToolPtr> tools() const;
  const std::map<std::string, std::string>& toolExposures() const { return toolExposures_; }
  size_t loadedCount() const { return loadedCount_; }
  size_t wrapperCount() const { return 0; }

  // Runtime plugin load diagnostics (recorded during loading); exposed through
  // RPC get_plugins and useful for doctor/telemetry-style reporting.
  struct PluginDiagnostic {
    std::string name;
    std::string path;
    std::string scope;
    bool project = false;
    std::string status;  // "loaded" | "failed" | "skipped"
    double loadMs = 0.0;
    std::string error;
  };
  struct CacheStats {
    size_t transpileFiles = 0;
    size_t transpileCacheHits = 0;
    size_t bytecodeHits = 0;
    size_t bytecodeWrites = 0;
  };
  std::vector<PluginDiagnostic> diagnostics() const { return diagnostics_; }
  CacheStats cacheStats() const { return cacheStats_; }

  pi::agent::BeforeToolCallHook beforeToolCallHook() const;
  pi::agent::AfterToolCallHook afterToolCallHook() const;

  void setUiHandler(UiHandler handler);
  // Host bridge for advanced M2-B ops (session changes, sendMessage, compact,
  // executeTool, model/thinking changes, provider registration, ...).
  void setHostBridge(HostBridge bridge);
  // Merges top-level keys into the host snapshot visible to extension context
  // (session, model, thinkingLevel, contextUsage, systemPrompt, tools, ...).
  void updateHostSnapshot(const pi::ai::Json& patch);
  pi::ai::Json hostSnapshot() const;
  // Synchronously runs a hook event (e.g. input, before_provider_request,
  // before_provider_headers, after_provider_response) through extension
  // handlers and returns the combined JSON result (null when no handler
  // produced a value). Thread-safe.
  pi::ai::Json runHook(const std::string& eventName, const pi::ai::Json& event) const;
  // Strict user_bash dispatch: handler errors / invalid results propagate as
  // exceptions (fail-closed) instead of falling back to local execution.
  pi::ai::Json runUserBashHook(const pi::ai::Json& event) const;
  // Runs operations.exec stored in the bootstrap by a user_bash handler.
  pi::ai::Json executeUserBashOperations(
      const std::string& handle, const std::string& command, const std::string& cwd,
      pi::agent::CancelToken* cancel,
      const std::function<void(const std::string&)>& onData) const;
  // M2-B remaining: routes a request for a virtual model registered via
  // pi.registerVirtualModel(). Returns the extension's route result.
  pi::ai::Json routeVirtualModel(const pi::ai::Json& request) const;
  std::vector<pi::ai::Json> registeredProviders() const;
  std::vector<pi::ai::Json> registeredVirtualModels() const;
  std::vector<pi::ai::Json> registeredMcpServers() const;
  std::vector<pi::ai::Json> registeredFlags() const;
  std::vector<pi::ai::Json> registeredShortcuts() const;
  // Applies raw CLI extension flag values (name -> optional string value) to
  // the effective flag values after extensions have registered their flags.
  // Returns user-facing diagnostics for unknown flags / missing string values.
  std::vector<std::string> applyFlagValues(
      const std::map<std::string, std::optional<std::string>>& provided);
  pi::ai::Json effectiveFlagValues() const;
  std::optional<std::vector<std::string>> takePendingActiveTools();
  // Core codemode worker jobs (used by the built-in codemode tool).
  pi::ai::Json startCodemodeJob(const pi::ai::Json& params) const;
  pi::ai::Json pollCodemodeJob(int jobId) const;
  void disposeCodemodeJob(int jobId) const;
  pi::ai::Json invokeShortcut(const std::string& shortcut,
                              const pi::ai::Json& context = pi::ai::Json()) const;

  // Dispatches an upstream-style extension event (`session_start`, `tool_call`,
  // agent events, ...). Runs asynchronously on the JS loop thread.
  void emitEvent(const std::string& eventName, const pi::ai::Json& payload);

  const std::vector<CommandInfo>& commands() const { return commandInfos_; }
  bool hasCommand(const std::string& invocationName) const;
  pi::ai::Json executeCommand(const std::string& invocationName, const std::string& args,
                              const std::string& rawInput, const pi::ai::Json& context,
                              pi::agent::CancelToken* cancel = nullptr);

  // M2-C rendering/UI extension callbacks (safe to call from any non-JS thread).
  pi::ai::Json renderCustomMessage(const std::string& customType, const pi::ai::Json& message,
                                   const pi::ai::Json& options = pi::ai::Json(),
                                   int width = 80) const;
  pi::ai::Json renderCustomEntry(const std::string& customType, const pi::ai::Json& entry,
                                 const pi::ai::Json& options = pi::ai::Json(),
                                 int width = 80) const;
  pi::ai::Json renderTool(const std::string& toolName, const std::string& phase,
                          const pi::ai::Json& payload, const pi::ai::Json& options = pi::ai::Json(),
                          const pi::ai::Json& context = pi::ai::Json(), int width = 80) const;
  std::string transformMarkdown(const std::string& text, const pi::ai::Json& context) const;
  pi::ai::Json autocompleteGet(const pi::ai::Json& lines, int cursorLine, int cursorCol,
                               bool force = false) const;
  pi::ai::Json autocompleteApply(const pi::ai::Json& lines, int cursorLine, int cursorCol,
                                 const pi::ai::Json& item, const std::string& prefix) const;
  pi::ai::Json terminalInput(const std::string& data) const;
  bool customInput(int64_t customId, const std::string& data) const;
  bool customCancel(int64_t customId) const;
  pi::ai::Json renderEditor(int width, const pi::ai::Json& context = pi::ai::Json()) const;
  bool editorInput(const std::string& data) const;

 private:
  struct Entry {
    std::string path;
    std::string name;
    std::string scope;
    bool project = false;
  };

  std::vector<Entry> discoverEntries(const std::vector<std::string>& extraPaths,
                                     const std::vector<std::string>& excludedPaths,
                                     const std::vector<std::string>& excludePatterns,
                                     bool projectTrusted) const;
  // Extension load timing breakdown (enabled by PI_CPP_PLUGIN_PROFILE).
  struct Profile {
    bool enabled = false;
    std::string runtime;
    double discoverMs = 0;
    double setupMs = 0;
    double bootstrapMs = 0;
    double cryptoMs = 0;
    double importsMs = 0;
    double applyMs = 0;
    double snapshotsMs = 0;
    double transpileMs = 0;
    size_t transpileFiles = 0;
    size_t transpileCacheHits = 0;
    size_t bytecodeHits = 0;
    size_t bytecodeWrites = 0;
    std::vector<std::pair<std::string, double>> perExtension;
  };
  std::vector<std::string> loadAll(js::JsRuntime& runtime, const std::vector<Entry>& entries,
                                   Profile* profile = nullptr);
  void buildSnapshots();

  std::string cwd_;
  std::string agentDir_;
  bool enabled_ = true;
  // Explicit `--plugin` paths (temporary scope): loaded even when discovery is
  // disabled and exempt from exclude patterns.
  std::vector<std::string> cliPaths_;
  std::shared_ptr<Core> core_;
  std::unique_ptr<js::JsLoop> loop_;
  std::vector<pi::agent::ToolPtr> tools_;
  std::map<std::string, std::string> toolExposures_;
  std::vector<CommandInfo> commandInfos_;
  size_t loadedCount_ = 0;
  std::vector<PluginDiagnostic> diagnostics_;
  CacheStats cacheStats_;
};

}  // namespace pi::runtime::detail
