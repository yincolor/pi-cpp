#include "keybindings.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace pi::runtime::detail {

using pi::ai::Json;

namespace {

std::string asciiLower(std::string value) {
  for (char& c : value) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return value;
}

bool isAsciiSymbol(char c) {
  static const std::string symbols = "`-=[]\\;',./!@#$%^&*()_+|~{}:<>?";
  return symbols.find(c) != std::string::npos;
}

const std::unordered_map<std::string, std::string>& specialKeyNames() {
  static const std::unordered_map<std::string, std::string> names = {
      {"escape", "escape"}, {"esc", "escape"},       {"enter", "enter"},
      {"return", "enter"},  {"tab", "tab"},          {"space", "space"},
      {"backspace", "backspace"}, {"delete", "delete"}, {"insert", "insert"},
      {"clear", "clear"},   {"home", "home"},        {"end", "end"},
      {"pageup", "pageUp"}, {"pagedown", "pageDown"}, {"up", "up"},
      {"down", "down"},     {"left", "left"},        {"right", "right"},
      {"f1", "f1"},         {"f2", "f2"},            {"f3", "f3"},
      {"f4", "f4"},         {"f5", "f5"},            {"f6", "f6"},
      {"f7", "f7"},         {"f8", "f8"},            {"f9", "f9"},
      {"f10", "f10"},       {"f11", "f11"},          {"f12", "f12"},
  };
  return names;
}

struct ParsedKeyId {
  std::string base;
  unsigned modifiers = 0;
  std::string normalized;
};

constexpr unsigned kCtrl = 1u << 0;
constexpr unsigned kShift = 1u << 1;
constexpr unsigned kAlt = 1u << 2;
constexpr unsigned kSuper = 1u << 3;

std::optional<ParsedKeyId> parseKeyId(const std::string& raw) {
  if (raw.empty()) return std::nullopt;
  std::string work = raw;
  size_t position = 0;
  unsigned modifiers = 0;
  std::vector<std::string> modifierOrder;
  while (true) {
    static const std::vector<std::pair<std::string, unsigned>> modifierNames = {
        {"ctrl", kCtrl}, {"shift", kShift}, {"alt", kAlt}, {"super", kSuper}};
    bool matched = false;
    for (const auto& [name, bit] : modifierNames) {
      if (position + name.size() + 1 <= work.size() &&
          asciiLower(work.substr(position, name.size())) == name &&
          work[position + name.size()] == '+') {
        if ((modifiers & bit) != 0) return std::nullopt;
        modifiers |= bit;
        modifierOrder.push_back(name);
        position += name.size() + 1;
        matched = true;
        break;
      }
    }
    if (!matched) break;
  }
  const std::string baseRaw = work.substr(position);
  if (baseRaw.empty()) return std::nullopt;
  if (baseRaw.find('+') != std::string::npos && baseRaw != "+") return std::nullopt;

  std::string base;
  const std::string lower = asciiLower(baseRaw);
  if (baseRaw.size() == 1) {
    const unsigned char c = static_cast<unsigned char>(baseRaw[0]);
    if (std::isalnum(c)) {
      base = lower;
    } else if (isAsciiSymbol(static_cast<char>(c))) {
      base = std::string(1, static_cast<char>(c));
    } else {
      return std::nullopt;
    }
  } else {
    const auto& names = specialKeyNames();
    auto it = names.find(lower);
    if (it == names.end()) return std::nullopt;
    base = it->second;
  }

  std::string normalized;
  for (const auto& modifier : modifierOrder) {
    normalized += modifier;
    normalized += '+';
  }
  normalized += base;
  return ParsedKeyId{base, modifiers, normalized};
}

std::vector<std::string> normalizedKeyList(const Json& value) {
  std::vector<std::string> keys;
  auto add = [&](const Json& item) {
    if (!item.isString()) return;
    auto parsed = parseKeyId(item.asString());
    if (!parsed) return;
    if (std::find(keys.begin(), keys.end(), parsed->normalized) == keys.end()) {
      keys.push_back(parsed->normalized);
    }
  };
  if (value.isString()) {
    add(value);
  } else if (value.isArray()) {
    for (const auto& item : value.asArray()) add(item);
  }
  return keys;
}

std::optional<Json> normalizeKeybindingValue(const Json& value) {
  if (value.isString()) {
    auto parsed = parseKeyId(value.asString());
    if (!parsed) return std::nullopt;
    return Json(parsed->normalized);
  }
  if (!value.isArray()) return std::nullopt;
  Json result = Json::array();
  for (const auto& item : value.asArray()) {
    if (!item.isString()) return std::nullopt;
    auto parsed = parseKeyId(item.asString());
    if (!parsed) return std::nullopt;
    result.push(Json(parsed->normalized));
  }
  return result;
}

const std::unordered_map<std::string, std::string>& legacyKeybindingNames() {
  static const std::unordered_map<std::string, std::string> migrations = {
      {"cursorUp", "tui.editor.cursorUp"},
      {"cursorDown", "tui.editor.cursorDown"},
      {"cursorLeft", "tui.editor.cursorLeft"},
      {"cursorRight", "tui.editor.cursorRight"},
      {"cursorWordLeft", "tui.editor.cursorWordLeft"},
      {"cursorWordRight", "tui.editor.cursorWordRight"},
      {"cursorLineStart", "tui.editor.cursorLineStart"},
      {"cursorLineEnd", "tui.editor.cursorLineEnd"},
      {"jumpForward", "tui.editor.jumpForward"},
      {"jumpBackward", "tui.editor.jumpBackward"},
      {"pageUp", "tui.editor.pageUp"},
      {"pageDown", "tui.editor.pageDown"},
      {"deleteCharBackward", "tui.editor.deleteCharBackward"},
      {"deleteCharForward", "tui.editor.deleteCharForward"},
      {"deleteWordBackward", "tui.editor.deleteWordBackward"},
      {"deleteWordForward", "tui.editor.deleteWordForward"},
      {"deleteToLineStart", "tui.editor.deleteToLineStart"},
      {"deleteToLineEnd", "tui.editor.deleteToLineEnd"},
      {"yank", "tui.editor.yank"},
      {"yankPop", "tui.editor.yankPop"},
      {"undo", "tui.editor.undo"},
      {"newLine", "tui.input.newLine"},
      {"submit", "tui.input.submit"},
      {"tab", "tui.input.tab"},
      {"copy", "tui.input.copy"},
      {"selectUp", "tui.select.up"},
      {"cancel", "tui.select.cancel"},
      {"confirm", "tui.select.confirm"},
      {"selectDown", "tui.select.down"},
      {"selectPageUp", "tui.select.pageUp"},
      {"selectPageDown", "tui.select.pageDown"},
      {"selectConfirm", "tui.select.confirm"},
      {"selectCancel", "tui.select.cancel"},
      {"interrupt", "app.interrupt"},
      {"clear", "app.clear"},
      {"exit", "app.exit"},
      {"suspend", "app.suspend"},
      {"cycleThinkingLevel", "app.thinking.cycle"},
      {"cycleModelForward", "app.model.cycleForward"},
      {"cycleModelBackward", "app.model.cycleBackward"},
      {"selectModel", "app.model.select"},
      {"expandTools", "app.tools.expand"},
      {"toggleThinking", "app.thinking.toggle"},
      {"toggleSessionNamedFilter", "app.session.toggleNamedFilter"},
      {"externalEditor", "app.editor.external"},
      {"followUp", "app.message.followUp"},
      {"dequeue", "app.message.dequeue"},
      {"pasteImage", "app.clipboard.pasteImage"},
      {"newSession", "app.session.new"},
      {"tree", "app.session.tree"},
      {"fork", "app.session.fork"},
      {"resume", "app.session.resume"},
      {"treeFoldOrUp", "app.tree.foldOrUp"},
      {"treeUnfoldOrDown", "app.tree.unfoldOrDown"},
      {"treeEditLabel", "app.tree.editLabel"},
      {"treeToggleLabelTimestamp", "app.tree.toggleLabelTimestamp"},
      {"toggleSessionPath", "app.session.togglePath"},
      {"toggleSessionSort", "app.session.toggleSort"},
      {"renameSession", "app.session.rename"},
      {"deleteSession", "app.session.delete"},
      {"deleteSessionNoninvasive", "app.session.deleteNoninvasive"},
  };
  return migrations;
}

bool useWindowsKeybindings() {
#ifdef _WIN32
  return true;
#else
  return std::getenv("WSL_DISTRO_NAME") != nullptr || std::getenv("WSL_INTEROP") != nullptr;
#endif
}

}  // namespace

