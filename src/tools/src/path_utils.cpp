#include "internal.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>

namespace pi::tools::detail {

using pi::agent::CancelToken;

void checkCancelled(CancelToken& cancel) {
  if (cancel.isCancelled()) throw std::runtime_error("Operation aborted");
}

fs::path resolveToCwd(const std::string& path, const fs::path& cwd) {
  fs::path input(path);
  fs::path combined = input.is_absolute() ? input : (cwd / input);
  std::error_code ec;
  fs::path normalized = fs::weakly_canonical(combined, ec);
  if (ec) normalized = combined.lexically_normal();
  return normalized;
}

namespace {

bool isUnicodeSpaceAt(const std::string& value, size_t pos, size_t& length) {
  static const char* sequences[] = {"\xC2\xA0", "\xE2\x80\x82", "\xE2\x80\x83",
                                    "\xE2\x80\x84", "\xE2\x80\x85", "\xE2\x80\x86",
                                    "\xE2\x80\x87", "\xE2\x80\x88", "\xE2\x80\x89",
                                    "\xE2\x80\x8A", "\xE2\x80\xAF", "\xE2\x81\x9F",
                                    "\xE3\x80\x80"};
  static const size_t lengths[] = {2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3};
  for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
    if (value.size() >= pos + lengths[i] && value.compare(pos, lengths[i], sequences[i]) == 0) {
      length = lengths[i];
      return true;
    }
  }
  return false;
}

std::string replaceUnicodeSpacesWithAscii(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size();) {
    size_t length = 0;
    if (isUnicodeSpaceAt(value, i, length)) {
      out.push_back(' ');
      i += length;
    } else {
      out.push_back(value[i++]);
    }
  }
  return out;
}

std::string replaceScreenshotNarrowSpaces(std::string value) {
  // Turn " (AM|PM)." into " AM." / " PM." (macOS screenshot spellings).
  const std::string narrow = "\xE2\x80\xAF";
  static const char* suffixes[] = {" AM.", " am.", " PM.", " pm.",
                                   " AM", " am", " PM", " pm"};
  for (const char* suffix : suffixes) {
    const std::string needle(suffix);
    size_t pos = 0;
    while ((pos = value.find(needle, pos)) != std::string::npos) {
      const bool period = needle.back() == '.';
      const std::string ampm = needle.substr(1, 2);
      std::string replacement = narrow + ampm + (period ? "." : "");
      value.replace(pos, needle.size(), replacement);
      pos += replacement.size();
    }
  }
  return value;
}

std::string replaceApostrophes(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    if (c == '\'') out += "\xE2\x80\x99";
    else out.push_back(c);
  }
  return out;
}

void appendUnique(std::vector<std::string>& out, const std::string& value) {
  if (std::find(out.begin(), out.end(), value) == out.end()) out.push_back(value);
}

std::vector<std::string> pathSpellings(const std::string& input) {
  std::vector<std::string> variants;
  variants.push_back(input);
  variants.push_back(replaceScreenshotNarrowSpaces(input));
  variants.push_back(replaceApostrophes(input));
  variants.push_back(replaceApostrophes(replaceScreenshotNarrowSpaces(input)));
  std::vector<std::string> out;
  for (const auto& value : variants) appendUnique(out, value);
  const std::string asciiSpaces = replaceUnicodeSpacesWithAscii(input);
  if (asciiSpaces != input) {
    appendUnique(out, asciiSpaces);
    appendUnique(out, replaceScreenshotNarrowSpaces(asciiSpaces));
    appendUnique(out, replaceApostrophes(asciiSpaces));
  }
  return out;
}

}  // namespace

fs::path findExistingPath(const std::string& path, const fs::path& cwd, std::string* spelling) {
  for (const auto& candidate : pathSpellings(path)) {
    fs::path absolute = resolveToCwd(candidate, cwd);
    std::error_code ec;
    const auto status = fs::symlink_status(absolute, ec);
    if (!ec && status.type() != fs::file_type::not_found) {
      if (spelling) *spelling = candidate;
      return absolute;
    }
    if (ec && ec != std::errc::no_such_file_or_directory && ec != std::errc::not_a_directory) {
      if (spelling) *spelling = candidate;
      return absolute;
    }
  }
  if (spelling) *spelling = path;
  return resolveToCwd(path, cwd);
}

std::string readFileBytes(const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    throw std::runtime_error("Could not read file: " + path.string() +
                             ". No such file or directory");
  }
  if (fs::is_directory(path, ec)) {
    throw std::runtime_error("Could not read file: " + path.string() + ". Is a directory");
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    throw std::runtime_error("Could not read file: " + path.string() + ". " +
                             std::strerror(errno));
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  if (!in.good() && !in.eof()) {
    throw std::runtime_error("Could not read file: " + path.string());
  }
  return buffer.str();
}

