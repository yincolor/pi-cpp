#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

// A `packages` entry from settings.json. Mirrors the pi-agent package source
// schema: either a plain source string or an object with resource filters.
struct PackageSourceConfig {
  std::string source;
  std::string scope;  // "user" | "project"
  bool hasFilter = false;
  bool autoload = true;
  std::optional<std::vector<std::string>> extensions;
  std::optional<std::vector<std::string>> skills;
  std::optional<std::vector<std::string>> prompts;
  std::optional<std::vector<std::string>> themes;
};

struct PackageManagerOptions {
  std::filesystem::path userDir;
  std::filesystem::path cwd;
  bool projectTrusted = true;
  bool offline = false;
  bool autoInstall = true;
};

struct PackageListEntry {
  std::string source;
  std::string scope;  // "user" | "project"
  std::string identity;
  std::string name;
  std::string version;
  std::string installedPath;
  bool installed = false;
  bool filtered = false;
};

struct PackageManagerResolution {
  std::vector<PackageListEntry> packages;
  std::vector<std::string> extensionPaths;
  std::vector<std::string> skillPaths;
  std::vector<std::string> promptPaths;
  std::vector<std::string> diagnostics;
};

// Parse settings["packages"] into configs tagged with `scope`.
void parsePackageSettings(const pi::ai::Json& settings, const std::string& scope,
                          std::vector<PackageSourceConfig>* out);

// Read settings["packages"] from a settings file. Missing file is not an error.
bool readSettingsPackages(const std::filesystem::path& settingsPath, const std::string& scope,
                          std::vector<PackageSourceConfig>* out,
                          std::string* error = nullptr);

// Persist a package source in settings.json, preserving other fields and
// object filters. `scopeBaseDir` is where local relative paths are stored
// relative to (userDir for user scope, <cwd>/.pi for project scope).
bool addPackageSourceToSettings(const std::filesystem::path& settingsPath,
                                const std::filesystem::path& scopeBaseDir,
                                const std::filesystem::path& cwd, const std::string& source,
                                std::string* error = nullptr);
bool removePackageSourceFromSettings(const std::filesystem::path& settingsPath,
                                     const std::filesystem::path& scopeBaseDir,
                                     const std::filesystem::path& cwd,
                                     const std::string& source, bool* changed,
                                     std::string* error = nullptr);

// Canonical package identity ("npm:name", "git:host/path", "local:<path>").
std::string packageIdentity(const std::string& source, const std::filesystem::path& cwd,
                            const std::filesystem::path& scopeBaseDir);

std::string normalizePackageSourceForSettings(const std::string& source,
                                              const std::filesystem::path& scopeBaseDir,
                                              const std::filesystem::path& cwd);

// Resolve configured packages, install missing remote packages when allowed,
// and collect enabled extension/skill/prompt resource file paths.
PackageManagerResolution resolveConfiguredPackages(
    const std::vector<PackageSourceConfig>& configured, const PackageManagerOptions& options);

std::vector<PackageListEntry> listConfiguredPackages(
    const std::vector<PackageSourceConfig>& configured, const PackageManagerOptions& options);

bool installPackageSource(const std::string& source, bool localScope,
                          const PackageManagerOptions& options, std::string* error);
bool removePackageSource(const std::string& source, bool localScope,
                         const PackageManagerOptions& options, bool* removed,
                         std::string* error);
bool updateConfiguredPackages(const std::optional<std::string>& source,
                              const PackageManagerOptions& options,
                              std::vector<std::string>* updated,
                              std::vector<std::string>* diagnostics, std::string* error);

bool isOfflineModeEnabled();

}  // namespace pi::runtime::detail