std::optional<std::string> normalizeKeyId(const std::string& raw) {
  auto parsed = parseKeyId(raw);
  if (!parsed) return std::nullopt;
  return parsed->normalized;
}

const std::map<std::string, KeybindingDefinition>& keybindingDefinitions() {
  static const std::map<std::string, KeybindingDefinition> definitions = [] {
    const bool windows = useWindowsKeybindings();
    std::map<std::string, KeybindingDefinition> out;
    auto add = [&](const std::string& id, std::vector<std::string> keys,
                   std::string description) {
      out[id] = KeybindingDefinition{std::move(keys), std::move(description)};
    };

    // Core TUI editor bindings.
    add("tui.editor.cursorUp", {"up"}, "Move cursor up");
    add("tui.editor.cursorDown", {"down"}, "Move cursor down");
    add("tui.editor.historyPrevious", {}, "Select previous prompt history entry");
    add("tui.editor.historyNext", {}, "Select next prompt history entry");
    add("tui.editor.cursorLeft", {"left", "ctrl+b"}, "Move cursor left");
    add("tui.editor.cursorRight", {"right", "ctrl+f"}, "Move cursor right");
    add("tui.editor.cursorWordLeft", {"alt+left", "ctrl+left", "alt+b"},
        "Move cursor word left");
    add("tui.editor.cursorWordRight", {"alt+right", "ctrl+right", "alt+f"},
        "Move cursor word right");
    add("tui.editor.cursorLineStart", {"home", "ctrl+a"}, "Move to line start");
    add("tui.editor.cursorLineEnd", {"end", "ctrl+e"}, "Move to line end");
    add("tui.editor.jumpForward", {"ctrl+]"}, "Jump forward to character");
    add("tui.editor.jumpBackward", {"ctrl+alt+]"}, "Jump backward to character");
    add("tui.editor.pageUp", {"pageUp", "ctrl+pageUp"}, "Page up");
    add("tui.editor.pageDown", {"pageDown", "ctrl+pageDown"}, "Page down");
    add("tui.editor.deleteCharBackward", {"backspace", "shift+backspace"},
        "Delete character backward");
    add("tui.editor.deleteCharForward", {"delete", "shift+delete", "ctrl+d"},
        "Delete character forward");
    add("tui.editor.deleteWordBackward", {"ctrl+w", "alt+backspace"},
        "Delete word backward");
    add("tui.editor.deleteWordForward", {"alt+d", "alt+delete"},
        "Delete word forward");
    add("tui.editor.deleteToLineStart", {"ctrl+u"}, "Delete to line start");
    add("tui.editor.deleteToLineEnd", {"ctrl+k"}, "Delete to line end");
    add("tui.editor.yank", {"ctrl+y"}, "Yank");
    add("tui.editor.yankPop", {"alt+y"}, "Yank pop");
    add("tui.editor.undo", {windows ? "ctrl+z" : "ctrl+-"}, "Undo");

    // Generic input and selection bindings.
    add("tui.input.newLine", {"shift+enter", "ctrl+j"}, "Insert newline");
    add("tui.input.submit", {"enter"}, "Submit input");
    add("tui.input.tab", {"tab"}, "Tab / autocomplete");
    add("tui.input.copy", {"ctrl+c"}, "Copy selection");
    add("tui.select.up", {"up"}, "Move selection up");
    add("tui.select.down", {"down"}, "Move selection down");
    add("tui.select.pageUp", {"pageUp"}, "Selection page up");
    add("tui.select.pageDown", {"pageDown"}, "Selection page down");
    add("tui.select.confirm", {"enter"}, "Confirm selection");
    add("tui.select.cancel", {"escape", "ctrl+c"}, "Cancel selection");

    // Alternate-screen viewport navigation bindings.
    add("tui.altScreen.pageUp", {"pageUp"}, "Scroll viewport up one page");
    add("tui.altScreen.pageDown", {"pageDown"}, "Scroll viewport down one page");
    add("tui.altScreen.halfPageUp", {}, "Scroll viewport up half a page");
    add("tui.altScreen.halfPageDown", {}, "Scroll viewport down half a page");
    add("tui.altScreen.lineUp", {}, "Scroll viewport up one line");
    add("tui.altScreen.lineDown", {}, "Scroll viewport down one line");
    add("tui.altScreen.previousPrompt",
        {windows ? "ctrl+up" : "ctrl+shift+up", "ctrl+up"},
        "Jump to previous semantic prompt");
    add("tui.altScreen.nextPrompt",
        {windows ? "ctrl+down" : "ctrl+shift+down", "ctrl+down"},
        "Jump to next semantic prompt");
    add("tui.altScreen.search", {windows ? "ctrl+f" : "ctrl+shift+f"},
        "Search the primary scroll view");
    add("tui.altScreen.searchNext", {"enter", "ctrl+g"}, "Select next search match");
    add("tui.altScreen.searchPrevious", {"shift+enter", "ctrl+shift+g"},
        "Select previous search match");
    add("tui.altScreen.searchClose", {"escape"}, "Close transcript search");
    add("tui.altScreen.top", {"ctrl+home"}, "Scroll viewport to top");
    add("tui.altScreen.bottom", {"ctrl+end"}, "Scroll viewport to bottom");

    // Application actions.
    add("app.interrupt", {"escape"}, "Cancel or abort");
    add("app.clear", {"ctrl+c"}, "Clear editor");
    add("app.exit", {"ctrl+d"}, "Exit when editor is empty");
    add("app.suspend", windows ? std::vector<std::string>{} : std::vector<std::string>{"ctrl+z"},
        "Suspend to background");
    add("app.thinking.cycle", {"shift+tab"}, "Cycle thinking level");
    add("app.thinking.save", {"ctrl+s"}, "Save thinking level");
    add("app.model.cycleForward", {"ctrl+p"}, "Cycle to next model");
    add("app.model.cycleBackward", {windows ? "alt+p" : "shift+ctrl+p"},
        "Cycle to previous model");
    add("app.model.select", {"ctrl+l"}, "Open model selector");
    add("app.tools.expand", {"ctrl+o"}, "Toggle tool output");
    add("app.thinking.toggle", {"ctrl+t"}, "Toggle thinking blocks");
    add("app.session.toggleNamedFilter", {"ctrl+n"}, "Toggle named session filter");
    add("app.editor.external", {"ctrl+g"}, "Open external editor");
    add("app.message.copy", {"ctrl+x"}, "Copy selection or last assistant message");
    add("app.message.followUp", {windows ? "ctrl+q" : "alt+enter"},
        "Queue follow-up message");
    add("app.message.dequeue", {windows ? "alt+q" : "alt+up"},
        "Restore queued messages");
    add("app.clipboard.pasteImage",
        windows ? std::vector<std::string>{"alt+v", "ctrl+v"} : std::vector<std::string>{"ctrl+v"},
        "Paste files, images, or text from clipboard");
    add("app.session.new", {}, "Start a new session");
    add("app.session.tree", {}, "Open session tree");
    add("app.session.fork", {}, "Fork current session");
    add("app.session.resume", {}, "Resume a session");
    add("app.tree.foldOrUp", {"ctrl+left", "alt+left"}, "Fold tree branch or move up");
    add("app.tree.unfoldOrDown", {"ctrl+right", "alt+right"},
        "Unfold tree branch or move down");
    add("app.tree.editLabel", {"shift+l"}, "Edit tree label");
    add("app.tree.toggleLabelTimestamp", {"shift+t"}, "Toggle tree label timestamps");
    add("app.session.togglePath", {"ctrl+p"}, "Toggle session path display");
    add("app.session.toggleSort", {"ctrl+s"}, "Toggle session sort mode");
    add("app.session.rename", {"ctrl+r"}, "Rename session");
    add("app.session.delete", {"ctrl+d"}, "Delete session");
    add("app.session.deleteNoninvasive", {"ctrl+backspace"},
        "Delete session when query is empty");
    add("app.models.save", {"ctrl+s"}, "Save model selection");
    add("app.models.enableAll", {"ctrl+a"}, "Enable all models");
    add("app.models.clearAll", {"ctrl+x"}, "Clear all models");
    add("app.models.toggleProvider", {"ctrl+p"}, "Toggle all models for provider");
    add("app.models.reorderUp", {"alt+up"}, "Move model up in order");
    add("app.models.reorderDown", {"alt+down"}, "Move model down in order");
    add("app.tree.filter.default", {"ctrl+d"}, "Tree filter: default view");
    add("app.tree.filter.noTools", {"ctrl+t"}, "Tree filter: hide tool results");
    add("app.tree.filter.userOnly", {"ctrl+u"}, "Tree filter: user messages only");
    add("app.tree.filter.labeledOnly", {"ctrl+l"}, "Tree filter: labeled entries only");
    add("app.tree.filter.all", {"ctrl+a"}, "Tree filter: show all entries");
    add("app.tree.filter.cycleForward", {"ctrl+o"}, "Tree filter: cycle forward");
    add("app.tree.filter.cycleBackward", {"shift+ctrl+o"}, "Tree filter: cycle backward");
    return out;
  }();
  return definitions;
}

