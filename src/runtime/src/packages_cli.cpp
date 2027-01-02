#include "packages.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#else
#include <process.h>
#endif

#include "config.hpp"
#include "packages_manager.hpp"
#include "session_resolve.hpp"
#include "pi/runtime/trust.hpp"

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

std::string readText(const fs::path& path, bool* ok = nullptr) {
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

bool copyRecursive(const fs::path& source, const fs::path& target, std::string* error) {
  std::error_code ec;
  fs::create_directories(target, ec);
  if (ec) {
    if (error) *error = "cannot create directory " + target.string() + ": " + ec.message();
    return false;
  }
  for (fs::recursive_directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path relative = fs::relative(it->path(), source, ec);
    if (ec) {
      if (error) *error = "cannot resolve " + it->path().string();
      return false;
    }
    const fs::path dest = target / relative;
    if (it->is_directory(ec)) {
      fs::create_directories(dest, ec);
    } else if (it->is_regular_file(ec)) {
      if (dest.has_parent_path()) fs::create_directories(dest.parent_path(), ec);
      fs::copy_file(it->path(), dest, fs::copy_options::overwrite_existing, ec);
    } else {
      if (error) *error = "unsupported file type in package: " + it->path().string();
      return false;
    }
    if (ec) {
      if (error) *error = "failed copying package: " + ec.message();
      return false;
    }
  }
  return true;
}

struct PkgCliOptions {
  std::string agentDir;
  std::string cwd;
  std::string scope;
  bool json = false;
  bool help = false;
  bool local = false;
  std::optional<bool> approve;
  std::vector<std::string> positional;
};

bool consume(int argc, char** argv, int* index, std::string* out, std::string* error) {
  if (*index + 1 >= argc) {
    if (error) *error = std::string("Missing value for ") + argv[*index];
    return false;
  }
  *out = argv[++(*index)];
  return true;
}

bool parsePkgArgs(int argc, char** argv, PkgCliOptions* options, std::string* error) {
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") options->help = true;
    else if (arg == "--json") options->json = true;
    else if (arg == "--local" || arg == "-l") options->local = true;
    else if (arg == "--approve" || arg == "-a") options->approve = true;
    else if (arg == "--no-approve" || arg == "-na") options->approve = false;
    else if (arg == "--agent-dir") {
      if (!consume(argc, argv, &i, &options->agentDir, error)) return false;
    } else if (arg == "--cwd") {
      if (!consume(argc, argv, &i, &options->cwd, error)) return false;
    } else if (arg == "--scope") {
      if (!consume(argc, argv, &i, &options->scope, error)) return false;
      if (options->scope != "user" && options->scope != "project") {
        if (error) *error = "Invalid --scope value: " + options->scope + " (expected user or project)";
        return false;
      }
    } else if (!arg.empty() && arg[0] == '-') {
      if (error) *error = "Unknown option: " + arg;
      return false;
    } else {
      options->positional.push_back(arg);
    }
  }
  return true;
}

struct PkgContext {
  std::string cwd;
  struct ScopeDirs {
    fs::path userDir;
    fs::path projectDir;
  } dirs;
  bool projectTrusted = true;
};

bool loadPkgContext(const PkgCliOptions& options, PkgContext* context, std::string* error) {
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
  if (options.approve.has_value()) cli.projectTrustOverride = options.approve;
  RuntimeConfig config = loadConfig(cli, error);
  if (error && !error->empty()) return false;
  context->cwd = config.cwd;
  context->dirs.userDir =
      fs::path(config.sessionConfigDir.empty() ? config.piCppDir : config.sessionConfigDir);
  context->dirs.projectDir = fs::path(config.cwd) / ".pi-cpp";
  context->projectTrusted = config.projectTrusted;
  return true;
}

fs::path scopeDirFor(const PkgContext& context, const std::string& scope) {
  return scope == "project" ? context.dirs.projectDir : context.dirs.userDir;
}

Json manifestToJson(const PackageManifest& manifest) {
  Json resources = Json::object();
  auto toArray = [](const std::vector<std::string>& values) {
    Json array = Json::array();
    for (const auto& value : values) array.push(value);
    return array;
  };
  resources.set("plugins", toArray(manifest.plugins));
  resources.set("skills", toArray(manifest.skills));
  resources.set("prompts", toArray(manifest.prompts));
  Json out = Json::object();
  out.set("name", manifest.name);
  out.set("version", manifest.version);
  out.set("description", manifest.description);
  out.set("license", manifest.license);
  out.set("rootPath", manifest.rootPath.string());
  out.set("manifestPath", manifest.manifestPath.string());
  out.set("resources", std::move(resources));
  return out;
}

Json recordToJson(const PackageRecord& record, const std::string& scope, bool valid,
                  bool effective, bool shadowed, const std::vector<std::string>& diagnostics,
                  const PackageManifest* manifest) {
  Json out = Json::object();
  out.set("name", record.name);
  out.set("version", record.version);
  out.set("description", record.description);
  out.set("license", record.license);
  out.set("scope", scope);
  out.set("enabled", record.enabled);
  out.set("valid", valid);
  out.set("effective", effective);
  out.set("shadowed", shadowed);
  out.set("source", record.source);
  out.set("path", record.path);
  if (!record.archivePath.empty()) out.set("archivePath", record.archivePath);
  out.set("installedAt", record.installedAt);
  if (manifest) out.set("manifest", manifestToJson(*manifest));
  Json diags = Json::array();
  for (const auto& diagnostic : diagnostics) diags.push(diagnostic);
  out.set("diagnostics", std::move(diags));
  return out;
}

bool extractArchivePackage(const fs::path& archive, const fs::path& managedDir,
                           bool replaceExisting, PackageManifest* manifestOut,
                           fs::path* targetOut, std::vector<std::string>* diagnostics,
                           std::string* error) {
  static int counter = 0;
  const fs::path tempDir = managedDir /
                           (".tmp-" + std::to_string(static_cast<long long>(
                                          std::chrono::system_clock::now()
                                              .time_since_epoch()
                                              .count())) +
                            "-" + std::to_string(++counter));
  std::error_code ec;
  fs::create_directories(tempDir, ec);
  if (ec) {
    if (error) *error = "cannot create temporary directory: " + ec.message();
    return false;
  }
  fs::path packageRoot;
  if (!extractPackageArchive(archive, tempDir, &packageRoot, error)) {
    fs::remove_all(tempDir, ec);
    return false;
  }
  std::vector<std::string> localDiagnostics;
  PackageManifest manifest;
  if (!parsePackageManifest(packageRoot, &manifest, &localDiagnostics, true)) {
    if (diagnostics) diagnostics->insert(diagnostics->end(), localDiagnostics.begin(),
                                          localDiagnostics.end());
    if (error) *error = "package validation failed";
    fs::remove_all(tempDir, ec);
    return false;
  }
  const fs::path target = managedDir / manifest.name;
  if (fs::exists(target, ec) && target != packageRoot) {
    if (!replaceExisting) {
      if (error) *error = "managed package directory already exists: " + target.string();
      fs::remove_all(tempDir, ec);
      return false;
    }
    fs::remove_all(target, ec);
    if (ec) {
      if (error) *error = "cannot replace package directory: " + ec.message();
      fs::remove_all(tempDir, ec);
      return false;
    }
  }
  fs::rename(packageRoot, target, ec);
  if (ec) {
    ec.clear();
    // Cross-device or Windows fallback: copy then remove.
    if (!copyRecursive(packageRoot, target, error)) {
      fs::remove_all(tempDir, ec);
      return false;
    }
    fs::remove_all(packageRoot, ec);
  }
  if (tempDir != packageRoot) fs::remove_all(tempDir, ec);
  if (manifestOut) *manifestOut = manifest;
  if (targetOut) *targetOut = target;
  return true;
}

