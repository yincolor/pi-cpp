#include "internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pi::tools {

using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolResult;
using pi::agent::ToolExecutionContext;
using pi::agent::ToolUpdateCallback;
using pi::ai::ContentBlock;
using pi::ai::Json;
namespace fs = std::filesystem;

namespace {

struct Edit {
  std::string oldText;
  std::string newText;
};

std::string normalizeToLF(std::string text) {
  text = detail::replaceAll(std::move(text), "\r\n", "\n");
  text = detail::replaceAll(std::move(text), "\r", "\n");
  return text;
}

std::string normalizeForFuzzyMatch(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == 0xC2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0xA0) {
      out.push_back(' ');
      i += 2;
      continue;
    }
    if (c == 0xE2 && i + 2 < text.size()) {
      const unsigned char b = static_cast<unsigned char>(text[i + 1]);
      const unsigned char d = static_cast<unsigned char>(text[i + 2]);
      if (b == 0x80) {
        if ((d >= 0x82 && d <= 0x8A) || d == 0xAF) {
          out.push_back(' ');
          i += 3;
          continue;
        }
        if (d >= 0x90 && d <= 0x95) {
          out.push_back('-');
          i += 3;
          continue;
        }
        if (d >= 0x98 && d <= 0x9B) {
          out.push_back('\'');
          i += 3;
          continue;
        }
        if (d >= 0x9C && d <= 0x9F) {
          out.push_back('"');
          i += 3;
          continue;
        }
      } else if (b == 0x81 && d == 0x9F) {
        out.push_back(' ');
        i += 3;
        continue;
      } else if (b == 0x88 && d == 0x92) {
        out.push_back('-');
        i += 3;
        continue;
      }
    }
    if (c == 0xE3 && i + 2 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x80 &&
        static_cast<unsigned char>(text[i + 2]) == 0x80) {
      out.push_back(' ');
      i += 3;
      continue;
    }
    out.push_back(text[i]);
    ++i;
  }
  // Strip trailing whitespace from each line.
  std::string stripped;
  stripped.reserve(out.size());
  size_t lineStart = 0;
  while (lineStart <= out.size()) {
    size_t newline = out.find('\n', lineStart);
    const size_t end = newline == std::string::npos ? out.size() : newline;
    size_t contentEnd = end;
    while (contentEnd > lineStart &&
           std::isspace(static_cast<unsigned char>(out[contentEnd - 1])) && out[contentEnd - 1] != '\n') {
      --contentEnd;
    }
    stripped.append(out, lineStart, contentEnd - lineStart);
    if (newline == std::string::npos) break;
    stripped.push_back('\n');
    lineStart = newline + 1;
  }
  return stripped;
}

std::vector<Edit> parseEdits(const Json& args) {
  std::vector<Edit> edits;

  auto addEdit = [&](const Json& value) {
    if (!value.isObject()) {
      throw std::runtime_error("Invalid edit: expected object with oldText and newText");
    }
    const Json* oldText = value.find("oldText");
    const Json* newText = value.find("newText");
    if (!oldText || !oldText->isString() || !newText || !newText->isString()) {
      throw std::runtime_error("Invalid edit: oldText and newText must be strings");
    }
    edits.push_back(Edit{oldText->asString(), newText->asString()});
  };

  const Json* editsValue = args.find("edits");
  if (editsValue) {
    if (editsValue->isString()) {
      std::string parseError;
      Json parsed = Json::parse(editsValue->asString(), &parseError);
      if (parseError.empty()) {
        if (parsed.isArray()) {
          for (const auto& item : parsed.asArray()) addEdit(item);
        } else if (parsed.isObject()) {
          addEdit(parsed);
        }
      }
    } else if (editsValue->isArray()) {
      for (const auto& item : editsValue->asArray()) addEdit(item);
    } else if (editsValue->isObject()) {
      addEdit(*editsValue);
    }
  }

  const Json* legacyOld = args.find("oldText");
  const Json* legacyNew = args.find("newText");
  if (legacyOld && legacyOld->isString() && legacyNew && legacyNew->isString()) {
    edits.push_back(Edit{legacyOld->asString(), legacyNew->asString()});
  }

  if (edits.empty()) {
    throw std::runtime_error(
        "Edit tool input is invalid. edits must contain at least one replacement.");
  }
  return edits;
}

