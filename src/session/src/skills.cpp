#include "pi/session/skills.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

namespace pi::session {

namespace fs = std::filesystem;

namespace {

std::string trim(const std::string& value) {
  size_t start = 0;
  size_t end = value.size();
  while (start < end && (value[start] == ' ' || value[start] == '\t' || value[start] == '\r' ||
                         value[start] == '\n')) {
    ++start;
  }
  while (end > start && (value[end - 1] == ' ' || value[end - 1] == '\t' ||
                         value[end - 1] == '\r' || value[end - 1] == '\n')) {
    --end;
  }
  return value.substr(start, end - start);
}

std::string stripBom(std::string value) {
  if (value.size() >= 3 && static_cast<unsigned char>(value[0]) == 0xEF &&
      static_cast<unsigned char>(value[1]) == 0xBB &&
      static_cast<unsigned char>(value[2]) == 0xBF) {
    value.erase(0, 3);
  }
  return value;
}

std::string normalizeNewlines(std::string value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '\r') {
      if (i + 1 < value.size() && value[i + 1] == '\n') ++i;
      out.push_back('\n');
    } else {
      out.push_back(value[i]);
    }
  }
  return out;
}

std::string unquote(std::string value) {
  value = trim(value);
  if (value.size() >= 2 &&
      ((value.front() == '"' && value.back() == '"') ||
       (value.front() == '\'' && value.back() == '\''))) {
    char quote = value.front();
    value = value.substr(1, value.size() - 2);
    std::string out;
    for (size_t i = 0; i < value.size(); ++i) {
      if (quote == '"' && value[i] == '\\' && i + 1 < value.size()) {
        char next = value[++i];
        if (next == 'n') out.push_back('\n');
        else if (next == 't') out.push_back('\t');
        else out.push_back(next);
      } else {
        out.push_back(value[i]);
      }
    }
    return out;
  }
  return value;
}

bool isValidSkillName(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  if (name.front() == '-' || name.back() == '-') return false;
  if (name.find("--") != std::string::npos) return false;
  for (char c : name) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  }
  return true;
}

