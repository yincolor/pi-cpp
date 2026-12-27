#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/image.hpp"

namespace pi::tools {

std::string layerVersion();

// ---------------------------------------------------------------------------
// Output truncation (matches pi's truncate.ts defaults)
// ---------------------------------------------------------------------------

inline constexpr int kDefaultMaxLines = 2000;
inline constexpr int kDefaultMaxBytes = 50 * 1024;
inline constexpr int kGrepMaxLineLength = 500;

struct TruncationResult {
  std::string content;
  bool truncated = false;
  // "lines", "bytes", or "" when not truncated
  std::string truncatedBy;
  int64_t totalLines = 0;
  int64_t totalBytes = 0;
  int64_t outputLines = 0;
  int64_t outputBytes = 0;
  bool lastLinePartial = false;
  bool firstLineExceedsLimit = false;
  int maxLines = kDefaultMaxLines;
  int maxBytes = kDefaultMaxBytes;
};

TruncationResult truncateHead(const std::string& content, int maxLines = kDefaultMaxLines,
                              int maxBytes = kDefaultMaxBytes);
TruncationResult truncateTail(const std::string& content, int maxLines = kDefaultMaxLines,
                              int maxBytes = kDefaultMaxBytes);
std::string formatSize(int64_t bytes);

// ---------------------------------------------------------------------------
// D1: bash executable resolution
// ---------------------------------------------------------------------------

struct BashOptions {
  std::filesystem::path cwd = std::filesystem::current_path();
  // Priority 1: explicit settings.json `bash.path`.
  std::string configuredPath;
  // Priority 2: PI_CPP_BASH. If empty and useEnvironment is true, read it from the process env.
  std::string envPath;
  bool useEnvironment = true;
  // PATH used for lookup. If empty and useEnvironment is true, read PATH from the process env.
  std::string pathEnv;
  // Priority 4 probes (common install locations) can be disabled for tests/tight environments.
  bool enableSystemProbes = true;
  // Prefix prepended to every command (settings.json shellCommandPrefix).
  std::string commandPrefix;
  // Override platform detection in tests (defaults to compile-time OS).
  std::optional<bool> windows;

  BashOptions() = default;
  explicit BashOptions(std::filesystem::path workingDir) : cwd(std::move(workingDir)) {}
};

struct BashResolution {
  bool found = false;
  std::string executable;
  std::vector<std::string> prefixArgs;
  std::string source;  // config | env | path | common | wsl
  std::string error;
};

BashResolution resolveBash(const BashOptions& options);

// Structured RPC/print bash execution result (combined stdout+stderr, tail-truncated).
struct BashCommandResult {
  std::string output;
  std::optional<int> exitCode;
  bool cancelled = false;
  bool truncated = false;
  std::optional<std::string> fullOutputPath;
  std::optional<std::string> fullOutputError;
};

BashCommandResult executeBashCommand(const std::string& command, const BashOptions& options,
                                     pi::agent::CancelToken& cancel,
                                     const std::function<void(const std::string&)>& onChunk = {});

// Finalizes already-captured output (e.g. from extension-provided bash
// operations) using the same truncation / full-output file behavior.
BashCommandResult finalizeBashCommandResult(const std::string& output,
                                            std::optional<int> exitCode,
                                            bool cancelled);

// ---------------------------------------------------------------------------
// Built-in tools
// ---------------------------------------------------------------------------

struct ReadToolOptions {
  bool autoResizeImages = true;
  pi::ai::ImageResizeOptions resizeOptions;
};
std::shared_ptr<pi::agent::Tool> createReadTool(std::filesystem::path cwd,
                                                ReadToolOptions options = {});
std::shared_ptr<pi::agent::Tool> createWriteTool(std::filesystem::path cwd);
std::shared_ptr<pi::agent::Tool> createEditTool(std::filesystem::path cwd);
std::shared_ptr<pi::agent::Tool> createBashTool(BashOptions options);
std::shared_ptr<pi::agent::Tool> createGrepTool(std::filesystem::path cwd);
std::shared_ptr<pi::agent::Tool> createFindTool(std::filesystem::path cwd);
std::shared_ptr<pi::agent::Tool> createLsTool(std::filesystem::path cwd);

// read / write / edit / bash / grep / find / ls
std::vector<pi::agent::ToolPtr> createDefaultTools(std::filesystem::path cwd,
                                                   BashOptions bashOptions = {},
                                                   ReadToolOptions readOptions = {});

}  // namespace pi::tools