size_t countOccurrencesFuzzy(const std::string& content, const std::string& oldText) {
  if (oldText.empty()) return 0;
  const std::string fuzzyContent = normalizeForFuzzyMatch(normalizeToLF(content));
  const std::string fuzzyOld = normalizeForFuzzyMatch(normalizeToLF(oldText));
  if (fuzzyOld.empty()) return 0;
  size_t count = 0;
  size_t position = 0;
  while ((position = fuzzyContent.find(fuzzyOld, position)) != std::string::npos) {
    ++count;
    position += fuzzyOld.size();
  }
  return count;
}

struct FuzzyMatchResult {
  bool found = false;
  size_t index = 0;
  size_t matchLength = 0;
  bool usedFuzzyMatch = false;
  std::string contentForReplacement;
};

FuzzyMatchResult fuzzyFindText(const std::string& content, const std::string& oldText) {
  FuzzyMatchResult result;
  const size_t exact = content.find(oldText);
  if (exact != std::string::npos) {
    result.found = true;
    result.index = exact;
    result.matchLength = oldText.size();
    result.contentForReplacement = content;
    return result;
  }
  const std::string fuzzyContent = normalizeForFuzzyMatch(content);
  const std::string fuzzyOld = normalizeForFuzzyMatch(oldText);
  const size_t fuzzyIndex = fuzzyContent.find(fuzzyOld);
  if (fuzzyIndex != std::string::npos) {
    result.found = true;
    result.index = fuzzyIndex;
    result.matchLength = fuzzyOld.size();
    result.usedFuzzyMatch = true;
    result.contentForReplacement = fuzzyContent;
  }
  return result;
}

struct TextReplacement {
  size_t matchIndex = 0;
  size_t matchLength = 0;
  std::string newText;
};

struct MatchedEdit {
  size_t editIndex = 0;
  size_t matchIndex = 0;
  size_t matchLength = 0;
  std::string newText;
};

std::string getLineEndingAt(const std::string& content, size_t offset) {
  size_t lineFeed = content.find('\n', offset);
  if (lineFeed == std::string::npos) {
    if (offset == 0) {
      lineFeed = content.find('\n');
    } else {
      lineFeed = content.rfind('\n', offset);
    }
  }
  if (lineFeed == std::string::npos) {
    return content.find('\r') != std::string::npos ? "\r" : "\n";
  }
  return lineFeed > 0 && content[lineFeed - 1] == '\r' ? "\r\n" : "\n";
}

std::string applyReplacementsToOriginal(const std::string& originalContent,
                                        const std::vector<TextReplacement>& replacements) {
  size_t crlfBefore = 0;
  size_t nextCrlf = originalContent.find("\r\n");
  auto toOriginal = [&](size_t offset) {
    while (nextCrlf != std::string::npos && nextCrlf - crlfBefore < offset) {
      ++crlfBefore;
      nextCrlf = originalContent.find("\r\n", nextCrlf + 2);
    }
    return offset + crlfBefore;
  };
  std::string output;
  bool endsWithCr = false;
  auto push = [&](const std::string& part) {
    if (part.empty()) return;
    if (endsWithCr && part[0] == '\n') output.push_back('\n');
    output += part;
    endsWithCr = part.back() == '\r';
  };
  size_t position = 0;
  for (const auto& replacement : replacements) {
    const size_t start = toOriginal(replacement.matchIndex);
    push(originalContent.substr(position, start - position));
    const std::string ending = getLineEndingAt(originalContent, start);
    std::string newText = replacement.newText;
    if (ending != "\n") {
      std::string converted;
      converted.reserve(newText.size());
      for (size_t i = 0; i < newText.size(); ++i) {
        if (newText[i] == '\n') converted += ending;
        else converted.push_back(newText[i]);
      }
      newText = std::move(converted);
    }
    push(newText);
    position = toOriginal(replacement.matchIndex + replacement.matchLength);
  }
  push(originalContent.substr(position));
  return output;
}

