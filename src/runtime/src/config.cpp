#include "config.hpp"
#include "keybindings.hpp"
#include "builtin_catalog.hpp"
#include "packages.hpp"
#include "session_resolve.hpp"
#include "pi/runtime/trust.hpp"

#include "pi/runtime/auth.hpp"
#include "pi/ai/llama_cpp.hpp"
#include "pi/ai/cloudflare.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <random>
#include <sstream>
#include <unordered_set>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace pi::runtime::detail {

using pi::ai::Json;
using pi::ai::Model;
using pi::ai::ProviderConfig;

namespace fs = std::filesystem;

namespace {

std::string getenvString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string homeDir() {
  std::string home = getenvString("HOME");
  if (home.empty()) home = getenvString("USERPROFILE");
  return home;
}

fs::path defaultPiAgentDir() {
  std::string override = getenvString("PI_CODING_AGENT_DIR");
  if (!override.empty()) return fs::path(override);
  std::string home = homeDir();
  if (home.empty()) return fs::path(".pi/agent");
  return fs::path(home) / ".pi" / "agent";
}

fs::path defaultPiCppDir() {
  std::string override = getenvString("PI_CPP_AGENT_DIR");
  if (!override.empty()) return fs::path(override);
#ifdef _WIN32
  std::string appData = getenvString("APPDATA");
  if (!appData.empty()) return fs::path(appData) / ".pi-cpp";
#elif defined(__APPLE__)
  std::string home = homeDir();
  if (!home.empty()) {
    return fs::path(home) / "Library" / "Application Support" / "pi-cpp";
  }
#else
  std::string xdg = getenvString("XDG_CONFIG_HOME");
  if (!xdg.empty()) return fs::path(xdg) / "pi-cpp";
  std::string home = homeDir();
  if (!home.empty()) return fs::path(home) / ".config" / ".pi-cpp";
#endif
  return fs::path(".pi-cpp");
}

bool isRegularFile(const fs::path& path) {
  std::error_code ec;
  return fs::exists(path, ec) && fs::is_regular_file(path, ec);
}

std::string readTextFile(const fs::path& path, bool* ok = nullptr) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (ok) *ok = false;
    return {};
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  if (ok) *ok = true;
  return buffer.str();
}

std::string stripUtf8Bom(std::string value) {
  if (value.size() >= 3 && static_cast<unsigned char>(value[0]) == 0xEF &&
      static_cast<unsigned char>(value[1]) == 0xBB &&
      static_cast<unsigned char>(value[2]) == 0xBF) {
    value.erase(0, 3);
  }
  return value;
}

std::string resolvePromptInput(const std::string& input, const std::string& description) {
  if (input.empty()) return {};
  std::error_code ec;
  fs::path path(input);
  if (fs::exists(path, ec) && !ec && fs::is_regular_file(path, ec) && !ec) {
    bool ok = false;
    std::string content = readTextFile(path, &ok);
    if (ok) return stripUtf8Bom(std::move(content));
    std::cerr << "Warning: Could not read " << description << " file " << input << "\n";
  }
  return input;
}

struct ContextFileRaw {
  std::string path;
  std::string content;
};

std::string trimValue(const std::string& value) {
  size_t b = 0;
  while (b < value.size() && std::isspace(static_cast<unsigned char>(value[b]))) ++b;
  size_t e = value.size();
  while (e > b && std::isspace(static_cast<unsigned char>(value[e - 1]))) --e;
  return value.substr(b, e - b);
}

std::optional<ContextFileRaw> loadContextFileFromDir(const fs::path& dir) {
  static const char* candidates[] = {"AGENTS.override.md", "AGENTS.md", "AGENTS.MD", "CLAUDE.md",
                                     "CLAUDE.MD"};
  for (const char* filename : candidates) {
    fs::path filePath = dir / filename;
    std::error_code ec;
    if (!fs::exists(filePath, ec) || ec) continue;
    if (!fs::is_regular_file(filePath, ec) || ec) continue;
    bool ok = false;
    std::string content = readTextFile(filePath, &ok);
    if (!ok) {
      std::cerr << "Warning: Could not read " << filePath.string() << "\n";
      continue;
    }
    ContextFileRaw out;
    out.path = fs::absolute(filePath, ec).lexically_normal().string();
    out.content = stripUtf8Bom(std::move(content));
    return out;
  }
  return std::nullopt;
}

std::string pathKey(const std::string& path) {
  std::error_code ec;
  fs::path canonical = fs::weakly_canonical(path, ec);
  std::string key = ec ? path : canonical.string();
#ifdef _WIN32
  std::transform(key.begin(), key.end(), key.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
#endif
  return key;
}

std::string canonicalPathString(const fs::path& path) {
  std::error_code ec;
  fs::path canonical = fs::weakly_canonical(path, ec);
  if (ec) canonical = fs::absolute(path, ec);
  if (ec) canonical = path;
  return canonical.lexically_normal().string();
}

bool pathsEqualCanonical(const fs::path& a, const fs::path& b) {
  return pathKey(a.string()) == pathKey(b.string());
}

bool pathIsWithin(const fs::path& child, const fs::path& parent) {
  const std::string childKey = pathKey(child.string());
  const std::string parentKey = pathKey(parent.string());
  if (childKey == parentKey) return true;
  const std::string prefix = parentKey.empty() || parentKey.back() == '/'
                                 ? parentKey
                                 : parentKey + "/";
  return childKey.size() > prefix.size() && childKey.compare(0, prefix.size(), prefix) == 0;
}

struct GitPaths {
  fs::path repoDir;
  fs::path commonGitDir;
};

std::optional<GitPaths> findGitPaths(const fs::path& cwd) {
  fs::path dir = cwd;
  for (;;) {
    const fs::path gitPath = dir / ".git";
    std::error_code ec;
    if (fs::exists(gitPath, ec) && !ec) {
      if (fs::is_regular_file(gitPath, ec) && !ec) {
        bool ok = false;
        std::string content = trimValue(readTextFile(gitPath, &ok));
        if (!ok || content.rfind("gitdir: ", 0) != 0) return std::nullopt;
        const std::string target = trimValue(content.substr(8));
        if (target.empty()) return std::nullopt;
        fs::path gitDir = fs::path(target);
        if (gitDir.is_relative()) gitDir = dir / gitDir;
        gitDir = fs::path(canonicalPathString(gitDir));
        if (!isRegularFile(gitDir / "HEAD")) return std::nullopt;
        fs::path commonGitDir = gitDir;
        const fs::path commondirPath = gitDir / "commondir";
        if (isRegularFile(commondirPath)) {
          bool commonOk = false;
          std::string commonText = trimValue(readTextFile(commondirPath, &commonOk));
          if (!commonOk || commonText.empty()) return std::nullopt;
          fs::path commonPath = fs::path(commonText);
          if (commonPath.is_relative()) commonPath = gitDir / commonPath;
          commonGitDir = fs::path(canonicalPathString(commonPath));
        }
        return GitPaths{dir, commonGitDir};
      }
      if (fs::is_directory(gitPath, ec) && !ec) {
        if (!isRegularFile(gitPath / "HEAD")) return std::nullopt;
        return GitPaths{dir, fs::path(canonicalPathString(gitPath))};
      }
    }
    const fs::path parent = dir.parent_path();
    if (parent == dir || parent.empty()) return std::nullopt;
    dir = parent;
  }
}

std::optional<std::string> findShadowedContextFile(const fs::path& cwd) {
  auto gitPaths = findGitPaths(cwd);
  if (!gitPaths) return std::nullopt;
  const fs::path commonGitDir = fs::path(canonicalPathString(gitPaths->commonGitDir));
  const fs::path worktreeRoot = fs::path(canonicalPathString(gitPaths->repoDir));
  const fs::path mainRepoRoot = commonGitDir.parent_path();
  if (!pathIsWithin(worktreeRoot, mainRepoRoot) || pathsEqualCanonical(worktreeRoot, mainRepoRoot)) {
    return std::nullopt;
  }
  if (!pathsEqualCanonical(mainRepoRoot / ".git", commonGitDir)) return std::nullopt;
  auto worktreeContextFile = loadContextFileFromDir(worktreeRoot);
  if (!worktreeContextFile) return std::nullopt;
  const fs::path basename = fs::path(worktreeContextFile->path).filename();
  return canonicalPathString(mainRepoRoot / basename);
}

std::vector<RuntimeConfig::ContextFile> loadProjectContextFiles(
    const std::string& cwd, const std::vector<std::string>& globalDirs) {
  std::vector<RuntimeConfig::ContextFile> result;
  std::set<std::string> seen;
  for (const auto& dir : globalDirs) {
    if (dir.empty()) continue;
    auto global = loadContextFileFromDir(fs::path(dir));
    if (global) {
      const std::string key = pathKey(global->path);
      if (seen.insert(key).second) {
        result.push_back({global->path, global->content});
      }
      break;
    }
  }
  std::error_code ec;
  fs::path resolved = fs::absolute(fs::path(cwd), ec);
  if (ec) resolved = fs::path(cwd);
  const auto shadowedContextFile = findShadowedContextFile(resolved);
  std::vector<ContextFileRaw> ancestors;
  fs::path current = resolved;
  for (;;) {
    auto file = loadContextFileFromDir(current);
    bool isShadowed = false;
    if (file && shadowedContextFile) {
      const fs::path shadowedCandidate =
          fs::path(canonicalPathString(current)) / fs::path(file->path).filename();
      isShadowed = pathKey(shadowedCandidate.string()) == pathKey(*shadowedContextFile);
    }
    if (file && !isShadowed) {
      const std::string key = pathKey(file->path);
      if (seen.insert(key).second) ancestors.push_back(std::move(*file));
    }
    fs::path parent = current.parent_path();
    if (parent == current || parent.empty()) break;
    current = parent;
  }
  for (auto it = ancestors.rbegin(); it != ancestors.rend(); ++it) {
    result.push_back({it->path, it->content});
  }
  return result;
}

std::optional<std::string> findExistingFile(const std::vector<fs::path>& candidates,
                                            fs::path* foundPath = nullptr) {
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (fs::exists(candidate, ec) && !ec && fs::is_regular_file(candidate, ec) && !ec) {
      if (foundPath) *foundPath = candidate;
      bool ok = false;
      std::string content = readTextFile(candidate, &ok);
      if (ok) return stripUtf8Bom(std::move(content));
    }
  }
  return std::nullopt;
}

Model modelFromStoreEntry(const Json& entry, const std::string& providerId) {
  Model model;
  model.id = entry.stringOr("id");
  model.name = entry.stringOr("name", model.id);
  model.api = entry.stringOr("api");
  model.provider = entry.stringOr("provider", providerId);
  if (model.provider.empty()) model.provider = providerId;
  model.baseUrl = entry.stringOr("baseUrl");
  model.type = entry.stringOr("type", "chat");
  model.reasoning = entry.boolOr("reasoning", false);
  model.contextWindow = entry.intOr("contextWindow", 128000);
  model.maxTokens = entry.intOr("maxTokens", 16384);
  if (const Json* input = entry.find("input"); input && input->isArray()) {
    model.input.clear();
    for (const auto& item : input->asArray()) {
      if (item.isString()) model.input.push_back(item.asString());
    }
    if (model.input.empty()) model.input.push_back("text");
  }
  if (const Json* output = entry.find("output"); output && output->isArray()) {
    model.output.clear();
    for (const auto& item : output->asArray()) {
      if (item.isString()) model.output.push_back(item.asString());
    }
    if (model.output.empty()) model.output.push_back("text");
  }
  if (const Json* headers = entry.find("headers"); headers && headers->isObject()) {
    for (const auto& kv : headers->asObject()) {
      if (kv.second.isString()) model.headers.emplace_back(kv.first, kv.second.asString());
    }
  }
  if (const Json* cost = entry.find("cost"); cost && cost->isObject()) {
    model.cost.input = cost->doubleOr("input", 0.0);
    model.cost.output = cost->doubleOr("output", 0.0);
    model.cost.cacheRead = cost->doubleOr("cacheRead", 0.0);
    model.cost.cacheWrite = cost->doubleOr("cacheWrite", 0.0);
    if (const Json* imageOutput = cost->find("imageOutput"); imageOutput && imageOutput->isNumber()) {
      model.cost.imageOutput = imageOutput->asDouble();
    }
  }
  model.raw = entry;
  return model;
}

void loadModelsStore(const fs::path& path, pi::ai::ModelRegistry& registry) {
  bool ok = false;
  const std::string text = readTextFile(path, &ok);
  if (!ok) return;
  std::string parseError;
  Json root = Json::parse(text, &parseError);
  if (!parseError.empty() || !root.isObject()) return;
  const int64_t generatedAt = builtinCatalogGeneratedAtMs();
  for (const auto& providerKv : root.asObject()) {
    if (!providerKv.second.isObject()) continue;
    const Json* models = providerKv.second.find("models");
    if (!models || !models->isArray()) continue;
    const std::string providerId = providerKv.first;
    const ProviderConfig* existing = registry.findProvider(providerId);
    if (existing && existing->builtin && providerId == "openrouter") {
      // OpenRouter persists a personalized account catalog (no Last-Modified);
      // a non-empty entry replaces the shipped catalog, including offline.
      ProviderConfig provider = *existing;
      std::vector<Model> restored;
      for (const auto& item : models->asArray()) {
        if (!item.isObject()) continue;
        Model model = modelFromStoreEntry(item, providerId);
        if (model.id.empty()) continue;
        restored.push_back(std::move(model));
      }
      if (!restored.empty()) {
        provider.models = std::move(restored);
        registry.addProvider(std::move(provider));
      }
      continue;
    }
    if (existing && existing->builtin) {
      const int64_t lastModified = providerKv.second.intOr("lastModified", 0);
      // Remote catalogs from pi.dev only override the shipped catalog when newer.
      if (generatedAt > 0 && lastModified <= generatedAt) continue;
    }
    ProviderConfig provider;
    if (existing) {
      provider = *existing;
    } else {
      provider.id = providerId;
      provider.name = providerId;
      provider.available = true;
    }
    for (const auto& item : models->asArray()) {
      if (!item.isObject()) continue;
      Model model = modelFromStoreEntry(item, providerId);
      if (model.id.empty()) continue;
      if (provider.api.empty()) provider.api = model.api;
      if (provider.baseUrl.empty()) provider.baseUrl = model.baseUrl;
      bool replaced = false;
      for (auto& target : provider.models) {
        if (target.id == model.id && target.type == model.type) {
          target = std::move(model);
          replaced = true;
          break;
        }
      }
      if (!replaced) provider.models.push_back(std::move(model));
    }
    if (!provider.models.empty()) registry.addProvider(std::move(provider));
  }
}

Json defaultModelJson(const Model& model) {
  Json out = Json::object();
  out.set("id", model.id);
  out.set("name", model.name.empty() ? model.id : model.name);
  out.set("api", model.api);
  out.set("baseUrl", model.baseUrl);
  out.set("provider", model.provider);
  out.set("reasoning", model.reasoning);
  out.set("input", Json::array({Json("text")}));
  Json cost = Json::object();
  cost.set("input", model.cost.input);
  cost.set("output", model.cost.output);
  cost.set("cacheRead", model.cost.cacheRead);
  cost.set("cacheWrite", model.cost.cacheWrite);
  out.set("cost", std::move(cost));
  out.set("contextWindow", model.contextWindow);
  out.set("maxTokens", model.maxTokens);
  out.set("type", "chat");
  return out;
}

std::string randomSessionId() {
  static std::mt19937_64 generator(std::random_device{}());
  std::uniform_int_distribution<uint64_t> distribution;
  auto now = std::chrono::system_clock::now().time_since_epoch().count();
  std::ostringstream out;
  out << std::hex << now << distribution(generator);
  return out.str();
}

std::vector<std::string> parseCommaList(const std::string& raw) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= raw.size()) {
    const size_t comma = raw.find(',', start);
    std::string part = comma == std::string::npos ? raw.substr(start)
                                                   : raw.substr(start, comma - start);
    size_t b = 0;
    while (b < part.size() && std::isspace(static_cast<unsigned char>(part[b]))) ++b;
    size_t e = part.size();
    while (e > b && std::isspace(static_cast<unsigned char>(part[e - 1]))) --e;
    part = part.substr(b, e - b);
    if (!part.empty()) out.push_back(part);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return out;
}

bool isToolModifierEntry(const std::string& entry) {
  return !entry.empty() && (entry[0] == '+' || entry[0] == '-');
}

