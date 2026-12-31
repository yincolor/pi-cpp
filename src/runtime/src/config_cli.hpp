#pragma once

#include <string>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

// One configurable resource entry (extension file, skill, prompt or theme).
struct ConfigResource {
  std::string type;    // "extensions" | "skills" | "prompts" | "themes"
  std::string path;    // absolute path of the resource
  std::string display; // human readable label
  std::string source;  // non-empty when the resource belongs to a configured package
  std::string relativePath;  // package-relative path for package resources
  bool enabled = true;
  bool fromSettings = false;  // listed because it is configured in settings.json
};

// Lists the configurable resources of one scope ("user" or "project").
std::vector<ConfigResource> listConfigResources(const std::string& scope,
                                                const std::string& cwd,
                                                const std::string& agentDir);

// Reads the resource entries of one settings scope.
std::vector<std::string> readResourceEntries(const std::string& settingsPath,
                                             const std::string& type);

// Writes the resource entries of one settings scope, preserving other fields.
bool writeResourceEntries(const std::string& settingsPath, const std::string& type,
                          const std::vector<std::string>& entries, std::string* error);

// `pi config`: interactive resource switcher (upstream `pi config [-l]`).
int runConfigCli(int argc, char** argv);

}  // namespace pi::runtime::detail