std::string escapeXml(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&apos;";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

bool readTextFile(const fs::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  out = buffer.str();
  return true;
}

bool simpleGlobMatch(const std::string& pattern, const std::string& text) {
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

std::string canonicalPathKey(const fs::path& path) {
  std::error_code ec;
  fs::path canonical = fs::weakly_canonical(path, ec);
  if (ec) {
    fs::path absolute = fs::absolute(path, ec);
    canonical = ec ? path : absolute;
    canonical = canonical.lexically_normal();
  }
  std::string result = canonical.string();
  while (result.size() > 1 && (result.back() == '/' || result.back() == '\\')) result.pop_back();
#ifdef _WIN32
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
  return result;
}

}  // namespace

bool parseSkillFrontmatter(const std::string& rawContent, ParsedFrontmatter& out) {
  out = ParsedFrontmatter{};
  const std::string content = normalizeNewlines(stripBom(rawContent));
  if (content.rfind("---", 0) != 0) {
    out.body = trim(content);
    return true;
  }
  size_t lineEnd = content.find('\n');
  if (lineEnd == std::string::npos) {
    out.body = trim(content);
    return true;
  }
  size_t close = content.find("\n---", 3);
  if (close == std::string::npos) {
    return false;
  }
  out.hadFrontmatter = true;
  const std::string yaml = content.substr(lineEnd + 1, close - (lineEnd + 1));
  size_t bodyStart = close + 4;
  if (bodyStart < content.size() && content[bodyStart] == '\n') ++bodyStart;
  out.body = trim(content.substr(bodyStart));

  std::istringstream lines(yaml);
  std::string line;
  std::string currentKey;
  std::string blockValue;
  bool inBlock = false;
  auto flushBlock = [&]() {
    if (!currentKey.empty() && inBlock) {
      out.values[currentKey] = trim(blockValue);
    }
    inBlock = false;
    blockValue.clear();
  };

  while (std::getline(lines, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (inBlock) {
      if (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        if (!blockValue.empty()) blockValue += "\n";
        blockValue += trim(line);
        continue;
      }
      flushBlock();
    }
    std::string trimmed = trim(line);
    if (trimmed.empty() || trimmed[0] == '#') continue;
    size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    currentKey = trim(line.substr(0, colon));
    std::string value = trim(line.substr(colon + 1));
    if (value == "|" || value == ">" || value == "|-" || value == ">-") {
      inBlock = true;
      blockValue.clear();
      continue;
    }
    out.values[currentKey] = unquote(value);
  }
  flushBlock();
  return true;
}

bool parseSkillFile(const fs::path& filePath, Skill& out,
                    std::vector<SkillDiagnostic>* diagnostics, bool standaloneMarkdown) {
  std::string raw;
  if (!readTextFile(filePath, raw)) {
    if (diagnostics) {
      diagnostics->push_back({"cannot read skill file", filePath.string()});
    }
    return false;
  }
  ParsedFrontmatter parsed;
  const bool declared = filePath.filename() == "SKILL.md";
  if (!parseSkillFrontmatter(raw, parsed)) {
    if (declared && diagnostics) {
      diagnostics->push_back({"malformed frontmatter", filePath.string()});
    }
    return false;
  }
  auto get = [&](const char* key) -> std::string {
    auto found = parsed.values.find(key);
    return found == parsed.values.end() ? std::string() : found->second;
  };
  std::string description = trim(get("description"));
  const std::string whenToUse = trim(get("whenToUse"));
  if (!declared && description.empty() && whenToUse.empty()) {
    return false;
  }
  (void)standaloneMarkdown;
  if (declared && description.empty() && whenToUse.empty()) {
    if (diagnostics) diagnostics->push_back({"description is required", filePath.string()});
    return false;
  }
  std::string name = trim(get("name"));
  if (name.empty()) name = filePath.parent_path().filename().string();
  if (!isValidSkillName(name) && diagnostics) {
    diagnostics->push_back({"invalid skill name: " + name, filePath.string()});
  }
  if (description.size() > 1024 && diagnostics) {
    diagnostics->push_back({"description exceeds 1024 characters", filePath.string()});
  }
  std::string disable = get("disable-model-invocation");
  bool disableInvocation = disable == "true" || disable == "True" || disable == "TRUE";
  if (description.empty() && !whenToUse.empty()) description = whenToUse;

  out = Skill{};
  out.name = name;
  out.description = description;
  out.whenToUse = whenToUse;
  out.filePath = filePath.string();
  out.baseDir = filePath.parent_path().string();
  out.body = parsed.body;
  out.disableModelInvocation = disableInvocation;
  return true;
}

void SkillRegistry::addSkill(Skill skill, const std::string& path) {
  for (const auto& existing : skills_) {
    if (existing.name == skill.name) {
      diagnostics_.push_back({"name collision with skill: " + existing.filePath, path});
      return;
    }
  }
  skills_.push_back(std::move(skill));
}

bool SkillRegistry::isExcluded(const fs::path& path) const {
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
    if (simpleGlobMatch(pattern, full) || simpleGlobMatch(pattern, lexical) ||
        simpleGlobMatch(pattern, path.filename().string())) {
      return true;
    }
  }
  return false;
}

void SkillRegistry::loadDir(const fs::path& dir, bool includeRootFiles, bool followHidden) {
  std::error_code ec;
  if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return;
  if (isExcluded(dir)) return;
  fs::path canonical = fs::weakly_canonical(dir, ec);
  std::string key = ec ? dir.string() : canonical.string();
  if (std::find(seenDirs_.begin(), seenDirs_.end(), key) != seenDirs_.end()) return;
  seenDirs_.push_back(key);

  // A directory containing SKILL.md is one skill root, not a container.
  fs::path skillFile = dir / "SKILL.md";
  if (fs::is_regular_file(skillFile, ec) && !isExcluded(skillFile)) {
    Skill skill;
    std::vector<SkillDiagnostic> diag;
    if (parseSkillFile(skillFile, skill, &diag, false)) {
      addSkill(std::move(skill), skillFile.string());
    }
    for (auto& d : diag) diagnostics_.push_back(std::move(d));
    return;
  }

  std::vector<fs::directory_entry> entries;
  for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
    if (ec) break;
    entries.push_back(entry);
  }
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
    return a.path().filename().string() < b.path().filename().string();
  });
  for (const auto& entry : entries) {
    const std::string name = entry.path().filename().string();
    if (name == "node_modules") continue;
    if (!followHidden && !name.empty() && name[0] == '.') continue;
    std::error_code typeEc;
    if (entry.is_directory(typeEc) && !typeEc) {
      loadDir(entry.path(), false);
      continue;
    }
    if (includeRootFiles && name.size() > 3 &&
        name.compare(name.size() - 3, 3, ".md") == 0 && !isExcluded(entry.path())) {
      Skill skill;
      std::vector<SkillDiagnostic> diag;
      if (parseSkillFile(entry.path(), skill, &diag, true)) {
        addSkill(std::move(skill), entry.path().string());
      }
    }
  }
}

