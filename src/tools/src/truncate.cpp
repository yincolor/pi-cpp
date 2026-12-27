#include "pi/tools/tools.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace pi::tools {

namespace {

int64_t utf8Length(const std::string& text) { return static_cast<int64_t>(text.size()); }

std::vector<std::string> splitLinesForCounting(const std::string& content) {
  std::vector<std::string> lines;
  if (content.empty()) return lines;
  size_t start = 0;
  while (true) {
    size_t newline = content.find('\n', start);
    if (newline == std::string::npos) {
      lines.push_back(content.substr(start));
      break;
    }
    lines.push_back(content.substr(start, newline - start));
    start = newline + 1;
  }
  if (!content.empty() && content.back() == '\n' && !lines.empty()) {
    lines.pop_back();
  }
  return lines;
}

bool isBlankLine(const std::string& line) {
  for (char c : line) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
  }
  return true;
}

std::string truncateStringToBytesFromEnd(const std::string& str, int maxBytes) {
  if (static_cast<int>(str.size()) <= maxBytes) return str;
  size_t start = str.size() - static_cast<size_t>(std::max(0, maxBytes));
  // Skip UTF-8 continuation bytes so we begin at a code point boundary.
  while (start < str.size() && (static_cast<unsigned char>(str[start]) & 0xC0) == 0x80) {
    ++start;
  }
  return str.substr(start);
}

}  // namespace

std::string formatSize(int64_t bytes) {
  char buffer[64];
  if (bytes < 1024) {
    std::snprintf(buffer, sizeof(buffer), "%lldB", static_cast<long long>(bytes));
  } else if (bytes < 1024LL * 1024LL) {
    std::snprintf(buffer, sizeof(buffer), "%.1fKB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1fMB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  return buffer;
}

TruncationResult truncateHead(const std::string& content, int maxLines, int maxBytes) {
  TruncationResult result;
  result.maxLines = maxLines;
  result.maxBytes = maxBytes;
  result.totalBytes = utf8Length(content);
  const auto lines = splitLinesForCounting(content);
  result.totalLines = static_cast<int64_t>(lines.size());

  if (result.totalLines <= maxLines && result.totalBytes <= maxBytes) {
    result.content = content;
    result.outputLines = result.totalLines;
    result.outputBytes = result.totalBytes;
    return result;
  }

  result.truncated = true;
  if (!lines.empty() && utf8Length(lines[0]) > maxBytes) {
    result.truncatedBy = "bytes";
    result.firstLineExceedsLimit = true;
    return result;
  }

  std::vector<std::string> output;
  int64_t outputBytes = 0;
  std::string truncatedBy = "lines";
  for (size_t i = 0; i < lines.size() && static_cast<int>(i) < maxLines; ++i) {
    const int64_t lineBytes = utf8Length(lines[i]) + (i > 0 ? 1 : 0);
    if (outputBytes + lineBytes > maxBytes) {
      truncatedBy = "bytes";
      break;
    }
    output.push_back(lines[i]);
    outputBytes += lineBytes;
  }
  if (static_cast<int>(output.size()) >= maxLines && outputBytes <= maxBytes) {
    truncatedBy = "lines";
  }
  result.truncatedBy = truncatedBy;
  result.outputLines = static_cast<int64_t>(output.size());
  for (size_t i = 0; i < output.size(); ++i) {
    if (i > 0) result.content += "\n";
    result.content += output[i];
  }
  result.outputBytes = utf8Length(result.content);
  return result;
}

TruncationResult truncateTail(const std::string& content, int maxLines, int maxBytes) {
  TruncationResult result;
  result.maxLines = maxLines;
  result.maxBytes = maxBytes;
  result.totalBytes = utf8Length(content);
  const auto lines = splitLinesForCounting(content);
  result.totalLines = static_cast<int64_t>(lines.size());

  if (result.totalLines <= maxLines && result.totalBytes <= maxBytes) {
    result.content = content;
    result.outputLines = result.totalLines;
    result.outputBytes = result.totalBytes;
    return result;
  }

  result.truncated = true;
  std::vector<std::string> output;
  int64_t outputBytes = 0;
  std::string truncatedBy = "lines";
  bool lastLinePartial = false;

  for (int i = static_cast<int>(lines.size()) - 1; i >= 0 && static_cast<int>(output.size()) < maxLines;
       --i) {
    const std::string& line = lines[static_cast<size_t>(i)];
    const int64_t lineBytes = utf8Length(line) + (!output.empty() ? 1 : 0);
    if (outputBytes + lineBytes > maxBytes) {
      truncatedBy = "bytes";
      const int64_t remainingBytes = maxBytes - outputBytes - (!output.empty() ? 1 : 0);
      bool onlyBlankAfter = !output.empty();
      if (onlyBlankAfter) {
        for (const auto& existing : output) {
          if (!isBlankLine(existing)) {
            onlyBlankAfter = false;
            break;
          }
        }
      }
      if (output.empty() || (!isBlankLine(line) && onlyBlankAfter && remainingBytes > 0)) {
        const std::string partial =
            truncateStringToBytesFromEnd(line, static_cast<int>(std::max<int64_t>(0, remainingBytes)));
        output.insert(output.begin(), partial);
        outputBytes += utf8Length(partial) - (utf8Length(line)) + lineBytes;
        lastLinePartial = true;
      }
      break;
    }
    output.insert(output.begin(), line);
    outputBytes += lineBytes;
  }
  if (static_cast<int>(output.size()) >= maxLines && outputBytes <= maxBytes) {
    truncatedBy = "lines";
  }
  result.truncatedBy = truncatedBy;
  result.lastLinePartial = lastLinePartial;
  result.outputLines = static_cast<int64_t>(output.size());
  for (size_t i = 0; i < output.size(); ++i) {
    if (i > 0) result.content += "\n";
    result.content += output[i];
  }
  result.outputBytes = utf8Length(result.content);
  return result;
}

}  // namespace pi::tools