std::vector<std::string> splitLinesWithEndings(const std::string& content) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (start < content.size()) {
    const size_t newline = content.find('\n', start);
    if (newline == std::string::npos) {
      lines.push_back(content.substr(start));
      break;
    }
    lines.push_back(content.substr(start, newline - start + 1));
    start = newline + 1;
  }
  return lines;
}

struct LineSpan {
  size_t start = 0;
  size_t end = 0;
};

std::vector<LineSpan> getLineSpans(const std::string& content) {
  std::vector<LineSpan> spans;
  size_t offset = 0;
  for (const auto& line : splitLinesWithEndings(content)) {
    spans.push_back(LineSpan{offset, offset + line.size()});
    offset += line.size();
  }
  return spans;
}

std::string applyReplacements(const std::string& content,
                              const std::vector<TextReplacement>& replacements, size_t offset = 0) {
  std::string result = content;
  for (auto it = replacements.rbegin(); it != replacements.rend(); ++it) {
    const size_t matchIndex = it->matchIndex - offset;
    if (matchIndex > result.size() || matchIndex + it->matchLength > result.size()) continue;
    result.replace(matchIndex, it->matchLength, it->newText);
  }
  return result;
}

std::vector<TextReplacement> widenReplacementsToLines(
    const std::string& originalContent, const std::string& baseContent,
    const std::vector<MatchedEdit>& replacements) {
  const auto originalLines = getLineSpans(originalContent);
  const auto baseLines = getLineSpans(baseContent);
  if (originalLines.size() != baseLines.size()) {
    throw std::runtime_error(
        "Cannot preserve unchanged lines because the base content has a different line count.");
  }
  struct Group {
    size_t startLine = 0;
    size_t endLine = 0;  // exclusive
    std::vector<TextReplacement> replacements;
  };
  std::vector<MatchedEdit> sorted = replacements;
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
    return a.matchIndex < b.matchIndex;
  });
  std::vector<Group> groups;
  for (const auto& replacement : sorted) {
    const size_t replacementStart = replacement.matchIndex;
    const size_t replacementEnd = replacement.matchIndex + replacement.matchLength;
    size_t startLine = baseLines.size();
    for (size_t i = 0; i < baseLines.size(); ++i) {
      if (replacementStart >= baseLines[i].start && replacementStart < baseLines[i].end) {
        startLine = i;
        break;
      }
    }
    if (startLine == baseLines.size()) {
      throw std::runtime_error("Replacement range is outside the base content.");
    }
    size_t endLine = startLine;
    while (endLine < baseLines.size() && baseLines[endLine].end < replacementEnd) ++endLine;
    if (endLine >= baseLines.size()) {
      throw std::runtime_error("Replacement range is outside the base content.");
    }
    ++endLine;
    if (!groups.empty() && startLine < groups.back().endLine) {
      groups.back().endLine = std::max(groups.back().endLine, endLine);
      groups.back().replacements.push_back(
          TextReplacement{replacement.matchIndex, replacement.matchLength, replacement.newText});
    } else {
      Group group;
      group.startLine = startLine;
      group.endLine = endLine;
      group.replacements.push_back(
          TextReplacement{replacement.matchIndex, replacement.matchLength, replacement.newText});
      groups.push_back(std::move(group));
    }
  }
  std::vector<TextReplacement> out;
  for (const auto& group : groups) {
    const size_t groupStartOffset = baseLines[group.startLine].start;
    const size_t groupEndOffset = baseLines[group.endLine - 1].end;
    const size_t originalStart = originalLines[group.startLine].start;
    out.push_back(TextReplacement{
        originalStart,
        originalLines[group.endLine - 1].end - originalStart,
        applyReplacements(baseContent.substr(groupStartOffset, groupEndOffset - groupStartOffset),
                          group.replacements, groupStartOffset),
    });
  }
  return out;
}

