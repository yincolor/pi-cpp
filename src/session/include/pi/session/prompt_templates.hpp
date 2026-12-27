#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace pi::session {

struct PromptTemplate {
  std::string name;
  std::string description;
  std::string argumentHint;
  std::string content;
  std::string filePath;
  // sourceInfo pieces (pi RpcSlashCommand.sourceInfo)
  std::string source = "local";
  std::string scope = "user";  // user | project | temporary
  std::string baseDir;
};

struct PromptTemplateDiagnostic {
  std::string message;
  std::string path;
};

struct LoadPromptTemplatesOptions {
  std::filesystem::path cwd;
  // User/global config directory (e.g. ~/.config/.pi-cpp or --agent-dir).
  std::filesystem::path agentDir;
  // Optional read-only fallback config directory (e.g. ~/.pi/agent).
  std::filesystem::path fallbackAgentDir;
  // Explicit prompt template files/directories (--prompt-template).
  std::vector<std::string> promptPaths;
  std::vector<std::string> excludedPaths;
  std::vector<std::string> excludePatterns;
  bool includeDefaults = true;
  // When false, project-scoped discovery (cwd .pi/.pi-cpp prompts) is
  // skipped. Explicit promptPaths still load.
  bool projectTrusted = true;
};

// Shell-like argument parser matching pi's parseCommandArgs:
// quotes only open at token start, \" / \' escape the quote, unmatched quotes
// stay literal.
std::vector<std::string> parsePromptTemplateArgs(const std::string& argsString);

// Substitute $1/$2, $@, $ARGUMENTS, ${N:-default}, ${@:-default}, ${@:N},
// ${@:N:L}. Replacement is non-recursive.
std::string substitutePromptTemplateArgs(const std::string& content,
                                         const std::vector<std::string>& args);

class PromptTemplateRegistry {
 public:
  static PromptTemplateRegistry load(const LoadPromptTemplatesOptions& options);

  const std::vector<PromptTemplate>& templates() const { return templates_; }
  const std::vector<PromptTemplateDiagnostic>& diagnostics() const { return diagnostics_; }
  const PromptTemplate* find(const std::string& name) const;

  // Expands "/name args" if the template exists; returns false otherwise.
  bool expandCommand(const std::string& input, std::string* expanded) const;

 private:
  bool isExcluded(const std::filesystem::path& path) const;
  void loadFile(const std::filesystem::path& filePath, const std::string& scope,
                const std::filesystem::path& baseDir);
  void loadDirectory(const std::filesystem::path& directory, const std::string& scope,
                     const std::filesystem::path& baseDir);
  void addTemplate(PromptTemplate tpl);

  std::vector<PromptTemplate> templates_;
  std::vector<PromptTemplateDiagnostic> diagnostics_;
  std::vector<std::string> excludedPaths_;
  std::vector<std::string> excludePatterns_;
};

}  // namespace pi::session