std::string validateToolSelectionEntries(const std::vector<std::string>& entries) {
  if (entries.empty()) return {};
  size_t modifiers = 0;
  for (const auto& entry : entries) {
    if (isToolModifierEntry(entry)) ++modifiers;
  }
  if (modifiers == 0) return {};
  if (modifiers < entries.size()) return "tool names cannot be mixed with +name or -name entries";
  for (const auto& entry : entries) {
    if (entry.find('*') != std::string::npos) {
      return "+name and -name entries take exact tool names, not patterns: " + entry;
    }
  }
  return {};
}

}  // namespace

CliOptions parseCli(int argc, char** argv) {
  CliOptions options;
  bool endOptions = false;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (endOptions) {
      options.positional.push_back(arg);
      continue;
    }
    if (arg == "--") {
      for (int j = i + 1; j < argc; ++j) {
        std::string value = argv[j];
        if (!value.empty() && value[0] == '@') options.fileArgs.push_back(value.substr(1));
        else options.positional.push_back(value);
      }
      break;
    }
    if (arg == "--mode" && i + 1 < argc) {
      options.mode = argv[++i];
    } else if (arg == "--provider" && i + 1 < argc) {
      options.provider = argv[++i];
    } else if (arg == "--model" && i + 1 < argc) {
      options.model = argv[++i];
    } else if (arg == "--agent-dir" && i + 1 < argc) {
      options.agentDir = argv[++i];
    } else if ((arg == "--cwd" || arg == "--cwd-dir") && i + 1 < argc) {
      options.cwd = argv[++i];
    } else if (arg == "--no-session") {
      options.noSession = true;
    } else if (arg == "--help" || arg == "-h") {
      options.help = true;
    } else if (arg == "--version" || arg == "-v") {
      options.version = true;
    } else if (arg == "-p" || arg == "--print") {
      options.print = true;
    } else if (arg == "--extension-runtime" && i + 1 < argc) {
      options.extensionRuntime = argv[++i];
    } else if (arg == "--extension-runtime") {
      options.extensionRuntime = "invalid";
    } else if ((arg == "--extension" || arg == "-e") && i + 1 < argc) {
      options.extensionPaths.push_back(argv[++i]);
    } else if (arg == "--no-extensions" || arg == "-ne") {
      options.noExtensions = true;
    } else if (arg == "--no-mcp") {
      options.noMcp = true;
    } else if (arg == "--offline") {
      options.offline = true;
    } else if (arg == "--verbose") {
      options.verbose = true;
    } else if (arg == "--approve" || arg == "-a") {
      options.projectTrustOverride = true;
    } else if (arg == "--no-approve" || arg == "-na") {
      options.projectTrustOverride = false;
    } else if (arg == "--no-skills" || arg == "-ns") {
      options.noSkills = true;
    } else if (arg == "--no-prompt-templates" || arg == "-np") {
      options.noPromptTemplates = true;
    } else if (arg == "--no-context-files" || arg == "-nc") {
      options.noContextFiles = true;
    } else if (arg == "--models" && i + 1 < argc) {
      const std::string raw = argv[++i];
      size_t start = 0;
      while (start <= raw.size()) {
        const size_t comma = raw.find(',', start);
        std::string part = comma == std::string::npos ? raw.substr(start)
                                                       : raw.substr(start, comma - start);
        size_t b = 0;
        while (b < part.size() && std::isspace(static_cast<unsigned char>(part[b]))) ++b;
        size_t e = part.size();
        while (e > b && std::isspace(static_cast<unsigned char>(part[e - 1]))) --e;
        part = part.substr(b, e - b);
        if (!part.empty()) options.modelPatterns.push_back(part);
        if (comma == std::string::npos) break;
        start = comma + 1;
      }
    } else if (arg == "--thinking" && i + 1 < argc) {
      options.thinking = argv[++i];
    } else if (arg == "--api-key" && i + 1 < argc) {
      options.apiKey = argv[++i];
    } else if (arg == "--system-prompt" && i + 1 < argc) {
      options.systemPrompt = argv[++i];
    } else if (arg == "--append-system-prompt" && i + 1 < argc) {
      options.appendSystemPrompt.push_back(argv[++i]);
    } else if ((arg == "--name" || arg == "-n") && i + 1 < argc) {
      options.sessionName = argv[++i];
    } else if (arg == "--session-id" && i + 1 < argc) {
      options.sessionId = argv[++i];
    } else if (arg == "--session" && i + 1 < argc) {
      options.sessionPath = argv[++i];
    } else if (arg == "--continue" || arg == "-c") {
      options.continueRecent = true;
    } else if (arg == "--resume" || arg == "-r") {
      options.resume = true;
    } else if (arg == "--fork" && i + 1 < argc) {
      options.forkSession = argv[++i];
    } else if (arg == "--session-dir" && i + 1 < argc) {
      options.sessionDir = argv[++i];
    } else if ((arg == "--prompt-template") && i + 1 < argc) {
      options.promptTemplatePaths.push_back(argv[++i]);
    } else if (arg == "--skill" && i + 1 < argc) {
      options.skillPaths.push_back(argv[++i]);
    } else if (arg == "--export" && i + 1 < argc) {
      options.exportMode = true;
      options.exportInput = argv[++i];
    } else if (arg == "--list-models") {
      options.listModels = true;
      if (i + 1 < argc && argv[i + 1][0] != '-') options.listModelsSearch = argv[++i];
    } else if (arg == "--max-turns" && i + 1 < argc) {
      options.maxTurnsInput = argv[++i];
    } else if (arg == "--max-cost" && i + 1 < argc) {
      options.maxCostInput = argv[++i];
    } else if (arg == "--output-schema" && i + 1 < argc) {
      options.outputSchema = argv[++i];
    } else if (arg == "--no-tools" || arg == "-nt") {
      options.noTools = true;
      options.noBuiltinTools = false;
      options.toolPatterns.clear();
    } else if (arg == "--no-builtin-tools" || arg == "-nbt") {
      options.noBuiltinTools = true;
    } else if (arg.rfind("--no-themes=", 0) == 0) {
      options.cliDiagnostics.push_back("--no-themes does not take a value");
    } else if (arg == "--no-themes") {
      options.noThemes = true;
    } else if (arg == "--theme" || arg.rfind("--theme=", 0) == 0) {
      std::string value;
      bool missing = false;
      if (arg.rfind("--theme=", 0) == 0) {
        value = arg.substr(8);
        if (value.empty()) missing = true;
      } else if (i + 1 < argc && argv[i + 1][0] != '\0' && argv[i + 1][0] != '-') {
        value = argv[++i];
      } else {
        missing = true;
      }
      if (missing) options.cliDiagnostics.push_back("--theme requires a path");
      else options.themePaths.push_back(value);
    } else if (arg == "--use-theme" || arg.rfind("--use-theme=", 0) == 0) {
      std::string value;
      bool missing = false;
      if (arg.rfind("--use-theme=", 0) == 0) {
        value = arg.substr(12);
        if (value.empty()) missing = true;
      } else if (i + 1 < argc && argv[i + 1][0] != '\0' && argv[i + 1][0] != '-') {
        value = argv[++i];
      } else {
        missing = true;
      }
      if (missing) options.cliDiagnostics.push_back("--use-theme requires a theme name");
      else options.useTheme = value;
    } else if (arg == "--tui-mode" || arg.rfind("--tui-mode=", 0) == 0) {
      std::string value;
      bool missing = false;
      if (arg.rfind("--tui-mode=", 0) == 0) {
        value = arg.substr(11);
        if (value.empty()) missing = true;
      } else if (i + 1 < argc && argv[i + 1][0] != '\0' && argv[i + 1][0] != '-') {
        value = argv[++i];
      } else {
        missing = true;
      }
      if (missing) {
        options.cliDiagnostics.push_back("--tui-mode requires regular or fullscreen");
      } else if (value != "regular" && value != "fullscreen") {
        options.cliDiagnostics.push_back("Invalid TUI mode \"" + value +
                                         "\". Valid values: regular, fullscreen");
      } else {
        options.tuiMode = value;
      }
    } else if ((arg == "--tools" || arg == "-t") && i + 1 < argc) {
      options.noTools = false;
      options.toolPatterns.clear();
      options.toolPatterns = parseCommaList(argv[++i]);
    } else if ((arg == "--exclude-tools" || arg == "-xt") && i + 1 < argc) {
      std::vector<std::string> excluded = parseCommaList(argv[++i]);
      options.excludeToolPatterns.insert(options.excludeToolPatterns.end(), excluded.begin(),
                                         excluded.end());
    } else if (!arg.empty() && arg[0] == '-') {
      // Unknown option: capture it for extension flag validation. Support
      // --name=value, --name value (when next arg is not another option or
      // @file), and bare boolean --name.
      std::string name = arg;
      std::optional<std::string> value;
      if (name.rfind("--", 0) == 0) name = name.substr(2);
      else name = name.substr(1);
      const size_t eq = name.find('=');
      if (eq != std::string::npos) {
        value = name.substr(eq + 1);
        name = name.substr(0, eq);
      } else if (i + 1 < argc) {
        const std::string next = argv[i + 1];
        if (!next.empty() && next[0] != '-' && next[0] != '@') {
          value = next;
          ++i;
        }
      }
      if (!name.empty()) options.extensionFlags[name] = value;
      options.extraArgs.push_back(arg);
    } else if (!arg.empty() && arg[0] == '@') {
      options.fileArgs.push_back(arg.substr(1));
    } else {
      options.positional.push_back(arg);
    }
  }
  return options;
}

Json cloudflareCompatJson(bool gateway) {
  Json compat = Json::object();
  compat.set("supportsStore", false);
  compat.set("supportsDeveloperRole", false);
  if (gateway) {
    compat.set("supportsReasoningEffort", false);
    compat.set("maxTokensField", "max_tokens");
  } else {
    compat.set("supportsStrictMode", true);
  }
  compat.set("supportsLongCacheRetention", false);
  compat.set("sendSessionAffinityHeaders", true);
  return compat;
}

Json cloudflareThinkingMapJson() {
  Json map = Json::object();
  map.set("off", nullptr);
  map.set("minimal", nullptr);
  map.set("low", "low");
  map.set("medium", nullptr);
  map.set("high", "high");
  map.set("xhigh", nullptr);
  map.set("max", "max");
  return map;
}

Model cloudflareModel(const std::string& providerId, const std::string& id, const std::string& name,
                      const std::string& baseUrl, bool gateway, bool flash) {
  Model model;
  model.id = id;
  model.name = name;
  model.api = "openai-completions";
  model.provider = providerId;
  model.baseUrl = baseUrl;
  model.reasoning = true;
  model.contextWindow = 1048576;
  model.maxTokens = 1048576;
  model.cost.input = flash ? 0.15 : 1.4;
  model.cost.output = flash ? 0.5 : 4.4;
  model.cost.cacheRead = flash ? 0.03 : 0.26;
  model.cost.cacheWrite = 0.0;
  Json raw = Json::object();
  raw.set("id", id);
  raw.set("name", name);
  raw.set("api", "openai-completions");
  raw.set("provider", providerId);
  raw.set("baseUrl", baseUrl);
  raw.set("reasoning", true);
  raw.set("compat", cloudflareCompatJson(gateway));
  raw.set("thinkingLevelMap", cloudflareThinkingMapJson());
  Json input = Json::array();
  input.push(Json("text"));
  if (flash) input.push(Json("image"));
  raw.set("input", std::move(input));
  model.raw = std::move(raw);
  return model;
}

ProviderConfig builtinCloudflareWorkersAiProvider() {
  ProviderConfig provider;
  provider.id = "cloudflare-workers-ai";
  provider.name = "Cloudflare Workers AI";
  provider.baseUrl = pi::ai::kCloudflareWorkersAiBaseUrl;
  provider.api = "openai-completions";
  provider.authScheme = "bearer";
  provider.models.push_back(cloudflareModel(provider.id, "@cf/zai-org/glm-5.3", "Glm 5.3",
                                            provider.baseUrl, false, false));
  provider.models.push_back(cloudflareModel(provider.id, "@cf/zai-org/glm-5.3-flash",
                                            "Glm 5.3 Flash", provider.baseUrl, false, true));
  return provider;
}

ProviderConfig builtinCloudflareAiGatewayProvider() {
  ProviderConfig provider;
  provider.id = "cloudflare-ai-gateway";
  provider.name = "Cloudflare AI Gateway";
  provider.baseUrl = pi::ai::kCloudflareAiGatewayCompatBaseUrl;
  provider.api = "openai-completions";
  provider.authScheme = "bearer";
  provider.models.push_back(cloudflareModel(provider.id, "workers-ai/@cf/zai-org/glm-5.3",
                                            "Glm 5.3", provider.baseUrl, true, false));
  provider.models.push_back(cloudflareModel(provider.id, "workers-ai/@cf/zai-org/glm-5.3-flash",
                                            "Glm 5.3 Flash", provider.baseUrl, true, true));
  return provider;
}

bool cloudflareEnvConfigured(const std::string& providerId) {
  const char* key = std::getenv("CLOUDFLARE_API_KEY");
  const char* account = std::getenv("CLOUDFLARE_ACCOUNT_ID");
  if (!key || !*key || !account || !*account) return false;
  if (providerId == "cloudflare-ai-gateway") {
    const char* gateway = std::getenv("CLOUDFLARE_GATEWAY_ID");
    if (!gateway || !*gateway) return false;
  }
  return true;
}

ProviderConfig builtinOpenAiCodexProvider() {
  ProviderConfig provider;
  provider.id = "openai-codex";
  provider.name = "OpenAI Codex";
  provider.baseUrl = "https://chatgpt.com/backend-api";
  provider.api = "openai-codex-responses";
  struct Entry {
    const char* id;
    const char* name;
    int64_t contextWindow;
    double input;
    double output;
    double cacheRead;
    double cacheWrite;
  };
  static const Entry entries[] = {
      {"gpt-6.3-astra", "GPT-6.3 Astra", 272000, 8, 40, 0.4, 10},
      {"gpt-6.2-astra", "GPT-6.2 Astra", 272000, 8, 40, 0.4, 10},
      {"gpt-6.2-sol", "GPT-6.2 Sol", 500000, 2, 10, 0.1, 2.5},
      {"gpt-6.1-sol", "GPT-6.1 Sol", 500000, 2, 10, 0.1, 2.5},
      {"gpt-6.1-terra", "GPT-6.1 Terra", 500000, 1, 5, 0.05, 1.25},
      {"gpt-6-astra", "GPT-6 Astra", 272000, 10, 50, 1, 12.5},
      {"gpt-6-sol", "GPT-6 Sol", 272000, 2, 10, 0.2, 2.5},
      {"gpt-6-luna", "GPT-6 Luna", 272000, 0.1, 0.5, 0.01, 0.125},
      {"gpt-5.6-luna", "GPT-5.6 Luna", 272000, 0.2, 1.2, 0.02, 0.25},
      {"gpt-5.6-sol", "GPT-5.6 Sol", 272000, 4, 20, 0.4, 5},
      {"gpt-5.6-terra", "GPT-5.6 Terra", 272000, 2, 12, 0.2, 2.5},
  };
  for (const Entry& entry : entries) {
    pi::ai::Model model;
    model.id = entry.id;
    model.name = entry.name;
    model.api = "openai-codex-responses";
    model.provider = "openai-codex";
    model.baseUrl = "https://chatgpt.com/backend-api";
    model.reasoning = true;
    model.contextWindow = entry.contextWindow;
    model.maxTokens = 128000;
    model.cost.input = entry.input;
    model.cost.output = entry.output;
    model.cost.cacheRead = entry.cacheRead;
    model.cost.cacheWrite = entry.cacheWrite;
    pi::ai::Json raw = pi::ai::Json::object();
    raw.set("input", pi::ai::Json::array({pi::ai::Json("text"), pi::ai::Json("image")}));
    pi::ai::Json thinkingMap = pi::ai::Json::object();
    thinkingMap.set("minimal", "low");
    thinkingMap.set("xhigh", "xhigh");
    raw.set("thinkingLevelMap", std::move(thinkingMap));
    model.raw = std::move(raw);
    provider.models.push_back(std::move(model));
  }
  return provider;
}

