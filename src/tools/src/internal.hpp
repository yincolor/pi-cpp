#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "pi/agent/cancel.hpp"
#include "pi/ai/json.hpp"
#include "pi/tools/tools.hpp"

namespace pi::tools::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

void checkCancelled(pi::agent::CancelToken& cancel);

fs::path resolveToCwd(const std::string& path, const fs::path& cwd);
// Resolve a path that should already exist, trying Unicode/macOS spelling variants.
// `spelling` receives the spelling that was found (or the original input when none).
fs::path findExistingPath(const std::string& path, const fs::path& cwd,
                          std::string* spelling = nullptr);
std::string readFileBytes(const fs::path& path);
void writeFileBytes(const fs::path& path, const std::string& content);

std::string requireString(const Json& args, const char* key);
std::optional<std::string> optionalString(const Json& args, const char* key);
std::optional<double> optionalNumber(const Json& args, const char* key);
std::optional<bool> optionalBool(const Json& args, const char* key);
int64_t effectiveLimit(const Json& args, const char* key, int64_t defaultValue);

Json truncationToJson(const TruncationResult& truncation);

std::string base64Encode(const std::string& bytes);
std::string toLower(std::string value);
bool endsWith(const std::string& value, const std::string& suffix);
std::string replaceAll(std::string value, const std::string& from, const std::string& to);

// Glob matching with '*' (no slash), '**' (any including slash), '?' (one non-slash).
// Patterns containing '/' match the relative path; otherwise the basename is matched.
bool globMatch(const std::string& pattern, const std::string& relativePath, bool ignoreCase = false);

// Gitignore-style matching for a simple pattern list (used by grep/find).
class GitignoreMatcher {
 public:
  struct Rule {
    std::string pattern;
    bool negated = false;
    bool dirOnly = false;
    bool hasSlash = false;
  };

  void loadFile(const fs::path& path);
  bool ignored(const std::string& relativePath, bool isDirectory) const;

 private:
  std::vector<Rule> rules_;
};

std::string tempFilePath(const std::string& prefix, const std::string& extension);
std::string randomToken();

}  // namespace pi::tools::detail
