#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace pi::session {

struct SkillDiagnostic {
  std::string message;
  std::string path;
};

struct Skill {
  std::string name;
  std::string description;
  std::string whenToUse;
  std::string filePath;
  std::string baseDir;
  std::string body;
  bool disableModelInvocation = false;
};

struct LoadSkillsOptions {
  std::filesystem::path cwd;
  std::filesystem::path agentDir;
  std::vector<std::string> skillPaths;
  std::vector<std::string> excludedPaths;
  std::vector<std::string> excludePatterns;
  bool includeDefaults = true;
  // When false, project-scoped discovery (cwd .pi/.pi-cpp skills and
  // .agents/skills directories) is skipped. Explicit skillPaths still load.
  bool projectTrusted = true;
};

struct ParsedFrontmatter {
  std::map<std::string, std::string> values;
  std::string body;
  bool hadFrontmatter = false;
};

// Parses a simple YAML frontmatter block (key: value, quoted strings, booleans,
// basic block scalars). Returns false only when a frontmatter block is opened
// but never closed.
bool parseSkillFrontmatter(const std::string& rawContent, ParsedFrontmatter& out);

bool parseSkillFile(const std::filesystem::path& filePath, Skill& out,
                    std::vector<SkillDiagnostic>* diagnostics,
                    bool standaloneMarkdown = false);

class SkillRegistry {
 public:
  static SkillRegistry load(const LoadSkillsOptions& options);

  const std::vector<Skill>& skills() const { return skills_; }
  const std::vector<SkillDiagnostic>& diagnostics() const { return diagnostics_; }
  const Skill* find(const std::string& name) const;

  // Pi-compatible <available_skills> system-prompt index. Skills with
  // disable-model-invocation are omitted.
  std::string systemPromptIndex() const;
  static std::string formatSkillsForPrompt(const std::vector<Skill>& skills);

  // Expands "/skill:<name> [args]" into the pi skill block. Returns false for
  // unknown commands (caller passes the original text through).
  bool expandCommand(const std::string& input, std::string* expanded) const;

 private:
  void loadDir(const std::filesystem::path& dir, bool includeRootFiles,
               bool followHidden = false);
  void addSkill(Skill skill, const std::string& path);

  bool isExcluded(const std::filesystem::path& path) const;
  std::vector<Skill> skills_;
  std::vector<SkillDiagnostic> diagnostics_;
  std::vector<std::string> seenDirs_;
  std::vector<std::string> excludedPaths_;
  std::vector<std::string> excludePatterns_;
};

}  // namespace pi::session