Json normalizeKeybindingsConfig(const Json& raw, bool* changed) {
  Json ordered = Json::object();
  bool mutated = false;
  if (!raw.isObject()) {
    if (changed) *changed = false;
    return ordered;
  }
  const auto& input = raw.asObject();
  std::map<std::string, Json> entries;
  const auto& migrations = legacyKeybindingNames();
  for (const auto& [key, value] : input) {
    if (key == "$schema") {
      mutated = true;
      continue;
    }
    std::string normalizedKey = key;
    auto migration = migrations.find(key);
    if (migration != migrations.end()) {
      normalizedKey = migration->second;
    }
    if (normalizedKey != key) {
      mutated = true;
      if (raw.find(normalizedKey) != nullptr) continue;
    }
    auto normalizedValue = normalizeKeybindingValue(value);
    if (!normalizedValue) {
      mutated = true;
      continue;
    }
    entries[normalizedKey] = std::move(*normalizedValue);
  }
  const auto& definitions = keybindingDefinitions();
  for (const auto& [id, definition] : definitions) {
    (void)definition;
    auto it = entries.find(id);
    if (it != entries.end()) {
      ordered.set(id, it->second);
      entries.erase(it);
    }
  }
  for (const auto& [key, value] : entries) {
    ordered.set(key, value);
  }
  if (changed) *changed = mutated;
  return ordered;
}

