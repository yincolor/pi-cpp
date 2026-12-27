#include "keybindings.hpp"

#include <cassert>
#include <iostream>
#include <string>

using pi::ai::Json;
using pi::runtime::detail::KeybindingsManager;
using pi::runtime::detail::keybindingConflictsToJson;
using pi::runtime::detail::keybindingDefinitions;
using pi::runtime::detail::normalizeKeyId;
using pi::runtime::detail::normalizeKeybindingsConfig;

int main() {
  assert(normalizeKeyId("Shift+Ctrl+P") == std::optional<std::string>("shift+ctrl+p"));
  assert(normalizeKeyId("Enter") == std::optional<std::string>("enter"));
  assert(normalizeKeyId("Esc") == std::optional<std::string>("escape"));
  assert(normalizeKeyId("pageUp") == std::optional<std::string>("pageUp"));
  assert(normalizeKeyId("ctrl++") == std::optional<std::string>("ctrl++"));
  assert(!normalizeKeyId("").has_value());
  assert(!normalizeKeyId("ctrl+").has_value());
  assert(!normalizeKeyId("ctrl+ctrl+p").has_value());
  assert(!normalizeKeyId("notakey").has_value());

  const auto& definitions = keybindingDefinitions();
  assert(definitions.count("app.model.cycleForward") == 1);
  assert(definitions.count("tui.input.submit") == 1);
  assert(definitions.count("tui.select.cancel") == 1);
  assert(definitions.at("tui.input.submit").defaultKeys.size() == 1);
  assert(definitions.at("tui.input.submit").defaultKeys.front() == "enter");

  const Json raw = Json::parse(R"({
    "$schema": "https://example.test/keybindings.json",
    "submit": "Enter",
    "cursorUp": "ctrl+k",
    "cancel": ["Escape", "CTRL+C"],
    "badBinding": "definitely-not-a-key",
    "custom.action": "ctrl+x"
  })");
  bool changed = false;
  const Json normalized = normalizeKeybindingsConfig(raw, &changed);
  assert(changed);
  assert(normalized.find("$schema") == nullptr);
  assert(normalized.find("submit") == nullptr);
  assert(normalized.find("cursorUp") == nullptr);
  assert(normalized.find("badBinding") == nullptr);
  assert(normalized.find("tui.input.submit") != nullptr);
  assert(normalized.find("tui.input.submit")->asString() == "enter");
  assert(normalized.find("tui.editor.cursorUp")->asString() == "ctrl+k");
  assert(normalized.find("custom.action")->asString() == "ctrl+x");
  const Json* cancel = normalized.find("tui.select.cancel");
  assert(cancel && cancel->isArray());
  assert(cancel->asArray().size() == 2);
  assert(cancel->asArray()[0].asString() == "escape");
  assert(cancel->asArray()[1].asString() == "ctrl+c");

  KeybindingsManager manager;
  assert(manager.matches("enter", "tui.input.submit"));
  assert(manager.matches("up", "tui.select.up"));
  assert(manager.keys("tui.select.cancel").size() == 2);
  assert(!manager.matches("ctrl+x", "app.thinking.toggle"));

  const Json user = Json::parse(R"({
    "app.thinking.toggle": "ctrl+y",
    "tui.input.submit": [],
    "app.tools.expand": "ctrl+y"
  })");
  manager.setUserBindings(user);
  assert(manager.matches("ctrl+y", "app.thinking.toggle"));
  assert(manager.matches("ctrl+y", "app.tools.expand"));
  assert(!manager.matches("enter", "tui.input.submit"));
  assert(manager.keys("tui.input.submit").empty());

  const auto conflicts = manager.conflicts();
  assert(conflicts.size() == 1);
  assert(conflicts[0].key == "ctrl+y");
  assert(conflicts[0].keybindings.size() == 2);
  const Json conflictJson = keybindingConflictsToJson(conflicts);
  assert(conflictJson.isArray());
  assert(conflictJson.asArray().size() == 1);

  const Json resolved = manager.resolvedBindings();
  assert(resolved.find("app.thinking.toggle")->asString() == "ctrl+y");
  assert(resolved.find("tui.input.submit")->isArray());
  assert(resolved.find("tui.input.submit")->asArray().empty());

  // Invalid objects are rejected by config loading before normalization; the
  // normalizer still safely returns an empty object for non-object input.
  const Json notObject = Json::parse("[]");
  const Json empty = normalizeKeybindingsConfig(notObject);
  assert(empty.isObject());
  assert(empty.asObject().empty());

  std::cout << "keybindings tests passed\n";
  return 0;
}