struct DiffPart {
  enum class Kind { Same, Removed, Added };
  Kind kind = Kind::Same;
  std::vector<std::string> lines;
};

std::vector<DiffPart> diffLinesText(const std::string& oldContent,
                                    const std::string& newContent) {
  const auto oldLines = splitLinesWithEndings(oldContent);
  const auto newLines = splitLinesWithEndings(newContent);
  size_t prefix = 0;
  while (prefix < oldLines.size() && prefix < newLines.size() &&
         oldLines[prefix] == newLines[prefix]) {
    ++prefix;
  }
  size_t suffix = 0;
  while (suffix < oldLines.size() - prefix && suffix < newLines.size() - prefix &&
         oldLines[oldLines.size() - 1 - suffix] == newLines[newLines.size() - 1 - suffix]) {
    ++suffix;
  }
  auto toDisplay = [](const std::vector<std::string>& lines, size_t begin, size_t end) {
    std::vector<std::string> out;
    for (size_t i = begin; i < end; ++i) {
      std::string line = lines[i];
      if (!line.empty() && line.back() == '\n') line.pop_back();
      if (!line.empty() && line.back() == '\r') line.pop_back();
      out.push_back(std::move(line));
    }
    return out;
  };
  std::vector<DiffPart> parts;
  auto pushPart = [&](DiffPart::Kind kind, const std::vector<std::string>& lines) {
    if (lines.empty()) return;
    if (!parts.empty() && parts.back().kind == kind) {
      parts.back().lines.insert(parts.back().lines.end(), lines.begin(), lines.end());
    } else {
      parts.push_back(DiffPart{kind, lines});
    }
  };
  if (prefix > 0) pushPart(DiffPart::Kind::Same, toDisplay(oldLines, 0, prefix));

  const size_t oldMidBegin = prefix;
  const size_t oldMidEnd = oldLines.size() - suffix;
  const size_t newMidBegin = prefix;
  const size_t newMidEnd = newLines.size() - suffix;
  const size_t n = oldMidEnd - oldMidBegin;
  const size_t m = newMidEnd - newMidBegin;
  std::vector<std::vector<int>> lcs(n + 1, std::vector<int>(m + 1, 0));
  for (size_t i = n; i-- > 0;) {
    for (size_t j = m; j-- > 0;) {
      if (oldLines[oldMidBegin + i] == newLines[newMidBegin + j]) {
        lcs[i][j] = lcs[i + 1][j + 1] + 1;
      } else {
        lcs[i][j] = std::max(lcs[i + 1][j], lcs[i][j + 1]);
      }
    }
  }
  std::vector<std::string> removed;
  std::vector<std::string> added;
  std::vector<std::string> same;
  auto flushSame = [&]() {
    if (!same.empty()) {
      pushPart(DiffPart::Kind::Same, same);
      same.clear();
    }
  };
  auto flushChanges = [&]() {
    if (!removed.empty() || !added.empty()) {
      pushPart(DiffPart::Kind::Removed, removed);
      pushPart(DiffPart::Kind::Added, added);
      removed.clear();
      added.clear();
    }
  };
  size_t i = 0;
  size_t j = 0;
  while (i < n || j < m) {
    if (i < n && j < m && oldLines[oldMidBegin + i] == newLines[newMidBegin + j]) {
      flushChanges();
      std::string line = oldLines[oldMidBegin + i];
      if (!line.empty() && line.back() == '\n') line.pop_back();
      if (!line.empty() && line.back() == '\r') line.pop_back();
      same.push_back(std::move(line));
      ++i;
      ++j;
    } else if (j < m && (i >= n || lcs[i][j + 1] >= lcs[i + 1][j])) {
      flushSame();
      std::string line = newLines[newMidBegin + j];
      if (!line.empty() && line.back() == '\n') line.pop_back();
      if (!line.empty() && line.back() == '\r') line.pop_back();
      added.push_back(std::move(line));
      ++j;
    } else {
      flushSame();
      std::string line = oldLines[oldMidBegin + i];
      if (!line.empty() && line.back() == '\n') line.pop_back();
      if (!line.empty() && line.back() == '\r') line.pop_back();
      removed.push_back(std::move(line));
      ++i;
    }
  }
  flushSame();
  flushChanges();
  if (suffix > 0) {
    pushPart(DiffPart::Kind::Same, toDisplay(oldLines, oldMidEnd, oldLines.size()));
  }
  return parts;
}