ProviderConfig builtinGoogleAiUltraProvider() {
  ProviderConfig provider;
  provider.id = "google-ai-ultra";
  provider.name = "Google AI Ultra";
  provider.baseUrl = "https://generativelanguage.googleapis.com/v1beta";
  provider.api = "google-interactions";

  struct MapEntry {
    const char* key;
    bool set;       // false => JSON null
    const char* value;
  };
  struct Entry {
    const char* id;
    const char* name;
    std::vector<MapEntry> map;
  };
  const std::vector<MapEntry> minimalToXhigh = {
      {"off", false, ""},      {"minimal", true, "minimal"}, {"low", true, "low"},
      {"medium", true, "medium"}, {"high", true, "high"},    {"xhigh", true, "xhigh"},
      {"max", false, ""},
  };
  const std::vector<MapEntry> gemini4Xhigh = {
      {"off", false, ""},      {"minimal", false, ""}, {"low", true, "low"},
      {"medium", true, "medium"}, {"high", true, "high"}, {"xhigh", true, "xhigh"},
      {"max", false, ""},
  };
  const std::vector<MapEntry> gemini4 = {
      {"off", false, ""},      {"minimal", false, ""}, {"low", true, "low"},
      {"medium", true, "medium"}, {"high", true, "high"}, {"xhigh", false, ""},
      {"max", false, ""},
  };
  const std::vector<MapEntry> flashLite = {
      {"off", false, ""},      {"minimal", true, "minimal"}, {"low", true, "low"},
      {"medium", true, "medium"}, {"high", true, "high"},    {"xhigh", false, ""},
      {"max", false, ""},
  };
  const std::vector<Entry> entries = {
      {"gemini-helium", "Gemini Helium", minimalToXhigh},
      {"gemini-4-hydrogen", "Gemini Hydrogen", gemini4Xhigh},
      {"gemini-4-neon", "Gemini Neon", gemini4Xhigh},
      {"gemini-4-carbon", "Gemini Carbon", gemini4},
      {"gemini-3.5-flash-lite", "Gemini 3.5 Flash-Lite", flashLite},
  };
  for (const Entry& entry : entries) {
    pi::ai::Model model;
    model.id = entry.id;
    model.name = entry.name;
    model.api = "google-interactions";
    model.provider = "google-ai-ultra";
    model.baseUrl = provider.baseUrl;
    model.reasoning = true;
    model.contextWindow = 1048576;
    model.maxTokens = 65536;
    pi::ai::Json raw = pi::ai::Json::object();
    raw.set("input", pi::ai::Json::array({pi::ai::Json("text"), pi::ai::Json("image")}));
    pi::ai::Json thinkingMap = pi::ai::Json::object();
    for (const MapEntry& item : entry.map) {
      thinkingMap.set(item.key, item.set ? pi::ai::Json(item.value) : pi::ai::Json());
    }
    raw.set("thinkingLevelMap", std::move(thinkingMap));
    model.raw = std::move(raw);
    provider.models.push_back(std::move(model));
  }
  return provider;
}

ProviderConfig builtinGitHubCopilotProvider(const Json& credential) {
  ProviderConfig provider;
  provider.id = "github-copilot";
  provider.name = "GitHub Copilot";
  provider.api = "anthropic-messages";
  provider.baseUrl = "https://api.individual.githubcopilot.com";
  provider.authScheme = "bearer";
  const Json* available = credential.find("availableModelIds");
  if (!available || !available->isArray()) return provider;
  const std::vector<std::pair<std::string, std::string>> headers = {
      {"User-Agent", "GitHubCopilotChat/0.35.0"},
      {"Editor-Version", "vscode/1.107.0"},
      {"Editor-Plugin-Version", "copilot-chat/0.35.0"},
      {"Copilot-Integration-Id", "vscode-chat"},
  };
  for (const auto& item : available->asArray()) {
    if (!item.isString()) continue;
    const std::string id = item.asString();
    if (id.empty()) continue;
    Json entry = Json::object();
    entry.set("id", id);
    entry.set("name", id);
    const bool claude = id.rfind("claude", 0) == 0;
    const bool reasoning = claude || id.rfind("gpt-5", 0) == 0 || id.rfind("o3", 0) == 0 ||
                           id.rfind("o4", 0) == 0;
    entry.set("api", claude ? "anthropic-messages" : "openai-completions");
    entry.set("reasoning", reasoning);
    entry.set("input", Json::array({Json("text"), Json("image")}));
    entry.set("contextWindow", claude ? 200000 : 128000);
    entry.set("maxTokens", claude ? 32000 : 16384);
    Json cost = Json::object();
    cost.set("input", 0);
    cost.set("output", 0);
    cost.set("cacheRead", 0);
    cost.set("cacheWrite", 0);
    entry.set("cost", cost);
    Json modelHeaders = Json::object();
    for (const auto& header : headers) modelHeaders.set(header.first, header.second);
    entry.set("headers", modelHeaders);
    entry.set("type", "chat");
    pi::ai::Model model = modelFromStoreEntry(entry, "github-copilot");
    if (model.baseUrl.empty()) model.baseUrl = provider.baseUrl;
    provider.models.push_back(std::move(model));
  }
  if (!provider.models.empty()) provider.api = provider.models.front().api;
  return provider;
}

ProviderConfig builtinAzureProvider() {
  ProviderConfig provider;
  provider.id = "azure";
  provider.name = "Azure";
  provider.api = "azure-openai-responses";
  provider.authScheme = "bearer";

  struct Entry {
    const char* id;
    const char* name;
    const char* api;
    bool reasoning;
    int64_t contextWindow;
    int64_t maxTokens;
    double input;
    double output;
    double cacheRead;
    double cacheWrite;
    bool hasImage;
  };
  static const Entry entries[] = {
      {"gpt-4o", "GPT-4o", "azure-openai-responses", false, 128000, 16384, 2.5, 10, 1.25, 0, true},
      {"gpt-4o-mini", "GPT-4o mini", "azure-openai-responses", false, 128000, 16384,
       0.15, 0.6, 0.075, 0, true},
      {"gpt-5", "GPT-5", "azure-openai-responses", true, 400000, 128000, 1.25, 10, 0.125, 0,
       true},
      {"gpt-5-mini", "GPT-5 Mini", "azure-openai-responses", true, 400000, 128000, 0.25, 2,
       0.025, 0, true},
      {"gpt-5.4", "GPT-5.4", "azure-openai-responses", true, 1050000, 128000, 2.5, 15, 0.25, 0,
       true},
      {"deepseek-v4-pro", "DeepSeek V4 Pro", "openai-completions", true, 1000000, 384000, 1.925,
       3.828, 0.165, 0, false},
  };
  for (const Entry& entry : entries) {
    pi::ai::Model model;
    model.id = entry.id;
    model.name = entry.name;
    model.api = entry.api;
    model.provider = "azure";
    model.reasoning = entry.reasoning;
    model.contextWindow = entry.contextWindow;
    model.maxTokens = entry.maxTokens;
    model.cost.input = entry.input;
    model.cost.output = entry.output;
    model.cost.cacheRead = entry.cacheRead;
    model.cost.cacheWrite = entry.cacheWrite;
    pi::ai::Json raw = pi::ai::Json::object();
    if (entry.hasImage) {
      raw.set("input", pi::ai::Json::array({pi::ai::Json("text"), pi::ai::Json("image")}));
    } else {
      raw.set("input", pi::ai::Json::array({pi::ai::Json("text")}));
    }
    const std::string id = entry.id;
    if (id == "gpt-5" || id == "gpt-5-mini" || id == "gpt-5.4") {
      pi::ai::Json thinkingMap = pi::ai::Json::object();
      thinkingMap.set("off", pi::ai::Json());
      if (id == "gpt-5.4") thinkingMap.set("xhigh", "xhigh");
      raw.set("thinkingLevelMap", std::move(thinkingMap));
      pi::ai::Json compat = pi::ai::Json::object();
      compat.set("supportsOpenAIGrammarTools", true);
      raw.set("compat", std::move(compat));
    } else if (id == "deepseek-v4-pro") {
      pi::ai::Json compat = pi::ai::Json::object();
      compat.set("supportsStrictMode", true);
      compat.set("requiresReasoningContentOnAssistantMessages", true);
      compat.set("thinkingFormat", "openai");
      compat.set("supportsDeveloperRole", false);
      compat.set("supportsMidConvoSystemMessages", true);
      compat.set("supportsLongCacheRetention", false);
      raw.set("compat", std::move(compat));
      pi::ai::Json thinkingMap = pi::ai::Json::object();
      thinkingMap.set("minimal", pi::ai::Json());
      thinkingMap.set("low", "low");
      thinkingMap.set("medium", "medium");
      thinkingMap.set("high", "high");
      thinkingMap.set("xhigh", pi::ai::Json());
      thinkingMap.set("max", pi::ai::Json());
      raw.set("thinkingLevelMap", std::move(thinkingMap));
    }
    model.raw = std::move(raw);
    provider.models.push_back(std::move(model));
  }
  return provider;
}

struct ParsedModelPattern {
  std::string base;
  std::optional<pi::agent::ThinkingLevel> thinking;
};

ParsedModelPattern parseModelPattern(const std::string& raw) {
  ParsedModelPattern out;
  std::string value = raw;
  size_t b = 0;
  while (b < value.size() && std::isspace(static_cast<unsigned char>(value[b]))) ++b;
  size_t e = value.size();
  while (e > b && std::isspace(static_cast<unsigned char>(value[e - 1]))) --e;
  value = value.substr(b, e - b);
  out.base = value;
  const size_t colon = value.rfind(':');
  if (colon != std::string::npos && colon + 1 < value.size() && colon > 0) {
    pi::agent::ThinkingLevel level;
    if (pi::agent::parseThinkingLevel(value.substr(colon + 1), level)) {
      out.base = value.substr(0, colon);
      out.thinking = level;
    }
  }
  return out;
}

