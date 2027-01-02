#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <reproc++/reproc.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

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

std::string trimWhitespace(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string envValue(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string expandHome(std::string path) {
  if (path == "~") {
    std::string home = envValue("HOME");
    if (home.empty()) home = envValue("USERPROFILE");
    return home.empty() ? path : home;
  }
  if (path.size() >= 2 && path[0] == '~' && (path[1] == '/' || path[1] == '\\')) {
    std::string home = envValue("HOME");
    if (home.empty()) home = envValue("USERPROFILE");
    if (!home.empty()) return home + path.substr(1);
  }
  return path;
}

fs::path defaultAgentDir() {
  std::string override = envValue("PI_CPP_AGENT_DIR");
  if (!override.empty()) return fs::path(expandHome(override));
#ifdef _WIN32
  std::string appData = envValue("APPDATA");
  if (!appData.empty()) return fs::path(appData) / "pi-cpp";
  std::string home = envValue("USERPROFILE");
  if (home.empty()) home = envValue("HOME");
  if (home.empty()) return fs::path("pi-cpp");
  return fs::path(home) / ".config" / "pi-cpp";
#else
  std::string xdg = envValue("XDG_CONFIG_HOME");
  if (!xdg.empty()) return fs::path(xdg) / "pi-cpp";
  std::string home = envValue("HOME");
  if (home.empty()) return fs::path("pi-cpp");
  return fs::path(home) / ".config" / "pi-cpp";
#endif
}

bool isExecutableFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec) || ec) return false;
  if (fs::is_directory(path, ec) || ec) return false;
#ifndef _WIN32
  return ::access(path.c_str(), X_OK) == 0;
#else
  return true;
#endif
}

std::vector<std::string> splitPathList(const std::string& value, char separator) {
  std::vector<std::string> parts;
  size_t start = 0;
  while (start <= value.size()) {
    const size_t sep = value.find(separator, start);
    std::string part =
        sep == std::string::npos ? value.substr(start) : value.substr(start, sep - start);
    if (!part.empty()) parts.push_back(std::move(part));
    if (sep == std::string::npos) break;
    start = sep + 1;
  }
  return parts;
}

std::vector<std::string> toolBinaryNames(const std::string& name) {
  if (name == "rg") return {"rg"};
  if (name == "fd") return {"fd", "fdfind"};
  return {name};
}

#ifdef _WIN32
std::string withExecutableExtension(std::string name) {
  if (name.size() < 4 || name.compare(name.size() - 4, 4, ".exe") != 0) {
    name += ".exe";
  }
  return name;
}
#endif

fs::path executablePath() {
#ifdef _WIN32
  std::wstring buffer(32768, L'\0');
  const DWORD length = GetModuleFileNameW(
      nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) return {};
  buffer.resize(length);
  return fs::path(buffer);
#elif defined(__linux__)
  std::array<char, 4096> buffer{};
  const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
  if (length <= 0) return {};
  return fs::path(std::string(buffer.data(), static_cast<size_t>(length)));
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size == 0) return {};
  std::vector<char> buffer(size, '\0');
  if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
  std::error_code ec;
  fs::path path = fs::weakly_canonical(fs::path(buffer.data()), ec);
  return ec ? fs::path(buffer.data()) : path;
#else
  return {};
#endif
}

std::vector<fs::path> toolSearchDirectories() {
  std::vector<fs::path> dirs;
  // Explicit override for tests or portable deployments. Bundled tools normally
  // win over user/agentDir and PATH so pi-cpp never depends on host packages.
  const std::string overrideDir = envValue("PI_CPP_TOOLS_DIR");
  if (!overrideDir.empty()) dirs.push_back(fs::path(expandHome(overrideDir)));

  const fs::path exe = executablePath();
  if (!exe.empty()) {
    const fs::path exeDir = exe.parent_path();
    // Build tree: <build>/pi-cpp -> <build>/libexec/pi-cpp/bin
    dirs.push_back(exeDir / "libexec" / "pi-cpp" / "bin");
    // Installed tree: <prefix>/bin/pi-cpp -> <prefix>/libexec/pi-cpp/bin
    dirs.push_back(exeDir.parent_path() / "libexec" / "pi-cpp" / "bin");
  }

  dirs.push_back(defaultAgentDir() / "bin");
  return dirs;
}