KeybindingsManager::KeybindingsManager(const Json& userBindings) {
  setUserBindings(userBindings);
}

void KeybindingsManager::setUserBindings(const Json& userBindings) {
  userBindings_ = normalizeKeybindingsConfig(userBindings);
  rebuild();
}

void KeybindingsManager::rebuild() {
  keysById_.clear();
  conflicts_.clear();
  const auto& definitions = keybindingDefinitions();

  std::map<std::string, std::set<std::string>> claims;
  if (userBindings_.isObject()) {
    for (const auto& [id, value] : userBindings_.asObject()) {
      if (definitions.find(id) == definitions.end()) continue;
      for (const auto& key : normalizedKeyList(value)) {
        claims[key].insert(id);
      }
    }
  }
  for (const auto& [key, actions] : claims) {
    if (actions.size() > 1) {
      conflicts_.push_back(
          KeybindingConflict{key, std::vector<std::string>(actions.begin(), actions.end())});
    }
  }

  for (const auto& [id, definition] : definitions) {
    const Json* userValue = userBindings_.find(id);
    if (userValue) {
      keysById_[id] = normalizedKeyList(*userValue);
    } else {
      std::vector<std::string> defaults;
      for (const auto& rawKey : definition.defaultKeys) {
        auto parsed = parseKeyId(rawKey);
        if (parsed &&
            std::find(defaults.begin(), defaults.end(), parsed->normalized) == defaults.end()) {
          defaults.push_back(parsed->normalized);
        }
      }
      keysById_[id] = std::move(defaults);
    }
  }
}