std::string asciiLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool globMatch(const std::string& pattern, const std::string& text) {
  size_t p = 0, t = 0;
  size_t star = std::string::npos;
  size_t match = 0;
  while (t < text.size()) {
    if (p < pattern.size() && pattern[p] == '?') {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      match = t;
    } else if (p < pattern.size() && pattern[p] == '[') {
      const size_t close = pattern.find(']', p + 1);
      if (close == std::string::npos) {
        if (text[t] != '[') {
          if (star == std::string::npos) return false;
          p = star + 1;
          t = ++match;
        } else {
          ++p;
          ++t;
        }
      } else {
        bool negate = false;
        size_t k = p + 1;
        if (k < close && (pattern[k] == '!' || pattern[k] == '^')) {
          negate = true;
          ++k;
        }
        bool matched = false;
        while (k < close) {
          if (k + 2 < close && pattern[k + 1] == '-') {
            if (text[t] >= pattern[k] && text[t] <= pattern[k + 2]) matched = true;
            k += 3;
          } else {
            if (text[t] == pattern[k]) matched = true;
            ++k;
          }
        }
        if (negate) matched = !matched;
        if (!matched) {
          if (star == std::string::npos) return false;
          p = star + 1;
          t = ++match;
        } else {
          p = close + 1;
          ++t;
        }
      }
    } else if (p < pattern.size() && pattern[p] == text[t]) {
      ++p;
      ++t;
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

struct ScopedModelMatch {
  const pi::ai::Model* model = nullptr;
  std::optional<pi::agent::ThinkingLevel> thinking;
};

std::vector<ScopedModelMatch> matchModelScope(const std::vector<const pi::ai::Model*>& models,
                                              const std::vector<std::string>& patterns) {
  std::vector<ScopedModelMatch> out;
  auto add = [&](const pi::ai::Model* model,
                 const std::optional<pi::agent::ThinkingLevel>& thinking) {
    for (const auto& existing : out) {
      if (existing.model && model && existing.model->provider == model->provider &&
          existing.model->id == model->id) {
        return;
      }
    }
    out.push_back({model, thinking});
  };
  for (const auto& rawPattern : patterns) {
    if (rawPattern.empty()) continue;
    ParsedModelPattern parsed = parseModelPattern(rawPattern);
    if (parsed.base.empty()) continue;
    const std::string baseLower = asciiLower(parsed.base);
    const bool hasGlob = parsed.base.find('*') != std::string::npos ||
                         parsed.base.find('?') != std::string::npos ||
                         parsed.base.find('[') != std::string::npos;
    std::vector<const pi::ai::Model*> matches;
    // Exact matches first (also handles literal ids containing glob characters).
    for (const auto* model : models) {
      if (!model) continue;
      const std::string full = asciiLower(model->provider + "/" + model->id);
      const std::string id = asciiLower(model->id);
      if (full == baseLower || id == baseLower) matches.push_back(model);
    }
    if (matches.empty() && hasGlob) {
      for (const auto* model : models) {
        if (!model) continue;
        const std::string full = asciiLower(model->provider + "/" + model->id);
        const std::string id = asciiLower(model->id);
        if (globMatch(baseLower, full) || globMatch(baseLower, id)) matches.push_back(model);
      }
    } else if (matches.empty()) {
      for (const auto* model : models) {
        if (!model) continue;
        const std::string full = asciiLower(model->provider + "/" + model->id);
        const std::string id = asciiLower(model->id);
        const std::string name = asciiLower(model->name);
        if (full.find(baseLower) != std::string::npos ||
            id.find(baseLower) != std::string::npos ||
            name.find(baseLower) != std::string::npos) {
          matches.push_back(model);
        }
      }
    }
    for (const auto* model : matches) add(model, parsed.thinking);
  }
  return out;
}

bool cliStdinIsTty() {
#ifdef _WIN32
  return _isatty(_fileno(stdin)) != 0;
#else
  return ::isatty(STDIN_FILENO) != 0;
#endif
}

RuntimeConfig loadConfig(const CliOptions& options, std::string* error) {
  RuntimeConfig early;
  (void)early;
  RuntimeConfig config;
  const std::string toolSelectionError = validateToolSelectionEntries(options.toolPatterns);
  if (!toolSelectionError.empty()) {
    if (error) *error = "Invalid --tools: " + toolSelectionError;
    return config;
  }
  config.noTools = options.noTools;
  config.noBuiltinTools = options.noBuiltinTools;
  config.toolPatterns = options.toolPatterns;
  config.excludeToolPatterns = options.excludeToolPatterns;
  config.noSession = options.noSession;
  config.noExtensions = options.noExtensions;
  config.noMcp = options.noMcp;
  config.verbose = options.verbose;
  config.noSkills = options.noSkills;
  config.noPromptTemplates = options.noPromptTemplates;
  config.noContextFiles = options.noContextFiles;
  config.sessionDir = options.sessionDir;
  config.sessionName = options.sessionName;
  config.sessionPath = options.sessionPath;
  config.promptTemplatePaths = options.promptTemplatePaths;
  config.skillPaths = options.skillPaths;

  std::error_code ec;
  config.cwd = options.cwd.empty() ? fs::current_path(ec).string() : options.cwd;
  if (config.cwd.empty()) config.cwd = ".";

  if (!options.maxTurnsInput.empty()) {
    try {
      size_t used = 0;
      long long parsed = std::stoll(options.maxTurnsInput, &used);
      if (used != options.maxTurnsInput.size() || parsed <= 0) throw std::runtime_error("bad");
      config.maxTurns = static_cast<int64_t>(parsed);
    } catch (...) {
      if (error) *error = "Invalid --max-turns: expected a positive integer";
      return config;
    }
  }
  if (!options.maxCostInput.empty()) {
    try {
      size_t used = 0;
      double parsed = std::stod(options.maxCostInput, &used);
      if (used != options.maxCostInput.size() || !(parsed >= 0.0) || !std::isfinite(parsed)) {
        throw std::runtime_error("bad");
      }
      config.maxCost = parsed;
    } catch (...) {
      if (error) *error = "Invalid --max-cost: expected a non-negative number";
      return config;
    }
  }
  if (!options.outputSchema.empty()) {
    std::string raw = options.outputSchema;
    fs::path schemaPath(raw);
    if (schemaPath.is_relative()) schemaPath = fs::path(config.cwd) / schemaPath;
    std::error_code schemaEc;
    bool fromFile = false;
    if (fs::is_regular_file(schemaPath, schemaEc)) {
      bool readOk = false;
      raw = readTextFile(schemaPath, &readOk);
      if (!readOk) {
        if (error) *error = "Cannot read --output-schema file: " + schemaPath.string();
        return config;
      }
      fromFile = true;
    }
    (void)fromFile;
    std::string parseError;
    Json schema = Json::parse(raw, &parseError);
    if (!parseError.empty() || !schema.isObject()) {
      if (error) {
        *error = "Invalid --output-schema: " +
                 (parseError.empty() ? std::string("expected JSON object") : parseError);
      }
      return config;
    }
    config.outputSchema = std::move(schema);
  }

  config.piCppDir = defaultPiCppDir().string();
  fs::path piAgentDir = defaultPiAgentDir();
  config.agentDir = options.agentDir.empty() ? piAgentDir.string() : options.agentDir;
  config.sessionConfigDir = options.agentDir.empty() ? config.piCppDir : options.agentDir;

  std::vector<fs::path> searchDirs;
  if (!options.agentDir.empty()) {
    searchDirs.push_back(fs::path(options.agentDir));
  } else {
    searchDirs.push_back(fs::path(config.piCppDir));
    searchDirs.push_back(piAgentDir);
  }
  auto findFile = [&](const std::string& name) -> fs::path {
    for (const auto& dir : searchDirs) {
      fs::path candidate = dir / name;
      if (isRegularFile(candidate)) return candidate;
    }
    return {};
  };

  // Early read of user/project settings needed before trust and session resolution
  // (sessionDir is read before project trust is determined, matching pi).
  auto parseJsonObjectFile = [&](const fs::path& path, Json* out, std::string* parseError) {
    bool ok = false;
    std::string text = readTextFile(path, &ok);
    if (!ok) {
      if (parseError) *parseError = "cannot read " + path.string();
      return false;
    }
    text = stripUtf8Bom(std::move(text));
    std::string err;
    Json parsed = Json::parse(text, &err);
    if (!err.empty() || !parsed.isObject()) {
      if (parseError) {
        *parseError = path.string() + ": " + (err.empty() ? "expected object" : err);
      }
      return false;
    }
    *out = std::move(parsed);
    return true;
  };
  std::function<Json(const Json&, const Json&)> mergeSettingsObject =
      [&](const Json& baseInput, const Json& overlay) -> Json {
    Json base = baseInput.isObject() ? baseInput : Json::object();
    if (!overlay.isObject()) return base;
    for (const auto& kv : overlay.asObject()) {
      const Json* existing = base.find(kv.first);
      if (existing && existing->isObject() && kv.second.isObject()) {
        base.set(kv.first, mergeSettingsObject(*existing, kv.second));
      } else {
        base.set(kv.first, kv.second);
      }
    }
    return base;
  };

  Json userSettings = Json::object();
  bool userSettingsLoaded = false;
  if (fs::path settingsPath = findFile("settings.json"); !settingsPath.empty()) {
    std::string settingsError;
    if (parseJsonObjectFile(settingsPath, &userSettings, &settingsError)) {
      userSettingsLoaded = true;
    } else {
      std::cerr << "pi-cpp: invalid settings " << settingsError << "\n";
    }
  }
  Json projectSettings = Json::object();
  bool projectSettingsLoaded = false;
  std::vector<fs::path> projectSettingsPaths;
  for (const char* projectDir : {".pi", ".pi-cpp"}) {
    const fs::path candidate = fs::path(config.cwd) / projectDir / "settings.json";
    if (isRegularFile(candidate)) projectSettingsPaths.push_back(candidate);
  }
  for (const auto& path : projectSettingsPaths) {
    Json parsed = Json::object();
    std::string settingsError;
    if (parseJsonObjectFile(path, &parsed, &settingsError)) {
      projectSettings = mergeSettingsObject(std::move(projectSettings), parsed);
      projectSettingsLoaded = true;
    } else {
      std::cerr << "pi-cpp: invalid project settings " << settingsError << "\n";
    }
  }
  std::string earlyProjectTrust = "ask";
  if (userSettingsLoaded) {
    const std::string trustSetting = userSettings.stringOr("defaultProjectTrust");
    if (trustSetting == "always" || trustSetting == "never" || trustSetting == "ask") {
      earlyProjectTrust = trustSetting;
    }
  }
  config.defaultProjectTrust = earlyProjectTrust;

  auto expandSessionDir = [&](const std::string& raw) -> std::string {
    if (raw.empty()) return {};
    std::string value = raw;
    if (value == "~" || value.rfind("~/", 0) == 0 || value.rfind("~\\", 0) == 0) {
      const std::string home = homeDir();
      if (!home.empty()) value = home + value.substr(1);
    }
    fs::path path(value);
    if (path.is_relative()) path = fs::path(config.cwd) / path;
    return path.lexically_normal().string();
  };
  if (!options.sessionDir.empty()) {
    config.sessionDir = expandSessionDir(options.sessionDir);
  } else if (!getenvString("PI_CODING_AGENT_SESSION_DIR").empty()) {
    config.sessionDir = expandSessionDir(getenvString("PI_CODING_AGENT_SESSION_DIR"));
  } else if (const std::string projectSessionDir = projectSettings.stringOr("sessionDir");
             !projectSessionDir.empty()) {
    config.sessionDir = expandSessionDir(projectSessionDir);
  } else if (userSettingsLoaded) {
    if (const std::string userSessionDir = userSettings.stringOr("sessionDir");
        !userSessionDir.empty()) {
      config.sessionDir = expandSessionDir(userSessionDir);
    }
  }

  // CLI session flag validation.
  if (!options.forkSession.empty()) {
    std::vector<std::string> conflicts;
    if (!options.sessionPath.empty()) conflicts.push_back("--session");
    if (options.continueRecent) conflicts.push_back("--continue");
    if (options.resume) conflicts.push_back("--resume");
    if (options.noSession) conflicts.push_back("--no-session");
    if (!conflicts.empty()) {
      std::string joined;
      for (const auto& item : conflicts) {
        if (!joined.empty()) joined += ", ";
        joined += item;
      }
      if (error) *error = "--fork cannot be combined with " + joined;
      return config;
    }
  }
  if (!options.sessionId.empty()) {
    std::vector<std::string> conflicts;
    if (!options.sessionPath.empty()) conflicts.push_back("--session");
    if (options.continueRecent) conflicts.push_back("--continue");
    if (options.resume) conflicts.push_back("--resume");
    if (!conflicts.empty()) {
      std::string joined;
      for (const auto& item : conflicts) {
        if (!joined.empty()) joined += ", ";
        joined += item;
      }
      if (error) *error = "--session-id cannot be combined with " + joined;
      return config;
    }
    std::string idError;
    if (!validateSessionId(options.sessionId, &idError)) {
      if (error) *error = idError;
      return config;
    }
  }

  // Resolve --fork / --session / --continue / --resume into config.sessionPath.
  if (!options.forkSession.empty()) {
    SessionLookup lookup = resolveSessionArgument(options.forkSession, config.cwd, config.sessionDir,
                                                  config.sessionConfigDir);
    if (lookup.kind == SessionLookupKind::NotFound) {
      if (error) *error = "No session found matching '" + options.forkSession + "'";
      return config;
    }
    std::optional<std::string> targetId;
    if (!options.sessionId.empty()) {
      targetId = options.sessionId;
      for (const auto& session : listSessions(config.cwd, config.sessionDir, config.sessionConfigDir)) {
        if (session.id == options.sessionId) {
          if (error) *error = "Session already exists with id '" + options.sessionId + "'";
          return config;
        }
      }
    }
    fs::path outPath;
    std::string outId;
    std::string forkError;
    if (!forkSessionFile(lookup.path, config.cwd, config.sessionDir, config.sessionConfigDir,
                         targetId, &outPath, &outId, &forkError)) {
      if (error) *error = forkError;
      return config;
    }
    config.sessionPath = outPath.string();
    config.sessionId = outId;
  } else if (!options.sessionPath.empty()) {
    SessionLookup lookup = resolveSessionArgument(options.sessionPath, config.cwd, config.sessionDir,
                                                  config.sessionConfigDir);
    if (lookup.kind == SessionLookupKind::NotFound) {
      if (error) *error = "No session found matching '" + options.sessionPath + "'";
      return config;
    }
    if (lookup.kind == SessionLookupKind::Global) {
      if (error) {
        *error = "Session found in different project: " + lookup.cwd +
                 ". Use --fork '" + options.sessionPath +
                 "' to fork it into the current directory.";
      }
      return config;
    }
    config.sessionPath = lookup.path.string();
    if (!lookup.cwd.empty()) config.cwd = lookup.cwd;
  } else if (options.continueRecent) {
    auto sessions = listSessions(config.cwd, config.sessionDir, config.sessionConfigDir);
    if (!sessions.empty()) config.sessionPath = sessions.front().path.string();
  } else if (options.resume) {
    if (options.mode == "rpc" || options.mode == "json" || !cliStdinIsTty()) {
      if (error) {
        *error = "--resume requires an interactive terminal; use --session <path|id> or --continue";
      }
      return config;
    }
    auto sessions = listSessions(config.cwd, config.sessionDir, config.sessionConfigDir);
    if (sessions.empty()) {
      if (error) *error = "No sessions found for " + config.cwd;
      return config;
    }
    std::cout << "Select a session to resume:\n";
    for (size_t i = 0; i < sessions.size(); ++i) {
      std::cout << "  " << (i + 1) << ") " << sessions[i].id;
      if (!sessions[i].timestamp.empty()) std::cout << "  " << sessions[i].timestamp;
      std::cout << "\n";
    }
    std::cout << "Enter number (1-" << sessions.size() << "): " << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) line.clear();
    line = trimValue(line);
    if (line.empty()) {
      if (error) *error = "No session selected";
      return config;
    }
    size_t index = 0;
    try {
      size_t consumed = 0;
      const int selected = std::stoi(line, &consumed);
      if (consumed != line.size() || selected < 1) throw std::invalid_argument("bad");
      index = static_cast<size_t>(selected - 1);
    } catch (...) {
      if (error) *error = "Invalid session selection: " + line;
      return config;
    }
    if (index >= sessions.size()) {
      if (error) *error = "Invalid session selection: " + line;
      return config;
    }
    config.sessionPath = sessions[index].path.string();
    if (!sessions[index].cwd.empty()) config.cwd = sessions[index].cwd;
  }

  // Project trust decision (needed to gate project settings, system prompts and MCP).
  {
    pi::runtime::ProjectTrustStore trustStore(config.agentDir);
    std::string trustError;
    std::optional<bool> cachedDecision = trustStore.get(config.cwd, &trustError);
    if (options.projectTrustOverride.has_value()) {
      config.projectTrusted = *options.projectTrustOverride;
    } else if (!pi::runtime::hasTrustRequiringProjectResources(config.cwd)) {
      config.projectTrusted = cachedDecision.value_or(true);
    } else if (cachedDecision.has_value()) {
      config.projectTrusted = *cachedDecision;
    } else if (config.defaultProjectTrust == "always") {
      config.projectTrusted = true;
    } else {
      config.projectTrusted = false;
    }
  }

  // Diagnostics for trust-gated project resources that are skipped.
  if (!config.projectTrusted) {
    const fs::path projectRoot(config.cwd);
    auto noteExisting = [&](const std::string& label, const fs::path& path) {
      std::error_code ec;
      if (fs::exists(path, ec) && !ec) {
        config.trustDiagnostics.push_back(label + " ignored because project is not trusted");
      }
    };
    noteExisting(".pi/extensions", projectRoot / ".pi" / "extensions");
    noteExisting(".pi/skills", projectRoot / ".pi" / "skills");
    noteExisting(".pi-cpp/skills", projectRoot / ".pi-cpp" / "skills");
    noteExisting(".pi/prompts", projectRoot / ".pi" / "prompts");
    noteExisting(".pi-cpp/prompts", projectRoot / ".pi-cpp" / "prompts");
    // Ancestor .agents/skills directories (excluding the user's ~/.agents/skills).
    std::string home = getenvString("HOME");
    if (home.empty()) home = getenvString("USERPROFILE");
    const std::string userAgentsKey =
        home.empty() ? std::string()
                     : pi::runtime::canonicalizeTrustPath(fs::path(home) / ".agents" / "skills");
    bool foundAgentsSkills = false;
    std::error_code walkEc;
    fs::path dir = fs::absolute(projectRoot, walkEc);
    if (walkEc) dir = projectRoot;
    while (true) {
      const fs::path candidate = dir / ".agents" / "skills";
      std::error_code skillEc;
      if (fs::exists(candidate, skillEc) && !skillEc) {
        const std::string key = pi::runtime::canonicalizeTrustPath(candidate);
        if (userAgentsKey.empty() || key != userAgentsKey) {
          foundAgentsSkills = true;
          break;
        }
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir || parent.empty()) break;
      dir = parent;
    }
    if (foundAgentsSkills) {
      config.trustDiagnostics.push_back(
          ".agents/skills ignored because project is not trusted");
    }
  }

  // Context files and system prompt overrides.
  if (!config.noContextFiles) {
    std::vector<std::string> globalDirs;
    if (!config.sessionConfigDir.empty()) globalDirs.push_back(config.sessionConfigDir);
    if (!config.agentDir.empty() && config.agentDir != config.sessionConfigDir) {
      globalDirs.push_back(config.agentDir);
    }
    config.contextFiles = loadProjectContextFiles(config.cwd, globalDirs);
  }

  auto discoverProjectOrGlobal = [&](const std::string& filename) -> std::optional<std::string> {
    std::vector<fs::path> candidates;
    if (config.projectTrusted) {
      for (const char* projectDir : {".pi-cpp", ".pi"}) {
        candidates.push_back(fs::path(config.cwd) / projectDir / filename);
      }
    }
    if (!config.sessionConfigDir.empty()) {
      candidates.push_back(fs::path(config.sessionConfigDir) / filename);
    }
    if (!config.agentDir.empty() && config.agentDir != config.sessionConfigDir) {
      candidates.push_back(fs::path(config.agentDir) / filename);
    }
    return findExistingFile(candidates);
  };

  const std::string defaultSystemPrompt =
      "You are pi, a coding assistant. Use the available tools to inspect and modify files when "
      "needed.";
  if (!options.systemPrompt.empty()) {
    config.systemPrompt = resolvePromptInput(options.systemPrompt, "system prompt");
    if (config.systemPrompt.empty()) config.systemPrompt = defaultSystemPrompt;
  } else if (auto discovered = discoverProjectOrGlobal("SYSTEM.md")) {
    config.systemPrompt = *discovered;
  } else {
    config.systemPrompt = defaultSystemPrompt;
  }

  if (!options.appendSystemPrompt.empty()) {
    for (const auto& input : options.appendSystemPrompt) {
      const std::string resolved = resolvePromptInput(input, "append system prompt");
      if (!resolved.empty()) config.appendSystemPrompt.push_back(resolved);
    }
  } else if (auto discovered = discoverProjectOrGlobal("APPEND_SYSTEM.md")) {
    if (!discovered->empty()) config.appendSystemPrompt.push_back(*discovered);
  }

  // Settings: user settings first, then trusted project settings override/merge.
  std::string defaultProvider;
  std::string defaultModel;
  std::vector<std::string> settingsEnabledModels;
  auto expandHomeValue = [](const std::string& raw) {
    if (raw == "~" || raw.rfind("~/", 0) == 0 || raw.rfind("~\\", 0) == 0) {
      const char* home = std::getenv("HOME");
      if (!home) home = std::getenv("USERPROFILE");
      if (home && *home) return std::string(home) + raw.substr(1);
    }
    return raw;
  };
  auto resolveSettingsPath = [&](const std::string& raw, bool isProject) {
    std::string value = expandHomeValue(raw);
    fs::path p(value);
    if (p.is_relative()) {
      fs::path base = isProject
                          ? fs::path(config.cwd) / ".pi"
                          : fs::path(config.sessionConfigDir.empty() ? config.piCppDir
                                                                     : config.sessionConfigDir);
      p = base / p;
    }
    return p.lexically_normal().string();
  };
  auto parseResourceEntries = [&](const Json* array, bool isProject,
                                  std::vector<std::string>& includes,
                                  std::vector<std::string>& excludePaths,
                                  std::vector<std::string>* excludePatterns,
                                  std::map<std::string, bool>* builtinToggles = nullptr) {
    if (!array || !array->isArray()) return;
    for (const auto& item : array->asArray()) {
      if (!item.isString() || item.asString().empty()) continue;
      const std::string raw = item.asString();
      if (builtinToggles) {
        std::string builtinName;
        if (raw.rfind("builtin:", 0) == 0) {
          builtinName = raw.substr(8);
        } else if (raw.size() > 9 && (raw[0] == '+' || raw[0] == '-') &&
                   raw.compare(1, 8, "builtin:") == 0) {
          builtinName = raw.substr(9);
        }
        if (!builtinName.empty()) {
          const bool enabled = raw[0] != '-';
          (*builtinToggles)[builtinName] = enabled;
          continue;
        }
      }
      if (raw[0] == '!') {
        if (excludePatterns && raw.size() > 1) excludePatterns->push_back(raw.substr(1));
      } else if (raw[0] == '-') {
        if (raw.size() > 1) excludePaths.push_back(resolveSettingsPath(raw.substr(1), isProject));
      } else {
        const std::string pathValue = raw[0] == '+' ? raw.substr(1) : raw;
        if (!pathValue.empty()) includes.push_back(resolveSettingsPath(pathValue, isProject));
      }
    }
  };
  auto parseNonNegativeInt = [](const Json* value, int64_t* out) {
    if (!value || !value->isNumber()) return false;
    const double raw = value->asDouble();
    if (raw < 0 || raw != static_cast<double>(static_cast<int64_t>(raw))) return false;
    *out = static_cast<int64_t>(raw);
    return true;
  };
  bool steeringModeExplicitlySet = false;
  std::set<std::string> unsupportedSettingNoted;
  auto applySettings = [&](const Json& settings, bool isProject) {
    const std::string scopeName = isProject ? "project settings.json" : "settings.json";
    auto renderedValue = [](const Json* value) {
      std::string rendered = value ? value->dump() : std::string("undefined");
      if (rendered.size() > 60) rendered = rendered.substr(0, 60) + "...";
      return rendered;
    };
    auto noteUnsupported = [&](const std::string& key) {
      if (!unsupportedSettingNoted.insert(key).second) return;
      config.settingsDiagnostics.push_back(
          key + " is not supported by pi-cpp's line-based TUI; configured value is recorded " +
          "but has no effect");
    };
    if (!settings.isObject()) return;
    if (const std::string value = settings.stringOr("defaultProvider"); !value.empty()) {
      defaultProvider = value;
    }
    if (const std::string value = settings.stringOr("defaultModel"); !value.empty()) {
      defaultModel = value;
    }
    if (const std::string runtime = settings.stringOr("extensionRuntime"); !runtime.empty()) {
      config.extensionRuntime = runtime;
    }
    if (const Json* hide = settings.find("hideThinkingBlock")) {
      if (hide->isBool()) {
        config.hideThinkingBlock = hide->asBool();
      } else {
        std::string rendered = hide->dump();
        if (rendered.size() > 60) rendered = rendered.substr(0, 60) + "...";
        config.hideThinkingBlock = false;
        config.settingsDiagnostics.push_back(
            std::string("hideThinkingBlock: expected a boolean, got ") + rendered + " in " +
            (isProject ? "project settings.json" : "settings.json") + "; using false");
      }
    }
    const Json* enableSkills = settings.find("enableSkillCommands");
    if (!enableSkills) {
      // Deprecated object form `skills: { enableSkillCommands }` (upstream migrates it).
      if (const Json* legacy = settings.find("skills"); legacy && legacy->isObject()) {
        enableSkills = legacy->find("enableSkillCommands");
      }
    }
    if (enableSkills) {
      if (enableSkills->isBool()) {
        config.enableSkillCommands = enableSkills->asBool();
      } else {
        std::string rendered = enableSkills->dump();
        if (rendered.size() > 60) rendered = rendered.substr(0, 60) + "...";
        config.enableSkillCommands = true;
        config.settingsDiagnostics.push_back(
            std::string("enableSkillCommands: expected a boolean, got ") + rendered + " in " +
            (isProject ? "project settings.json" : "settings.json") + "; using true");
      }
    }
    if (const Json* editor = settings.find("externalEditor"); editor && editor->isString()) {
      const std::string value = editor->asString();
      size_t begin = 0;
      while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
      size_t end = value.size();
      while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
      config.externalEditor = value.substr(begin, end - begin);
    }
    if (const Json* quiet = settings.find("quietStartup")) {
      if (quiet->isBool()) {
        config.quietStartup = quiet->asBool() ? QuietStartup::All : QuietStartup::Off;
      } else if (quiet->isString() && quiet->asString() == "header") {
        config.quietStartup = QuietStartup::Header;
      } else {
        // Upstream (`SettingsManager.getQuietStartup`) falls back to the default
        // `false` for every other value; report it so the typo is diagnosable.
        std::string rendered = quiet->dump();
        if (rendered.size() > 60) rendered = rendered.substr(0, 60) + "...";
        config.quietStartup = QuietStartup::Off;
        config.settingsDiagnostics.push_back(
            std::string("quietStartup: expected true, false, or \"header\", got ") + rendered +
            " in " + (isProject ? "project settings.json" : "settings.json") +
            "; using false");
      }
    }
    if (const Json* themeSetting = settings.find("theme")) {
      if (themeSetting->isString()) {
        config.theme = trimValue(themeSetting->asString());
      } else {
        std::string rendered = themeSetting->dump();
        if (rendered.size() > 60) rendered = rendered.substr(0, 60) + "...";
        config.settingsDiagnostics.push_back(
            std::string("theme: expected a string, got ") + rendered + " in " +
            (isProject ? "project settings.json" : "settings.json") + "; ignoring");
      }
    }
    if (const Json* tuiModeSetting = settings.find("tuiMode")) {
      if (tuiModeSetting->isString() &&
          (tuiModeSetting->asString() == "regular" || tuiModeSetting->asString() == "fullscreen")) {
        config.tuiMode = tuiModeSetting->asString();
      } else {
        std::string rendered = tuiModeSetting->dump();
        if (rendered.size() > 60) rendered = rendered.substr(0, 60) + "...";
        config.tuiMode = "regular";
        config.settingsDiagnostics.push_back(
            std::string("tuiMode: expected \"regular\" or \"fullscreen\", got ") + rendered +
            " in " + (isProject ? "project settings.json" : "settings.json") +
            "; using regular");
      }
    }
    if (const Json* doubleEscape = settings.find("doubleEscapeAction")) {
      if (doubleEscape->isString() &&
          (doubleEscape->asString() == "fork" || doubleEscape->asString() == "tree" ||
           doubleEscape->asString() == "none")) {
        config.doubleEscapeAction = doubleEscape->asString();
      } else {
        config.doubleEscapeAction = "tree";
        config.settingsDiagnostics.push_back(
            std::string("doubleEscapeAction: expected \"fork\", \"tree\", or \"none\", got ") +
            renderedValue(doubleEscape) + " in " + scopeName + "; using tree");
      }
    }
    if (const Json* shareDestination = settings.find("sessionShareDestination")) {
      if (shareDestination->isString() &&
          (shareDestination->asString() == "auto" || shareDestination->asString() == "gist" ||
           shareDestination->asString() == "radius")) {
        config.sessionShareDestination = shareDestination->asString();
      } else {
        config.sessionShareDestination = "auto";
        config.settingsDiagnostics.push_back(
            std::string("sessionShareDestination: expected \"auto\", \"gist\", or \"radius\", got ") +
            renderedValue(shareDestination) + " in " + scopeName + "; using auto");
      }
    }
    if (const Json* treeFilter = settings.find("treeFilterMode")) {
      if (treeFilter->isString() &&
          (treeFilter->asString() == "default" || treeFilter->asString() == "no-tools" ||
           treeFilter->asString() == "user-only" || treeFilter->asString() == "labeled-only" ||
           treeFilter->asString() == "all")) {
        config.treeFilterMode = treeFilter->asString();
      } else {
        config.treeFilterMode = "default";
        config.settingsDiagnostics.push_back(
            std::string("treeFilterMode: expected \"default\", \"no-tools\", \"user-only\", "
                        "\"labeled-only\", or \"all\", got ") +
            renderedValue(treeFilter) + " in " + scopeName + "; using default");
      }
    }
    if (!isProject) {
      if (const Json* mode = settings.find("cacheWarming")) {
        if (mode->isString() && (mode->asString() == "off" || mode->asString() == "streaming" ||
                                 mode->asString() == "idle")) {
          config.cacheWarming = mode->asString();
        } else {
          config.cacheWarming = "idle";
          config.settingsDiagnostics.push_back(
              "cacheWarming: expected \"off\", \"streaming\", or \"idle\", got " +
              renderedValue(mode) + " in " + scopeName + "; using idle");
        }
      }
      if (const Json* value = settings.find("collapseChangelog")) {
        if (value->isBool()) {
          config.collapseChangelog = value->asBool();
        } else {
          config.collapseChangelog = false;
          config.settingsDiagnostics.push_back(
              "collapseChangelog: expected a boolean, got " + renderedValue(value) + " in " +
              scopeName + "; using false");
        }
      }
      if (const Json* value = settings.find("lastChangelogVersion")) {
        if (value->isString()) {
          config.lastChangelogVersion = value->asString();
        } else {
          config.settingsDiagnostics.push_back(
              "lastChangelogVersion: expected a string, got " + renderedValue(value) + " in " +
              scopeName + "; ignoring");
        }
      }
      if (const Json* value = settings.find("radiusIntroShown")) {
        if (value->isBool()) {
          config.radiusIntroShown = value->asBool();
        } else {
          config.radiusIntroShown = false;
          config.settingsDiagnostics.push_back(
              "radiusIntroShown: expected a boolean, got " + renderedValue(value) + " in " +
              scopeName + "; using false");
        }
      }
      if (const Json* value = settings.find("extensionChangelogVersions")) {
        if (!value->isObject()) {
          config.settingsDiagnostics.push_back(
              "extensionChangelogVersions: expected an object, got " + renderedValue(value) +
              " in " + scopeName + "; ignoring");
        } else {
          config.extensionChangelogVersions.clear();
          for (const auto& kv : value->asObject()) {
            if (kv.second.isString()) {
              config.extensionChangelogVersions[kv.first] = kv.second.asString();
            } else {
              config.settingsDiagnostics.push_back(
                  "extensionChangelogVersions." + kv.first +
                  ": expected a string, got " + renderedValue(&kv.second) + " in " + scopeName +
                  "; ignoring");
            }
          }
        }
      }
    }
    if (const Json* legacy = settings.find("showCacheMissNotices"); legacy && legacy->isBool()) {
      const bool shown = legacy->asBool();
      config.notices.cacheMisses = shown;
      config.notices.cacheWarming = shown;
      config.notices.compactionCosts = shown;
      config.notices.reasoningDrops = shown;
    }
    if (const Json* notices = settings.find("notices")) {
      if (notices->isObject()) {
        auto applyNotice = [&](const char* key, bool& target) {
          const Json* value = notices->find(key);
          if (!value) return;
          if (value->isBool()) {
            target = value->asBool();
          } else {
            config.settingsDiagnostics.push_back(
                std::string("notices.") + key + ": expected a boolean, got " +
                renderedValue(value) + " in " + scopeName + "; ignoring");
          }
        };
        applyNotice("cacheMisses", config.notices.cacheMisses);
        applyNotice("cacheWarming", config.notices.cacheWarming);
        applyNotice("compactionCosts", config.notices.compactionCosts);
        applyNotice("reasoningDrops", config.notices.reasoningDrops);
      } else {
        config.settingsDiagnostics.push_back(
            std::string("notices: expected an object, got ") + renderedValue(notices) +
            " in " + scopeName + "; ignoring");
      }
    }
    if (const Json* warnings = settings.find("warnings")) {
      if (!warnings->isObject()) {
        config.warnings = {
            {"anthropicExtraUsage", true}, {"trust", true}, {"settings", true},
            {"packages", true}, {"extensions", true}, {"themes", true}, {"tui", true},
        };
        config.settingsDiagnostics.push_back(
            std::string("warnings: expected an object, got ") + renderedValue(warnings) +
            " in " + scopeName + "; using defaults");
      } else {
        for (const auto& kv : warnings->asObject()) {
          if (kv.second.isBool()) {
            config.warnings[kv.first] = kv.second.asBool();
          } else {
            config.warnings[kv.first] = true;
            config.settingsDiagnostics.push_back(
                "warnings." + kv.first + ": expected a boolean, got " +
                renderedValue(&kv.second) + " in " + scopeName + "; using true");
          }
        }
      }
    }
    if (settings.find("steeringMode")) {
      steeringModeExplicitlySet = true;
      const Json* steeringValue = settings.find("steeringMode");
      if (steeringValue->isString() &&
          (steeringValue->asString() == "all" || steeringValue->asString() == "one-at-a-time")) {
        config.steeringMode = steeringValue->asString() == "all" ? pi::agent::QueueMode::All
                                                                 : pi::agent::QueueMode::OneAtATime;
      } else {
        config.steeringMode = pi::agent::QueueMode::OneAtATime;
        config.settingsDiagnostics.push_back(
            std::string("steeringMode: expected \"all\" or \"one-at-a-time\", got ") +
            renderedValue(steeringValue) + " in " + scopeName + "; using one-at-a-time");
      }
    }
    if (const Json* queueMode = settings.find("queueMode")) {
      const bool validQueue = queueMode->isString() &&
                              (queueMode->asString() == "all" ||
                               queueMode->asString() == "one-at-a-time");
      if (!validQueue) {
        config.settingsDiagnostics.push_back(
            std::string("queueMode is deprecated; expected \"all\" or \"one-at-a-time\", got ") +
            renderedValue(queueMode) + " in " + scopeName + "; ignoring");
      } else if (!steeringModeExplicitlySet) {
        config.steeringMode = queueMode->asString() == "all" ? pi::agent::QueueMode::All
                                                              : pi::agent::QueueMode::OneAtATime;
        steeringModeExplicitlySet = true;
        config.settingsDiagnostics.push_back(
            "queueMode is deprecated; migrated to steeringMode=\"" +
            queueMode->asString() + "\"");
      } else {
        config.settingsDiagnostics.push_back(
            "queueMode is deprecated; ignoring because steeringMode is also set");
      }
    }
    if (const Json* followUpValue = settings.find("followUpMode")) {
      if (followUpValue->isString() &&
          (followUpValue->asString() == "all" || followUpValue->asString() == "one-at-a-time")) {
        config.followUpMode = followUpValue->asString() == "all" ? pi::agent::QueueMode::All
                                                                  : pi::agent::QueueMode::OneAtATime;
      } else {
        config.followUpMode = pi::agent::QueueMode::OneAtATime;
        config.settingsDiagnostics.push_back(
            std::string("followUpMode: expected \"all\" or \"one-at-a-time\", got ") +
            renderedValue(followUpValue) + " in " + scopeName + "; using one-at-a-time");
      }
    }
    if (const Json* exitOutput = settings.find("fullscreenExitOutput")) {
      noteUnsupported("fullscreenExitOutput");
      if (exitOutput->isString() &&
          (exitOutput->asString() == "transcript" || exitOutput->asString() == "resume-hint")) {
        config.fullscreenExitOutput = exitOutput->asString();
      } else {
        config.fullscreenExitOutput = "transcript";
        config.settingsDiagnostics.push_back(
            std::string("fullscreenExitOutput: expected \"transcript\" or \"resume-hint\", got ") +
            renderedValue(exitOutput) + " in " + scopeName + "; using transcript");
      }
    }
    if (const Json* scrollbar = settings.find("fullscreenScrollbar")) {
      noteUnsupported("fullscreenScrollbar");
      if (scrollbar->isString() &&
          (scrollbar->asString() == "auto" || scrollbar->asString() == "always" ||
           scrollbar->asString() == "hidden")) {
        config.fullscreenScrollbar = scrollbar->asString();
      } else {
        config.fullscreenScrollbar = "auto";
        config.settingsDiagnostics.push_back(
            std::string("fullscreenScrollbar: expected \"auto\", \"always\", or \"hidden\", got ") +
            renderedValue(scrollbar) + " in " + scopeName + "; using auto");
      }
    }
    if (const Json* copyOnSelect = settings.find("fullscreenCopyOnSelect")) {
      noteUnsupported("fullscreenCopyOnSelect");
      if (copyOnSelect->isBool()) {
        config.fullscreenCopyOnSelect = copyOnSelect->asBool();
      } else {
        config.fullscreenCopyOnSelect = true;
        config.settingsDiagnostics.push_back(
            std::string("fullscreenCopyOnSelect: expected a boolean, got ") +
            renderedValue(copyOnSelect) + " in " + scopeName + "; using true");
      }
    }
    if (const Json* wheelLines = settings.find("fullscreenWheelScrollLines")) {
      noteUnsupported("fullscreenWheelScrollLines");
      if (wheelLines->isString() && wheelLines->asString() == "auto") {
        config.fullscreenWheelScrollLines = "auto";
      } else if (wheelLines->isNumber()) {
        const double raw = wheelLines->asDouble();
        const int64_t clamped = std::max<int64_t>(
            1, std::min<int64_t>(100, static_cast<int64_t>(std::floor(raw))));
        config.fullscreenWheelScrollLines = std::to_string(clamped);
      } else {
        config.fullscreenWheelScrollLines = "auto";
        config.settingsDiagnostics.push_back(
            std::string("fullscreenWheelScrollLines: expected a number or \"auto\", got ") +
            renderedValue(wheelLines) + " in " + scopeName + "; using auto");
      }
    }
    if (const Json* editorPadding = settings.find("editorPaddingX")) {
      noteUnsupported("editorPaddingX");
      if (editorPadding->isNumber()) {
        const double raw = editorPadding->asDouble();
        config.editorPaddingX = std::max<int64_t>(
            0, std::min<int64_t>(3, static_cast<int64_t>(std::floor(raw))));
      } else {
        config.editorPaddingX = 0;
        config.settingsDiagnostics.push_back(
            std::string("editorPaddingX: expected a number, got ") +
            renderedValue(editorPadding) + " in " + scopeName + "; using 0");
      }
    }
    if (const Json* outputPad = settings.find("outputPad")) {
      noteUnsupported("outputPad");
      if (outputPad->isNumber() &&
          (outputPad->asDouble() == 0 || outputPad->asDouble() == 1)) {
        config.outputPad = static_cast<int64_t>(outputPad->asDouble());
      } else {
        config.outputPad = 1;
        config.settingsDiagnostics.push_back(
            std::string("outputPad: expected 0 or 1, got ") + renderedValue(outputPad) +
            " in " + scopeName + "; using 1");
      }
    }
    if (const Json* autocomplete = settings.find("autocompleteMaxVisible")) {
      noteUnsupported("autocompleteMaxVisible");
      if (autocomplete->isNumber()) {
        const double raw = autocomplete->asDouble();
        config.autocompleteMaxVisible = std::max<int64_t>(
            3, std::min<int64_t>(20, static_cast<int64_t>(std::floor(raw))));
      } else {
        config.autocompleteMaxVisible = 5;
        config.settingsDiagnostics.push_back(
            std::string("autocompleteMaxVisible: expected a number, got ") +
            renderedValue(autocomplete) + " in " + scopeName + "; using 5");
      }
    }
    if (const Json* cursor = settings.find("showHardwareCursor")) {
      noteUnsupported("showHardwareCursor");
      if (cursor->isBool()) {
        config.showHardwareCursor = cursor->asBool();
      } else {
        config.showHardwareCursor = false;
        config.settingsDiagnostics.push_back(
            std::string("showHardwareCursor: expected a boolean, got ") +
            renderedValue(cursor) + " in " + scopeName + "; using false");
      }
    }
    if (const Json* level = settings.find("defaultThinkingLevel"); level && level->isString()) {
      pi::agent::ThinkingLevel parsed;
      if (pi::agent::parseThinkingLevel(level->asString(), parsed)) {
        config.defaultThinkingLevel = parsed;
      }
    } else if (!isProject) {
      if (const Json* legacyLevel = settings.find("thinkingLevel");
          legacyLevel && legacyLevel->isString()) {
        pi::agent::ThinkingLevel parsed;
        if (pi::agent::parseThinkingLevel(legacyLevel->asString(), parsed)) {
          config.defaultThinkingLevel = parsed;
        }
      }
    }
    if (const Json* levels = settings.find("modelThinkingLevels"); levels && levels->isObject()) {
      for (const auto& kv : levels->asObject()) {
        if (!kv.second.isString()) continue;
        pi::agent::ThinkingLevel parsed;
        if (pi::agent::parseThinkingLevel(kv.second.asString(), parsed)) {
          config.modelThinkingLevels[kv.first] = parsed;
        }
      }
    }
    if (const Json* budgets = settings.find("thinkingBudgets"); budgets && budgets->isObject()) {
      for (const auto& kv : budgets->asObject()) {
        if (!kv.second.isNumber() || kv.second.asDouble() <= 0) continue;
        config.thinkingBudgets[kv.first] = static_cast<int64_t>(kv.second.asDouble());
      }
    }
    if (const Json* enabled = settings.find("enabledModels"); enabled && enabled->isArray()) {
      settingsEnabledModels.clear();
      for (const auto& item : enabled->asArray()) {
        if (!item.isString()) continue;
        std::string raw = item.asString();
        size_t start = 0;
        while (start <= raw.size()) {
          const size_t comma = raw.find(',', start);
          std::string part = comma == std::string::npos ? raw.substr(start)
                                                         : raw.substr(start, comma - start);
          size_t b = 0;
          while (b < part.size() && std::isspace(static_cast<unsigned char>(part[b]))) ++b;
          size_t e = part.size();
          while (e > b && std::isspace(static_cast<unsigned char>(part[e - 1]))) --e;
          part = part.substr(b, e - b);
          if (!part.empty()) settingsEnabledModels.push_back(part);
          if (comma == std::string::npos) break;
          start = comma + 1;
        }
      }
    }
    if (const Json* defaultTools = settings.find("defaultTools");
        defaultTools && defaultTools->isArray()) {
      std::vector<std::string> entries;
      for (const auto& item : defaultTools->asArray()) {
        if (item.isString() && !item.asString().empty()) entries.push_back(item.asString());
      }
      bool hasPlain = false;
      for (const auto& entry : entries) {
        if (entry[0] != '+' && entry[0] != '-') {
          hasPlain = true;
          break;
        }
      }
      if (!isProject || hasPlain || !config.defaultTools.has_value()) {
        config.defaultTools = entries;
      } else {
        std::vector<std::string> combined = *config.defaultTools;
        combined.insert(combined.end(), entries.begin(), entries.end());
        config.defaultTools = std::move(combined);
      }
    }
    if (const Json* codemode = settings.find("codemode"); codemode && codemode->isObject()) {
      const std::string mode = codemode->stringOr("mode");
      if (mode == "on" || mode == "only") config.codemodeMode = mode;
      if (const Json* budget = codemode->find("inlineBudget");
          budget && budget->isNumber() && budget->asDouble() >= 0) {
        config.codemodeInlineBudget = static_cast<int64_t>(budget->asDouble());
      }
      if (const Json* timeout = codemode->find("timeoutMs");
          timeout && timeout->isNumber() && timeout->asDouble() >= 100) {
        config.codemodeTimeoutMs = std::min<int64_t>(600000, static_cast<int64_t>(timeout->asDouble()));
      }
      if (const Json* memory = codemode->find("memoryLimitMb");
          memory && memory->isNumber() && memory->asDouble() >= 16) {
        config.codemodeMemoryLimitMb =
            std::min<int64_t>(2048, static_cast<int64_t>(memory->asDouble()));
      }
    }
    if (const Json* disabled = settings.find("disabledProviders"); disabled && disabled->isArray()) {
      config.disabledProviders.clear();
      for (const auto& item : disabled->asArray()) {
        if (item.isString() && !item.asString().empty()) {
          config.disabledProviders.push_back(item.asString());
        }
      }
    }
    if (!isProject) {
      const std::string trustSetting = settings.stringOr("defaultProjectTrust");
      if (trustSetting == "always" || trustSetting == "never" || trustSetting == "ask") {
        config.defaultProjectTrust = trustSetting;
      }
    }
    if (const Json* compaction = settings.find("compaction"); compaction && compaction->isObject()) {
      config.compaction.enabled = compaction->boolOr("enabled", config.compaction.enabled);
      if (const Json* reserve = compaction->find("reserveTokens");
          reserve && reserve->isNumber() && reserve->asDouble() >= 0) {
        config.compaction.reserveTokens = static_cast<int64_t>(reserve->asDouble());
      }
      if (const Json* keep = compaction->find("keepRecentTokens");
          keep && keep->isNumber() && keep->asDouble() >= 0) {
        config.compaction.keepRecentTokens = static_cast<int64_t>(keep->asDouble());
      }
      if (const Json* overrides = compaction->find("modelOverrides");
          overrides && overrides->isObject()) {
        for (const auto& kv : overrides->asObject()) {
          if (!kv.second.isObject()) continue;
          auto& target = config.compactionModelOverrides[kv.first];
          if (const Json* reserve = kv.second.find("reserveTokens")) {
            int64_t parsed = 0;
            if (parseNonNegativeInt(reserve, &parsed)) target.reserveTokens = parsed;
          }
          if (const Json* keep = kv.second.find("keepRecentTokens")) {
            int64_t parsed = 0;
            if (parseNonNegativeInt(keep, &parsed)) target.keepRecentTokens = parsed;
          }
        }
      }
    }
    if (const Json* branchSummary = settings.find("branchSummary");
        branchSummary && branchSummary->isObject()) {
      if (const Json* reserve = branchSummary->find("reserveTokens");
          reserve && reserve->isNumber() && reserve->asDouble() >= 0) {
        config.branchSummaryReserveTokens = static_cast<int64_t>(reserve->asDouble());
      }
      if (const Json* skip = branchSummary->find("skipPrompt"); skip && skip->isBool()) {
        config.branchSummarySkipPrompt = skip->asBool();
      }
    }
    if (const std::string shellPath = settings.stringOr("shellPath"); !shellPath.empty()) {
      config.shellPath = expandHomeValue(shellPath);
    } else if (config.shellPath.empty()) {
      // Legacy `bash.path` setting maps to shellPath.
      if (const Json* bash = settings.find("bash"); bash && bash->isObject()) {
        if (const Json* path = bash->find("path"); path && path->isString() &&
            !path->asString().empty()) {
          config.shellPath = expandHomeValue(path->asString());
        }
      }
    }
    if (const Json* prefix = settings.find("shellCommandPrefix"); prefix && prefix->isString()) {
      config.shellCommandPrefix = prefix->asString();
    }
    if (const Json* images = settings.find("images"); images && images->isObject()) {
      if (const Json* autoResize = images->find("autoResize"); autoResize && autoResize->isBool()) {
        config.imageAutoResize = autoResize->asBool();
      }
      if (const Json* blockImages = images->find("blockImages");
          blockImages && blockImages->isBool()) {
        config.blockImages = blockImages->asBool();
      }
    }
    if (const Json* terminal = settings.find("terminal"); terminal && terminal->isObject()) {
      if (const Json* showImages = terminal->find("showImages");
          showImages && showImages->isBool()) {
        config.showImages = showImages->asBool();
      }
      if (const Json* width = terminal->find("imageWidthCells");
          width && width->isNumber() && width->asDouble() >= 1) {
        config.imageWidthCells = static_cast<int64_t>(width->asDouble());
      }
    }
    if (!isProject) {
      const std::string proxy = settings.stringOr("httpProxy");
      if (!proxy.empty()) config.httpProxy = proxy;
    }
    if (const Json* idle = settings.find("httpIdleTimeoutMs")) {
      if (idle->isString() && idle->asString() == "disabled") {
        config.httpIdleTimeoutMs = 0;
      } else if (idle->isNumber() && idle->asDouble() >= 0) {
        config.httpIdleTimeoutMs = static_cast<int64_t>(idle->asDouble());
      }
    }
    if (const Json* transport = settings.find("transport"); transport && transport->isString()) {
      const std::string value = transport->asString();
      if (value == "auto" || value == "sse" || value == "websocket" ||
          value == "websocket-cached") {
        config.transport = value;
      }
    } else if (const Json* legacyWebsockets = settings.find("websockets");
               legacyWebsockets && legacyWebsockets->isBool() && !isProject) {
      config.transport = legacyWebsockets->asBool() ? "websocket" : "sse";
    }
    if (const Json* wsTimeout = settings.find("websocketConnectTimeoutMs")) {
      if (wsTimeout->isNumber() && wsTimeout->asDouble() > 0) {
        config.websocketConnectTimeoutMs = static_cast<int64_t>(wsTimeout->asDouble());
      }
    }
    if (const Json* resources = settings.find("extensions")) {
      parseResourceEntries(resources, isProject, config.extensionPaths,
                           config.extensionExcludePaths, &config.extensionExcludePatterns,
                           &config.builtinExtensionToggles);
    }
    if (const Json* resources = settings.find("skills")) {
      parseResourceEntries(resources, isProject, config.skillPaths, config.skillExcludePaths,
                           &config.skillExcludePatterns, nullptr);
    }
    if (const Json* resources = settings.find("prompts")) {
      parseResourceEntries(resources, isProject, config.promptTemplatePaths,
                           config.promptExcludePaths, &config.promptExcludePatterns, nullptr);
    }
    if (const Json* resources = settings.find("themes")) {
      parseResourceEntries(resources, isProject, config.themes, config.themeExcludePaths,
                           &config.themeExcludePatterns, nullptr);
    }
    parsePackageSettings(settings, isProject ? "project" : "user", &config.packages);
    if (const Json* retry = settings.find("retry"); retry && retry->isObject()) {
      if (const Json* enabled = retry->find("enabled"); enabled && enabled->isBool()) {
        config.retry.enabled = enabled->asBool();
        config.autoRetry = config.retry.enabled;
      }
      if (const Json* maxRetries = retry->find("maxRetries");
          maxRetries && maxRetries->isNumber() && maxRetries->asDouble() >= 0) {
        config.retry.maxRetries = static_cast<int>(maxRetries->asDouble());
      }
      if (const Json* baseDelay = retry->find("baseDelayMs");
          baseDelay && baseDelay->isNumber() && baseDelay->asDouble() >= 0) {
        config.retry.baseDelayMs = static_cast<int64_t>(baseDelay->asDouble());
      }
      if (const Json* maxDelay = retry->find("maxAgentDelayMs");
          maxDelay && maxDelay->isNumber() && maxDelay->asDouble() >= 0) {
        config.retry.maxAgentDelayMs = static_cast<int64_t>(maxDelay->asDouble());
      }
      if (const Json* provider = retry->find("provider"); provider && provider->isObject()) {
        if (const Json* timeout = provider->find("timeoutMs");
            timeout && timeout->isNumber() && timeout->asDouble() >= 0) {
          config.retry.providerTimeoutMs = static_cast<int64_t>(timeout->asDouble());
        }
        if (const Json* maxProviderRetries = provider->find("maxRetries");
            maxProviderRetries && maxProviderRetries->isNumber() &&
            maxProviderRetries->asDouble() >= 0) {
          config.retry.providerMaxRetries = static_cast<int>(maxProviderRetries->asDouble());
        }
        if (const Json* maxRetryDelay = provider->find("maxRetryDelayMs");
            maxRetryDelay && maxRetryDelay->isNumber() && maxRetryDelay->asDouble() >= 0) {
          config.retry.maxRetryDelayMs = static_cast<int64_t>(maxRetryDelay->asDouble());
        }
      }
    }
  };
  if (userSettingsLoaded) applySettings(userSettings, false);
  if (config.projectTrusted && projectSettingsLoaded) applySettings(projectSettings, true);

  // `-e/--extension` resources: pi treats them as temporary-scope sources.
  // Relative paths resolve against the cwd (not `.pi`), `builtin:<name>` names
  // a built-in extension, and explicit resources load even with --no-extensions.
  for (const auto& rawEntry : options.extensionPaths) {
    const std::string entry = trimValue(rawEntry);
    if (entry.empty()) continue;
    if (entry.rfind("builtin:", 0) == 0) {
      const std::string name = entry.substr(8);
      if (name == "mcp" || name == "llama.cpp" || name == "codemode" || name == "tool-search") {
        config.explicitBuiltinExtensions.insert(name);
      } else {
        config.extensionDiagnostics.push_back("Unknown built-in extension: " + entry);
      }
      continue;
    }
    fs::path path(expandHomeValue(entry));
    if (path.is_relative()) path = fs::path(config.cwd) / path;
    path = path.lexically_normal();
    std::error_code pathEc;
    if (!fs::exists(path, pathEc)) {
      config.extensionDiagnostics.push_back("Extension path does not exist: " + path.string());
    }
    config.cliExtensionPaths.push_back(path.string());
  }

  // `--theme <path>` / `--use-theme <name>` / `--no-themes`: CLI values
  // override settings (`theme`, `tuiMode`); `--no-themes` disables configured
  // theme discovery while explicit `--theme` paths are still recorded.
  config.noThemes = options.noThemes;
  if (options.noThemes) config.themes.clear();
  for (const auto& rawEntry : options.themePaths) {
    const std::string entry = trimValue(rawEntry);
    if (entry.empty()) continue;
    fs::path path(expandHomeValue(entry));
    if (path.is_relative()) path = fs::path(config.cwd) / path;
    path = path.lexically_normal();
    std::error_code themeEc;
    if (!fs::exists(path, themeEc)) {
      config.themeDiagnostics.push_back("Theme path does not exist: " + path.string());
    } else if (fs::is_regular_file(path, themeEc) && path.extension() != ".json") {
      config.themeDiagnostics.push_back("Theme path is not a JSON file: " + path.string());
    }
    const std::string resolved = path.string();
    if (std::find(config.themes.begin(), config.themes.end(), resolved) == config.themes.end()) {
      config.themes.push_back(resolved);
    }
  }
  if (options.noThemes && !options.themePaths.empty()) {
    config.themeDiagnostics.push_back(
        "--no-themes disables configured themes; explicit --theme paths are still recorded");
  }
  if (options.noThemes && !options.useTheme.empty()) {
    config.themeDiagnostics.push_back(
        "--no-themes disables configured themes; --use-theme \"" + options.useTheme +
        "\" is still recorded as the requested theme");
  }
  if (!options.useTheme.empty()) config.theme = options.useTheme;
  if (!options.themePaths.empty()) {
    config.themeDiagnostics.push_back(
        "theme runtime is not implemented in pi-cpp; --theme paths are recorded but not rendered");
  }
  if (!options.useTheme.empty()) {
    config.themeDiagnostics.push_back(
        "theme runtime is not implemented in pi-cpp; --use-theme \"" + options.useTheme +
        "\" is recorded but not applied");
  }
  if (options.noThemes) {
    config.themeDiagnostics.push_back(
        "theme runtime is not implemented in pi-cpp; --no-themes disables configured themes (no visual change)");
  }
  if (!options.tuiMode.empty()) config.tuiMode = options.tuiMode;
  config.tuiModeEffective = "regular";
  if (config.tuiMode == "fullscreen") {
    config.tuiDiagnostics.push_back(
        !options.tuiMode.empty()
            ? "--tui-mode fullscreen is not supported by pi-cpp's line-based TUI; using regular mode"
            : "tuiMode \"fullscreen\" from settings is not supported by pi-cpp's line-based TUI; using regular mode");
  }
  {
    const fs::path keybindingsPath = fs::path(config.agentDir) / "keybindings.json";
    if (fs::exists(keybindingsPath)) {
      std::ifstream input(keybindingsPath, std::ios::binary);
      if (!input) {
        config.keybindingDiagnostics.push_back("Unable to read keybindings file: " +
                                               keybindingsPath.string());
      } else {
        std::stringstream buffer;
        buffer << input.rdbuf();
        std::string parseError;
        auto parsed = Json::parse(buffer.str(), &parseError);
        if (!parseError.empty() || !parsed.isObject()) {
          config.keybindingDiagnostics.push_back(
              "Invalid keybindings file " + keybindingsPath.string() + ": expected a JSON object");
        } else {
          config.keybindings = detail::normalizeKeybindingsConfig(parsed);
        }
      }
    }
  }
  {
    auto normalizeRuntime = [](std::string value) -> std::string {
      for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (value == "quickjs" || value == "node" || value == "auto") return value;
      return "";
    };
    std::string chosen = normalizeRuntime(config.extensionRuntime);
    if (chosen.empty()) chosen = "auto";
    const std::string envValue = getenvString("PI_EXTENSION_RUNTIME");
    if (!trimValue(envValue).empty()) {
      const std::string parsed = normalizeRuntime(trimValue(envValue));
      if (!parsed.empty()) chosen = parsed;
      else {
        std::cerr << "pi-cpp: Ignoring PI_EXTENSION_RUNTIME=\"" << envValue
                  << "\". Valid values: quickjs, node, auto\n";
      }
    }
    if (!options.extensionRuntime.empty()) {
      const std::string parsed = normalizeRuntime(options.extensionRuntime);
      if (parsed.empty()) {
        if (error) {
          *error = "Invalid extension runtime \"" + options.extensionRuntime +
                   "\". Valid values: quickjs, node, auto";
        }
        return config;
      }
      chosen = parsed;
    }
    config.extensionRuntime = chosen;
  }

  // Native pi-cpp packages contribute resource paths after settings resources.
  {
    const fs::path userScopeDir =
        fs::path(config.sessionConfigDir.empty() ? config.piCppDir : config.sessionConfigDir);
    PackageResolution packageResolution =
        resolvePackages(userScopeDir, fs::path(config.cwd), config.projectTrusted);
    config.packageDiagnostics = packageResolution.diagnostics;
    if (!config.noExtensions) {
      for (const auto& path : packageResolution.extensionPaths) config.extensionPaths.push_back(path);
    }
    if (!config.noSkills) {
      for (const auto& path : packageResolution.skillPaths) config.skillPaths.push_back(path);
    }
    if (!config.noPromptTemplates) {
      for (const auto& path : packageResolution.promptPaths)
        config.promptTemplatePaths.push_back(path);
    }
  }

  // pi-agent compatible package sources from settings["packages"].
  if (!config.packages.empty()) {
    PackageManagerOptions packageOptions;
    packageOptions.userDir = fs::path(config.sessionConfigDir.empty() ? config.piCppDir
                                                                     : config.sessionConfigDir);
    packageOptions.cwd = fs::path(config.cwd);
    packageOptions.projectTrusted = config.projectTrusted;
    packageOptions.offline = isOfflineModeEnabled();
    packageOptions.autoInstall = true;
    PackageManagerResolution resolution =
        resolveConfiguredPackages(config.packages, packageOptions);
    for (const auto& diagnostic : resolution.diagnostics) {
      config.packageDiagnostics.push_back(diagnostic);
    }
    config.extensionChangelogs = resolution.changelogs;
    if (!config.noExtensions) {
      for (const auto& path : resolution.extensionPaths) config.extensionPaths.push_back(path);
    }
    if (!config.noSkills) {
      for (const auto& path : resolution.skillPaths) config.skillPaths.push_back(path);
    }
    if (!config.noPromptTemplates) {
      for (const auto& path : resolution.promptPaths)
        config.promptTemplatePaths.push_back(path);
    }
  }

  // Models: shipped built-in catalog, cached remote catalogs, then models.json.
  for (const auto& provider : builtinCatalogSharedProviders()) {
    config.registry.addSharedProvider(provider);
  }
  if (fs::path storePath = findFile("models-store.json"); !storePath.empty()) {
    loadModelsStore(storePath, config.registry);
  }
  if (fs::path modelsPath = findFile("models.json"); !modelsPath.empty()) {
    std::string loadError;
    if (!config.registry.loadFromFile(modelsPath.string(), &loadError)) {
      if (error) *error = "Failed to load models.json: " + loadError;
      return config;
    }
  }
  // Preserve legacy model entries that are no longer in the generated catalog.
  auto mergeLegacyModels = [&](const std::vector<Model>& legacyModels) {
    if (legacyModels.empty()) return;
    const ProviderConfig* current = config.registry.findProvider(legacyModels.front().provider);
    if (!current) return;
    ProviderConfig merged = *current;
    for (const auto& legacy : legacyModels) {
      bool exists = false;
      for (const auto& model : merged.models) {
        if (model.id == legacy.id && model.type == legacy.type) {
          exists = true;
          break;
        }
      }
      if (!exists) merged.models.push_back(legacy);
    }
    config.registry.addProvider(std::move(merged));
  };
  mergeLegacyModels(builtinAzureProvider().models);
  mergeLegacyModels(builtinCloudflareWorkersAiProvider().models);
  mergeLegacyModels(builtinCloudflareAiGatewayProvider().models);

  const fs::path authWritePath =
      fs::path(config.sessionConfigDir.empty() ? config.piCppDir : config.sessionConfigDir) /
      "auth.json";
  fs::path authFallbackPath;
  if (options.agentDir.empty() && !config.agentDir.empty() &&
      fs::path(config.agentDir) != fs::path(config.sessionConfigDir)) {
    authFallbackPath = fs::path(config.agentDir) / "auth.json";
  }
  config.authWritePath = authWritePath.string();
  config.authFallbackPath = authFallbackPath.string();
  pi::runtime::AuthStore authStore(authWritePath, authFallbackPath);

  auto hasStoredCredential = [&](const std::string& providerId) {
    std::optional<pi::ai::Json> entry;
    std::string readError;
    return authStore.readCredential(providerId, &entry, &readError) && entry.has_value() &&
           entry->isObject();
  };
  for (const std::string cloudflareId :
       {"cloudflare-workers-ai", "cloudflare-ai-gateway"}) {
    if (!config.registry.hasProvider(cloudflareId) &&
        (hasStoredCredential(cloudflareId) || cloudflareEnvConfigured(cloudflareId))) {
      if (cloudflareId == "cloudflare-workers-ai") {
        config.registry.addProvider(builtinCloudflareWorkersAiProvider());
      } else {
        config.registry.addProvider(builtinCloudflareAiGatewayProvider());
      }
    }
  }

  if (!config.registry.hasProvider("llama.cpp")) {
    std::optional<pi::ai::Json> llamaCredential;
    std::string llamaCredError;
    authStore.readCredential("llama.cpp", &llamaCredential, &llamaCredError);
    std::string serverUrl;
    if (llamaCredential && llamaCredential->isObject()) {
      if (const pi::ai::Json* env = llamaCredential->find("env"); env && env->isObject()) {
        serverUrl = env->stringOr("LLAMA_BASE_URL");
      }
    }
    if (serverUrl.empty()) {
      const char* envUrl = std::getenv("LLAMA_BASE_URL");
      if (envUrl) serverUrl = envUrl;
    }
    size_t begin = 0;
    while (begin < serverUrl.size() &&
           std::isspace(static_cast<unsigned char>(serverUrl[begin]))) {
      ++begin;
    }
    size_t end = serverUrl.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(serverUrl[end - 1]))) --end;
    serverUrl = serverUrl.substr(begin, end - begin);
    if (!serverUrl.empty()) {
      std::string apiKey;
      if (llamaCredential && llamaCredential->isObject()) {
        apiKey = llamaCredential->stringOr("key");
      }
      if (apiKey.empty()) {
        const char* envKey = std::getenv("LLAMA_API_KEY");
        apiKey = envKey ? envKey : "";
      }
      if (apiKey.empty()) apiKey = "local";
      pi::ai::LlamaCatalog catalog;
      std::string llamaError;
      if (pi::ai::fetchLlamaCatalog(serverUrl, apiKey, &catalog, &llamaError, 3000)) {
        pi::ai::ProviderConfig llama = pi::ai::buildLlamaProvider(serverUrl, apiKey, catalog,
                                                                   &llamaError, 3000);
        if (llamaError.empty() && !llama.models.empty()) {
          config.registry.addProvider(std::move(llama));
        }
      } else {
        std::cerr << "pi-cpp: llama.cpp: " << llamaError << "\n";
      }
    }
  }

  if (!config.registry.hasProvider("azure")) {
    std::optional<pi::ai::Json> azureCredential;
    std::string azureCredError;
    const bool hasAzureEntraEnvironment =
        !getenvString("AZURE_OPENAI_AD_TOKEN").empty() ||
        !getenvString("AZURE_ACCESS_TOKEN").empty() ||
        (!getenvString("AZURE_TENANT_ID").empty() &&
         !getenvString("AZURE_CLIENT_ID").empty() &&
         !getenvString("AZURE_CLIENT_SECRET").empty()) ||
        !getenvString("IDENTITY_ENDPOINT").empty() ||
        !getenvString("MSI_ENDPOINT").empty() ||
        !getenvString("AZURE_OPENAI_IMDS_ENDPOINT").empty();
    const bool hasAzureCredential =
        (authStore.readCredential("azure", &azureCredential, &azureCredError) &&
         azureCredential && azureCredential->isObject()) ||
        !getenvString("AZURE_OPENAI_API_KEY").empty() || hasAzureEntraEnvironment;
    if (hasAzureCredential) config.registry.addProvider(builtinAzureProvider());
  }

  if (!config.registry.hasProvider("openai-codex")) {
    std::optional<pi::ai::Json> codexCredential;
    std::string credError;
    if (authStore.readCredential("openai-codex", &codexCredential, &credError) &&
        codexCredential && codexCredential->isObject()) {
      config.registry.addProvider(builtinOpenAiCodexProvider());
    }
  }

  if (!config.registry.hasProvider("google-ai-ultra")) {
    std::optional<pi::ai::Json> googleCredential;
    std::string credError;
    if (authStore.readCredential("google-ai-ultra", &googleCredential, &credError) &&
        googleCredential && googleCredential->isObject()) {
      config.registry.addProvider(builtinGoogleAiUltraProvider());
    }
  }

  if (const ProviderConfig* existingCopilot = config.registry.findProvider("github-copilot")) {
    std::optional<pi::ai::Json> copilotCredential;
    std::string credError;
    if (authStore.readCredential("github-copilot", &copilotCredential, &credError) &&
        copilotCredential && copilotCredential->isObject()) {
      const Json* available = copilotCredential->find("availableModelIds");
      if (available && available->isArray()) {
        std::set<std::string> chatIds;
        for (const auto& item : available->asArray()) {
          if (item.isString()) chatIds.insert(item.asString());
        }
        std::set<std::string> classifierIds;
        if (const Json* classifiers = copilotCredential->find("availableClassifierModelIds");
            classifiers && classifiers->isArray()) {
          for (const auto& item : classifiers->asArray()) {
            if (item.isString()) classifierIds.insert(item.asString());
          }
        }
        ProviderConfig filtered = *existingCopilot;
        filtered.models.clear();
        for (const auto& model : existingCopilot->models) {
          if (model.type == "classifier") {
            if (classifierIds.empty() || classifierIds.count(model.id)) {
              filtered.models.push_back(model);
            }
          } else if (chatIds.count(model.id)) {
            filtered.models.push_back(model);
          }
        }
        // Older/synthetic account IDs that are not in the generated catalog keep
        // the legacy synthesized definition (e.g. gpt-4.1 from mock accounts).
        ProviderConfig legacy = builtinGitHubCopilotProvider(*copilotCredential);
        for (const auto& legacyModel : legacy.models) {
          bool exists = false;
          for (const auto& model : filtered.models) {
            if (model.id == legacyModel.id && model.type == legacyModel.type) {
              exists = true;
              break;
            }
          }
          if (!exists && chatIds.count(legacyModel.id)) {
            filtered.models.push_back(legacyModel);
          }
        }
        config.registry.addProvider(std::move(filtered));
      }
    }
  }

  for (const auto& id : config.registry.providerIds()) {
    if (const ProviderConfig* provider = config.registry.findProvider(id)) {
      pi::runtime::ResolveOptions resolveOptions;
      resolveOptions.providerKnown = true;
      resolveOptions.configuredApiKey = provider->apiKey;
      resolveOptions.configuredBaseUrl = provider->baseUrl;
      resolveOptions.configuredApiKeySource = "models.json";
      const pi::runtime::ResolvedCredential credential = pi::runtime::resolveProviderCredential(
          id, authStore, pi::runtime::builtinOAuthFlows(), resolveOptions);
      if (credential.status == pi::runtime::CredentialStatus::Ready) {
        const std::string nextApiKey =
            credential.isCommand ? provider->apiKey : credential.value;
        bool changed = !provider->available || provider->apiKey != nextApiKey ||
                       provider->apiKeyUncached != credential.isCommand;
        if (!changed && !credential.baseUrl.empty() &&
            provider->baseUrl != credential.baseUrl) {
          changed = true;
        }
        if (!changed && !credential.authScheme.empty() &&
            provider->authScheme != credential.authScheme) {
          changed = true;
        }
        if (!changed) {
          for (const auto& entry : credential.env) {
            if (entry.second.empty()) continue;
            const auto existing = provider->env.find(entry.first);
            if (existing == provider->env.end() || existing->second != entry.second) {
              changed = true;
              break;
            }
          }
        }
        if (!changed && provider->suppressedHeaders != credential.suppressedHeaders) {
          changed = true;
        }
        if (!changed) {
          for (const auto& header : credential.headers) {
            const auto existing = std::find_if(
                provider->headers.begin(), provider->headers.end(),
                [&](const auto& item) { return item.first == header.first; });
            if (existing == provider->headers.end() || existing->second != header.second) {
              changed = true;
              break;
            }
          }
        }
        if (changed) {
          ProviderConfig resolved = *provider;
          resolved.available = true;
          resolved.apiKey = nextApiKey;
          resolved.apiKeyUncached = credential.isCommand;
          if (!credential.baseUrl.empty()) resolved.baseUrl = credential.baseUrl;
          if (!credential.authScheme.empty()) resolved.authScheme = credential.authScheme;
          for (const auto& entry : credential.env) {
            if (!entry.second.empty()) resolved.env[entry.first] = entry.second;
          }
          resolved.suppressedHeaders = credential.suppressedHeaders;
          for (const auto& header : credential.headers) {
            bool replaced = false;
            for (auto& existing : resolved.headers) {
              if (existing.first == header.first) {
                existing.second = header.second;
                replaced = true;
                break;
              }
            }
            if (!replaced) resolved.headers.push_back(header);
          }
          config.registry.addProvider(std::move(resolved));
        }
      } else if (credential.status == pi::runtime::CredentialStatus::Invalid) {
        config.authErrors[id] = credential.error.empty()
                                    ? "Authentication credentials for provider \"" + id +
                                          "\" are invalid"
                                    : credential.error;
        if (!provider->apiKey.empty()) {
          ProviderConfig resolved = *provider;
          resolved.apiKey.clear();
          config.registry.addProvider(std::move(resolved));
        }
      } else if (!provider->apiKey.empty()) {
        ProviderConfig resolved = *provider;
        resolved.apiKey.clear();
        config.registry.addProvider(std::move(resolved));
      }
    }
  }

  // Resolve model scope (CLI --models overrides settings.enabledModels).
  config.enabledModels = !options.modelPatterns.empty() ? options.modelPatterns : settingsEnabledModels;
  {
    std::vector<const Model*> all;
    for (const Model* model : config.registry.chatModels()) {
      if (isProviderDisabled(config, model->provider)) continue;
      all.push_back(model);
    }
    for (const auto& match : matchModelScope(all, config.enabledModels)) {
      if (!match.thinking.has_value() || !match.model) continue;
      const std::string key = match.model->provider + "/" + match.model->id;
      if (!config.patternThinking.count(key)) config.patternThinking[key] = *match.thinking;
    }
  }

  // Select model.
  const Model* selected = nullptr;
  std::optional<pi::agent::ThinkingLevel> suffixThinking;
  bool explicitCliModel = !options.provider.empty() || !options.model.empty();
  if (explicitCliModel) {
    std::string providerId = options.provider.empty() ? defaultProvider : options.provider;
    std::string modelId = options.model.empty() ? defaultModel : options.model;
    if (!modelId.empty()) {
      // Support optional ":thinking" suffix on CLI model patterns.
      ParsedModelPattern parsedPattern = parseModelPattern(modelId);
      if (parsedPattern.thinking.has_value() && !options.model.empty()) {
        suffixThinking = parsedPattern.thinking;
        modelId = parsedPattern.base;
      }
      size_t slash = modelId.find('/');
      if (slash != std::string::npos && providerId.empty()) {
        providerId = modelId.substr(0, slash);
        modelId = modelId.substr(slash + 1);
      }
      if (!providerId.empty()) {
        selected = config.registry.findModel(providerId, modelId);
      }
      if (!selected) {
        for (const Model* candidate : availableModels(config)) {
          if (candidate->id == modelId &&
              (providerId.empty() || candidate->provider == providerId)) {
            selected = candidate;
            break;
          }
        }
      }
      if (!selected && (!options.model.empty() || !options.provider.empty())) {
        if (error) {
          *error = "Model not found: " +
                   (providerId.empty() ? modelId : (providerId + "/" + modelId));
        }
        return config;
      }
    }
  } else if (!config.enabledModels.empty()) {
    // enabledModels controls startup selection: first matching model wins.
    std::vector<const Model*> all;
    for (const Model* model : config.registry.chatModels()) {
      if (isProviderDisabled(config, model->provider)) continue;
      all.push_back(model);
    }
    auto scoped = matchModelScope(all, config.enabledModels);
    if (!scoped.empty() && scoped.front().model) {
      selected = scoped.front().model;
      if (scoped.front().thinking.has_value()) suffixThinking = scoped.front().thinking;
    }
  }
  if (!selected && !explicitCliModel && !defaultModel.empty()) {
    std::string providerId = defaultProvider;
    std::string modelId = defaultModel;
    if (!modelId.empty()) {
      size_t slash = modelId.find('/');
      if (slash != std::string::npos && providerId.empty()) {
        providerId = modelId.substr(0, slash);
        modelId = modelId.substr(slash + 1);
      }
      if (!providerId.empty()) selected = config.registry.findModel(providerId, modelId);
      if (!selected) {
        for (const Model* candidate : availableModels(config)) {
          if (candidate->id == modelId &&
              (providerId.empty() || candidate->provider == providerId)) {
            selected = candidate;
            break;
          }
        }
      }
    }
  }
  if (!selected) {
    auto all = availableModels(config);
    const auto& defaults = defaultModelPerProvider();
    for (const auto* candidate : all) {
      auto it = defaults.find(candidate->provider);
      if (it != defaults.end() && it->second == candidate->id) {
        selected = candidate;
        break;
      }
    }
    if (!selected && !all.empty()) selected = all.front();
  }
  if (selected) {
    config.model = *selected;
    config.hasModel = true;
    if (const ProviderConfig* provider = config.registry.findProvider(config.model.provider)) {
      config.provider = pi::ai::copyProviderMetadata(*provider);
    } else {
      config.provider.id = config.model.provider;
      config.provider.api = config.model.api;
      config.provider.baseUrl = config.model.baseUrl;
    }
    std::optional<pi::agent::ThinkingLevel> chosen;
    if (!options.thinking.empty()) {
      pi::agent::ThinkingLevel parsed = pi::agent::ThinkingLevel::Off;
      if (!pi::agent::parseThinkingLevel(options.thinking, parsed)) {
        if (error) *error = "Invalid thinking level: " + options.thinking;
        return config;
      }
      chosen = parsed;
    } else if (suffixThinking.has_value()) {
      chosen = suffixThinking;
    } else {
      const std::string key = config.model.provider + "/" + config.model.id;
      auto patternIt = config.patternThinking.find(key);
      auto modelIt = config.modelThinkingLevels.find(key);
      if (patternIt != config.patternThinking.end()) chosen = patternIt->second;
      else if (modelIt != config.modelThinkingLevels.end()) chosen = modelIt->second;
      else chosen = config.defaultThinkingLevel;
    }
    config.thinkingLevel = clampThinkingLevel(config.model, *chosen);
    if (!options.apiKey.empty()) {
      ProviderConfig updated = config.provider;
      updated.apiKey = options.apiKey;
      config.registry.addProvider(updated);
      config.provider = updated;
    }
  }

  if (!options.sessionId.empty()) config.sessionId = options.sessionId;
  else config.sessionId = randomSessionId();
  return config;
}

