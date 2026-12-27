#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "pi/session/prompt_history.hpp"

namespace pi::runtime::detail {

// Load persistent prompt history from JSONL ({text,timestamp,cwd} per line).
// Malformed lines are skipped and reported via diagnostics when provided.
// Duplicate texts keep their latest occurrence; only the newest maxEntries
// entries are retained.
bool loadPromptHistoryFile(const std::filesystem::path& path,
                           pi::session::PromptHistory* history,
                           size_t maxEntries = 1000,
                           std::vector<std::string>* diagnostics = nullptr);

// Record a prompt into persistent history under a directory lock:
// dedupe by text (move latest to end), trim to maxEntries, atomic replace.
bool appendPromptHistoryFile(const std::filesystem::path& path, const std::string& text,
                             const std::string& cwd, size_t maxEntries = 1000,
                             std::string* error = nullptr);

}  // namespace pi::runtime::detail