std::string padLeft(const std::string& value, size_t width) {
  if (value.size() >= width) return value;
  return std::string(width - value.size(), ' ') + value;
}

std::string formatDisplayDiff(const std::vector<DiffPart>& parts, size_t oldStartLine,
                              size_t newStartLine, size_t lineNumWidth, int contextLines,
                              int64_t* firstChangedLine) {
  std::vector<std::string> output;
  size_t oldLineNum = oldStartLine;
  size_t newLineNum = newStartLine;
  bool lastWasChange = false;
  bool firstSet = false;
  const std::string skipMarker =
      " " + std::string(lineNumWidth, ' ') + " ...";
  for (size_t i = 0; i < parts.size(); ++i) {
    const auto& part = parts[i];
    if (part.kind == DiffPart::Kind::Added || part.kind == DiffPart::Kind::Removed) {
      if (!firstSet) {
        if (firstChangedLine) *firstChangedLine = static_cast<int64_t>(newLineNum);
        firstSet = true;
      }
      for (const auto& line : part.lines) {
        if (part.kind == DiffPart::Kind::Added) {
          output.push_back("+" + padLeft(std::to_string(newLineNum), lineNumWidth) + " " + line);
          ++newLineNum;
        } else {
          output.push_back("-" + padLeft(std::to_string(oldLineNum), lineNumWidth) + " " + line);
          ++oldLineNum;
        }
      }
      lastWasChange = true;
      continue;
    }
    const bool nextIsChange = i + 1 < parts.size() &&
                              (parts[i + 1].kind == DiffPart::Kind::Added ||
                               parts[i + 1].kind == DiffPart::Kind::Removed);
    const bool hasLeadingChange = lastWasChange;
    const bool hasTrailingChange = nextIsChange;
    const size_t count = part.lines.size();
    auto emitContext = [&](const std::string& line) {
      output.push_back(" " + padLeft(std::to_string(oldLineNum), lineNumWidth) + " " + line);
      ++oldLineNum;
      ++newLineNum;
    };
    if (hasLeadingChange && hasTrailingChange) {
      if (count <= static_cast<size_t>(contextLines * 2)) {
        for (const auto& line : part.lines) emitContext(line);
      } else {
        for (int k = 0; k < contextLines; ++k) emitContext(part.lines[static_cast<size_t>(k)]);
        const size_t skipped = count - static_cast<size_t>(contextLines * 2);
        output.push_back(skipMarker);
        oldLineNum += skipped;
        newLineNum += skipped;
        for (size_t k = count - static_cast<size_t>(contextLines); k < count; ++k) {
          emitContext(part.lines[k]);
        }
      }
    } else if (hasLeadingChange) {
      const size_t shown = std::min(part.lines.size(), static_cast<size_t>(contextLines));
      for (size_t k = 0; k < shown; ++k) emitContext(part.lines[k]);
      if (count > shown) {
        output.push_back(skipMarker);
        oldLineNum += count - shown;
        newLineNum += count - shown;
      }
    } else if (hasTrailingChange) {
      const size_t skipped =
          part.lines.size() > static_cast<size_t>(contextLines)
              ? part.lines.size() - static_cast<size_t>(contextLines)
              : 0;
      if (skipped > 0) {
        output.push_back(skipMarker);
        oldLineNum += skipped;
        newLineNum += skipped;
      }
      for (size_t k = skipped; k < count; ++k) emitContext(part.lines[k]);
    } else {
      oldLineNum += count;
      newLineNum += count;
    }
    lastWasChange = false;
  }
  std::string joined;
  for (size_t i = 0; i < output.size(); ++i) {
    if (i > 0) joined.push_back('\n');
    joined += output[i];
  }
  return joined;
}

