#include "config_cli.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "config.hpp"
#include "packages_manager.hpp"

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

using pi::ai::Json;

namespace {

namespace fs = std::filesystem;

constexpr const char* kConfigHelp =
    "Usage: pi config [-l|--local] [-a|--approve] [-na|--no-approve] [--json]\n"
    "\n"
    "Open the resource switcher to enable or disable extensions, skills, prompts\n"
    "and themes. Without --local the changes are written to the user settings;\n"
    "with --local they are written to the project settings.\n";

const char* const kResourceTypes[] = {"extensions", "skills", "prompts", "themes"};

std::string readTextFile(const fs::path& path, bool* ok = nullptr) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    if (ok) *ok = false;
    return std::string();
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  if (ok) *ok = true;
  return buffer.str();
}

std::string trimAscii(std::string value) {
  size_t begin = 0;
  size_t end = value.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool hasExtensionSuffix(const std::string& name) {
  static const char* const kSuffixes[] = {".ts",  ".tsx", ".js",  ".jsx",
                                          ".mts", ".cts", ".mjs", ".cjs"};
  for (const char* suffix : kSuffixes) {
    const std::string s(suffix);
    if (name.size() > s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0) {
      return true;
    }
  }
  return false;
}

std::string canonicalPath(const fs::path& path) {
  std::error_code ec;
  const fs::path resolved = fs::weakly_canonical(path, ec);
  return ec ? path.string() : resolved.string();
}

// The settings file of one scope.
fs::path settingsPathFor(const std::string& scope, const std::string& cwd,
                          const std::string& agentDir) {
  if (scope == "project") return fs::path(cwd) / ".pi-cpp" / "settings.json";
  return fs::path(agentDir) / "settings.json";
}

// The resource directories of one scope.
std::vector<fs::path> resourceDirsFor(const std::string& scope, const std::string& cwd,
                                      const std::string& agentDir) {
  std::vector<fs::path> dirs;
  if (scope == "project") {
    dirs.push_back(fs::path(cwd) / ".pi-cpp");
  } else {
    dirs.push_back(fs::path(agentDir));
  }
  return dirs;
}

void collectFiles(const fs::path& dir, const std::function<bool(const fs::path&)>& accept,
                  std::vector<fs::path>* out) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec) || ec) return;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (ec) return;
    std::error_code fileEc;
    if (!fs::is_regular_file(entry.path(), fileEc) || fileEc) continue;
    if (!accept(entry.path())) continue;
    out->push_back(entry.path());
  }
}

void collectSkillDirs(const fs::path& dir, std::vector<fs::path>* out) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec) || ec) return;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (ec) return;
    std::error_code dirEc;
    if (!fs::is_directory(entry.path(), dirEc) || dirEc) continue;
    std::error_code skillEc;
    if (!fs::exists(entry.path() / "SKILL.md", skillEc) || skillEc) continue;
    out->push_back(entry.path());
  }
}

}  // namespace

std::vector<std::string> readResourceEntries(const std::string& settingsPath,
                                             const std::string& type) {
  std::vector<std::string> entries;
  bool ok = false;
  const std::string text = readTextFile(fs::path(settingsPath), &ok);
  if (!ok || text.empty()) return entries;
  std::string parseError;
  const Json settings = Json::parse(text, &parseError);
  if (!parseError.empty() || !settings.isObject()) return entries;
  const Json* array = settings.find(type);
  if (!array || !array->isArray()) return entries;
  for (const auto& item : array->asArray()) {
    if (item.isString() && !item.asString().empty()) entries.push_back(item.asString());
  }
  return entries;
}

bool writeResourceEntries(const std::string& settingsPath, const std::string& type,
                          const std::vector<std::string>& entries, std::string* error) {
  const fs::path path(settingsPath);
  Json settings = Json::object();
  bool ok = false;
  const std::string text = readTextFile(path, &ok);
  if (ok && !trimAscii(text).empty()) {
    std::string parseError;
    const Json parsed = Json::parse(text, &parseError);
    if (parseError.empty() && parsed.isObject()) settings = parsed;
  }
  Json array = Json::array();
  for (const auto& entry : entries) array.push(entry);
  settings.set(type, std::move(array));
  std::error_code ec;
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  if (!stream) {
    if (error) *error = "could not write " + path.string();
    return false;
  }
  stream << settings.dump() << "\n";
  stream.close();
  if (!stream) {
    if (error) *error = "could not write " + path.string();
    return false;
  }
  return true;
}