Json modelToJson(const Model& model) {
  Json out = model.rawCompact
                ? pi::ai::modelToFullJson(model)
                : (model.raw.isObject() ? model.raw : defaultModelJson(model));
  auto ensure = [&](const char* key, Json value) {
    if (!out.has(key)) out.set(key, std::move(value));
  };
  ensure("id", Json(model.id));
  ensure("name", Json(model.name.empty() ? model.id : model.name));
  ensure("api", Json(model.api));
  ensure("baseUrl", Json(model.baseUrl));
  ensure("provider", Json(model.provider));
  ensure("reasoning", Json(model.reasoning));
  ensure("input", Json::array({Json("text")}));
  if (!out.has("cost")) {
    Json cost = Json::object();
    cost.set("input", model.cost.input);
    cost.set("output", model.cost.output);
    cost.set("cacheRead", model.cost.cacheRead);
    cost.set("cacheWrite", model.cost.cacheWrite);
    out.set("cost", std::move(cost));
  }
  ensure("contextWindow", Json(model.contextWindow));
  ensure("maxTokens", Json(model.maxTokens));
  // Upstream's `Model.type` is optional and chat models do not carry one, so
  // the RPC payloads only keep the marker for the other model kinds.
  if (out.stringOr("type", "chat") == "chat") out.erase("type");
  return out;
}

