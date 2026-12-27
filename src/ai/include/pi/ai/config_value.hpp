#pragma once

#include <map>
#include <string>

namespace pi::ai {

// True when a models.json/header/auth config value is a leading "!command".
bool isCommandConfigValue(const std::string& config);

// Resolve a models.json/config value:
// - leading "!command": execute shell command, trim output; commands may be
//   cached per-process when cacheCommands is true (auth.json stored keys) or
//   executed every time when false (models.json apiKey/header values).
// - "$NAME"/"${NAME}": interpolate envOverride then process env; "$$" -> "$",
//   "$!" -> "!"; missing env fails.
bool resolveConfigValue(const std::string& config,
                        const std::map<std::string, std::string>& envOverride,
                        std::string* out, bool* wasCommand = nullptr,
                        std::string* error = nullptr, bool cacheCommands = true);

}  // namespace pi::ai
