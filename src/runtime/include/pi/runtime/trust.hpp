#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pi::runtime {

// Normalize a path for project trust comparisons (absolute, canonical if possible).
std::string canonicalizeTrustPath(const std::filesystem::path& path);

// Returns true when the project directory contains resources gated by trust:
// .pi/ or .pi-cpp/ entries (settings.json, mcp.json, extensions, skills,
// prompts, SYSTEM.md, APPEND_SYSTEM.md) or .agents/skills in the cwd or an
// ancestor (excluding the user's ~/.agents/skills).
bool hasTrustRequiringProjectResources(const std::filesystem::path& cwd);

struct ProjectTrustUpdate {
  std::string path;
  std::optional<bool> decision;
};

struct ProjectTrustEntry {
  std::string path;
  bool decision = false;
};

struct ProjectTrustOption {
  std::string label;
  bool trusted = false;
  std::vector<ProjectTrustUpdate> updates;
  std::string savedPath;
};

// Parent directory used by the "Trust parent folder" option (canonical unless root).
std::optional<std::string> projectTrustParentPath(const std::string& cwd);

// Selector options matching upstream `/trust` (no session-only options by default).
std::vector<ProjectTrustOption> projectTrustOptions(const std::string& cwd,
                                                    bool includeSessionOnly = false);

// Persistent project trust decisions stored in <agent-dir>/trust.json.
// Keys are canonicalized project paths; decisions are true/false/null.
class ProjectTrustStore {
 public:
  explicit ProjectTrustStore(std::filesystem::path agentDir);
  const std::filesystem::path& path() const { return path_; }

  // Nearest decision for cwd or an ancestor; nullopt when no entry exists.
  std::optional<bool> get(const std::filesystem::path& cwd, std::string* error = nullptr) const;

  // Nearest decision plus the path/key that supplied it.
  std::optional<ProjectTrustEntry> getEntry(const std::filesystem::path& cwd,
                                            std::string* error = nullptr) const;

  // Set/remove the decision for cwd (exact path, not ancestors).
  bool set(const std::filesystem::path& cwd, std::optional<bool> decision,
           std::string* error = nullptr) const;

  // Apply multiple updates atomically (one lock/read/write); null decision removes.
  bool setMany(const std::vector<ProjectTrustUpdate>& updates,
               std::string* error = nullptr) const;

 private:
  std::filesystem::path path_;
};

}  // namespace pi::runtime