int packagesAdd(const PkgCliOptions& options, const PkgContext& context, const std::string& scope) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages add requires a path or archive\n";
    return 2;
  }
  const fs::path cwd(context.cwd);
  fs::path source = options.positional[0];
  if (source.is_relative()) source = cwd / source;
  std::error_code ec;
  if (!fs::exists(source, ec)) {
    std::cerr << "pi-cpp: packages: source not found: " << source.string() << "\n";
    return 1;
  }
  source = fs::absolute(source, ec).lexically_normal();
  fs::path scopeDir = scopeDirFor(context, scope);
  PackageState state;
  std::string error;
  std::vector<std::string> stateDiags;
  if (!loadPackageState(scopeDir, &state, &error, &stateDiags)) {
    std::cerr << "pi-cpp: packages: " << error << "\n";
    return 1;
  }
  PackageRecord record;
  record.enabled = true;
  record.installedAt = packageTimestampUtc();
  if (fs::is_directory(source, ec)) {
    std::vector<std::string> diagnostics;
    PackageManifest manifest;
    if (!parsePackageManifest(source, &manifest, &diagnostics, true)) {
      for (const auto& diagnostic : diagnostics)
        std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
      return 1;
    }
    if (state.records.count(manifest.name)) {
      std::cerr << "pi-cpp: packages: package '" << manifest.name
                << "' is already installed in " << scope << " scope\n";
      return 1;
    }
    record.name = manifest.name;
    record.version = manifest.version;
    record.description = manifest.description;
    record.license = manifest.license;
    record.source = "directory";
    record.path = canonicalPackagePath(source);
  } else if (isSupportedArchivePath(source)) {
    std::vector<std::string> diagnostics;
    PackageManifest manifest;
    fs::path target;
    if (!extractArchivePackage(source, state.managedDir, false, &manifest, &target,
                               &diagnostics, &error)) {
      for (const auto& diagnostic : diagnostics)
        std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
      std::cerr << "pi-cpp: packages: " << error << "\n";
      return 1;
    }
    if (state.records.count(manifest.name)) {
      fs::remove_all(target, ec);
      std::cerr << "pi-cpp: packages: package '" << manifest.name
                << "' is already installed in " << scope << " scope\n";
      return 1;
    }
    record.name = manifest.name;
    record.version = manifest.version;
    record.description = manifest.description;
    record.license = manifest.license;
    record.source = "archive";
    record.path = canonicalPackagePath(target);
    record.archivePath = canonicalPackagePath(source);
  } else {
    std::cerr << "pi-cpp: packages: source is not a directory or supported archive (.zip, .tar, .tar.gz, .tgz)\n";
    return 1;
  }
  state.records[record.name] = record;
  if (!savePackageState(state, &error)) {
    std::cerr << "pi-cpp: packages: " << error << "\n";
    return 1;
  }
  if (options.json) {
    std::cout << recordToJson(record, scope, true, true, false, {}, nullptr).dump() << "\n";
  } else {
    std::cout << "Added package " << record.name << "@" << record.version << " (" << scope
              << ")\n";
  }
  return 0;
}

int packagesRemove(const PkgCliOptions& options, const PkgContext& context, const std::string& scope) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages remove requires a package name\n";
    return 2;
  }
  const std::string name = options.positional[0];
  const fs::path scopeDir = scopeDirFor(context, scope);
  PackageState state;
  std::string error;
  if (!loadPackageState(scopeDir, &state, &error)) {
    std::cerr << "pi-cpp: packages: " << error << "\n";
    return 1;
  }
  auto it = state.records.find(name);
  if (it == state.records.end()) {
    std::cerr << "pi-cpp: packages: package '" << name << "' is not installed in " << scope
              << " scope\n";
    return 1;
  }
  const PackageRecord record = it->second;
  if (record.source == "archive") {
    const fs::path target = fs::path(record.path);
    const fs::path managed = fs::path(canonicalPackagePath(state.managedDir));
    const fs::path canonicalTarget = fs::path(canonicalPackagePath(target));
    const std::string managedText = managed.string();
    const std::string targetText = canonicalTarget.string();
    bool inside = targetText == managedText ||
                  (targetText.size() > managedText.size() &&
                   targetText.compare(0, managedText.size(), managedText) == 0 &&
                   (targetText[managedText.size()] == '/' ||
                    targetText[managedText.size()] == '\\'));
    if (!inside) {
      std::cerr << "pi-cpp: packages: refusing to delete managed path outside package directory: "
                << record.path << "\n";
      return 1;
    }
    std::error_code ec;
    fs::remove_all(canonicalTarget, ec);
    if (ec) {
      std::cerr << "pi-cpp: packages: failed to remove " << record.path << ": " << ec.message()
                << "\n";
      return 1;
    }
  }
  state.records.erase(it);
  state.rawEntries.erase(name);
  if (!savePackageState(state, &error)) {
    std::cerr << "pi-cpp: packages: " << error << "\n";
    return 1;
  }
  if (options.json) {
    Json out = Json::object();
    out.set("removed", name);
    out.set("scope", scope);
    out.set("keptSourceDirectory", record.source == "directory");
    std::cout << out.dump() << "\n";
  } else {
    std::cout << "Removed package " << name << " (" << scope << ")"
              << (record.source == "directory" ? "; source directory kept" : "") << "\n";
  }
  return 0;
}

int packagesSetEnabled(const PkgCliOptions& options, const PkgContext& context,
                       const std::string& scope, bool enabled) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages " << (enabled ? "enable" : "disable")
              << " requires a package name\n";
    return 2;
  }
  const std::string name = options.positional[0];
  const fs::path scopeDir = scopeDirFor(context, scope);
  PackageState state;
  std::string error;
  if (!loadPackageState(scopeDir, &state, &error)) {
    std::cerr << "pi-cpp: packages: " << error << "\n";
    return 1;
  }
  auto it = state.records.find(name);
  if (it == state.records.end()) {
    std::cerr << "pi-cpp: packages: package '" << name << "' is not installed in " << scope
              << " scope\n";
    return 1;
  }
  it->second.enabled = enabled;
  if (!savePackageState(state, &error)) {
    std::cerr << "pi-cpp: packages: " << error << "\n";
    return 1;
  }
  if (options.json) {
    std::cout << recordToJson(it->second, scope, true, enabled, false, {}, nullptr).dump()
              << "\n";
  } else {
    std::cout << (enabled ? "Enabled" : "Disabled") << " package " << name << " (" << scope
              << ")\n";
  }
  return 0;
}

struct ListedPackage {
  PackageRecord record;
  std::string scope;
  bool valid = false;
  bool shadowed = false;
  bool effective = false;
  bool projectIgnored = false;
  PackageManifest manifest;
  std::vector<std::string> diagnostics;
};