std::string generateUnifiedPatch(const std::string& path, const std::string& oldContent,
                                 const std::string& newContent, int contextLines) {
  const auto parts = diffLinesText(oldContent, newContent);
  struct Op {
    char kind = ' ';
    std::string line;
  };
  std::vector<Op> ops;
  for (const auto& part : parts) {
    for (const auto& line : part.lines) {
      if (part.kind == DiffPart::Kind::Same) ops.push_back(Op{' ', line});
      else if (part.kind == DiffPart::Kind::Removed) ops.push_back(Op{'-', line});
      else ops.push_back(Op{'+', line});
    }
  }
  std::string patch = "--- " + path + "\n+++ " + path + "\n";
  const int n = static_cast<int>(ops.size());
  std::vector<std::pair<int, int>> ranges;
  for (int i = 0; i < n; ++i) {
    if (ops[static_cast<size_t>(i)].kind == ' ') continue;
    const int start = std::max(0, i - contextLines);
    const int end = std::min(n, i + contextLines + 1);
    if (!ranges.empty() && start <= ranges.back().second) {
      ranges.back().second = std::max(ranges.back().second, end);
    } else {
      ranges.push_back({start, end});
    }
  }
  for (const auto& range : ranges) {
    size_t oldBefore = 0;
    size_t newBefore = 0;
    for (int k = 0; k < range.first; ++k) {
      if (ops[static_cast<size_t>(k)].kind != '+') ++oldBefore;
      if (ops[static_cast<size_t>(k)].kind != '-') ++newBefore;
    }
    size_t oldCount = 0;
    size_t newCount = 0;
    for (int k = range.first; k < range.second; ++k) {
      if (ops[static_cast<size_t>(k)].kind != '+') ++oldCount;
      if (ops[static_cast<size_t>(k)].kind != '-') ++newCount;
    }
    const size_t oldStart = oldCount == 0 ? oldBefore : oldBefore + 1;
    const size_t newStart = newCount == 0 ? newBefore : newBefore + 1;
    patch += "@@ -" + std::to_string(oldStart) + "," + std::to_string(oldCount) + " +" +
             std::to_string(newStart) + "," + std::to_string(newCount) + " @@\n";
    for (int k = range.first; k < range.second; ++k) {
      const auto& op = ops[static_cast<size_t>(k)];
      patch.push_back(op.kind);
      patch += op.line;
      patch.push_back('\n');
    }
  }
  return patch;
}

struct EditDiff {
  std::string diff;
  std::string patch;
  int64_t firstChangedLine = -1;
};

size_t countLines(const std::string& content) {
  return static_cast<size_t>(std::count(content.begin(), content.end(), '\n')) + 1;
}

EditDiff generateEditDiff(const std::string& path, const std::string& baseContent,
                          const std::string& newContent) {
  EditDiff result;
  const auto parts = diffLinesText(baseContent, newContent);
  const size_t maxLines = std::max(countLines(baseContent), countLines(newContent));
  const size_t lineNumWidth = std::to_string(maxLines).size();
  int64_t firstChanged = -1;
  result.diff =
      formatDisplayDiff(parts, 1, 1, lineNumWidth, 4, &firstChanged);
  result.firstChangedLine = firstChanged;
  result.patch = generateUnifiedPatch(path, baseContent, newContent, 4);
  return result;
}