std::string findToolBinary(const std::string& name) {
#ifdef _WIN32
  const auto toolNames = [&]() {
    std::vector<std::string> names;
    for (const std::string& candidate : toolBinaryNames(name)) {
      names.push_back(withExecutableExtension(candidate));
    }
    return names;
  }();
#else
  const std::vector<std::string> toolNames = toolBinaryNames(name);
#endif
  for (const fs::path& dir : toolSearchDirectories()) {
    for (const std::string& binary : toolNames) {
      const fs::path path = dir / binary;
      if (isExecutableFile(path)) return path.string();
    }
  }

  const char* pathEnv = std::getenv("PATH");
  if (!pathEnv || !*pathEnv) return {};
#ifdef _WIN32
  constexpr char separator = ';';
#else
  constexpr char separator = ':';
#endif
  for (const std::string& dir : splitPathList(pathEnv, separator)) {
    for (const std::string& binary : toolNames) {
      const fs::path path = fs::path(dir) / binary;
      if (isExecutableFile(path)) return path.string();
    }
  }
  return {};
}

int base64Value(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

std::string base64Decode(const std::string& encoded) {
  std::string output;
  output.reserve((encoded.size() * 3) / 4);
  int value = 0;
  int bits = -8;
  for (unsigned char c : encoded) {
    if (c == '=') break;
    if (std::isspace(c)) continue;
    const int decoded = base64Value(c);
    if (decoded < 0) return {};
    value = (value << 6) | decoded;
    bits += 6;
    if (bits >= 0) {
      output.push_back(static_cast<char>((value >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return output;
}

std::string decodeRgText(const Json* data) {
  if (!data || !data->isObject()) return {};
  const Json* text = data->find("text");
  if (text && text->isString()) return text->asString();
  const Json* bytes = data->find("bytes");
  if (bytes && bytes->isString()) return base64Decode(bytes->asString());
  return {};
}

std::string stripLineEnding(std::string line) {
  if (!line.empty() && line.back() == '\n') {
    line.pop_back();
    if (!line.empty() && line.back() == '\r') line.pop_back();
  } else if (!line.empty() && line.back() == '\r') {
    line.pop_back();
  }
  return line;
}

std::string truncateGrepLine(const std::string& line, bool& wasTruncated) {
  if (line.size() <= static_cast<size_t>(kGrepMaxLineLength)) {
    wasTruncated = false;
    return line;
  }
  wasTruncated = true;
  return line.substr(0, static_cast<size_t>(kGrepMaxLineLength)) + "... [truncated]";
}

std::string stripLeadingDotSlash(std::string value) {
  while (value.compare(0, 2, "./") == 0) value.erase(0, 2);
  return value;
}

std::string normalizeRgGlob(std::string glob) {
  bool negated = false;
  size_t start = 0;
  if (!glob.empty() && glob[0] == '!') {
    negated = true;
    start = 1;
  }
  while (glob.compare(start, 2, "./") == 0) start += 2;
  return std::string(negated ? "!" : "") + glob.substr(start);
}

std::string formatGrepPath(const std::string& filePath, const fs::path& searchPath,
                           bool isDirectory) {
  fs::path raw(filePath);
  if (isDirectory) {
    fs::path absolute = raw.is_absolute() ? raw : (searchPath / raw);
    absolute = absolute.lexically_normal();
    fs::path relative = absolute.lexically_relative(searchPath.lexically_normal());
    std::string text = relative.generic_string();
    if (!text.empty() && text.rfind("..", 0) != 0) return text;
  }
  return raw.filename().generic_string();
}

std::string relativizeFindResultPath(const std::string& resultPath, const fs::path& searchPath) {
  bool hadTrailingSeparator = false;
  if (!resultPath.empty()) {
    hadTrailingSeparator = resultPath.back() == '/';
#ifdef _WIN32
    hadTrailingSeparator = hadTrailingSeparator || resultPath.back() == '\\';
#endif
  }
  fs::path raw(resultPath);
  std::string relativePath;
  if (raw.is_absolute()) {
    std::error_code ec;
    fs::path relative = fs::relative(raw, searchPath, ec);
    if (ec) relative = raw.lexically_relative(searchPath);
    relativePath = relative.generic_string();
  } else {
    relativePath = raw.generic_string();
  }
  if (hadTrailingSeparator && !relativePath.empty() && relativePath.back() != '/') {
    relativePath += '/';
  }
  return relativePath;
}

bool isInsideGitRepo(const fs::path& searchPath) {
  for (fs::path current = searchPath;;) {
    std::error_code ec;
    if (fs::exists(current / ".git", ec) && !ec) return true;
    const fs::path parent = current.parent_path();
    if (parent == current || parent.empty()) return false;
    current = parent;
  }
}

struct ProcessResult {
  int exitCode = -1;
  std::string error;
  bool cancelled = false;
  bool stoppedEarly = false;
};

ProcessResult runToolProcess(const std::string& executable,
                             const std::vector<std::string>& args, const fs::path& cwd,
                             const std::string& displayName, CancelToken& cancel,
                             const std::function<bool(const std::string&)>& onLine) {
  std::vector<std::string> argv;
  argv.reserve(args.size() + 1);
  argv.push_back(executable);
  argv.insert(argv.end(), args.begin(), args.end());
  const std::string cwdString = cwd.string();

  reproc::process process;
  reproc::options procOptions;
  procOptions.working_directory = cwdString.c_str();
  procOptions.nonblocking = false;
  procOptions.redirect.in.type = reproc::redirect::discard;
  procOptions.redirect.out.type = reproc::redirect::pipe;
  procOptions.redirect.err.type = reproc::redirect::pipe;

  std::error_code ec = process.start(reproc::arguments(argv), procOptions);
  if (ec) throw std::runtime_error("Failed to run " + displayName + ": " + ec.message());

  ProcessResult result;
  bool outOpen = true;
  bool errOpen = true;
  bool exited = false;
  std::string outBuffer;
  uint8_t buffer[8192];

  auto stopProcess = [&]() {
    process.terminate();
    auto [statusValue, waitEc] = process.wait(reproc::milliseconds(500));
    if (waitEc) {
      process.kill();
      std::tie(statusValue, waitEc) = process.wait(reproc::infinite);
    }
    if (!waitEc) result.exitCode = statusValue;
  };

  auto readStream = [&](reproc::stream which, bool stdoutStream) -> bool {
    if (which == reproc::stream::out ? !outOpen : !errOpen) return true;
    for (int iteration = 0; iteration < 64; ++iteration) {
      auto [bytesRead, readEc] = process.read(which, buffer, sizeof(buffer));
      if (readEc == std::errc::broken_pipe) {
        process.close(which);
        if (stdoutStream) outOpen = false;
        else errOpen = false;
        return true;
      }
      if (readEc) {
        if (readEc.value() == EAGAIN || readEc.value() == EWOULDBLOCK) return true;
        process.close(which);
        if (stdoutStream) outOpen = false;
        else errOpen = false;
        return true;
      }
      if (bytesRead == 0) {
        process.close(which);
        if (stdoutStream) outOpen = false;
        else errOpen = false;
        return true;
      }
      if (stdoutStream) {
        outBuffer.append(reinterpret_cast<const char*>(buffer), bytesRead);
        while (true) {
          const size_t newline = outBuffer.find('\n');
          if (newline == std::string::npos) break;
          std::string line = outBuffer.substr(0, newline);
          outBuffer.erase(0, newline + 1);
          if (!onLine(line)) {
            result.stoppedEarly = true;
            return false;
          }
        }
      } else {
        result.error.append(reinterpret_cast<const char*>(buffer), bytesRead);
      }
    }
    return true;
  };

  while (true) {
    if (cancel.isCancelled()) {
      result.cancelled = true;
      stopProcess();
      break;
    }
    int interests = 0;
    if (outOpen) interests |= reproc::event::out;
    if (errOpen) interests |= reproc::event::err;
    if (!exited) interests |= reproc::event::exit;
    if (interests == 0) break;
    auto [events, pollEc] = process.poll(interests, reproc::milliseconds(25));
    if (pollEc) {
      if (pollEc == std::errc::broken_pipe) {
        exited = true;
        break;
      }
      throw std::runtime_error("Failed to poll " + displayName + " output: " +
                               pollEc.message());
    }
    if ((events & reproc::event::out) && outOpen) {
      if (!readStream(reproc::stream::out, true)) {
        stopProcess();
        break;
      }
    }
    if ((events & reproc::event::err) && errOpen) {
      readStream(reproc::stream::err, false);
    }
    if (events & reproc::event::exit) {
      exited = true;
    }
    if (exited && !outOpen && !errOpen) break;
  }

  if (!result.cancelled && !result.stoppedEarly && !outBuffer.empty()) {
    if (!onLine(outBuffer)) result.stoppedEarly = true;
  }
  if (result.cancelled) {
    detail::checkCancelled(cancel);
    throw std::runtime_error("Operation aborted");
  }
  if (!result.stoppedEarly) {
    auto [statusValue, waitEc] = process.wait(reproc::milliseconds(0));
    if (waitEc) {
      auto [infiniteStatus, infiniteEc] = process.wait(reproc::infinite);
      if (!infiniteEc) result.exitCode = infiniteStatus;
    } else {
      result.exitCode = statusValue;
    }
  }
  return result;
}

class GrepTool : public Tool {
 public:
  explicit GrepTool(fs::path cwd) : cwd_(std::move(cwd)) {}

  std::string name() const override { return "grep"; }
  std::string promptSnippet() const override {
    return "Search file contents for patterns (respects .gitignore)";
  }
  std::string description() const override {
    return "Search file contents for a pattern. Returns matching lines with file paths and line "
           "numbers. Respects .gitignore. Output is truncated to 100 matches or 50KB (whichever is "
           "hit first). Long lines are truncated to 500 chars.";
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"pattern":{"type":"string","description":"Search pattern (regex or literal string)"},"path":{"type":"string","description":"Directory or file to search (default: current directory)"},"glob":{"type":"string","description":"Filter files by glob pattern relative to path, e.g. 'src/**/*.ts'. Without '/', e.g. '*.ts', it matches file names at any depth"},"ignoreCase":{"type":"boolean","description":"Case-insensitive search (default: false)"},"literal":{"type":"boolean","description":"Treat pattern as literal string instead of regex (default: false)"},"context":{"type":"number","description":"Number of lines to show before and after each match (default: 0)"},"limit":{"type":"number","description":"Maximum number of matches to return (default: 100)"}},"required":["pattern"]})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&, const ToolExecutionContext& toolContext) override {
    detail::checkCancelled(cancel);
    const fs::path effectiveCwd = toolContext.cwd.empty() ? cwd_ : toolContext.cwd;
    const std::string pattern = detail::requireString(args, "pattern");
    const std::string inputPath = detail::optionalString(args, "path").value_or(".");
    const std::string glob = detail::optionalString(args, "glob").value_or("");
    const bool ignoreCase = detail::optionalBool(args, "ignoreCase").value_or(false);
    const bool literal = detail::optionalBool(args, "literal").value_or(false);
    int64_t contextValue = 0;
    if (auto contextOpt = detail::optionalNumber(args, "context");
        contextOpt && std::isfinite(*contextOpt) && *contextOpt > 0) {
      constexpr double kMaxSafeInteger = 9007199254740991.0;
      contextValue =
          static_cast<int64_t>(std::min(std::floor(*contextOpt), kMaxSafeInteger));
    }
    const int64_t limit = detail::effectiveLimit(args, "limit", 100);

    const std::string rgBinary = findToolBinary("rg");
    if (rgBinary.empty()) {
      throw std::runtime_error("ripgrep (rg) is not available and could not be downloaded");
    }

    const fs::path searchPath = detail::findExistingPath(inputPath, effectiveCwd);
    std::error_code ec;
    if (!fs::exists(searchPath, ec)) {
      throw std::runtime_error("Path not found: " + searchPath.string());
    }
    const bool searchIsDirectory = fs::is_directory(searchPath, ec);

    std::vector<std::string> rgArgs = {"--no-config", "--json", "--line-number",
                                       "--color=never", "--hidden"};
    if (ignoreCase) rgArgs.push_back("--ignore-case");
    if (literal) rgArgs.push_back("--fixed-strings");
    if (!glob.empty()) {
      rgArgs.push_back("--glob");
      rgArgs.push_back(normalizeRgGlob(glob));
    }
    if (contextValue > 0) {
      rgArgs.push_back("--context");
      rgArgs.push_back(std::to_string(contextValue));
    }
    rgArgs.push_back("--");
    rgArgs.push_back(pattern);
    rgArgs.push_back(searchIsDirectory ? "." : searchPath.string());

    fs::path processCwd = searchIsDirectory ? searchPath : searchPath.parent_path();
    if (processCwd.empty()) processCwd = effectiveCwd;

    int64_t matchCount = 0;
    bool matchLimitReached = false;
    bool linesTruncated = false;
    bool limitHit = false;
    int64_t trailingContextEnd = 0;
    std::string lastFile;
    std::vector<std::string> outputLines;
    int64_t outputBytes = 0;
    int64_t outputLineCount = 0;
    bool done = false;

    auto pushLine = [&](const std::string& filePath, int64_t lineNumber,
                        const std::string& lineText, bool isMatch) {
      lastFile = filePath;
      const std::string relativePath = formatGrepPath(filePath, searchPath, searchIsDirectory);
      const std::string sanitized = stripLineEnding(lineText);
      bool wasTruncated = false;
      const std::string truncated = truncateGrepLine(sanitized, wasTruncated);
      if (wasTruncated) linesTruncated = true;
      std::string line = isMatch
                             ? relativePath + ":" + std::to_string(lineNumber) + ": " + truncated
                             : relativePath + "-" + std::to_string(lineNumber) + "- " + truncated;
      const int64_t lineBytes = static_cast<int64_t>(line.size()) + 1;
      if (outputBytes - 1 <= kDefaultMaxBytes) outputLines.push_back(std::move(line));
      outputBytes += lineBytes;
      ++outputLineCount;
    };

    auto onLine = [&](const std::string& line) -> bool {
      if (done || trimWhitespace(line).empty()) return true;
      std::string parseError;
      Json event = Json::parse(line, &parseError);
      if (!parseError.empty() || !event.isObject()) return true;
      const std::string type = event.stringOr("type");
      const bool isMatch = type == "match";
      if (!isMatch && type != "context") return true;
      const Json* data = event.find("data");
      if (!data || !data->isObject()) return true;
      const std::string filePath = decodeRgText(data->find("path"));
      const Json* lineNumberNode = data->find("line_number");
      if (filePath.empty() || !lineNumberNode || !lineNumberNode->isNumber()) return true;
      int64_t lineNumber = 0;
      if (lineNumberNode->isInt()) {
        lineNumber = lineNumberNode->asInt();
      } else {
        const double value = lineNumberNode->asDouble();
        if (!std::isfinite(value)) return true;
        lineNumber = static_cast<int64_t>(value);
      }
      const std::string lineText = decodeRgText(data->find("lines"));

      if (!limitHit) {
        pushLine(filePath, lineNumber, lineText, isMatch);
        if (!isMatch) return true;
        ++matchCount;
        if (matchCount >= limit) {
          limitHit = true;
          trailingContextEnd = lineNumber + contextValue;
        }
        return true;
      }

      const bool inWindow = filePath == lastFile && lineNumber <= trailingContextEnd;
      if (inWindow) pushLine(filePath, lineNumber, lineText, false);
      if (isMatch) matchLimitReached = true;
      if (matchLimitReached && !(inWindow && lineNumber < trailingContextEnd)) {
        done = true;
        return false;
      }
      return true;
    };

    ProcessResult process =
        runToolProcess(rgBinary, rgArgs, processCwd, "ripgrep", cancel, onLine);
    if (!process.stoppedEarly && process.exitCode != 0 && process.exitCode != 1) {
      std::string errorMsg = trimWhitespace(process.error);
      if (errorMsg.empty()) {
        errorMsg = "ripgrep exited with code " + std::to_string(process.exitCode);
      }
      throw std::runtime_error(errorMsg);
    }

    if (matchCount == 0) {
      ToolResult result;
      result.content.push_back(ContentBlock::makeText("No matches found"));
      return result;
    }

    std::string rawOutput;
    for (size_t i = 0; i < outputLines.size(); ++i) {
      if (i > 0) rawOutput += "\n";
      rawOutput += outputLines[i];
    }
    TruncationResult truncation =
        truncateHead(rawOutput, 1 << 30, kDefaultMaxBytes);
    truncation.totalLines = outputLineCount;
    truncation.totalBytes = outputBytes > 0 ? outputBytes - 1 : 0;
    std::string output = truncation.content;
    Json details = Json::object();
    bool hasDetails = false;
    std::vector<std::string> notices;
    if (matchLimitReached) {
      notices.push_back(std::to_string(limit) + " matches limit reached. Use limit=" +
                        std::to_string(limit * 2) + " for more, or refine pattern");
      details.set("matchLimitReached", limit);
      hasDetails = true;
    }
    if (truncation.truncated) {
      notices.push_back(formatSize(kDefaultMaxBytes) + " limit reached");
      details.set("truncation", detail::truncationToJson(truncation));
      hasDetails = true;
    }
    if (linesTruncated) {
      notices.push_back("Some lines truncated to " + std::to_string(kGrepMaxLineLength) +
                        " chars. Use read tool to see full lines");
      details.set("linesTruncated", true);
      hasDetails = true;
    }
    if (!notices.empty()) {
      output += "\n\n[";
      for (size_t i = 0; i < notices.size(); ++i) {
        if (i > 0) output += ". ";
        output += notices[i];
      }
      output += "]";
    }
    ToolResult result;
    result.content.push_back(ContentBlock::makeText(output));
    if (hasDetails) result.details = details;
    return result;
  }

 private:
  fs::path cwd_;
};

class FindTool : public Tool {
 public:
  explicit FindTool(fs::path cwd) : cwd_(std::move(cwd)) {}

  std::string name() const override { return "find"; }
  std::string promptSnippet() const override {
    return "Find files by glob pattern (respects .gitignore)";
  }
  std::string description() const override {
    return "Search for files by glob pattern. Returns matching file paths relative to the search "
           "directory. Respects .gitignore. Output is truncated to 1000 results or 50KB (whichever "
           "is hit first).";
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"pattern":{"type":"string","description":"Glob pattern relative to the search directory, e.g. 'src/**/*.ts'. Without '/', e.g. '*.ts', it matches file names at any depth"},"path":{"type":"string","description":"Directory to search in (default: current directory)"},"limit":{"type":"number","description":"Maximum number of results (default: 1000)"}},"required":["pattern"]})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&, const ToolExecutionContext& context) override {
    detail::checkCancelled(cancel);
    const std::string pattern = detail::requireString(args, "pattern");
    const std::string inputPath = detail::optionalString(args, "path").value_or(".");
    const int64_t limit = detail::effectiveLimit(args, "limit", 1000);
    const fs::path effectiveCwd = context.cwd.empty() ? cwd_ : context.cwd;
    const fs::path searchPath = detail::findExistingPath(inputPath, effectiveCwd);
    std::error_code ec;
    if (!fs::exists(searchPath, ec)) {
      throw std::runtime_error("Path not found: " + searchPath.string());
    }

    std::string effectivePattern = pattern;
#ifdef _WIN32
    std::replace(effectivePattern.begin(), effectivePattern.end(), '\\', '/');
#endif
    effectivePattern = stripLeadingDotSlash(effectivePattern);
    const bool isPathPattern = effectivePattern.find('/') != std::string::npos;
    const bool ignoreCase = effectivePattern == detail::toLower(effectivePattern);
    const bool isRelativePathPattern = isPathPattern && !fs::path(effectivePattern).is_absolute();

    const std::string fdBinary = findToolBinary("fd");
    if (fdBinary.empty()) {
      throw std::runtime_error("fd is not available and could not be downloaded");
    }

    std::vector<std::string> fdArgs = {"--color=never", "--hidden"};
    if (!isInsideGitRepo(searchPath)) fdArgs.push_back("--no-require-git");

#ifdef _WIN32
    const bool windowsPathMatcher = isPathPattern;
#else
    const bool windowsPathMatcher = false;
#endif

    std::string fdPattern = effectivePattern;
    if (windowsPathMatcher) {
      fdArgs.push_back("--");
      fdArgs.push_back("");
      fdArgs.push_back(searchPath.string());
    } else {
      fdArgs.push_back("--glob");
      fdArgs.push_back("--max-results");
      fdArgs.push_back(std::to_string(limit + 1));
      if (isPathPattern) fdArgs.push_back("--full-path");
      if (isRelativePathPattern) {
        std::string root = searchPath.string();
        while (!root.empty() && root.back() == '/') root.pop_back();
        std::string escapedRoot;
        escapedRoot.reserve(root.size() + 8);
        for (char c : root) {
          if (c == '\\' || c == '*' || c == '?' || c == '[' || c == ']' || c == '{' ||
              c == '}') {
            escapedRoot.push_back('\\');
          }
          escapedRoot.push_back(c);
        }
        fdPattern = escapedRoot + "/" + effectivePattern;
        if (ignoreCase) fdArgs.push_back("--ignore-case");
      }
      fdArgs.push_back("--");
      fdArgs.push_back(fdPattern);
      fdArgs.push_back(searchPath.string());
    }

    std::vector<std::string> storedResults;
    int64_t resultCount = 0;
    int64_t outputBytes = 0;
    bool resultLimitReached = false;
    bool stopRequested = false;

    auto onLine = [&](const std::string& rawLine) -> bool {
      if (stopRequested) return false;
      const std::string line = trimWhitespace(rawLine);
      if (line.empty()) return true;
      const std::string result = relativizeFindResultPath(line, searchPath);
      if (windowsPathMatcher &&
          !detail::globMatch(effectivePattern, isRelativePathPattern ? result : line,
                             ignoreCase)) {
        return true;
      }
      if (resultCount == limit) {
        resultLimitReached = true;
        if (windowsPathMatcher) {
          stopRequested = true;
          return false;
        }
        return true;
      }
      ++resultCount;
      if (outputBytes - 1 <= kDefaultMaxBytes) storedResults.push_back(result);
      outputBytes += static_cast<int64_t>(result.size()) + 1;
      return true;
    };

    ProcessResult process =
        runToolProcess(fdBinary, fdArgs, effectiveCwd, "fd", cancel, onLine);
    if (!process.stoppedEarly && process.exitCode != 0 && resultCount == 0) {
      std::string errorMsg = trimWhitespace(process.error);
      if (errorMsg.empty()) errorMsg = "fd exited with code " + std::to_string(process.exitCode);
      throw std::runtime_error(errorMsg);
    }

    if (resultCount == 0) {
      ToolResult result;
      result.content.push_back(ContentBlock::makeText("No files found matching pattern"));
      return result;
    }

    std::string rawOutput;
    for (size_t i = 0; i < storedResults.size(); ++i) {
      if (i > 0) rawOutput += "\n";
      rawOutput += storedResults[i];
    }
    TruncationResult truncation =
        truncateHead(rawOutput, 1 << 30, kDefaultMaxBytes);
    truncation.totalLines = resultCount;
    truncation.totalBytes = outputBytes > 0 ? outputBytes - 1 : 0;
    std::string output = truncation.content;
    Json details = Json::object();
    bool hasDetails = false;
    std::vector<std::string> notices;
    if (resultLimitReached) {
      notices.push_back(std::to_string(limit) + " results limit reached. Use limit=" +
                        std::to_string(limit * 2) + " for more, or refine pattern");
      details.set("resultLimitReached", limit);
      hasDetails = true;
    }
    if (truncation.truncated) {
      notices.push_back(formatSize(kDefaultMaxBytes) + " limit reached");
      details.set("truncation", detail::truncationToJson(truncation));
      hasDetails = true;
    }
    if (!notices.empty()) {
      output += "\n\n[";
      for (size_t i = 0; i < notices.size(); ++i) {
        if (i > 0) output += ". ";
        output += notices[i];
      }
      output += "]";
    }
    ToolResult result;
    result.content.push_back(ContentBlock::makeText(output));
    if (hasDetails) result.details = details;
    return result;
  }

 private:
  fs::path cwd_;
};