std::vector<ConfigResource> listConfigResources(const std::string& scope, const std::string& cwd,
                                                const std::string& agentDir) {
  std::vector<ConfigResource> resources;
  const fs::path settingsPath = settingsPathFor(scope, cwd, agentDir);
  const std::vector<fs::path> baseDirs = resourceDirsFor(scope, cwd, agentDir);

  // The exclude lists of the scope decide the enabled state.
  std::set<std::string> excluded;
  std::vector<std::string> excludePatterns;
  for (const auto& entry : readResourceEntries(settingsPath.string(), "extensions")) {
    if (entry.rfind('!', 0) == 0) excludePatterns.push_back(entry.substr(1));
    else if (entry.rfind('-', 0) == 0) excluded.insert(canonicalPath(fs::path(entry.substr(1))));
  }

  auto isExcluded = [&](const fs::path& path) {
    const std::string canonical = canonicalPath(path);
    if (excluded.count(canonical) > 0) return true;
    for (const auto& pattern : excludePatterns) {
      if (pattern.empty()) continue;
      if (canonical.find(pattern) != std::string::npos) return true;
    }
    return false;
  };

  for (const char* type : kResourceTypes) {
    const std::string typeName(type);
    // Configured entries first (they may point outside the standard dirs).
    for (const auto& entry : readResourceEntries(settingsPath.string(), typeName)) {
      if (entry.empty() || entry[0] == '!' || entry[0] == '-' || entry[0] == '+') continue;
      ConfigResource resource;
      resource.type = typeName;
      resource.path = canonicalPath(fs::path(entry));
      resource.display = fs::path(entry).filename().string();
      resource.enabled = true;
      resource.fromSettings = true;
      resources.push_back(std::move(resource));
    }
    // Then the resources discovered in the standard directories.
    for (const auto& base : baseDirs) {
      // Plugin resources live in `plugins/` (legacy settings key/type name
      // remains `extensions` for the explicit path list).
      const fs::path dir = base / (typeName == "extensions" ? "plugins" : typeName);
      std::vector<fs::path> found;
      if (typeName == "extensions") {
        collectFiles(dir, [](const fs::path& path) { return hasExtensionSuffix(path.filename().string()); },
                     &found);
      } else if (typeName == "skills") {
        collectSkillDirs(dir, &found);
      } else if (typeName == "prompts") {
        collectFiles(dir, [](const fs::path& path) { return path.extension() == ".md"; }, &found);
      } else {
        collectFiles(dir, [](const fs::path&) { return true; }, &found);
      }
      for (const auto& path : found) {
        const std::string canonical = canonicalPath(path);
        const bool duplicate = std::any_of(resources.begin(), resources.end(),
                                           [&](const ConfigResource& resource) {
                                             return resource.type == typeName &&
                                                    resource.path == canonical;
                                           });
        if (duplicate) continue;
        ConfigResource resource;
        resource.type = typeName;
        resource.path = canonical;
        resource.display = path.filename().string();
        resource.enabled = !isExcluded(path);
        resources.push_back(std::move(resource));
      }
    }
  }
  // Package resources (resolved from packages configured in this scope).
  PackageManagerOptions packageOptions;
  packageOptions.userDir = fs::path(agentDir);
  packageOptions.cwd = fs::path(cwd);
  packageOptions.projectTrusted = true;
  packageOptions.offline = true;
  packageOptions.autoInstall = false;
  std::vector<PackageSourceConfig> packages;
  if (readSettingsPackages(settingsPath, scope, &packages, nullptr)) {
    for (const auto& cfg : packages) {
      for (const auto& status : listPackageResources(cfg, packageOptions)) {
        const std::string canonical = canonicalPath(fs::path(status.path));
        const bool duplicate = std::any_of(resources.begin(), resources.end(),
                                           [&](const ConfigResource& resource) {
                                             return resource.type == status.type &&
                                                    resource.path == canonical;
                                           });
        if (duplicate) continue;
        ConfigResource resource;
        resource.type = status.type;
        resource.path = canonical;
        resource.display = status.display;
        resource.source = cfg.source;
        resource.relativePath = status.relativePath;
        resource.enabled = status.enabled;
        resources.push_back(std::move(resource));
      }
    }
  }
  return resources;
}