std::vector<std::string> KeybindingsManager::keys(const std::string& action) const {
  auto it = keysById_.find(action);
  if (it == keysById_.end()) return {};
  return it->second;
}

bool KeybindingsManager::matches(const std::string& keyId, const std::string& action) const {
  auto wanted = parseKeyId(keyId);
  if (!wanted) return false;
  for (const auto& key : keys(action)) {
    auto parsed = parseKeyId(key);
    if (!parsed) continue;
    if (parsed->base == wanted->base && parsed->modifiers == wanted->modifiers) return true;
  }
  return false;
}

const KeybindingDefinition* KeybindingsManager::definition(const std::string& action) const {
  const auto& definitions = keybindingDefinitions();
  auto it = definitions.find(action);
  return it == definitions.end() ? nullptr : &it->second;
}

std::vector<KeybindingConflict> KeybindingsManager::conflicts() const {
  return conflicts_;
}

Json KeybindingsManager::resolvedBindings() const {
  Json resolved = Json::object();
  for (const auto& [id, keysValue] : keysById_) {
    if (keysValue.size() == 1) {
      resolved.set(id, Json(keysValue.front()));
    } else {
      Json array = Json::array();
      for (const auto& key : keysValue) array.push(Json(key));
      resolved.set(id, std::move(array));
    }
  }
  return resolved;
}

Json keybindingConflictsToJson(const std::vector<KeybindingConflict>& conflicts) {
  Json result = Json::array();
  for (const auto& conflict : conflicts) {
    Json item = Json::object();
    item.set("key", Json(conflict.key));
    Json actions = Json::array();
    for (const auto& id : conflict.keybindings) actions.push(Json(id));
    item.set("keybindings", std::move(actions));
    result.push(std::move(item));
  }
  return result;
}

}  // namespace pi::runtime::detail