class LsTool : public Tool {
 public:
  explicit LsTool(fs::path cwd) : cwd_(std::move(cwd)) {}

  std::string name() const override { return "ls"; }
  std::string promptSnippet() const override { return "List directory contents"; }
  std::string description() const override {
    return "List directory contents. Returns entries sorted alphabetically, with '/' suffix for "
           "directories. Includes dotfiles. Output is truncated to 500 entries or 50KB (whichever "
           "is hit first).";
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"path":{"type":"string","description":"Directory to list (default: current directory)"},"limit":{"type":"number","description":"Maximum number of entries to return (default: 500)"}}})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&, const ToolExecutionContext& context) override {
    detail::checkCancelled(cancel);
    const std::string inputPath = detail::optionalString(args, "path").value_or(".");
    const int64_t limit = detail::effectiveLimit(args, "limit", 500);
    const fs::path effectiveCwd = context.cwd.empty() ? cwd_ : context.cwd;
    const fs::path dirPath = detail::resolveToCwd(inputPath, effectiveCwd);
    std::error_code ec;
    if (!fs::exists(dirPath, ec)) {
      throw std::runtime_error("Path not found: " + dirPath.string());
    }
    if (!fs::is_directory(dirPath, ec)) {
      throw std::runtime_error("Not a directory: " + dirPath.string());
    }
    std::vector<std::string> entries;
    try {
      for (const auto& entry : fs::directory_iterator(dirPath)) {
        detail::checkCancelled(cancel);
        entries.push_back(entry.path().filename().string());
      }
    } catch (const std::exception& error) {
      throw std::runtime_error(std::string("Cannot read directory: ") + error.what());
    }
    std::sort(entries.begin(), entries.end(), [](const std::string& a, const std::string& b) {
      std::string lowerA = detail::toLower(a);
      std::string lowerB = detail::toLower(b);
      if (lowerA != lowerB) return lowerA < lowerB;
      return a < b;
    });
    std::vector<std::string> results;
    bool entryLimitReached = false;
    for (const auto& entry : entries) {
      detail::checkCancelled(cancel);
      if (static_cast<int64_t>(results.size()) >= limit) {
        entryLimitReached = true;
        break;
      }
      const fs::path fullPath = dirPath / entry;
      std::error_code statEc;
      bool isDir = fs::is_directory(fullPath, statEc);
      if (statEc) continue;
      results.push_back(entry + (isDir ? "/" : ""));
    }
    if (results.empty()) {
      ToolResult result;
      result.content.push_back(ContentBlock::makeText("(empty directory)"));
      return result;
    }
    std::string rawOutput;
    for (size_t i = 0; i < results.size(); ++i) {
      if (i > 0) rawOutput += "\n";
      rawOutput += results[i];
    }
    TruncationResult truncation = truncateHead(rawOutput, 1 << 30, kDefaultMaxBytes);
    std::string output = truncation.content;
    Json details = Json::object();
    bool hasDetails = false;
    std::vector<std::string> notices;
    if (entryLimitReached) {
      notices.push_back(std::to_string(limit) + " entries limit reached. Use limit=" +
                        std::to_string(limit * 2) + " for more");
      details.set("entryLimitReached", limit);
      hasDetails = true;
    }
    if (truncation.truncated) {
      notices.push_back(formatSize(kDefaultMaxBytes) + " limit reached");
      details.set("truncation", detail::truncationToJson(truncation));
      hasDetails = true;
    }
    if (!notices.empty()) {
      output += "\n\n[";
      for (size_t i = 0; i < notices.size(); ++i) {
        if (i > 0) output += ". ";
        output += notices[i];
      }
      output += "]";
    }
    ToolResult result;
    result.content.push_back(ContentBlock::makeText(output));
    if (hasDetails) result.details = details;
    return result;
  }

 private:
  fs::path cwd_;
};

}  // namespace

std::shared_ptr<pi::agent::Tool> createGrepTool(std::filesystem::path cwd) {
  return std::make_shared<GrepTool>(std::move(cwd));
}
std::shared_ptr<pi::agent::Tool> createFindTool(std::filesystem::path cwd) {
  return std::make_shared<FindTool>(std::move(cwd));
}
std::shared_ptr<pi::agent::Tool> createLsTool(std::filesystem::path cwd) {
  return std::make_shared<LsTool>(std::move(cwd));
}

std::string layerVersion() { return "pi-cpp-tools/p0-4"; }

std::vector<pi::agent::ToolPtr> createDefaultTools(std::filesystem::path cwd,
                                                   BashOptions bashOptions,
                                                   ReadToolOptions readOptions) {
  if (bashOptions.cwd.empty()) bashOptions.cwd = cwd;
  return {
      createReadTool(cwd, readOptions), createWriteTool(cwd), createEditTool(cwd),
      createBashTool(std::move(bashOptions)), createGrepTool(cwd),
      createFindTool(cwd),  createLsTool(cwd),
  };
}

}  // namespace pi::tools