int runConfigCli(int argc, char** argv) {
  struct Options {
    bool help = false;
    bool json = false;
    bool local = false;
    std::optional<bool> approve;
    std::string agentDir;
    std::string cwd;
  };
  Options options;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      options.help = true;
    } else if (arg == "--json") {
      options.json = true;
    } else if (arg == "--local" || arg == "-l") {
      options.local = true;
    } else if (arg == "--approve" || arg == "-a") {
      options.approve = true;
    } else if (arg == "--no-approve" || arg == "-na") {
      options.approve = false;
    } else if (arg == "--agent-dir" && i + 1 < argc) {
      options.agentDir = argv[++i];
    } else if (arg == "--cwd" && i + 1 < argc) {
      options.cwd = argv[++i];
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "pi-cpp: unknown option for \"config\": " << arg << "\n";
      std::cerr << "pi-cpp: use \"pi --help\" or \"pi config --help\".\n";
      return 1;
    } else {
      std::cerr << "pi-cpp: unexpected argument " << arg << ".\n";
      std::cerr << "pi-cpp: usage: pi config [-l]\n";
      return 1;
    }
  }
  if (options.help) {
    std::cout << kConfigHelp;
    return 0;
  }

  CliOptions cli;
  cli.mode = "rpc";
  cli.noSession = true;
  cli.noExtensions = true;
  cli.noMcp = true;
  cli.noSkills = true;
  cli.noPromptTemplates = true;
  cli.noContextFiles = true;
  cli.agentDir = options.agentDir;
  cli.cwd = options.cwd;
  if (options.approve.has_value()) cli.projectTrustOverride = *options.approve;
  std::string error;
  RuntimeConfig config = loadConfig(cli, &error);
  if (!error.empty()) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  for (const auto& diagnostic : config.settingsDiagnostics) {
    std::cerr << "pi-cpp: settings: " << diagnostic << "\n";
  }
  const std::string scope = options.local ? "project" : "user";
  if (options.local && !config.projectTrusted) {
    std::cerr << "pi-cpp: Project is not trusted. Use --approve to modify local resource config.\n";
    return 1;
  }
  const std::string agentDir =
      config.agentDir.empty() ? config.piCppDir : config.agentDir;
  const fs::path settingsPath = settingsPathFor(scope, config.cwd, agentDir);

  std::vector<ConfigResource> resources = listConfigResources(scope, config.cwd, agentDir);
  if (options.json) {
    Json out = Json::object();
    out.set("scope", scope);
    out.set("settingsPath", settingsPath.string());
    Json list = Json::array();
    for (const auto& resource : resources) {
      Json item = Json::object();
      item.set("type", resource.type);
      item.set("path", resource.path);
      item.set("name", resource.display);
      if (!resource.source.empty()) item.set("source", resource.source);
      item.set("enabled", resource.enabled);
      list.push(std::move(item));
    }
    out.set("resources", std::move(list));
    std::cout << out.dump() << "\n";
    return 0;
  }

  // Interactive switcher.
  std::cout << "pi-cpp config (" << scope << " scope, " << settingsPath.string() << ")\n";
#ifdef _WIN32
  const bool interactive = _isatty(_fileno(stdin)) != 0;
#else
  const bool interactive = isatty(STDIN_FILENO) != 0;
#endif
  // Piped input is consumed up front so scripts can drive the switcher.
  std::vector<std::string> pending;
  if (!interactive) {
    std::string all((std::istreambuf_iterator<char>(std::cin)),
                    std::istreambuf_iterator<char>());
    std::istringstream piped(all);
    std::string pipedLine;
    while (std::getline(piped, pipedLine)) pending.push_back(pipedLine);
    if (pending.empty()) {
      // Nothing to act on: print the resource list so scripts can inspect it.
      for (const auto& resource : resources) {
        std::cout << "[" << (resource.enabled ? "x" : " ") << "] " << resource.type << "  "
                  << resource.display
                  << (resource.source.empty() ? "" : "  [package: " + resource.source + "]")
                  << "  (" << resource.path << ")\n";
      }
      return 0;
    }
  }
  std::cout << "Enter a resource number to toggle it, or 'q' to quit.\n";
  bool dirty = false;
  while (true) {
    std::cout << "\n";
    for (size_t i = 0; i < resources.size(); ++i) {
      const ConfigResource& resource = resources[i];
      std::cout << "  " << (i + 1) << ") [" << (resource.enabled ? "x" : " ") << "] "
                << resource.type << "  " << resource.display
                << (resource.source.empty() ? "" : "  [package: " + resource.source + "]")
                << "  (" << resource.path << ")\n";
    }
    std::cout << "q) quit\n> " << std::flush;
    std::string line;
    if (!pending.empty()) {
      line = pending.front();
      pending.erase(pending.begin());
    } else if (!interactive) {
      break;
    } else if (!std::getline(std::cin, line)) {
      break;
    }
    line = trimAscii(line);
    if (line.empty()) continue;
    if (line == "q" || line == "quit" || line == "exit") break;
    char* end = nullptr;
    const long index = std::strtol(line.c_str(), &end, 10);
    if (!end || *end != '\0' || index < 1 || index > static_cast<long>(resources.size())) {
      std::cout << "Invalid selection.\n";
      continue;
    }
    ConfigResource& resource = resources[static_cast<size_t>(index - 1)];
    resource.enabled = !resource.enabled;
    dirty = true;
    // Persist the new state for the resource type.
    if (!resource.source.empty()) {
      if (!setPackageResourceEnabled(settingsPath, resource.source, resource.type,
                                     resource.relativePath, resource.enabled, &error)) {
        std::cout << "pi-cpp: " << error << "\n";
        return 1;
      }
    } else {
      std::vector<std::string> entries = readResourceEntries(settingsPath.string(), resource.type);
      const std::string pattern = resource.path;
      std::vector<std::string> updated;
      for (const auto& entry : entries) {
        std::string stripped = entry;
        if (!stripped.empty() && (stripped[0] == '+' || stripped[0] == '-' || stripped[0] == '!')) {
          stripped = stripped.substr(1);
        }
        if (stripped == pattern) continue;
        updated.push_back(entry);
      }
      if (resource.enabled) {
        updated.push_back("+" + pattern);
      } else {
        updated.push_back("-" + pattern);
      }
      if (!writeResourceEntries(settingsPath.string(), resource.type, updated, &error)) {
        std::cout << "pi-cpp: " << error << "\n";
        return 1;
      }
    }
  }
  if (dirty) {
    std::cout << "Updated " << settingsPath.string() << "\n";
  }
  return 0;
}

}  // namespace pi::runtime::detail