void writeFileBytes(const fs::path& path, const std::string& content) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("Could not write file: " + path.string() + ". " +
                             std::strerror(errno));
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.flush();
  if (!out) {
    throw std::runtime_error("Could not write file: " + path.string());
  }
}

std::string requireString(const Json& args, const char* key) {
  if (!args.isObject()) throw std::runtime_error("Tool arguments must be a JSON object");
  const Json* value = args.find(key);
  if (!value || !value->isString()) {
    throw std::runtime_error(std::string("Invalid arguments: '") + key + "' must be a string");
  }
  return value->asString();
}

std::optional<std::string> optionalString(const Json& args, const char* key) {
  const Json* value = args.find(key);
  if (!value || value->isNull()) return std::nullopt;
  if (!value->isString()) {
    throw std::runtime_error(std::string("Invalid arguments: '") + key + "' must be a string");
  }
  return value->asString();
}

std::optional<double> optionalNumber(const Json& args, const char* key) {
  const Json* value = args.find(key);
  if (!value || value->isNull()) return std::nullopt;
  if (!value->isNumber()) {
    throw std::runtime_error(std::string("Invalid arguments: '") + key + "' must be a number");
  }
  return value->asDouble();
}

std::optional<bool> optionalBool(const Json& args, const char* key) {
  const Json* value = args.find(key);
  if (!value || value->isNull()) return std::nullopt;
  if (!value->isBool()) {
    throw std::runtime_error(std::string("Invalid arguments: '") + key + "' must be a boolean");
  }
  return value->asBool();
}

int64_t effectiveLimit(const Json& args, const char* key, int64_t defaultValue) {
  auto value = optionalNumber(args, key);
  if (!value) return defaultValue;
  double limited = std::floor(*value);
  if (!std::isfinite(limited) || limited < 1) return 1;
  return static_cast<int64_t>(limited);
}

Json truncationToJson(const TruncationResult& truncation) {
  Json out = Json::object();
  out.set("truncated", truncation.truncated);
  if (truncation.truncated) {
    out.set("truncatedBy", truncation.truncatedBy);
  }
  out.set("totalLines", truncation.totalLines);
  out.set("totalBytes", truncation.totalBytes);
  out.set("outputLines", truncation.outputLines);
  out.set("outputBytes", truncation.outputBytes);
  if (truncation.lastLinePartial) out.set("lastLinePartial", true);
  if (truncation.firstLineExceedsLimit) out.set("firstLineExceedsLimit", true);
  out.set("maxLines", truncation.maxLines);
  out.set("maxBytes", truncation.maxBytes);
  return out;
}

std::string base64Encode(const std::string& bytes) {
  static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 3 <= bytes.size()) {
    unsigned int n = (static_cast<unsigned char>(bytes[i]) << 16) |
                     (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                     static_cast<unsigned char>(bytes[i + 2]);
    out.push_back(table[(n >> 18) & 63]);
    out.push_back(table[(n >> 12) & 63]);
    out.push_back(table[(n >> 6) & 63]);
    out.push_back(table[n & 63]);
    i += 3;
  }
  if (i + 1 == bytes.size()) {
    unsigned int n = static_cast<unsigned char>(bytes[i]) << 16;
    out.push_back(table[(n >> 18) & 63]);
    out.push_back(table[(n >> 12) & 63]);
    out.push_back('=');
    out.push_back('=');
  } else if (i + 2 == bytes.size()) {
    unsigned int n = (static_cast<unsigned char>(bytes[i]) << 16) |
                     (static_cast<unsigned char>(bytes[i + 1]) << 8);
    out.push_back(table[(n >> 18) & 63]);
    out.push_back(table[(n >> 12) & 63]);
    out.push_back(table[(n >> 6) & 63]);
    out.push_back('=');
  }
  return out;
}

std::string toLower(std::string value) {
  for (char& c : value) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return value;
}