std::vector<ListedPackage> listPackages(const PkgContext& context, const std::string& scopeFilter,
                                         std::vector<std::string>* globalDiagnostics) {
  std::vector<ListedPackage> results;
  std::set<std::string> userNames;
  std::map<std::string, PackageState> states;
  std::vector<std::string> scopes;
  if (scopeFilter.empty() || scopeFilter == "user") scopes.push_back("user");
  if (scopeFilter.empty() || scopeFilter == "project") scopes.push_back("project");
  for (const auto& scope : scopes) {
    PackageState state;
    std::string error;
    std::vector<std::string> diags;
    if (!loadPackageState(scopeDirFor(context, scope), &state, &error, &diags)) {
      if (globalDiagnostics) globalDiagnostics->push_back(error);
    } else {
      for (const auto& diagnostic : diags) {
        if (globalDiagnostics) globalDiagnostics->push_back(scope + ": " + diagnostic);
      }
      if (scope == "user") {
        for (const auto& kv : state.records) userNames.insert(kv.first);
      }
      states[scope] = std::move(state);
    }
  }
  // If --scope project only, still need user names to detect conflicts.
  if (scopeFilter == "project") {
    PackageState userState;
    std::string error;
    if (loadPackageState(context.dirs.userDir, &userState, &error)) {
      for (const auto& kv : userState.records) userNames.insert(kv.first);
    }
  }
  for (const auto& scope : scopes) {
    auto stateIt = states.find(scope);
    if (stateIt == states.end()) continue;
    const PackageState& state = stateIt->second;
    for (const auto& kv : state.records) {
      ListedPackage item;
      item.record = kv.second;
      item.scope = scope;
      std::vector<std::string> manifestDiagnostics;
      item.valid = parsePackageManifest(fs::path(item.record.path), &item.manifest,
                                        &manifestDiagnostics, false) &&
                   manifestDiagnostics.empty();
      item.diagnostics.insert(item.diagnostics.end(), manifestDiagnostics.begin(),
                              manifestDiagnostics.end());
      if (scope == "project" && !context.projectTrusted) {
        item.projectIgnored = true;
        item.diagnostics.push_back("project packages are ignored because this project is not trusted");
      }
      if (scope == "project" && userNames.count(item.record.name)) {
        item.shadowed = true;
        item.diagnostics.push_back(
            "conflicting package name with user scope; project package is skipped");
      }
      item.effective = item.valid && item.record.enabled && !item.shadowed && !item.projectIgnored;
      results.push_back(std::move(item));
    }
  }
  return results;
}

int packagesList(const PkgCliOptions& options, const PkgContext& context) {
  std::vector<std::string> diagnostics;
  const auto packages = listPackages(context, options.scope, &diagnostics);
  for (const auto& diagnostic : diagnostics) std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
  if (options.json) {
    Json array = Json::array();
    for (const auto& item : packages) {
      array.push(recordToJson(item.record, item.scope, item.valid, item.effective,
                              item.shadowed, item.diagnostics,
                              item.valid ? &item.manifest : nullptr));
    }
    std::cout << array.dump() << "\n";
    return 0;
  }
  if (packages.empty()) {
    std::cout << "No packages installed.\n";
    return 0;
  }
  for (const auto& item : packages) {
    std::cout << item.record.name << "@" << item.record.version << "  [" << item.scope
              << (item.record.enabled ? ", enabled" : ", disabled")
              << (item.effective ? "" : (item.projectIgnored ? ", untrusted-package-ignored" : ", ineffective"))
              << "]  " << item.record.source << "  " << item.record.path << "\n";
    for (const auto& diagnostic : item.diagnostics) {
      std::cout << "  ! " << diagnostic << "\n";
    }
  }
  return 0;
}

int packagesInfo(const PkgCliOptions& options, const PkgContext& context) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages info requires a package name\n";
    return 2;
  }
  const std::string name = options.positional[0];
  std::string scopeFilter = options.scope;
  if (scopeFilter.empty()) scopeFilter.clear();
  const auto packages = listPackages(context, scopeFilter, nullptr);
  const ListedPackage* found = nullptr;
  for (const auto& item : packages) {
    if (item.record.name == name && !item.shadowed) {
      found = &item;
      break;
    }
  }
  if (!found) {
    for (const auto& item : packages) {
      if (item.record.name == name) {
        found = &item;
        break;
      }
    }
  }
  if (!found) {
    std::cerr << "pi-cpp: packages: package '" << name << "' is not installed\n";
    return 1;
  }
  if (options.json) {
    std::cout << recordToJson(found->record, found->scope, found->valid, found->effective,
                              found->shadowed, found->diagnostics,
                              found->valid ? &found->manifest : nullptr)
                     .dump()
              << "\n";
  } else {
    std::cout << "Name: " << found->record.name << "\n"
              << "Version: " << found->record.version << "\n"
              << "Scope: " << found->scope << "\n"
              << "Enabled: " << (found->record.enabled ? "yes" : "no") << "\n"
              << "Source: " << found->record.source << "\n"
              << "Path: " << found->record.path << "\n";
    if (!found->record.archivePath.empty())
      std::cout << "Archive: " << found->record.archivePath << "\n";
    if (!found->record.description.empty()) std::cout << "Description: " << found->record.description << "\n";
    if (!found->record.license.empty()) std::cout << "License: " << found->record.license << "\n";
    if (found->valid) {
      std::cout << "Plugins: " << found->manifest.plugins.size() << "\n"
                << "Skills: " << found->manifest.skills.size() << "\n"
                << "Prompts: " << found->manifest.prompts.size() << "\n";
    }
    for (const auto& diagnostic : found->diagnostics)
      std::cout << "Diagnostic: " << diagnostic << "\n";
  }
  return 0;
}

int packagesValidate(const PkgCliOptions& options, const PkgContext& context) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages validate requires a package directory or pi-cpp-package.json\n";
    return 2;
  }
  fs::path path = options.positional[0];
  if (path.is_relative()) path = fs::path(context.cwd) / path;
  std::error_code ec;
  if (fs::is_regular_file(path, ec)) {
    if (path.filename() == "pi-cpp-package.json") path = path.parent_path();
    else {
      std::cerr << "pi-cpp: packages: expected a package directory or pi-cpp-package.json\n";
      return 1;
    }
  }
  if (!fs::is_directory(path, ec)) {
    std::cerr << "pi-cpp: packages: directory not found: " << path.string() << "\n";
    return 1;
  }
  std::vector<std::string> diagnostics;
  PackageManifest manifest;
  const bool ok = parsePackageManifest(path, &manifest, &diagnostics, true);
  if (options.json) {
    Json out = Json::object();
    out.set("valid", ok);
    if (ok) out.set("manifest", manifestToJson(manifest));
    else if (!manifest.name.empty()) out.set("name", manifest.name);
    Json diags = Json::array();
    for (const auto& diagnostic : diagnostics) diags.push(diagnostic);
    out.set("diagnostics", std::move(diags));
    std::cout << out.dump() << "\n";
  } else {
    if (ok) {
      std::cout << "Valid package " << manifest.name << "@" << manifest.version << ": "
                << manifest.plugins.size() << " plugin path(s), "
                << manifest.skills.size() << " skill path(s), "
                << manifest.prompts.size() << " prompt path(s)\n";
    } else {
      for (const auto& diagnostic : diagnostics)
        std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
    }
  }
  return ok ? 0 : 1;
}

