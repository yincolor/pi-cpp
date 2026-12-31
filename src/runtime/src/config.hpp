#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/retry.hpp"
#include "pi/ai/types.hpp"
#include "pi/session/session.hpp"
#include "packages_manager.hpp"

namespace pi::runtime::detail {

// `quietStartup` (upstream: `boolean | "header"`): `Off` = start-up header and
// details are printed, `Header` = only the header, `All` = no start-up output.
enum class QuietStartup { Off, Header, All };

struct CliOptions {
  std::string mode = "text";
  std::string provider;
  std::string model;
  std::string agentDir;
  std::string cwd;
  bool noSession = false;
  bool noExtensions = false;
  bool noMcp = false;
  // `--offline`: same as PI_OFFLINE=1 (startup network operations disabled).
  bool offline = false;
  // `--verbose`: print startup details (overrides quietStartup upstream).
  bool verbose = false;
  std::string extensionRuntime;
  std::optional<bool> projectTrustOverride;
  bool print = false;
  bool noSkills = false;
  bool noPromptTemplates = false;
  bool noContextFiles = false;
  bool exportMode = false;
  bool listModels = false;
  std::string exportInput;
  std::string exportOutput;
  std::string listModelsSearch;
  std::string sessionPath;
  std::string sessionId;
  std::string sessionDir;
  std::string sessionName;
  bool continueRecent = false;
  bool resume = false;
  std::string forkSession;
  std::vector<std::string> fileArgs;
  std::string apiKey;
  std::string systemPrompt;
  std::vector<std::string> appendSystemPrompt;
  std::string thinking;
  bool noTools = false;
  bool noBuiltinTools = false;
  std::vector<std::string> toolPatterns;
  std::vector<std::string> excludeToolPatterns;
  std::vector<std::string> modelPatterns;
  std::vector<std::string> promptTemplatePaths;
  std::vector<std::string> skillPaths;
  // `--theme <path>` (repeatable), `--use-theme <name>`, `--no-themes`.
  std::vector<std::string> themePaths;
  std::string useTheme;
  bool noThemes = false;
  // `--tui-mode regular|fullscreen` (overrides settings `tuiMode`).
  std::string tuiMode;
  // Parse-time CLI diagnostics (missing or invalid option values).
  std::vector<std::string> cliDiagnostics;
  // `-e/--extension` values: extension files/directories or `builtin:<name>`.
  std::vector<std::string> extensionPaths;
  bool help = false;
  bool version = false;
  std::vector<std::string> positional;
  std::vector<std::string> extraArgs;
  // Raw unknown CLI options (name without leading dashes -> value, or nullopt
  // for a bare boolean flag). Validated against extension flags at runtime.
  std::map<std::string, std::optional<std::string>> extensionFlags;
  std::string maxTurnsInput;
  std::string maxCostInput;
  std::string outputSchema;
};

struct RuntimeConfig {
  std::string cwd;
  std::string agentDir;
  std::string piCppDir;
  std::string sessionConfigDir;
  pi::ai::ModelRegistry registry;
  pi::ai::ProviderConfig provider;
  pi::ai::Model model;
  bool hasModel = false;
  pi::agent::ThinkingLevel thinkingLevel = pi::agent::ThinkingLevel::Off;
  pi::agent::ThinkingLevel defaultThinkingLevel = pi::agent::ThinkingLevel::Medium;
  std::vector<std::string> enabledModels;
  std::vector<std::string> disabledProviders;
  std::map<std::string, pi::agent::ThinkingLevel> modelThinkingLevels;
  std::map<std::string, pi::agent::ThinkingLevel> patternThinking;
  std::map<std::string, int64_t> thinkingBudgets;
  struct NoticesConfig {
    bool cacheMisses = false;
    bool cacheWarming = false;
    bool compactionCosts = false;
    bool reasoningDrops = false;
  };
  NoticesConfig notices;
  // Global-only because each cache-warming refresh costs money.
  std::string cacheWarming = "idle";
  // Changelog/onboarding state (upstream settings-manager fields).
  bool collapseChangelog = false;
  std::string lastChangelogVersion;
  bool radiusIntroShown = false;
  std::map<std::string, std::string> extensionChangelogVersions;
  std::vector<PackageChangelogEntry> extensionChangelogs;
  struct CompactionModelOverride {
    std::optional<int64_t> reserveTokens;
    std::optional<int64_t> keepRecentTokens;
  };
  std::map<std::string, CompactionModelOverride> compactionModelOverrides;
  int64_t branchSummaryReserveTokens = 16384;
  bool branchSummarySkipPrompt = false;
  std::string shellPath;
  std::string shellCommandPrefix;
  bool imageAutoResize = true;
  bool blockImages = false;
  bool showImages = true;
  int64_t imageWidthCells = 60;
  std::string httpProxy;
  int64_t httpIdleTimeoutMs = 300000;
  std::string transport = "auto";
  int64_t websocketConnectTimeoutMs = 15000;
  std::vector<std::string> extensionPaths;
  // Explicit `-e/--extension` paths: temporary scope, loaded even under
  // --no-extensions, and exempt from `extensions` exclude patterns.
  std::vector<std::string> cliExtensionPaths;
  // Built-in extensions named explicitly with `-e builtin:<name>`; they stay
  // enabled even when `--no-extensions` is passed.
  std::set<std::string> explicitBuiltinExtensions;
  // Diagnostics for CLI extension resources (unknown builtin, missing path).
  std::vector<std::string> extensionDiagnostics;
  // Diagnostics for settings values that are invalid and fall back to defaults.
  std::vector<std::string> settingsDiagnostics;
  std::vector<std::string> skillExcludePaths;
  std::vector<std::string> skillExcludePatterns;
  std::vector<std::string> promptExcludePaths;
  std::vector<std::string> promptExcludePatterns;
  std::vector<std::string> extensionExcludePaths;
  std::vector<std::string> extensionExcludePatterns;
  std::vector<std::string> themes;
  std::vector<std::string> themeExcludePaths;
  std::vector<std::string> themeExcludePatterns;
  // Effective theme request: CLI `--use-theme` > settings `theme` > empty.
  std::string theme;
  // `--no-themes`: disable configured theme discovery; explicit `--theme` paths stay.
  bool noThemes = false;
  // Resolved `tuiMode` request: CLI `--tui-mode` > settings `tuiMode` > "regular".
  std::string tuiMode = "regular";
  // pi-cpp renders the line-based TUI; `fullscreen` is accepted but not mapped.
  std::string tuiModeEffective = "regular";
  std::vector<std::string> tuiDiagnostics;
  // Theme CLI/resource diagnostics (missing path, unsupported runtime).
  std::vector<std::string> themeDiagnostics;
  std::map<std::string, bool> builtinExtensionToggles;
  pi::ai::Json keybindings = pi::ai::Json::object();
  std::vector<std::string> keybindingDiagnostics;
  std::optional<std::vector<std::string>> defaultTools;
  std::string codemodeMode = "on";
  int64_t codemodeInlineBudget = 0;
  int64_t codemodeTimeoutMs = 30000;
  int64_t codemodeMemoryLimitMb = 256;
  bool noTools = false;
  bool noBuiltinTools = false;
  std::vector<std::string> toolPatterns;
  std::vector<std::string> excludeToolPatterns;
  pi::agent::QueueMode steeringMode = pi::agent::QueueMode::OneAtATime;
  pi::agent::QueueMode followUpMode = pi::agent::QueueMode::OneAtATime;
  std::string sessionId;
  std::string systemPrompt;
  std::string systemPromptSource;
  std::vector<std::string> appendSystemPrompt;
  struct ContextFile {
    std::string path;
    std::string content;
  };
  std::vector<ContextFile> contextFiles;
  bool noSession = false;
  bool noExtensions = false;
  bool noMcp = false;
  bool verbose = false;
  // `quietStartup`: how much start-up output the TUI shows (see QuietStartup).
  QuietStartup quietStartup = QuietStartup::Off;
  // `hideThinkingBlock`: never render thinking blocks (upstream default false).
  bool hideThinkingBlock = false;
  // `enableSkillCommands`: list skills as `/skill:<name>` commands (default true).
  bool enableSkillCommands = true;
  // `externalEditor`: command for Ctrl+G; empty falls back to $VISUAL/$EDITOR.
  std::string externalEditor;
  // `doubleEscapeAction`: empty-editor double Escape behavior (tree|fork|none).
  std::string doubleEscapeAction = "tree";
  // `sessionShareDestination`: /share target (auto|gist|radius).
  std::string sessionShareDestination = "auto";
  // `treeFilterMode`: initial `/tree` filter (default|no-tools|user-only|labeled-only|all).
  std::string treeFilterMode = "default";
  // `warnings`: warning display switches. Upstream defines `anthropicExtraUsage`;
  // pi-cpp also gates its trust/settings/packages/extensions/themes/tui diagnostics.
  std::map<std::string, bool> warnings = {
      {"anthropicExtraUsage", true},
      {"trust", true},
      {"settings", true},
      {"packages", true},
      {"extensions", true},
      {"themes", true},
      {"tui", true},
  };
  // S12 unsupported layout/fullscreen setting values (validated and recorded
  // for diagnostics/summary, but pi-cpp's line-based TUI does not render them).
  std::string fullscreenExitOutput = "transcript";
  std::string fullscreenScrollbar = "auto";
  bool fullscreenCopyOnSelect = true;
  std::string fullscreenWheelScrollLines = "auto";
  int64_t editorPaddingX = 0;
  int64_t outputPad = 1;
  int64_t autocompleteMaxVisible = 5;
  bool showHardwareCursor = false;
  bool warningEnabled(const std::string& key) const {
    auto it = warnings.find(key);
    return it == warnings.end() || it->second;
  }
  std::string extensionRuntime = "auto";
  bool noSkills = false;
  bool noPromptTemplates = false;
  bool noContextFiles = false;
  bool autoRetry = true;
  pi::ai::RetryPolicy retry;
  std::string defaultProjectTrust = "ask";
  bool projectTrusted = true;
  std::string sessionDir;
  std::string sessionName;
  std::string sessionPath;
  std::vector<std::string> promptTemplatePaths;
  std::vector<std::string> skillPaths;
  pi::session::CompactionSettings compaction;
  std::string authWritePath;
  std::string authFallbackPath;
  std::map<std::string, std::string> authErrors;
  std::vector<std::string> packageDiagnostics;
  std::vector<PackageSourceConfig> packages;
  std::vector<std::string> trustDiagnostics;
  std::optional<int64_t> maxTurns;
  std::optional<double> maxCost;
  std::optional<pi::ai::Json> outputSchema;
};

CliOptions parseCli(int argc, char** argv);
RuntimeConfig loadConfig(const CliOptions& options, std::string* error);
pi::ai::Json modelToJson(const pi::ai::Model& model);
pi::ai::Json providerModelJson(const pi::ai::ProviderConfig& provider,
                               const pi::ai::Model& model);

std::vector<pi::agent::ThinkingLevel> availableThinkingLevels(const pi::ai::Model& model);
pi::agent::ThinkingLevel clampThinkingLevel(const pi::ai::Model& model,
                                            pi::agent::ThinkingLevel level);
bool isProviderDisabled(const RuntimeConfig& config, const std::string& providerId);
std::vector<const pi::ai::Model*> availableModels(const RuntimeConfig& config);
std::vector<const pi::ai::Model*> availableAllModels(const RuntimeConfig& config);
bool isBuiltinToolName(const std::string& name);
bool builtinExtensionEnabled(const RuntimeConfig& config, const std::string& name);
// Whether a built-in extension actually runs: enabled by settings and not
// disabled by --no-extensions, or named explicitly with `-e builtin:<name>`.
// `--no-mcp` still disables the mcp built-in.
bool builtinExtensionActive(const RuntimeConfig& config, const std::string& name);
bool toolPatternMatches(const std::string& pattern, const std::string& name);
std::vector<std::string> filterToolNames(const RuntimeConfig& config,
                                         const std::vector<std::string>& availableNames);

}  // namespace pi::runtime::detail
