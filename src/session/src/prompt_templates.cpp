#include "pi/session/prompt_templates.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <regex>
#include <sstream>

#include "pi/session/skills.hpp"

namespace pi::session {

namespace {
bool simplePromptGlobMatch(const std::string& pattern, const std::string& text) {
  size_t p = 0, t = 0, star = std::string::npos, match = 0;
  while (t < text.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      match = t;
    } else if (star != std::string::npos) {
      p = star + 1;
      t = ++match;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}
}  // namespace


namespace fs = std::filesystem;

namespace {

std::string trim(const std::string& value) {
  size_t start = 0;
  size_t end = value.size();
  while (start < end && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
  while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(start, end - start);
}

bool readFile(const fs::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  out = buffer.str();
  return true;
}

std::string parseTargetValue(const std::string& target, const std::vector<std::string>& args,
                             const std::string& allArgs) {
  if (target == "@" || target == "ARGUMENTS") return allArgs;
  char* end = nullptr;
  long index = std::strtol(target.c_str(), &end, 10);
  if (!end || *end != '\0' || index <= 0) return "";
  if (static_cast<size_t>(index) > args.size()) return "";
  return args[static_cast<size_t>(index - 1)];
}

}  // namespace

std::vector<std::string> parsePromptTemplateArgs(const std::string& argsString) {
  std::vector<std::string> args;
  std::string current;
  bool hasToken = false;
  char inQuote = 0;
  size_t quoteStart = 0;
  for (size_t i = 0; i < argsString.size(); ++i) {
    char ch = argsString[i];
    if (inQuote) {
      if (ch == '\\' && i + 1 < argsString.size() && argsString[i + 1] == inQuote) {
        current.push_back(inQuote);
        ++i;
      } else if (ch == inQuote) {
        inQuote = 0;
      } else {
        current.push_back(ch);
      }
    } else if ((ch == '"' || ch == '\'') && !hasToken) {
      inQuote = ch;
      quoteStart = i;
      hasToken = true;
    } else if (std::isspace(static_cast<unsigned char>(ch))) {
      if (hasToken) {
        args.push_back(current);
        current.clear();
        hasToken = false;
      }
    } else {
      current.push_back(ch);
      hasToken = true;
    }

    if (inQuote && i + 1 == argsString.size()) {
      // Unmatched quote: re-read from the quote character as literal text.
      inQuote = 0;
      current.assign(1, argsString[quoteStart]);
      i = quoteStart;
    }
  }
  if (hasToken) args.push_back(current);
  return args;
}

std::string substitutePromptTemplateArgs(const std::string& content,
                                         const std::vector<std::string>& args) {
  std::string allArgs;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) allArgs.push_back(' ');
    allArgs += args[i];
  }