int packagesUpdate(const PkgCliOptions& options, const PkgContext& context) {
  std::string error;
  int updated = 0;
  int failed = 0;
  std::vector<std::string> scopes;
  if (options.scope.empty()) {
    scopes = {"user", "project"};
  } else {
    scopes = {options.scope};
  }
  const std::string onlyName = !options.positional.empty() ? options.positional[0] : "";
  for (const auto& scope : scopes) {
    PackageState state;
    error.clear();
    if (!loadPackageState(scopeDirFor(context, scope), &state, &error)) {
      std::cerr << "pi-cpp: packages: " << error << "\n";
      ++failed;
      continue;
    }
    bool changed = false;
    for (auto& kv : state.records) {
      PackageRecord& record = kv.second;
      if (!onlyName.empty() && record.name != onlyName) continue;
      if (record.source == "directory") {
        std::vector<std::string> diagnostics;
        PackageManifest manifest;
        if (!parsePackageManifest(fs::path(record.path), &manifest, &diagnostics, true)) {
          std::cerr << "pi-cpp: packages: update failed for '" << record.name << "': "
                    << (diagnostics.empty() ? "invalid package" : diagnostics.front()) << "\n";
          ++failed;
          continue;
        }
        if (record.version != manifest.version || record.description != manifest.description ||
            record.license != manifest.license) {
          record.version = manifest.version;
          record.description = manifest.description;
          record.license = manifest.license;
          record.installedAt = packageTimestampUtc();
          ++updated;
          changed = true;
        }
      } else if (record.source == "archive") {
        if (record.archivePath.empty() || !fs::exists(record.archivePath)) {
          std::cerr << "pi-cpp: packages: update failed for '" << record.name
                    << "': archive not found: " << record.archivePath << "\n";
          ++failed;
          continue;
        }
        std::vector<std::string> diagnostics;
        PackageManifest manifest;
        fs::path target;
        if (!extractArchivePackage(record.archivePath, state.managedDir, true, &manifest, &target,
                                   &diagnostics, &error)) {
          std::cerr << "pi-cpp: packages: update failed for '" << record.name << "': "
                    << (diagnostics.empty() ? error : diagnostics.front()) << "\n";
          ++failed;
          continue;
        }
        if (manifest.name != record.name) {
          std::error_code cleanupEc;
          fs::remove_all(target, cleanupEc);
          std::cerr << "pi-cpp: packages: update failed for '" << record.name
                    << "': archive package name changed to '" << manifest.name << "'\n";
          ++failed;
          continue;
        }
        record.version = manifest.version;
        record.description = manifest.description;
        record.license = manifest.license;
        record.path = canonicalPackagePath(target);
        record.installedAt = packageTimestampUtc();
        ++updated;
        changed = true;
      }
    }
    if (onlyName.empty() && state.records.empty() && options.scope != "project" && scope == "user") {
      // keep silent
    }
    if (changed && !savePackageState(state, &error)) {
      std::cerr << "pi-cpp: packages: " << error << "\n";
      return 1;
    }
  }
  if (options.json) {
    Json out = Json::object();
    out.set("updated", updated);
    out.set("failed", failed);
    std::cout << out.dump() << "\n";
  } else {
    if (failed > 0) std::cout << updated << " package(s) updated, " << failed << " failed\n";
    else if (updated > 0) std::cout << "Updated " << updated << " package(s)\n";
    else std::cout << "All packages are up to date.\n";
  }
  return failed > 0 ? 1 : 0;
}

// ---------------------------------------------------------------------------
// pi-agent compatible package commands (settings packages + npm/git/local)
// ---------------------------------------------------------------------------

fs::path newProjectPiDir(const PkgContext& context) {
  return fs::path(context.cwd) / ".pi-cpp";
}

fs::path packageSettingsPath(const PkgContext& context, bool projectScope) {
  return projectScope ? newProjectPiDir(context) / "settings.json"
                      : context.dirs.userDir / "settings.json";
}

bool effectiveProjectTrust(const PkgCliOptions& options, const PkgContext& context) {
  if (options.approve.has_value()) return *options.approve;
  pi::runtime::ProjectTrustStore store(context.dirs.userDir);
  std::string trustError;
  const auto cached = store.get(context.cwd, &trustError);
  return cached.value_or(false);
}

PackageManagerOptions packageManagerOptions(const PkgContext& context) {
  PackageManagerOptions options;
  options.userDir = context.dirs.userDir;
  options.cwd = fs::path(context.cwd);
  options.projectTrusted = context.projectTrusted;
  options.offline = isOfflineModeEnabled();
  options.autoInstall = true;
  return options;
}

bool hasLegacyPackage(const PkgContext& context, const std::string& scope,
                      const std::string& name = std::string()) {
  auto checkScope = [&](const std::string& value) {
    PackageState state;
    std::string error;
    if (!loadPackageState(scopeDirFor(context, value), &state, &error)) return false;
    if (name.empty()) return !state.records.empty();
    return state.records.count(name) > 0;
  };
  if (!scope.empty()) return checkScope(scope);
  return checkScope("user") || (context.projectTrusted && checkScope("project"));
}

std::vector<PackageSourceConfig> readConfiguredForCli(const PkgContext& context) {
  std::vector<PackageSourceConfig> configured;
  std::string error;
  readSettingsPackages(packageSettingsPath(context, false), "user", &configured, &error);
  if (context.projectTrusted) {
    std::vector<PackageSourceConfig> projectConfigured;
    readSettingsPackages(packageSettingsPath(context, true), "project", &projectConfigured, &error);
    configured.insert(configured.end(), projectConfigured.begin(), projectConfigured.end());
  }
  return configured;
}

