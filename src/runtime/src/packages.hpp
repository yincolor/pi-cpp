#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

struct RuntimeConfig;

struct PackageManifest {
  std::string name;
  std::string version;
  std::string description;
  std::string license;
  std::filesystem::path rootPath;
  std::filesystem::path manifestPath;
  std::vector<std::string> plugins;
  std::vector<std::string> skills;
  std::vector<std::string> prompts;
};

struct PackageRecord {
  std::string name;
  std::string version;
  std::string description;
  std::string license;
  std::string source;  // "directory" or "archive"
  std::string path;    // root directory (in place for directory, managed dir for archive)
  std::string archivePath;
  bool enabled = true;
  std::string installedAt;
};

struct PackageState {
  std::filesystem::path scopeDir;
  std::filesystem::path statePath;
  std::filesystem::path managedDir;
  std::map<std::string, PackageRecord> records;
  std::map<std::string, pi::ai::Json> rawEntries;
  pi::ai::Json extraRoot = pi::ai::Json::object();
};

struct LoadedPackage {
  PackageRecord record;
  PackageManifest manifest;
  std::string scope;  // "user" | "project"
  bool valid = false;
  bool enabled = true;
  std::vector<std::string> diagnostics;
};

struct PackageResolution {
  std::vector<LoadedPackage> packages;
  std::vector<std::string> extensionPaths;
  std::vector<std::string> skillPaths;
  std::vector<std::string> promptPaths;
  std::vector<std::string> diagnostics;
};

// Parse and validate a package's pi-cpp-package.json. When strictChecks is true,
// missing resource paths and unsupported entries are errors; otherwise they
// are reported in diagnostics and skipped.
bool parsePackageManifest(const std::filesystem::path& root, PackageManifest* out,
                          std::vector<std::string>* diagnostics, bool strictChecks);

bool loadPackageState(const std::filesystem::path& scopeDir, PackageState* out,
                      std::string* error, std::vector<std::string>* diagnostics = nullptr);
bool savePackageState(const PackageState& state, std::string* error);

// Resolve user and (when trusted) project packages. Same-name packages in
// both scopes: the user package wins and the project package is skipped with
// a diagnostic.
PackageResolution resolvePackages(const std::filesystem::path& userDir,
                                  const std::filesystem::path& cwd, bool projectTrusted);

// Extract a local archive (.tar, .tar.gz/.tgz, .zip) into an empty temporary
// directory. On success returns the package root (either tempDir itself or a
// single top-level directory containing pi-cpp-package.json).
bool extractPackageArchive(const std::filesystem::path& archive,
                           const std::filesystem::path& tempDir,
                           std::filesystem::path* packageRoot, std::string* error);

bool isSupportedArchivePath(const std::filesystem::path& path);
std::string packageTimestampUtc();
std::string canonicalPackagePath(const std::filesystem::path& path);

// Static plugin discovery (no plugin code executes): entry points from the
// user/project plugin directories, enabled packages and configured resource
// paths, plus manifest / trust diagnostics. Shared by `plugins list`/`doctor`.
struct PluginDiscoveryItem {
  std::string name;
  std::string version;
  std::string source;
  std::string scope;
  bool valid = true;
  std::vector<std::string> entryPoints;
  std::vector<std::string> diagnostics;
};
struct PluginDiscoveryResult {
  std::vector<PluginDiscoveryItem> plugins;
  std::vector<std::string> diagnostics;
};
PluginDiscoveryResult discoverPluginEntries(const std::string& cwd, const std::string& userDir,
                                             bool projectTrusted, const RuntimeConfig& config);

int runPackagesCli(int argc, char** argv);
int runPluginsCli(int argc, char** argv);
// `pi config`: interactive resource switcher (declared in config_cli.hpp).
int runConfigCli(int argc, char** argv);

}  // namespace pi::runtime::detail
