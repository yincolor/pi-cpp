#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pi/session/session.hpp"

namespace pi::session {

// In-memory prompt history for interactive editors. pi keeps prompt history for
// the active session and seeds it from user messages when a session is loaded;
// this class provides the same navigation semantics without a TUI dependency.
struct PromptHistoryEntry {
  std::string text;
  std::string entryId;
  int64_t timestamp = 0;
};

class PromptHistory {
 public:
  void add(const std::string& text);
  void load(const std::vector<PromptHistoryEntry>& entries);
  void clear();

  const std::vector<PromptHistoryEntry>& entries() const { return entries_; }
  bool empty() const { return entries_.empty(); }
  size_t size() const { return entries_.size(); }

  // Navigation mirrors editor history: reset() returns to the draft line;
  // previous() walks toward older entries, next() toward the draft/newer.
  void resetNavigation();
  bool previous(std::string& current);
  bool next(std::string& current);
  bool navigating() const { return cursor_ >= 0; }

  // Seeds history from the active branch's user messages.
  static PromptHistory fromSession(const SessionStore& store,
                                   const std::optional<std::string>& leafId = std::nullopt);

 private:
  std::vector<PromptHistoryEntry> entries_;
  std::string draft_;
  int64_t cursor_ = -1;
};

}  // namespace pi::session