  static const std::regex pattern(
      R"(\$\{(\d+|ARGUMENTS|@):-([^}]*)\}|\$\{@:(\d+)(?::(\d+))?\}|\$(ARGUMENTS|@|\d+))");
  std::string out;
  auto begin = content.cbegin();
  auto end = content.cend();
  std::smatch match;
  while (std::regex_search(begin, end, match, pattern)) {
    out.append(begin, match[0].first);
    std::string replacement;
    if (match[1].matched) {
      const std::string value = parseTargetValue(match[1].str(), args, allArgs);
      replacement = value.empty() ? match[2].str() : value;
    } else if (match[3].matched) {
      long start = std::strtol(match[3].str().c_str(), nullptr, 10) - 1;
      if (start < 0) start = 0;
      size_t pos = static_cast<size_t>(start);
      std::vector<std::string> slice;
      if (match[4].matched) {
        long length = std::strtol(match[4].str().c_str(), nullptr, 10);
        if (length < 0) length = 0;
        for (size_t i = pos; i < args.size() && i < pos + static_cast<size_t>(length); ++i) {
          slice.push_back(args[i]);
        }
      } else {
        for (size_t i = pos; i < args.size(); ++i) slice.push_back(args[i]);
      }
      for (size_t i = 0; i < slice.size(); ++i) {
        if (i > 0) replacement.push_back(' ');
        replacement += slice[i];
      }
    } else if (match[5].matched) {
      const std::string simple = match[5].str();
      if (simple == "ARGUMENTS" || simple == "@") {
        replacement = allArgs;
      } else {
        long index = std::strtol(simple.c_str(), nullptr, 10) - 1;
        if (index >= 0 && static_cast<size_t>(index) < args.size()) {
          replacement = args[static_cast<size_t>(index)];
        }
      }
    }
    out += replacement;
    begin = match[0].second;
  }
  out.append(begin, end);
  return out;
}

void PromptTemplateRegistry::addTemplate(PromptTemplate tpl) {
  for (const auto& existing : templates_) {
    if (existing.name == tpl.name) return;
  }
  templates_.push_back(std::move(tpl));
}

bool PromptTemplateRegistry::isExcluded(const fs::path& path) const {
  std::error_code ec;
  const fs::path canonical = fs::weakly_canonical(path, ec);
  const std::string full = ec ? path.lexically_normal().string() : canonical.string();
  const std::string lexical = path.lexically_normal().string();
  for (const auto& excluded : excludedPaths_) {
    std::error_code exEc;
    const fs::path exCanonical = fs::weakly_canonical(fs::path(excluded), exEc);
    const std::string exFull = exEc ? fs::path(excluded).lexically_normal().string()
                                    : exCanonical.string();
    if (full == exFull || lexical == exFull || full.rfind(exFull + "/", 0) == 0) return true;
  }
  for (const auto& pattern : excludePatterns_) {
    if (simplePromptGlobMatch(pattern, full) || simplePromptGlobMatch(pattern, lexical) ||
        simplePromptGlobMatch(pattern, path.filename().string())) {
      return true;
    }
  }
  return false;
}

void PromptTemplateRegistry::loadFile(const fs::path& filePath, const std::string& scope,
                                      const fs::path& baseDir) {
  if (isExcluded(filePath)) return;
  std::string raw;
  if (!readFile(filePath, raw)) {
    diagnostics_.push_back({"cannot read prompt template file", filePath.string()});
    return;
  }
  ParsedFrontmatter parsed;
  if (!parseSkillFrontmatter(raw, parsed)) {
    diagnostics_.push_back({"failed to parse prompt template frontmatter", filePath.string()});
    return;
  }
  std::string name = filePath.filename().string();
  if (name.size() > 3 && name.compare(name.size() - 3, 3, ".md") == 0) {
    name.resize(name.size() - 3);
  }
  std::string description;
  auto desc = parsed.values.find("description");
  if (desc != parsed.values.end()) description = desc->second;
  if (description.empty()) {
    std::istringstream lines(parsed.body);
    std::string line;
    while (std::getline(lines, line)) {
      const std::string t = trim(line);
      if (t.empty()) continue;
      description = t.size() > 60 ? t.substr(0, 60) + "..." : t;
      break;
    }
  }
  PromptTemplate tpl;
  tpl.name = name;
  tpl.description = description;
  auto hint = parsed.values.find("argument-hint");
  if (hint != parsed.values.end()) tpl.argumentHint = hint->second;
  tpl.content = parsed.body;
  tpl.filePath = filePath.string();
  tpl.source = "local";
  tpl.scope = scope;
  tpl.baseDir = baseDir.string();
  addTemplate(std::move(tpl));
}

void PromptTemplateRegistry::loadDirectory(const fs::path& directory, const std::string& scope,
                                           const fs::path& baseDir) {
  std::error_code ec;
  if (!fs::exists(directory, ec) || !fs::is_directory(directory, ec)) return;
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(directory, ec)) {
    if (ec) break;
    std::error_code typeEc;
    if (!entry.is_regular_file(typeEc) || typeEc) continue;
    const std::string name = entry.path().filename().string();
    if (name.size() > 3 && name.compare(name.size() - 3, 3, ".md") == 0) {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  for (const auto& file : files) loadFile(file, scope, baseDir);
}

PromptTemplateRegistry PromptTemplateRegistry::load(const LoadPromptTemplatesOptions& options) {
  PromptTemplateRegistry registry;
  registry.excludedPaths_ = options.excludedPaths;
  registry.excludePatterns_ = options.excludePatterns;
  const fs::path cwd = options.cwd.empty() ? fs::current_path() : options.cwd;
  if (options.includeDefaults) {
    if (!options.agentDir.empty()) {
      const fs::path dir = options.agentDir / "prompts";
      registry.loadDirectory(dir, "user", dir);
    }
    if (!options.fallbackAgentDir.empty() && options.fallbackAgentDir != options.agentDir) {
      const fs::path dir = options.fallbackAgentDir / "prompts";
      registry.loadDirectory(dir, "user", dir);
    }
    if (options.projectTrusted) {
      const fs::path piProject = cwd / ".pi" / "prompts";
      registry.loadDirectory(piProject, "project", piProject);
      const fs::path cppProject = cwd / ".pi-cpp" / "prompts";
      registry.loadDirectory(cppProject, "project", cppProject);
    }
  }
  for (const auto& rawPath : options.promptPaths) {
    fs::path path(rawPath);
    if (path.empty()) continue;
    if (path.is_relative()) path = cwd / path;
    std::error_code ec;
    if (!fs::exists(path, ec)) continue;
    if (fs::is_directory(path, ec)) {
      registry.loadDirectory(path, "temporary", path);
    } else if (fs::is_regular_file(path, ec)) {
      registry.loadFile(path, "temporary", path.parent_path());
    }
  }
  return registry;
}

const PromptTemplate* PromptTemplateRegistry::find(const std::string& name) const {
  for (const auto& tpl : templates_) {
    if (tpl.name == name) return &tpl;
  }
  return nullptr;
}

bool PromptTemplateRegistry::expandCommand(const std::string& input, std::string* expanded) const {
  if (input.empty() || input[0] != '/') return false;
  size_t pos = 1;
  while (pos < input.size() && !std::isspace(static_cast<unsigned char>(input[pos]))) ++pos;
  const std::string name = input.substr(1, pos - 1);
  const PromptTemplate* tpl = find(name);
  if (!tpl) return false;
  std::string argsString;
  if (pos < input.size()) argsString = input.substr(pos + 1);
  const auto args = parsePromptTemplateArgs(argsString);
  if (expanded) *expanded = substitutePromptTemplateArgs(tpl->content, args);
  return true;
}

}  // namespace pi::session
