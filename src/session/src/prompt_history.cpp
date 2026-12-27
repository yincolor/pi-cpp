#include "pi/session/prompt_history.hpp"

#include <algorithm>

namespace pi::session {

void PromptHistory::add(const std::string& text) {
  if (text.empty()) return;
  PromptHistoryEntry entry;
  entry.text = text;
  if (!entries_.empty() && entries_.back().text == text) {
    resetNavigation();
    return;
  }
  entries_.push_back(std::move(entry));
  resetNavigation();
}

void PromptHistory::load(const std::vector<PromptHistoryEntry>& entries) {
  entries_ = entries;
  resetNavigation();
}

void PromptHistory::clear() {
  entries_.clear();
  draft_.clear();
  cursor_ = -1;
}

void PromptHistory::resetNavigation() {
  cursor_ = -1;
  draft_.clear();
}

bool PromptHistory::previous(std::string& current) {
  if (entries_.empty()) return false;
  if (cursor_ < 0) {
    draft_ = current;
    cursor_ = static_cast<int64_t>(entries_.size()) - 1;
  } else if (cursor_ > 0) {
    --cursor_;
  } else {
    return false;
  }
  current = entries_[static_cast<size_t>(cursor_)].text;
  return true;
}

bool PromptHistory::next(std::string& current) {
  if (cursor_ < 0) return false;
  if (cursor_ + 1 < static_cast<int64_t>(entries_.size())) {
    ++cursor_;
    current = entries_[static_cast<size_t>(cursor_)].text;
    return true;
  }
  cursor_ = -1;
  current = draft_;
  return true;
}

PromptHistory PromptHistory::fromSession(const SessionStore& store,
                                         const std::optional<std::string>& leafId) {
  PromptHistory history;
  const std::optional<std::string>& activeLeaf = leafId ? leafId : store.leafId();
  if (!activeLeaf) return history;
  std::vector<PromptHistoryEntry> entries;
  for (const auto* entry : store.pathTo(activeLeaf)) {
    if (!entry || !entry->isMessage() || entry->messageRole() != "user") continue;
    const std::string text = entry->text();
    if (text.empty()) continue;
    PromptHistoryEntry item;
    item.text = text;
    item.entryId = entry->id;
    item.timestamp = 0;
    if (const pi::ai::Json* ts = entry->message() ? entry->message()->find("timestamp") : nullptr) {
      if (ts->isNumber()) item.timestamp = ts->asInt();
    }
    entries.push_back(std::move(item));
  }
  history.entries_ = std::move(entries);
  return history;
}

}  // namespace pi::session