SkillRegistry SkillRegistry::load(const LoadSkillsOptions& options) {
  SkillRegistry registry;
  registry.excludedPaths_ = options.excludedPaths;
  registry.excludePatterns_ = options.excludePatterns;
  for (const auto& path : options.skillPaths) {
    std::error_code ec;
    fs::path p(path);
    if (fs::is_regular_file(p, ec)) {
      if (registry.isExcluded(p)) continue;
      Skill skill;
      std::vector<SkillDiagnostic> diag;
      uintmax_t size = fs::file_size(p, ec);
      if (parseSkillFile(p, skill, &diag, size > 1000)) {
        registry.addSkill(std::move(skill), p.string());
      }
      for (auto& d : diag) registry.diagnostics_.push_back(std::move(d));
    } else {
      registry.loadDir(p, true);
    }
  }
  if (options.includeDefaults) {
    if (!options.agentDir.empty()) registry.loadDir(options.agentDir / "skills", true);
    const char* home = std::getenv("HOME");
    if (!home) home = std::getenv("USERPROFILE");
    const fs::path userAgentsSkills =
        (home && *home) ? fs::path(home) / ".agents" / "skills" : fs::path();
    if (!userAgentsSkills.empty()) registry.loadDir(userAgentsSkills, true);
    if (!options.cwd.empty() && options.projectTrusted) {
      registry.loadDir(options.cwd / ".pi" / "skills", true);
      // Project .agents/skills directories from cwd up to the git repo root
      // (or filesystem root), excluding the user's ~/.agents/skills.
      const fs::path cwdAbs = fs::absolute(options.cwd);
      fs::path gitRoot;
      {
        fs::path probe = cwdAbs;
        while (true) {
          std::error_code gitEc;
          if (fs::exists(probe / ".git", gitEc) && !gitEc) {
            gitRoot = probe;
            break;
          }
          const fs::path parent = probe.parent_path();
          if (parent == probe || parent.empty()) break;
          probe = parent;
        }
      }
      const std::string userKey = userAgentsSkills.empty()
                                      ? std::string()
                                      : canonicalPathKey(userAgentsSkills);
      fs::path dir = cwdAbs;
      while (true) {
        const fs::path agentsSkills = dir / ".agents" / "skills";
        if (userKey.empty() || canonicalPathKey(agentsSkills) != userKey) {
          registry.loadDir(agentsSkills, true);
        }
        if (!gitRoot.empty() && dir == gitRoot) break;
        const fs::path parent = dir.parent_path();
        if (parent == dir || parent.empty()) break;
        dir = parent;
      }
      registry.loadDir(options.cwd / ".pi-cpp" / "skills", true);
    }
  }
  return registry;
}

const Skill* SkillRegistry::find(const std::string& name) const {
  for (const auto& skill : skills_) {
    if (skill.name == name) return &skill;
  }
  return nullptr;
}

std::string SkillRegistry::formatSkillsForPrompt(const std::vector<Skill>& skills) {
  std::vector<const Skill*> visible;
  for (const auto& skill : skills) {
    if (!skill.disableModelInvocation) visible.push_back(&skill);
  }
  if (visible.empty()) return "";
  std::vector<std::string> lines;
  lines.push_back("");
  lines.push_back("");
  lines.push_back("The following skills provide specialized instructions for specific tasks.");
  lines.push_back("Use the read tool to load a skill's file when the task matches its description.");
  lines.push_back("Resolve relative paths against the skill's directory (parent of SKILL.md). Use absolute paths in tool calls.");
  lines.push_back("");
  lines.push_back("<available_skills>");
  for (const Skill* skill : visible) {
    lines.push_back("  <skill>");
    lines.push_back("    <name>" + escapeXml(skill->name) + "</name>");
    lines.push_back("    <description>" + escapeXml(skill->description) + "</description>");
    if (!skill->whenToUse.empty()) {
      lines.push_back("    <whenToUse>" + escapeXml(skill->whenToUse) + "</whenToUse>");
    }
    lines.push_back("    <location>" + escapeXml(skill->filePath) + "</location>");
    lines.push_back("  </skill>");
  }
  lines.push_back("</available_skills>");
  std::string out;
  for (const auto& line : lines) {
    if (!out.empty()) out += "\n";
    out += line;
  }
  return out;
}

std::string SkillRegistry::systemPromptIndex() const {
  return formatSkillsForPrompt(skills_);
}

bool SkillRegistry::expandCommand(const std::string& input, std::string* expanded) const {
  const std::string prefix = "/skill:";
  if (input.rfind(prefix, 0) != 0) return false;
  size_t space = input.find(' ');
  std::string name = space == std::string::npos ? input.substr(prefix.size())
                                                : input.substr(prefix.size(), space - prefix.size());
  std::string args = space == std::string::npos ? "" : trim(input.substr(space + 1));
  const Skill* skill = find(name);
  if (!skill) return false;
  std::string block = "<skill name=\"" + skill->name + "\" location=\"" + skill->filePath +
                      "\">\nReferences are relative to " + skill->baseDir + ".\n\n" +
                      skill->body + "\n</skill>";
  if (expanded) *expanded = args.empty() ? block : (block + "\n\n" + args);
  return true;
}

}  // namespace pi::session