int runNewPackageInstall(const PkgCliOptions& options, const PkgContext& context) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages install: Missing install source.\n";
    return 1;
  }
  const std::string source = options.positional.front();
  const bool projectScope = options.local || options.scope == "project";
  if (projectScope && !effectiveProjectTrust(options, context)) {
    std::cerr << "pi-cpp: Project is not trusted; refusing to access project package storage\n";
    return 1;
  }
  PackageManagerOptions managerOptions = packageManagerOptions(context);
  std::string error;
  if (!installPackageSource(source, projectScope, managerOptions, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  const fs::path settingsPath = packageSettingsPath(context, projectScope);
  const fs::path baseDir = projectScope ? newProjectPiDir(context) : context.dirs.userDir;
  if (!addPackageSourceToSettings(settingsPath, baseDir, fs::path(context.cwd), source, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  if (options.json) {
    Json out = Json::object();
    out.set("installed", true);
    out.set("source", source);
    out.set("scope", projectScope ? "project" : "user");
    std::cout << out.dump() << "\n";
  } else {
    std::cout << "Installed " << source << " (" << (projectScope ? "project" : "user")
              << ")\n";
  }
  return 0;
}

int runNewPackageRemove(const PkgCliOptions& options, const PkgContext& context) {
  if (options.positional.empty()) {
    std::cerr << "pi-cpp: packages remove: Missing remove source.\n";
    return 1;
  }
  const std::string source = options.positional.front();
  const bool projectScope = options.local || options.scope == "project";
  if (projectScope && !effectiveProjectTrust(options, context)) {
    std::cerr << "pi-cpp: Project is not trusted; refusing to access project package storage\n";
    return 1;
  }
  const fs::path settingsPath = packageSettingsPath(context, projectScope);
  const fs::path baseDir = projectScope ? newProjectPiDir(context) : context.dirs.userDir;
  const std::string argIdentity =
      packageIdentity(source, fs::path(context.cwd), baseDir);
  std::vector<PackageSourceConfig> configured;
  std::string error;
  readSettingsPackages(settingsPath, projectScope ? "project" : "user", &configured, &error);
  bool configuredMatch = false;
  for (const auto& cfg : configured) {
    if (packageIdentity(cfg.source, fs::path(context.cwd), baseDir) == argIdentity) {
      configuredMatch = true;
      break;
    }
  }
  if (!configuredMatch) {
    std::cerr << "pi-cpp: No matching package found for " << source << "\n";
    return 1;
  }
  bool removed = false;
  PackageManagerOptions managerOptions = packageManagerOptions(context);
  if (!removePackageSource(source, projectScope, managerOptions, &removed, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  bool changed = false;
  if (!removePackageSourceFromSettings(settingsPath, baseDir, fs::path(context.cwd), source,
                                       &changed, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  if (!changed && !removed) {
    std::cerr << "pi-cpp: No matching package found for " << source << "\n";
    return 1;
  }
  if (options.json) {
    Json out = Json::object();
    out.set("removed", source);
    out.set("scope", projectScope ? "project" : "user");
    std::cout << out.dump() << "\n";
  } else {
    std::cout << "Removed " << source << " (" << (projectScope ? "project" : "user") << ")\n";
  }
  return 0;
}

int runNewPackageList(const PkgCliOptions& options, const PkgContext& context) {
  std::vector<PackageSourceConfig> configured = readConfiguredForCli(context);
  if (!options.scope.empty()) {
    configured.erase(std::remove_if(configured.begin(), configured.end(),
                                    [&](const PackageSourceConfig& cfg) {
                                      return cfg.scope != options.scope;
                                    }),
                     configured.end());
  }
  if (options.local) {
    configured.erase(std::remove_if(configured.begin(), configured.end(),
                                    [&](const PackageSourceConfig& cfg) {
                                      return cfg.scope != "project";
                                    }),
                     configured.end());
  }
  PackageManagerOptions managerOptions = packageManagerOptions(context);
  const auto packages = listConfiguredPackages(configured, managerOptions);
  if (options.json) {
    Json array = Json::array();
    for (const auto& item : packages) {
      Json entry = Json::object();
      entry.set("source", item.source);
      entry.set("scope", item.scope);
      entry.set("installed", item.installed);
      entry.set("installedPath", item.installedPath);
      if (!item.name.empty()) entry.set("name", item.name);
      if (!item.version.empty()) entry.set("version", item.version);
      entry.set("filtered", item.filtered);
      array.push(std::move(entry));
    }
    std::cout << array.dump() << "\n";
    return 0;
  }
  if (packages.empty()) {
    std::cout << "No packages configured.\n";
    return 0;
  }
  for (const auto& item : packages) {
    std::cout << item.source << "  [" << item.scope << "]"
              << (item.installed ? "  " + item.installedPath : "  (not installed)") << "\n";
  }
  return 0;
}

int runNewPackageUpdate(const PkgCliOptions& options, const PkgContext& context) {
  std::vector<PackageSourceConfig> configured = readConfiguredForCli(context);
  if (options.scope.empty() && !options.local) {
    // updateConfiguredPackages reads settings itself for the all-packages case.
  }
  PackageManagerOptions managerOptions = packageManagerOptions(context);
  std::optional<std::string> source;
  if (!options.positional.empty()) source = options.positional.front();
  std::vector<std::string> updated;
  std::vector<std::string> diagnostics;
  std::string error;
  if (!updateConfiguredPackages(source, managerOptions, &updated, &diagnostics, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  for (const auto& diagnostic : diagnostics) {
    if (diagnostic.rfind("Failed", 0) == 0) std::cerr << "pi-cpp: " << diagnostic << "\n";
    else if (diagnostic.rfind("Invalid", 0) == 0) std::cerr << "pi-cpp: " << diagnostic << "\n";
    else if (diagnostic.rfind("Package source not found", 0) == 0)
      std::cerr << "pi-cpp: " << diagnostic << "\n";
    else if (!options.json) std::cout << diagnostic << "\n";
  }
  bool failed = false;
  for (const auto& diagnostic : diagnostics) {
    if (diagnostic.rfind("Failed", 0) == 0 || diagnostic.rfind("Invalid", 0) == 0 ||
        diagnostic.rfind("Package source not found", 0) == 0) {
      failed = true;
      break;
    }
  }
  if (options.json) {
    Json out = Json::object();
    out.set("updated", static_cast<int>(updated.size()));
    out.set("failed", failed ? 1 : 0);
    Json sources = Json::array();
    for (const auto& item : updated) sources.push(item);
    out.set("sources", std::move(sources));
    std::cout << out.dump() << "\n";
  } else if (updated.empty()) {
    std::cout << "All packages are up to date.\n";
  } else {
    std::cout << "Updated " << updated.size() << " package(s)\n";
  }
  return failed ? 1 : 0;
}

bool isRemotePackageSource(const std::string& source) {
  const std::string lower = [&]() {
    std::string value = source;
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
  }();
  for (const char* prefix : {"git:", "git+", "https://", "http://", "ssh://",
                            "git@", "github:"}) {
    if (lower.rfind(prefix, 0) == 0) return true;
  }
  return false;
}

const char* kPackagesHelp = R"(Usage:
  pi-cpp packages install <source> [-l] [--json]
  pi-cpp packages remove <source> [-l] [--scope user|project] [--json]
  pi-cpp packages list [--scope user|project] [--json]
  pi-cpp packages update [source] [--json]
  pi-cpp packages add <path|archive> [--scope user|project] [--json]
  pi-cpp packages info <name> [--scope user|project] [--json]
  pi-cpp packages enable <name> [--scope user|project]
  pi-cpp packages disable <name> [--scope user|project]
  pi-cpp packages validate <path> [--json]

Options:
  --agent-dir <dir>   Agent/config directory (user scope root)
  --cwd <dir>         Project directory (project scope root: <cwd>/.pi-cpp)
  --scope user|project
  --local, -l         Install/remove in project scope (<cwd>/.pi-cpp/settings.json)
  --approve, -a / --no-approve, -na   Override project trust for this invocation
  --json
)";

}  // namespace

int runPackagesCli(int argc, char** argv) {
  PkgCliOptions options;
  std::string error;
  if (!parsePkgArgs(argc, argv, &options, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  if (options.help) {
    std::cout << kPackagesHelp;
    return 0;
  }
  std::string subcommand = "list";
  if (!options.positional.empty()) {
    subcommand = options.positional.front();
    options.positional.erase(options.positional.begin());
  }
  if (subcommand == "help") {
    std::cout << kPackagesHelp;
    return 0;
  }
  PkgContext context;
  if (!loadPkgContext(options, &context, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  const std::string scope = options.scope.empty() ? "user" : options.scope;
  if (subcommand == "add") return packagesAdd(options, context, scope);
  if (subcommand == "install") return runNewPackageInstall(options, context);
  if (subcommand == "remove" || subcommand == "rm" || subcommand == "uninstall") {
    if (options.positional.empty()) return packagesRemove(options, context, scope);
    const std::string first = options.positional.front();
    if (!isRemotePackageSource(first) &&
        hasLegacyPackage(context, options.scope, first)) {
      return packagesRemove(options, context, scope);
    }
    return runNewPackageRemove(options, context);
  }
  if (subcommand == "list" || subcommand == "ls") {
    if (options.local || !readConfiguredForCli(context).empty()) {
      return runNewPackageList(options, context);
    }
    return packagesList(options, context);
  }
  if (subcommand == "info" || subcommand == "show") return packagesInfo(options, context);
  if (subcommand == "enable") return packagesSetEnabled(options, context, scope, true);
  if (subcommand == "disable") return packagesSetEnabled(options, context, scope, false);
  if (subcommand == "update" || subcommand == "upgrade") {
    const bool legacyAny = hasLegacyPackage(context, options.scope);
    const auto configured = readConfiguredForCli(context);
    if (!options.positional.empty()) {
      const std::string only = options.positional.front();
      const bool legacyMatch = hasLegacyPackage(context, options.scope, only);
      bool newMatch = false;
      for (const auto& cfg : configured) {
        const bool projectScope = cfg.scope == "project";
        const fs::path base = projectScope ? newProjectPiDir(context) : context.dirs.userDir;
        if (packageIdentity(cfg.source, fs::path(context.cwd), base) ==
                packageIdentity(only, fs::path(context.cwd), base) ||
            cfg.source == only) {
          newMatch = true;
          break;
        }
      }
      if (newMatch || (!legacyMatch && !configured.empty())) return runNewPackageUpdate(options, context);
      return packagesUpdate(options, context);
    }
    if (!configured.empty() && !legacyAny) return runNewPackageUpdate(options, context);
    return packagesUpdate(options, context);
  }
  if (subcommand == "validate" || subcommand == "check")
    return packagesValidate(options, context);
  std::cerr << "pi-cpp: unknown packages subcommand: " << subcommand << "\n";
  return 2;
}

// ---------------------------------------------------------------------------
// Extensions CLI (plugin entries: file, index.{ts,js}, or
// package.json "pi-cpp.plugins")
// ---------------------------------------------------------------------------

namespace {

struct ExtensionSummary {
  fs::path manifestPath;
  fs::path extensionDir;
  std::string name;
  std::string version;
  std::string description;
  std::string source = "direct";  // direct | package | configured
  std::string scope = "user";     // user | project | package scope | configured
  std::string packageName;
  std::string packageVersion;
  bool valid = true;
  bool projectTrusted = true;
  std::vector<std::string> entryPoints;
  std::vector<std::string> diagnostics;
};

const char* const kIndexNames[] = {"index.ts", "index.js", "index.mts", "index.cts", "index.mjs",
                                   "index.cjs"};

bool isExtensionSourceFile(const fs::path& path) {
  const std::string ext = path.extension().string();
  return ext == ".ts" || ext == ".js" || ext == ".mts" || ext == ".cts" || ext == ".mjs" ||
         ext == ".cjs";
}

void fillCommon(ExtensionSummary* summary, const std::string& source, const std::string& scope,
                bool projectTrusted, const std::string& packageName,
                const std::string& packageVersion) {
  summary->source = source;
  summary->scope = scope;
  summary->projectTrusted = projectTrusted;
  summary->packageName = packageName;
  summary->packageVersion = packageVersion;
  summary->valid = summary->diagnostics.empty();
}

ExtensionSummary summarizeFile(const fs::path& file, const std::string& source,
                               const std::string& scope, bool projectTrusted,
                               const std::string& packageName,
                               const std::string& packageVersion) {
  ExtensionSummary summary;
  summary.manifestPath = file;
  summary.extensionDir = file.parent_path();
  summary.entryPoints.push_back(file.lexically_normal().generic_string());
  summary.name = file.stem().string();
  fillCommon(&summary, source, scope, projectTrusted, packageName, packageVersion);
  return summary;
}

bool summarizeDirectoryUnit(const fs::path& dir, const std::string& source,
                            const std::string& scope, bool projectTrusted,
                            const std::string& packageName, const std::string& packageVersion,
                            ExtensionSummary* out, std::vector<std::string>* diagnostics) {
  // Returns true if `dir` itself looks like an extension unit (has package.json,
  // pi-cpp.plugins, or index.*), false if the caller should treat it as a container.
  std::error_code ec;
  ExtensionSummary summary;
  summary.extensionDir = dir;
  summary.manifestPath = dir;
  summary.name = dir.filename().string();
  const fs::path packageJson = dir / "package.json";
  bool hasPackageJson = fs::is_regular_file(packageJson, ec);
  bool found = false;
  if (hasPackageJson) {
    summary.manifestPath = packageJson;
    bool ok = false;
    const std::string text = readText(packageJson, &ok);
    if (!ok) {
      diagnostics->push_back("cannot read " + packageJson.string());
    } else {
      std::string parseError;
      Json manifest = Json::parse(text, &parseError);
      if (!parseError.empty() || !manifest.isObject()) {
        diagnostics->push_back("invalid package.json: " +
                               (parseError.empty() ? std::string("expected object") : parseError));
      } else {
        summary.name = manifest.stringOr("name", summary.name);
        summary.version = manifest.stringOr("version");
        summary.description = manifest.stringOr("description");
        if (const Json* legacyPi = manifest.find("pi"); legacyPi && legacyPi->isObject()) {
          diagnostics->push_back(
              "package.json \"pi\" manifest is no longer supported; use \"pi-cpp\" with "
              "plugins/skills/prompts");
        }
        if (const Json* pluginManifest = manifest.find("pi-cpp");
            pluginManifest && pluginManifest->isObject()) {
          found = true;
          if (pluginManifest->find("native")) {
            diagnostics->push_back("pi-cpp.native is not supported by pi-cpp");
          }
          if (const Json* pluginArray = pluginManifest->find("plugins"); pluginArray) {
            if (!pluginArray->isArray()) {
              diagnostics->push_back("pi-cpp.plugins must be an array of paths");
            } else {
              for (const auto& item : pluginArray->asArray()) {
                if (!item.isString() || item.asString().empty()) {
                  diagnostics->push_back("pi-cpp.plugins entries must be non-empty strings");
                  continue;
                }
                fs::path entry(item.asString());
                if (entry.is_relative()) entry = dir / entry;
                entry = entry.lexically_normal();
                std::error_code eec;
                if (!fs::exists(entry, eec)) {
                  diagnostics->push_back("pi-cpp.plugins path does not exist: " + item.asString());
                  continue;
                }
                if (fs::is_regular_file(entry, eec)) {
                  summary.entryPoints.push_back(entry.generic_string());
                } else if (fs::is_directory(entry, eec)) {
                  // A directory entry: use its index file if present.
                  bool dirEntry = false;
                  for (const char* idx : kIndexNames) {
                    const fs::path candidate = entry / idx;
                    std::error_code iec;
                    if (fs::is_regular_file(candidate, iec)) {
                      summary.entryPoints.push_back(candidate.lexically_normal().generic_string());
                      dirEntry = true;
                      break;
                    }
                  }
                  if (!dirEntry) {
                    diagnostics->push_back("pi-cpp.plugins directory has no index file: " +
                                           item.asString());
                  }
                } else {
                  diagnostics->push_back("pi-cpp.plugins path is not a file or directory: " +
                                         item.asString());
                }
              }
              if (summary.entryPoints.empty() && diagnostics->empty()) {
                diagnostics->push_back("pi-cpp.plugins declares no entry points");
              }
            }
          }
        }
      }
    }
  }
  if (!found || (summary.entryPoints.empty() && hasPackageJson && !summary.version.empty())) {
    // No pi-cpp.plugins declaration: accept index.{ts,js} directly.
    if (summary.entryPoints.empty()) {
      for (const char* idx : kIndexNames) {
        const fs::path candidate = dir / idx;
        std::error_code iec;
        if (fs::is_regular_file(candidate, iec)) {
          summary.entryPoints.push_back(candidate.lexically_normal().generic_string());
          if (!hasPackageJson) summary.manifestPath = candidate;
          found = true;
          break;
        }
      }
    }
  }
  if (!found && summary.entryPoints.empty()) {
    return false;
  }
  summary.diagnostics = *diagnostics;
  fillCommon(&summary, source, scope, projectTrusted, packageName, packageVersion);
  *out = std::move(summary);
  return true;
}

void scanExtensionContainer(const fs::path& dir, const std::string& source,
                            const std::string& scope, bool projectTrusted,
                            const std::string& packageName, const std::string& packageVersion,
                            std::map<std::string, ExtensionSummary>* seen,
                            std::vector<std::string>* globalDiagnostics) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return;
  std::vector<fs::directory_entry> items;
  for (const auto& item : fs::directory_iterator(dir, ec)) items.push_back(item);
  std::sort(items.begin(), items.end(), [](const fs::directory_entry& a, const fs::directory_entry& b) {
    return a.path().filename().string() < b.path().filename().string();
  });
  auto addSummary = [&](ExtensionSummary summary) {
    if (summary.entryPoints.empty()) return;
    std::string key = canonicalPackagePath(summary.entryPoints.front());
    if (seen->count(key)) return;
    for (const auto& diagnostic : summary.diagnostics) {
      if (globalDiagnostics)
        globalDiagnostics->push_back(summary.name + ": " + diagnostic);
    }
    (*seen)[key] = std::move(summary);
  };
  for (const auto& item : items) {
    std::error_code iec;
    const fs::path path = item.path();
    if (item.is_regular_file(iec)) {
      if (isExtensionSourceFile(path)) {
        addSummary(summarizeFile(path, source, scope, projectTrusted, packageName,
                                 packageVersion));
      }
      continue;
    }
    if (!item.is_directory(iec)) continue;
    ExtensionSummary unit;
    std::vector<std::string> diagnostics;
    if (summarizeDirectoryUnit(path, source, scope, projectTrusted, packageName,
                               packageVersion, &unit, &diagnostics)) {
      addSummary(std::move(unit));
    } else {
      scanExtensionContainer(path, source, scope, projectTrusted, packageName, packageVersion,
                             seen, globalDiagnostics);
    }
  }
}

void scanExtensionPath(const fs::path& path, const std::string& source, const std::string& scope,
                       bool projectTrusted, const std::string& packageName,
                       const std::string& packageVersion,
                       std::map<std::string, ExtensionSummary>* seen,
                       std::vector<std::string>* globalDiagnostics) {
  std::error_code ec;
  if (path.empty()) return;
  if (!fs::exists(path, ec)) {
    if (globalDiagnostics)
      globalDiagnostics->push_back("extension path not found: " + path.string());
    return;
  }
  auto addSummary = [&](ExtensionSummary summary) {
    for (const auto& diagnostic : summary.diagnostics) {
      if (globalDiagnostics)
        globalDiagnostics->push_back(summary.name + ": " + diagnostic);
    }
    if (summary.entryPoints.empty()) return;
    const std::string key = canonicalPackagePath(summary.entryPoints.front());
    if (seen->count(key)) return;
    (*seen)[key] = std::move(summary);
  };
  if (fs::is_regular_file(path, ec)) {
    if (!isExtensionSourceFile(path)) {
      if (globalDiagnostics)
        globalDiagnostics->push_back("extension path is not a .ts/.js file or directory: " +
                                     path.string());
      return;
    }
    addSummary(summarizeFile(path, source, scope, projectTrusted, packageName, packageVersion));
    return;
  }
  if (!fs::is_directory(path, ec)) return;
  ExtensionSummary unit;
  std::vector<std::string> diagnostics;
  if (summarizeDirectoryUnit(path, source, scope, projectTrusted, packageName, packageVersion,
                             &unit, &diagnostics)) {
    addSummary(std::move(unit));
  } else {
    scanExtensionContainer(path, source, scope, projectTrusted, packageName, packageVersion,
                           seen, globalDiagnostics);
  }
}

std::vector<ExtensionSummary> discoverExtensions(const PkgContext& context,
                                                 const RuntimeConfig& config,
                                                 std::vector<std::string>* globalDiagnostics) {
  std::map<std::string, ExtensionSummary> seen;
  std::error_code ec;
  const fs::path projectDir = fs::path(context.cwd) / ".pi-cpp" / "plugins";
  if (fs::is_directory(projectDir, ec)) {
    if (context.projectTrusted) {
      scanExtensionContainer(projectDir, "direct", "project", true, "", "", &seen,
                             globalDiagnostics);
    } else if (globalDiagnostics) {
      globalDiagnostics->push_back("project .pi-cpp/plugins ignored because project is not trusted");
    }
  }
  scanExtensionContainer(context.dirs.userDir / "plugins", "direct", "user", true, "", "",
                         &seen, globalDiagnostics);
  // Enabled packages.
  PackageResolution packages =
      resolvePackages(context.dirs.userDir, fs::path(context.cwd), context.projectTrusted);
  for (const auto& package : packages.packages) {
    if (!package.valid || !package.enabled) continue;
    for (const auto& path : package.manifest.plugins) {
      scanExtensionPath(fs::path(path), "package", package.scope, context.projectTrusted,
                        package.manifest.name, package.manifest.version, &seen,
                        globalDiagnostics);
    }
  }
  std::set<std::string> packagePaths;
  for (const auto& package : packages.packages) {
    if (!package.valid) continue;
    for (const auto& path : package.manifest.plugins)
      packagePaths.insert(canonicalPackagePath(path));
  }
  for (const auto& rawPath : config.extensionPaths) {
    const std::string canonical = canonicalPackagePath(rawPath);
    if (packagePaths.count(canonical)) continue;
    scanExtensionPath(fs::path(rawPath), "configured", "configured", true, "", "", &seen,
                      globalDiagnostics);
  }
  std::vector<ExtensionSummary> result;
  for (auto& kv : seen) result.push_back(std::move(kv.second));
  std::sort(result.begin(), result.end(), [](const ExtensionSummary& a, const ExtensionSummary& b) {
    if (a.name != b.name) return a.name < b.name;
    return a.manifestPath.string() < b.manifestPath.string();
  });
  return result;
}

Json extensionToJson(const ExtensionSummary& summary) {
  Json out = Json::object();
  out.set("name", summary.name);
  out.set("version", summary.version);
  out.set("description", summary.description);
  out.set("manifestPath", summary.manifestPath.string());
  out.set("extensionDir", summary.extensionDir.string());
  out.set("source", summary.source);
  out.set("scope", summary.scope);
  out.set("projectTrusted", summary.projectTrusted);
  out.set("valid", summary.valid);
  if (summary.source == "package") {
    Json package = Json::object();
    package.set("name", summary.packageName);
    package.set("version", summary.packageVersion);
    out.set("package", std::move(package));
  } else {
    out.set("package", nullptr);
  }
  Json entries = Json::array();
  for (const auto& entry : summary.entryPoints) entries.push(entry);
  out.set("entryPoints", std::move(entries));
  Json diags = Json::array();
  for (const auto& diagnostic : summary.diagnostics) diags.push(diagnostic);
  out.set("diagnostics", std::move(diags));
  return out;
}

const char* kPluginsHelp = R"(Usage:
  pi-cpp plugins list [--json]
  pi-cpp plugins info <name|path> [--json]
  pi-cpp plugins validate <path> [--json]

Lists plugin entry points from project (.pi-cpp/plugins), user (agentDir/plugins),
enabled packages and configured resource paths.
Manifests use package.json "pi-cpp": { "plugins": [...] } (or an index.{ts,js} entry file).

Options:
  --agent-dir <dir>   Agent/config directory
  --cwd <dir>         Project directory
  --approve, -a / --no-approve, -na   Override project trust
  --json
)";

}  // namespace

PluginDiscoveryResult discoverPluginEntries(const std::string& cwd, const std::string& userDir,
                                             bool projectTrusted, const RuntimeConfig& config) {
  PkgContext context;
  context.cwd = cwd;
  context.dirs.userDir = fs::path(userDir);
  context.dirs.projectDir = fs::path(cwd) / ".pi-cpp";
  context.projectTrusted = projectTrusted;
  PluginDiscoveryResult result;
  const auto extensions = discoverExtensions(context, config, &result.diagnostics);
  for (const auto& summary : extensions) {
    PluginDiscoveryItem item;
    item.name = summary.name;
    item.version = summary.version;
    item.source = summary.source;
    item.scope = summary.scope;
    item.valid = summary.valid;
    item.entryPoints = summary.entryPoints;
    item.diagnostics = summary.diagnostics;
    result.plugins.push_back(std::move(item));
  }
  return result;
}

int runPluginsCli(int argc, char** argv) {
  PkgCliOptions options;
  std::string error;
  if (!parsePkgArgs(argc, argv, &options, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  if (options.help) {
    std::cout << kPluginsHelp;
    return 0;
  }
  std::string subcommand = "list";
  if (!options.positional.empty()) {
    subcommand = options.positional.front();
    options.positional.erase(options.positional.begin());
  }
  if (subcommand == "help") {
    std::cout << kPluginsHelp;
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
  if (options.approve.has_value()) cli.projectTrustOverride = options.approve;
  RuntimeConfig config = loadConfig(cli, &error);
  if (!error.empty()) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  PkgContext context;
  context.cwd = config.cwd;
  context.dirs.userDir =
      fs::path(config.sessionConfigDir.empty() ? config.piCppDir : config.sessionConfigDir);
  context.dirs.projectDir = fs::path(config.cwd) / ".pi-cpp";
  context.projectTrusted = config.projectTrusted;

  if (subcommand == "validate" || subcommand == "check") {
    if (options.positional.empty()) {
      std::cerr << "pi-cpp: plugins validate requires a path\n";
      return 2;
    }
    fs::path path = options.positional.front();
    if (path.is_relative()) path = fs::path(context.cwd) / path;
    std::map<std::string, ExtensionSummary> seen;
    std::vector<std::string> diagnostics;
    scanExtensionPath(path, "direct", "direct", true, "", "", &seen, &diagnostics);
    std::vector<ExtensionSummary> found;
    for (auto& kv : seen) found.push_back(std::move(kv.second));
    const bool ok = diagnostics.empty() && !found.empty() && found.front().valid;
    if (options.json) {
      Json out = Json::object();
      out.set("valid", ok);
      Json diags = Json::array();
      for (const auto& diagnostic : diagnostics) diags.push(diagnostic);
      for (const auto& item : found) {
        for (const auto& diagnostic : item.diagnostics) diags.push(diagnostic);
      }
      out.set("diagnostics", std::move(diags));
      if (!found.empty()) out.set("plugin", extensionToJson(found.front()));
      std::cout << out.dump() << "\n";
    } else if (ok) {
      const auto& summary = found.front();
      std::cout << "Valid plugin " << summary.name << ": "
                << summary.entryPoints.size() << " entry point(s), manifest "
                << summary.manifestPath.string() << "\n";
    } else {
      if (found.empty() && diagnostics.empty()) {
        std::cerr << "pi-cpp: plugins: no plugin entry point found at " << path.string()
                  << "\n";
      }
      for (const auto& diagnostic : diagnostics)
        std::cerr << "pi-cpp: plugins: " << diagnostic << "\n";
      for (const auto& item : found) {
        for (const auto& diagnostic : item.diagnostics)
          std::cerr << "pi-cpp: plugins: " << diagnostic << "\n";
      }
    }
    return ok ? 0 : 1;
  }

  std::vector<std::string> globalDiagnostics;
  const auto extensions = discoverExtensions(context, config, &globalDiagnostics);
  if (subcommand == "list" || subcommand == "ls") {
    if (options.json) {
      Json array = Json::array();
      for (const auto& extension : extensions) array.push(extensionToJson(extension));
      std::cout << array.dump() << "\n";
    } else if (extensions.empty()) {
      std::cout << "No plugins found.\n";
    } else {
      for (const auto& extension : extensions) {
        std::cout << extension.name << (extension.version.empty() ? "" : "@" + extension.version)
                  << "  [" << extension.source << "/" << extension.scope << "]  "
                  << extension.entryPoints.size() << " entry point(s)  "
                  << extension.manifestPath.string() << "\n";
        for (const auto& diagnostic : extension.diagnostics)
          std::cout << "  ! " << diagnostic << "\n";
      }
    }
    for (const auto& diagnostic : config.packageDiagnostics)
      std::cerr << "pi-cpp: packages: " << diagnostic << "\n";
    for (const auto& diagnostic : globalDiagnostics)
      std::cerr << "pi-cpp: plugins: " << diagnostic << "\n";
    return 0;
  }
  if (subcommand == "info" || subcommand == "show") {
    if (options.positional.empty()) {
      std::cerr << "pi-cpp: plugins info requires a name or path\n";
      return 2;
    }
    const std::string target = options.positional.front();
    const ExtensionSummary* found = nullptr;
    std::vector<const ExtensionSummary*> nameMatches;
    fs::path pathTarget(target);
    if (pathTarget.is_relative()) pathTarget = fs::path(context.cwd) / pathTarget;
    const std::string canonicalTarget = canonicalPackagePath(pathTarget);
    for (const auto& extension : extensions) {
      bool pathMatch = canonicalPackagePath(extension.manifestPath) == canonicalTarget ||
                       canonicalPackagePath(extension.extensionDir) == canonicalTarget;
      for (const auto& entry : extension.entryPoints) {
        if (canonicalPackagePath(entry) == canonicalTarget) pathMatch = true;
      }
      if (pathMatch) {
        found = &extension;
        break;
      }
      if (extension.name == target) nameMatches.push_back(&extension);
    }
    if (!found && nameMatches.size() == 1) found = nameMatches.front();
    if (!found && nameMatches.size() > 1) {
      std::cerr << "pi-cpp: plugins: multiple plugins named '" << target
                << "'; use a manifest path\n";
      for (const auto* item : nameMatches)
        std::cerr << "  " << item->manifestPath.string() << "\n";
      return 1;
    }
    if (!found) {
      std::cerr << "pi-cpp: plugins: plugin not found: " << target << "\n";
      return 1;
    }
    if (options.json) {
      std::cout << extensionToJson(*found).dump() << "\n";
    } else {
      std::cout << "Name: " << found->name << "\n"
                << "Version: " << found->version << "\n"
                << "Description: " << found->description << "\n"
                << "Manifest: " << found->manifestPath.string() << "\n"
                << "Source: " << found->source << " (" << found->scope << ")\n";
      if (found->source == "package")
        std::cout << "Package: " << found->packageName << "@" << found->packageVersion << "\n";
      std::cout << "Project trusted: " << (found->projectTrusted ? "yes" : "no") << "\n"
                << "Entry points (" << found->entryPoints.size() << "):\n";
      for (const auto& entry : found->entryPoints) std::cout << "  - " << entry << "\n";
      for (const auto& diagnostic : found->diagnostics)
        std::cout << "Diagnostic: " << diagnostic << "\n";
    }
    return 0;
  }
  std::cerr << "pi-cpp: unknown plugins subcommand: " << subcommand << "\n";
  return 2;
}

}  // namespace pi::runtime::detail