bool endsWith(const std::string& value, const std::string& suffix) {
  return value.size() >= suffix.size() &&
         value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string replaceAll(std::string value, const std::string& from, const std::string& to) {
  if (from.empty()) return value;
  size_t pos = 0;
  while ((pos = value.find(from, pos)) != std::string::npos) {
    value.replace(pos, from.size(), to);
    pos += to.size();
  }
  return value;
}

namespace {

bool matchGlobRec(const std::string& pattern, const std::string& text, size_t p, size_t t,
                  std::vector<std::vector<int8_t>>& memo) {
  if (p == pattern.size()) return t == text.size();
  int8_t& cached = memo[p][t];
  if (cached != -1) return cached == 1;
  auto store = [&](bool value) {
    cached = value ? 1 : 0;
    return value;
  };
  const char c = pattern[p];
  if (c == '*') {
    if (p + 1 < pattern.size() && pattern[p + 1] == '*') {
      size_t next = p + 2;
      // "**/" may match zero directories.
      if (next < pattern.size() && pattern[next] == '/') {
        if (matchGlobRec(pattern, text, next + 1, t, memo)) return store(true);
      }
      // "**" consumes anything including '/'.
      for (size_t k = t; k <= text.size(); ++k) {
        if (matchGlobRec(pattern, text, next, k, memo)) return store(true);
      }
      return store(false);
    }
    for (size_t k = t; k <= text.size(); ++k) {
      if (matchGlobRec(pattern, text, p + 1, k, memo)) return store(true);
      if (k < text.size() && text[k] == '/') break;
    }
    return store(false);
  }
  if (c == '?') {
    if (t >= text.size() || text[t] == '/') return store(false);
    return store(matchGlobRec(pattern, text, p + 1, t + 1, memo));
  }
  if (t >= text.size()) return store(false);
  if (c != text[t]) return store(false);
  return store(matchGlobRec(pattern, text, p + 1, t + 1, memo));
}

bool matchGlob(const std::string& pattern, const std::string& text) {
  std::vector<std::vector<int8_t>> memo(pattern.size() + 1,
                                        std::vector<int8_t>(text.size() + 1, -1));
  return matchGlobRec(pattern, text, 0, 0, memo);
}

std::string normalizePatternPath(std::string value) {
  value = replaceAll(std::move(value), "\\", "/");
  while (value.rfind("./", 0) == 0) value.erase(0, 2);
  return value;
}

bool matchRules(const std::vector<GitignoreMatcher::Rule>& rules, const std::string& relativePath,
                bool isDirectory) {
  bool ignored = false;
  for (const auto& rule : rules) {
    if (rule.dirOnly && !isDirectory) continue;
    std::string candidate = relativePath;
    bool matched = false;
    if (rule.hasSlash) {
      matched = matchGlob(rule.pattern, candidate);
      if (!matched && rule.pattern.find('/') == std::string::npos) {
        matched = matchGlob(rule.pattern, fs::path(candidate).filename().string());
      }
    } else {
      // Match any path component.
      size_t start = 0;
      while (start <= candidate.size()) {
        size_t slash = candidate.find('/', start);
        std::string part = slash == std::string::npos ? candidate.substr(start)
                                                      : candidate.substr(start, slash - start);
        if (matchGlob(rule.pattern, part)) {
          matched = true;
          break;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
      }
    }
    if (matched) ignored = !rule.negated;
  }
  return ignored;
}


}  // namespace

bool globMatch(const std::string& pattern, const std::string& relativePath, bool ignoreCase) {
  std::string normalizedPattern = normalizePatternPath(pattern);
  std::string normalizedPath = normalizePatternPath(relativePath);
  if (ignoreCase) {
    normalizedPattern = toLower(normalizedPattern);
    normalizedPath = toLower(normalizedPath);
  }
  if (normalizedPattern.empty()) return false;
  if (normalizedPattern.find('/') == std::string::npos) {
    return matchGlob(normalizedPattern, fs::path(normalizedPath).filename().string());
  }
  return matchGlob(normalizedPattern, normalizedPath);
}

void GitignoreMatcher::loadFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec) || !fs::is_regular_file(path, ec)) return;
  std::ifstream in(path);
  if (!in) return;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    Rule rule;
    if (line[0] == '!') {
      rule.negated = true;
      line.erase(0, 1);
    }
    if (line.empty()) continue;
    if (line.back() == '/') {
      rule.dirOnly = true;
      line.pop_back();
    }
    if (!line.empty() && line[0] == '/') {
      line.erase(0, 1);
    }
    rule.pattern = normalizePatternPath(line);
    rule.hasSlash = rule.pattern.find('/') != std::string::npos;
    if (!rule.pattern.empty()) rules_.push_back(std::move(rule));
  }
}

bool GitignoreMatcher::ignored(const std::string& relativePath, bool isDirectory) const {
  if (rules_.empty()) return false;
  std::string normalized = normalizePatternPath(relativePath);
  // Test path prefixes for directory rules.
  return matchRules(rules_, normalized, isDirectory);
}

std::string randomToken() {
  static std::atomic<uint64_t> counter{0};
  static thread_local std::mt19937_64 generator(std::random_device{}());
  std::uniform_int_distribution<uint64_t> distribution;
  std::ostringstream out;
  out << std::hex << std::chrono::steady_clock::now().time_since_epoch().count() << "-"
      << (++counter) << "-" << distribution(generator);
  return out.str();
}

std::string tempFilePath(const std::string& prefix, const std::string& extension) {
  std::error_code ec;
  fs::path dir = fs::temp_directory_path(ec);
  if (ec) dir = ".";
  return (dir / (prefix + "-" + randomToken() + extension)).string();
}

}  // namespace pi::tools::detail
