#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

struct KeybindingDefinition {
  std::vector<std::string> defaultKeys;
  std::string description;
};

struct KeybindingConflict {
  std::string key;
  std::vector<std::string> keybindings;
};

// Validates and canonicalizes a key identifier such as "ctrl+c", "shift+enter"
// or "pageUp". Returns nullopt for malformed identifiers.
std::optional<std::string> normalizeKeyId(const std::string& raw);

// Returns the keybinding registry with platform-appropriate defaults.
const std::map<std::string, KeybindingDefinition>& keybindingDefinitions();

// Applies legacy-name migration, drops invalid values, removes $schema and
// orders known bindings before unknown extension bindings.
pi::ai::Json normalizeKeybindingsConfig(const pi::ai::Json& raw, bool* changed = nullptr);

class KeybindingsManager {
 public:
  explicit KeybindingsManager(const pi::ai::Json& userBindings = pi::ai::Json::object());

  void setUserBindings(const pi::ai::Json& userBindings);
  const pi::ai::Json& userBindings() const { return userBindings_; }

  std::vector<std::string> keys(const std::string& action) const;
  bool matches(const std::string& keyId, const std::string& action) const;
  const KeybindingDefinition* definition(const std::string& action) const;
  std::vector<KeybindingConflict> conflicts() const;
  pi::ai::Json resolvedBindings() const;

 private:
  void rebuild();

  pi::ai::Json userBindings_ = pi::ai::Json::object();
  std::map<std::string, std::vector<std::string>> keysById_;
  std::vector<KeybindingConflict> conflicts_;
};

pi::ai::Json keybindingConflictsToJson(const std::vector<KeybindingConflict>& conflicts);

}  // namespace pi::runtime::detail
