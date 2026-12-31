#pragma once

#include <algorithm>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace pi::runtime::detail {

struct ChangelogEntry {
  std::string version;
  std::string markdown;
};

struct SemanticVersion {
  int major = 0;
  int minor = 0;
  int patch = 0;
};

inline std::optional<SemanticVersion> parseChangelogVersion(const std::string& value) {
  static const std::regex re("^v?(\\d+)\\.(\\d+)\\.(\\d+)");
  std::smatch match;
  if (!std::regex_search(value, match, re)) return std::nullopt;
  try {
    return SemanticVersion{std::stoi(match[1].str()), std::stoi(match[2].str()),
                           std::stoi(match[3].str())};
  } catch (...) {
    return std::nullopt;
  }
}

inline bool isVersionNewer(const std::string& candidate, const std::string& baseline) {
  const auto a = parseChangelogVersion(candidate);
  const auto b = parseChangelogVersion(baseline);
  if (!a || !b) return false;
  return std::tie(a->major, a->minor, a->patch) > std::tie(b->major, b->minor, b->patch);
}

inline std::vector<ChangelogEntry> parseChangelogEntries(const std::string& markdown) {
  std::vector<ChangelogEntry> entries;
  std::istringstream stream(markdown);
  std::string line;
  std::string version;
  std::string content;
  bool inEntry = false;
  const std::regex headingRe("^##\\s+\\[?(\\d+)\\.(\\d+)\\.(\\d+)\\]?");
  auto flush = [&]() {
    if (inEntry && !content.empty()) {
      while (!content.empty() && (content.back() == '\n' || content.back() == '\r')) {
        content.pop_back();
      }
      entries.push_back({version, content});
    }
    content.clear();
  };
  while (std::getline(stream, line)) {
    if (line.rfind("## ", 0) == 0) {
      flush();
      std::smatch match;
      if (std::regex_search(line, match, headingRe)) {
        version = match[1].str() + "." + match[2].str() + "." + match[3].str();
        inEntry = true;
        content = line;
      } else {
        inEntry = false;
      }
    } else if (inEntry) {
      content += line + "\n";
    }
  }
  flush();
  return entries;
}

inline std::vector<ChangelogEntry> newerChangelogEntries(
    const std::vector<ChangelogEntry>& entries, const std::string& lastVersion) {
  std::vector<ChangelogEntry> result;
  for (const auto& entry : entries) {
    if (isVersionNewer(entry.version, lastVersion)) result.push_back(entry);
  }
  return result;
}

inline std::string renderChangelogMarkdown(const std::vector<ChangelogEntry>& entries,
                                           bool descending = true) {
  std::string out;
  if (descending) {
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
      if (!out.empty()) out += "\n\n";
      out += it->markdown;
    }
  } else {
    for (const auto& entry : entries) {
      if (!out.empty()) out += "\n\n";
      out += entry.markdown;
    }
  }
  return out;
}

inline std::string renderAllChangelog(const std::string& markdown,
                                      const std::string& emptyText = "No changelog entries found.") {
  const auto entries = parseChangelogEntries(markdown);
  if (entries.empty()) return emptyText;
  return std::string("What's New\n\n") + renderChangelogMarkdown(entries, true);
}

}  // namespace pi::runtime::detail