std::string errorNotFound(const std::string& path, size_t editIndex, size_t total) {
  if (total == 1) {
    return "Could not find the exact text in " + path +
           ". The old text must match exactly including all whitespace and newlines.";
  }
  return "Could not find edits[" + std::to_string(editIndex) + "] in " + path +
         ". The oldText must match exactly including all whitespace and newlines.";
}

std::string errorDuplicate(const std::string& path, size_t editIndex, size_t total,
                           size_t occurrences) {
  if (total == 1) {
    return "Found " + std::to_string(occurrences) + " occurrences of the text in " + path +
           ". The text must be unique. Please provide more context to make it unique.";
  }
  return "Found " + std::to_string(occurrences) + " occurrences of edits[" +
         std::to_string(editIndex) + "] in " + path +
         ". Each oldText must be unique. Please provide more context to make it unique.";
}

std::string errorEmpty(const std::string& path, size_t editIndex, size_t total) {
  if (total == 1) return "oldText must not be empty in " + path + ".";
  return "edits[" + std::to_string(editIndex) + "].oldText must not be empty in " + path + ".";
}

std::string errorNoChange(const std::string& path, size_t total) {
  if (total == 1) {
    return "No changes made to " + path +
           ". The replacement produced identical content. This might indicate an issue with "
           "special characters or the text not existing as expected.";
  }
  return "No changes made to " + path + ". The replacements produced identical content.";
}

class EditTool : public Tool {
 public:
  explicit EditTool(fs::path cwd) : cwd_(std::move(cwd)) {}