Json providerModelJson(const ProviderConfig&, const Model& model) { return modelToJson(model); }

std::vector<pi::agent::ThinkingLevel> availableThinkingLevels(const Model& model) {
  using pi::agent::ThinkingLevel;
  if (!model.reasoning) return {ThinkingLevel::Off};
  const Json* map = model.raw.find("thinkingLevelMap");
  const Json* offMapped = nullptr;
  if (map && map->isObject()) offMapped = map->find("off");
  if (offMapped && offMapped->isNull()) return {ThinkingLevel::Off};
  std::vector<ThinkingLevel> levels;
  const std::vector<std::pair<const char*, ThinkingLevel>> all = {
      {"off", ThinkingLevel::Off},       {"minimal", ThinkingLevel::Minimal},
      {"low", ThinkingLevel::Low},       {"medium", ThinkingLevel::Medium},
      {"high", ThinkingLevel::High},     {"xhigh", ThinkingLevel::Xhigh},
      {"max", ThinkingLevel::Max},
  };
  for (const auto& item : all) {
    const bool extended = item.second == ThinkingLevel::Xhigh || item.second == ThinkingLevel::Max;
    if (map && map->isObject()) {
      if (const Json* mapped = map->find(item.first)) {
        if (mapped->isNull()) continue;
        if (extended) levels.push_back(item.second);
        else levels.push_back(item.second);
      } else if (!extended) {
        levels.push_back(item.second);
      }
    } else if (!extended) {
      levels.push_back(item.second);
    }
  }
  if (levels.empty()) levels.push_back(ThinkingLevel::Off);
  return levels;
}