  std::string name() const override { return "edit"; }
  std::string promptSnippet() const override {
    return "Make precise file edits with exact text replacement, including multiple disjoint edits in one call";
  }
  std::vector<std::string> promptGuidelines() const override {
    return {
        "Use edit for targeted changes. Batch changes to one file in a single call.",
        "Each edits[].oldText must exactly and uniquely match the original file. Keep matches short and non-overlapping; merge nearby changes without including large unchanged regions.",
    };
  }
  std::string description() const override {
    return "Edit a single file using exact text replacement. Every edits[].oldText must match a "
           "unique, non-overlapping region of the original file. If two changes affect the same "
           "block or nearby lines, merge them into one edit instead of emitting overlapping edits. "
           "Do not include large unchanged regions just to connect distant changes.";
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"path":{"type":"string","description":"Path to the file to edit (relative or absolute)"},"edits":{"type":"array","description":"One or more targeted replacements. Each edit is matched against the original file, not incrementally. Do not include overlapping or nested edits. If two changes touch the same block or nearby lines, merge them into one edit instead.","items":{"type":"object","properties":{"oldText":{"type":"string","description":"Exact text for one targeted replacement. It must be unique in the original file and must not overlap with any other edits[].oldText in the same call."},"newText":{"type":"string","description":"Replacement text for this targeted edit."}},"required":["oldText","newText"]}}},"required":["path","edits"]})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&, const ToolExecutionContext& context) override {
    detail::checkCancelled(cancel);
    const std::string inputPath = detail::requireString(args, "path");
    const auto edits = parseEdits(args);
    const fs::path effectiveCwd = context.cwd.empty() ? cwd_ : context.cwd;
    std::string shownPath = inputPath;
    const fs::path absPath = detail::findExistingPath(inputPath, effectiveCwd, &shownPath);

    std::string rawContent;
    try {
      rawContent = detail::readFileBytes(absPath);
    } catch (const std::exception& error) {
      throw std::runtime_error("Could not edit file: " + shownPath + ". " + error.what() + ".");
    }
    detail::checkCancelled(cancel);

    std::string bom;
    std::string content = rawContent;
    if (content.size() >= 3 && static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
      bom = content.substr(0, 3);
      content.erase(0, 3);
    }

    const std::string normalized = normalizeToLF(content);
    std::vector<Edit> normalizedEdits;
    normalizedEdits.reserve(edits.size());
    for (size_t i = 0; i < edits.size(); ++i) {
      Edit edit;
      edit.oldText = normalizeToLF(edits[i].oldText);
      edit.newText = normalizeToLF(edits[i].newText);
      if (edit.oldText.empty()) {
        throw std::runtime_error(errorEmpty(shownPath, i, edits.size()));
      }
      normalizedEdits.push_back(std::move(edit));
    }

    bool usedFuzzy = false;
    for (const auto& edit : normalizedEdits) {
      const auto match = fuzzyFindText(normalized, edit.oldText);
      if (match.found && match.usedFuzzyMatch) {
        usedFuzzy = true;
        break;
      }
    }
    const std::string replacementBase =
        usedFuzzy ? normalizeForFuzzyMatch(normalized) : normalized;

    std::vector<MatchedEdit> matched;
    for (size_t i = 0; i < normalizedEdits.size(); ++i) {
      const auto& edit = normalizedEdits[i];
      const auto match = fuzzyFindText(replacementBase, edit.oldText);
      if (!match.found) {
        throw std::runtime_error(errorNotFound(shownPath, i, normalizedEdits.size()));
      }
      const size_t occurrences = countOccurrencesFuzzy(replacementBase, edit.oldText);
      if (occurrences > 1) {
        throw std::runtime_error(
            errorDuplicate(shownPath, i, normalizedEdits.size(), occurrences));
      }
      matched.push_back(MatchedEdit{i, match.index, match.matchLength, edit.newText});
    }
    std::sort(matched.begin(), matched.end(), [](const auto& a, const auto& b) {
      return a.matchIndex < b.matchIndex;
    });
    for (size_t i = 1; i < matched.size(); ++i) {
      const auto& previous = matched[i - 1];
      const auto& current = matched[i];
      if (previous.matchIndex + previous.matchLength > current.matchIndex) {
        throw std::runtime_error("edits[" + std::to_string(previous.editIndex) +
                                 "] and edits[" + std::to_string(current.editIndex) +
                                 "] overlap in " + shownPath +
                                 ". Merge them into one edit or target disjoint regions.");
      }
    }

    std::vector<TextReplacement> replacements;
    if (usedFuzzy) {
      replacements = widenReplacementsToLines(normalized, replacementBase, matched);
    } else {
      for (const auto& item : matched) {
        replacements.push_back(TextReplacement{item.matchIndex, item.matchLength, item.newText});
      }
    }
    const std::string newContent = applyReplacements(normalized, replacements);
    if (newContent == normalized) {
      throw std::runtime_error(errorNoChange(shownPath, normalizedEdits.size()));
    }

    const EditDiff diff = generateEditDiff(shownPath, normalized, newContent);
    detail::checkCancelled(cancel);
    const std::string finalContent =
        content == normalized ? newContent : applyReplacementsToOriginal(content, replacements);
    detail::writeFileBytes(absPath, bom + finalContent);
    detail::checkCancelled(cancel);

    ToolResult result;
    result.content.push_back(ContentBlock::makeText(
        "Successfully replaced " + std::to_string(edits.size()) + " block(s) in " + shownPath + "."));
    Json details = Json::object();
    details.set("diff", diff.diff);
    details.set("patch", diff.patch);
    if (diff.firstChangedLine >= 0) details.set("firstChangedLine", diff.firstChangedLine);
    result.details = std::move(details);
    return result;
  }

 private:
  fs::path cwd_;
};

}  // namespace

std::shared_ptr<pi::agent::Tool> createEditTool(std::filesystem::path cwd) {
  return std::make_shared<EditTool>(std::move(cwd));
}

}  // namespace pi::tools