bool isProviderDisabled(const RuntimeConfig& config, const std::string& providerId) {
  return std::find(config.disabledProviders.begin(), config.disabledProviders.end(), providerId) !=
         config.disabledProviders.end();
}

std::vector<const pi::ai::Model*> availableModels(const RuntimeConfig& config) {
  std::vector<const pi::ai::Model*> all;
  for (const Model* model : config.registry.chatModels()) {
    if (!model) continue;
    if (isProviderDisabled(config, model->provider)) continue;
    if (const auto* provider = config.registry.findProvider(model->provider);
        provider && !provider->available) {
      continue;
    }
    all.push_back(model);
  }
  if (config.enabledModels.empty()) return all;
  std::vector<const pi::ai::Model*> result;
  for (const auto& match : matchModelScope(all, config.enabledModels)) {
    if (match.model) result.push_back(match.model);
  }
  return result;
}

std::vector<const pi::ai::Model*> availableAllModels(const RuntimeConfig& config) {
  std::vector<const pi::ai::Model*> all;
  for (const Model* model : config.registry.allModels()) {
    if (!model) continue;
    if (isProviderDisabled(config, model->provider)) continue;
    if (const auto* provider = config.registry.findProvider(model->provider);
        provider && !provider->available) {
      continue;
    }
    all.push_back(model);
  }
  if (config.enabledModels.empty()) return all;
  std::vector<const pi::ai::Model*> result;
  for (const auto& match : matchModelScope(all, config.enabledModels)) {
    if (match.model) result.push_back(match.model);
  }
  return result;
}

pi::agent::ThinkingLevel clampThinkingLevel(const Model& model, pi::agent::ThinkingLevel level) {
  using pi::agent::ThinkingLevel;
  const auto available = availableThinkingLevels(model);
  if (std::find(available.begin(), available.end(), level) != available.end()) return level;
  const std::vector<ThinkingLevel> all = {ThinkingLevel::Off, ThinkingLevel::Minimal,
                                          ThinkingLevel::Low, ThinkingLevel::Medium,
                                          ThinkingLevel::High, ThinkingLevel::Xhigh,
                                          ThinkingLevel::Max};
  auto found = std::find(all.begin(), all.end(), level);
  if (found == all.end()) return available.empty() ? ThinkingLevel::Off : available.front();
  size_t index = static_cast<size_t>(found - all.begin());
  for (size_t i = index; i < all.size(); ++i) {
    if (std::find(available.begin(), available.end(), all[i]) != available.end()) return all[i];
  }
  for (size_t i = index; i > 0; --i) {
    if (std::find(available.begin(), available.end(), all[i - 1]) != available.end()) {
      return all[i - 1];
    }
  }
  return available.empty() ? ThinkingLevel::Off : available.front();
}

bool builtinExtensionEnabled(const RuntimeConfig& config, const std::string& name) {
  const auto it = config.builtinExtensionToggles.find(name);
  if (it != config.builtinExtensionToggles.end()) return it->second;
  return true;
}

bool builtinExtensionActive(const RuntimeConfig& config, const std::string& name) {
  // --no-mcp disables the mcp built-in even when it is named explicitly, matching
  // pi's disabledBuiltinExtensions filter.
  if (name == "mcp" && config.noMcp) return false;
  if (config.explicitBuiltinExtensions.count(name)) return true;
  if (config.noExtensions) return false;
  return builtinExtensionEnabled(config, name);
}

bool isBuiltinToolName(const std::string& name) {
  return name == "read" || name == "bash" || name == "powershell" || name == "edit" ||
         name == "write" || name == "grep" || name == "find" || name == "ls" ||
         name == "codemode";
}

bool toolPatternMatches(const std::string& pattern, const std::string& name) {
  if (pattern == "*") return true;
  // Simple glob where '*' matches any sequence of characters.
  size_t pi = 0;
  size_t ni = 0;
  size_t star = std::string::npos;
  size_t match = 0;
  while (ni < name.size()) {
    if (pi < pattern.size() &&
        (pattern[pi] == '?' || pattern[pi] == name[ni])) {
      ++pi;
      ++ni;
    } else if (pi < pattern.size() && pattern[pi] == '*') {
      star = pi++;
      match = ni;
    } else if (star != std::string::npos) {
      pi = star + 1;
      ni = ++match;
    } else {
      return false;
    }
  }
  while (pi < pattern.size() && pattern[pi] == '*') ++pi;
  return pi == pattern.size();
}

std::vector<std::string> filterToolNames(const RuntimeConfig& config,
                                         const std::vector<std::string>& availableNames) {
  static const std::vector<std::string> kDefaultTools = {"read", "bash", "edit", "write"};
  std::unordered_set<std::string> available(availableNames.begin(), availableNames.end());
  std::unordered_set<std::string> enabled;

  // Resolve the base selection: settings defaultTools, then --no-builtin-tools/--no-tools.
  std::vector<std::string> settingsEntries;
  if (config.defaultTools.has_value()) settingsEntries = *config.defaultTools;
  std::vector<std::string> plainDefault;
  for (const auto& entry : settingsEntries) {
    if (!isToolModifierEntry(entry)) plainDefault.push_back(entry);
  }
  std::vector<std::string> baseBuiltins;
  if (!settingsEntries.empty()) {
    if (plainDefault.empty()) {
      baseBuiltins = kDefaultTools;
    } else {
      baseBuiltins = plainDefault;
    }
  } else {
    baseBuiltins = kDefaultTools;
  }
  std::vector<std::string> baseWithModifiers = baseBuiltins;
  for (const auto& entry : settingsEntries) {
    if (!isToolModifierEntry(entry)) continue;
    const std::string name = entry.substr(1);
    auto it = std::find(baseWithModifiers.begin(), baseWithModifiers.end(), name);
    if (entry[0] == '+') {
      if (it == baseWithModifiers.end() && !name.empty()) baseWithModifiers.push_back(name);
    } else if (it != baseWithModifiers.end()) {
      baseWithModifiers.erase(it);
    }
  }

  for (const auto& name : availableNames) {
    if (name == "tool_search") {
      if (!config.noTools &&
          (std::find(baseWithModifiers.begin(), baseWithModifiers.end(), name) !=
           baseWithModifiers.end())) {
        enabled.insert(name);
      }
    } else if (isBuiltinToolName(name)) {
      if (!config.noTools && !config.noBuiltinTools &&
          std::find(baseWithModifiers.begin(), baseWithModifiers.end(), name) !=
              baseWithModifiers.end()) {
        enabled.insert(name);
      }
    } else {
      if (!config.noTools) enabled.insert(name);
    }
  }
  // Settings +name/-name modifiers may also enable/remove custom tools.
  for (const auto& entry : settingsEntries) {
    if (!isToolModifierEntry(entry)) continue;
    const std::string name = entry.substr(1);
    if (entry[0] == '+' && available.count(name)) enabled.insert(name);
    else if (entry[0] == '-' && available.count(name)) enabled.erase(name);
  }

  if (config.noTools) {
    enabled.clear();
  } else if (!config.toolPatterns.empty()) {
    bool modifiersOnly = true;
    for (const auto& entry : config.toolPatterns) {
      if (!isToolModifierEntry(entry)) {
        modifiersOnly = false;
        break;
      }
    }
    if (modifiersOnly) {
      for (const auto& entry : config.toolPatterns) {
        const std::string name = entry.substr(1);
        if (entry[0] == '+') {
          if (available.count(name)) enabled.insert(name);
        } else {
          enabled.erase(name);
        }
      }
    } else {
      std::unordered_set<std::string> selected;
      for (const auto& name : availableNames) {
        for (const auto& pattern : config.toolPatterns) {
          if (toolPatternMatches(pattern, name)) {
            selected.insert(name);
            break;
          }
        }
      }
      enabled = std::move(selected);
    }
  }

  for (const auto& pattern : config.excludeToolPatterns) {
    for (const auto& name : availableNames) {
      if (toolPatternMatches(pattern, name)) enabled.erase(name);
    }
  }

  std::vector<std::string> result;
  for (const auto& name : availableNames) {
    if (enabled.count(name)) result.push_back(name);
  }
  return result;
}

}  // namespace pi::runtime::detail
