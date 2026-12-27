#include "internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <reproc++/reproc.hpp>

#ifndef _WIN32
#include <unistd.h>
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

std::string trimLineEnd(std::string line) {
  if (!line.empty() && line.back() == '\r') line.pop_back();
  return line;
}

std::string relativePosix(const fs::path& path, const fs::path& root) {
  std::error_code ec;
  fs::path relative = fs::relative(path, root, ec);
  if (ec) relative = path.lexically_relative(root);
  std::string text = relative.generic_string();
  if (text.rfind("./", 0) == 0) text.erase(0, 2);
  return text;
}

std::string truncateGrepLine(const std::string& line, bool& wasTruncated) {
  if (line.size() <= static_cast<size_t>(kGrepMaxLineLength)) {
    wasTruncated = false;
    return line;
  }
  wasTruncated = true;
  return line.substr(0, static_cast<size_t>(kGrepMaxLineLength)) + "... [truncated]";
}

std::vector<std::string> splitLines(std::string content) {
  std::vector<std::string> lines;
  if (!content.empty() && content.back() == '\n') content.pop_back();
  size_t start = 0;
  while (true) {
    size_t newline = content.find('\n', start);
    if (newline == std::string::npos) {
      lines.push_back(trimLineEnd(content.substr(start)));
      break;
    }
    lines.push_back(trimLineEnd(content.substr(start, newline - start)));
    start = newline + 1;
  }
  return lines;
}


// ---------------------------------------------------------------------------
// Native search backend helpers (mtgrep / fnd binaries built alongside pi-cpp)
// ---------------------------------------------------------------------------

std::string trimWhitespace(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool isExecutableFile(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) return false;
#ifndef _WIN32
  return ::access(path.c_str(), X_OK) == 0;
#else
  return true;
#endif
}

std::string findSearchToolBinary(const char* envVar, const char* name) {
  if (const char* overridePath = std::getenv(envVar); overridePath && *overridePath) {
    fs::path candidate(overridePath);
    if (isExecutableFile(candidate)) return candidate.string();
  }
#ifdef __linux__
  std::vector<char> buffer(4096);
  const ssize_t length = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
  if (length > 0) {
    buffer[static_cast<size_t>(length)] = '\0';
    fs::path candidate = fs::path(buffer.data()).parent_path() / name;
    if (isExecutableFile(candidate)) return candidate.string();
  }
#endif
  if (const char* pathEnv = std::getenv("PATH"); pathEnv && *pathEnv) {
    std::string pathString(pathEnv);
    size_t start = 0;
    while (start <= pathString.size()) {
      const size_t colon = pathString.find(':', start);
      const std::string dir = colon == std::string::npos ? pathString.substr(start)
                                                          : pathString.substr(start, colon - start);
      if (!dir.empty()) {
        fs::path candidate = fs::path(dir) / name;
        if (isExecutableFile(candidate)) return candidate.string();
      }
      if (colon == std::string::npos) break;
      start = colon + 1;
    }
  }
  return {};
}

struct ProcessCapture {
  int exitCode = -1;
  std::string output;
  std::string error;
  bool cancelled = false;
};

ProcessCapture runCapturedProcess(const std::string& executable,
                                  const std::vector<std::string>& args, const fs::path& cwd,
                                  const std::string& toolName, CancelToken& cancel) {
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
  if (ec) throw std::runtime_error("Failed to start " + toolName + ": " + ec.message());

  ProcessCapture capture;
  bool outOpen = true;
  bool errOpen = true;
  bool exited = false;
  uint8_t buffer[8192];

  auto readStream = [&](reproc::stream which, std::string& target, bool& open) {
    if (!open) return;
    for (int iteration = 0; iteration < 64; ++iteration) {
      auto [bytesRead, readEc] = process.read(which, buffer, sizeof(buffer));
      if (readEc == std::errc::broken_pipe) {
        process.close(which);
        open = false;
        return;
      }
      if (readEc) {
        if (readEc.value() == EAGAIN || readEc.value() == EWOULDBLOCK) return;
        process.close(which);
        open = false;
        return;
      }
      if (bytesRead == 0) {
        process.close(which);
        open = false;
        return;
      }
      target.append(reinterpret_cast<const char*>(buffer), bytesRead);
    }
  };

  auto stopProcess = [&]() {
    process.terminate();
    auto [statusValue, waitEc] = process.wait(reproc::milliseconds(500));
    if (waitEc) {
      process.kill();
      std::tie(statusValue, waitEc) = process.wait(reproc::infinite);
    }
    capture.exitCode = statusValue;
  };

  while (true) {
    if (cancel.isCancelled()) {
      capture.cancelled = true;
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
      throw std::runtime_error("Failed to poll " + toolName + " output: " + pollEc.message());
    }
    if (events & reproc::event::out) readStream(reproc::stream::out, capture.output, outOpen);
    if (events & reproc::event::err) readStream(reproc::stream::err, capture.error, errOpen);
    if (events & reproc::event::exit) {
      exited = true;
      if (!outOpen && !errOpen) break;
    }
    if (exited && !outOpen && !errOpen) break;
  }
  if (capture.cancelled) {
    detail::checkCancelled(cancel);
    throw std::runtime_error("Operation aborted");
  }
  auto [statusValue, waitEc] = process.wait(reproc::milliseconds(0));
  if (waitEc) {
    auto [infiniteStatus, infiniteEc] = process.wait(reproc::infinite);
    if (!infiniteEc) capture.exitCode = infiniteStatus;
  } else {
    capture.exitCode = statusValue;
  }
  return capture;
}

bool hasGitComponent(const std::string& relative) {
  size_t start = 0;
  while (start <= relative.size()) {
    const size_t slash = relative.find('/', start);
    const std::string part = slash == std::string::npos ? relative.substr(start)
                                                         : relative.substr(start, slash - start);
    if (part == ".git") return true;
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return false;
}

std::string normalizeRelativeSearchPath(std::string value) {
  for (char& c : value) {
    if (c == '\\') c = '/';
  }
  while (value.rfind("./", 0) == 0) value.erase(0, 2);
  return value;
}

std::vector<std::string> splitOutputLines(const std::string& output) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (start < output.size()) {
    size_t newline = output.find('\n', start);
    if (newline == std::string::npos) newline = output.size();
    std::string line = output.substr(start, newline - start);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) lines.push_back(std::move(line));
    start = newline + 1;
  }
  return lines;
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
    auto contextOpt = detail::optionalNumber(args, "context");
    int context = 0;
    if (contextOpt && std::isfinite(*contextOpt) && *contextOpt > 0) {
      context = static_cast<int>(std::floor(*contextOpt));
    }
    const int64_t limit = detail::effectiveLimit(args, "limit", 100);

    const fs::path searchPath = detail::resolveToCwd(inputPath, effectiveCwd);
    std::error_code ec;
    if (!fs::exists(searchPath, ec)) {
      throw std::runtime_error("Path not found: " + searchPath.string());
    }
    const bool searchIsDirectory = fs::is_directory(searchPath, ec);

    struct MatchRecord {
      std::string file;
      int lineNumber = 0;
      std::string text;
    };
    std::vector<MatchRecord> matches;
    bool matchLimitReached = false;
    bool linesTruncated = false;

    const std::string mtgrepBinary = findSearchToolBinary("PI_CPP_MTGREP", "mtgrep");
    if (!mtgrepBinary.empty()) {
      std::vector<std::string> nativeArgs = {
          "--mode", "ripgrep", "--color=never", "--no-config", "--hidden", "--json",
          "--sort", "path", "--max-count=" + std::to_string(limit + 1)};
      if (ignoreCase) nativeArgs.push_back("--ignore-case");
      if (literal) nativeArgs.push_back("--fixed-strings");
      nativeArgs.push_back("-e");
      nativeArgs.push_back(pattern);
      fs::path processCwd = searchPath;
      if (!searchIsDirectory) {
        processCwd = searchPath.parent_path();
        if (processCwd.empty()) processCwd = ".";
        nativeArgs.push_back("--");
        nativeArgs.push_back(searchPath.filename().string());
      }
      ProcessCapture capture =
          runCapturedProcess(mtgrepBinary, nativeArgs, processCwd, "mtgrep", cancel);
      if (capture.exitCode != 0 && capture.exitCode != 1) {
        std::string detail = trimWhitespace(capture.error);
        if (detail.empty()) detail = trimWhitespace(capture.output);
        throw std::runtime_error("grep failed: " +
                                 (detail.empty() ? ("exit code " + std::to_string(capture.exitCode))
                                                 : detail));
      }
      for (const auto& rawLine : splitOutputLines(capture.output)) {
        std::string parseError;
        Json event = Json::parse(rawLine, &parseError);
        if (!parseError.empty() || !event.isObject()) continue;
        if (event.stringOr("type") != "match") continue;
        const Json* data = event.find("data");
        if (!data || !data->isObject()) continue;
        const Json* pathNode = data->find("path");
        std::string file;
        if (pathNode && pathNode->isObject()) {
          const Json* text = pathNode->find("text");
          if (text && text->isString()) file = text->asString();
        }
        const Json* linesNode = data->find("lines");
        std::string lineText;
        if (linesNode && linesNode->isObject()) {
          const Json* text = linesNode->find("text");
          if (text && text->isString()) lineText = text->asString();
        }
        if (file.empty()) continue;
        file = normalizeRelativeSearchPath(file);
        if (hasGitComponent(file)) continue;
        if (!glob.empty() && !detail::globMatch(glob, file)) continue;
        while (!lineText.empty() && (lineText.back() == '\n' || lineText.back() == '\r')) {
          lineText.pop_back();
        }
        if (static_cast<int64_t>(matches.size()) >= limit) {
          matchLimitReached = true;
          break;
        }
        bool truncated = false;
        std::string text = truncateGrepLine(lineText, truncated);
        if (truncated) linesTruncated = true;
        matches.push_back(MatchRecord{file, static_cast<int>(data->intOr("line_number", 0)),
                                      std::move(text)});
      }
    } else {
      std::string regexError;
      std::regex regex;
      if (!literal) {
        try {
          auto flags = std::regex::ECMAScript;
          if (ignoreCase) flags |= std::regex::icase;
          regex = std::regex(pattern, flags);
        } catch (const std::regex_error& error) {
          regexError = error.what();
        }
        if (!regexError.empty()) {
          throw std::runtime_error("Invalid regex pattern: " + pattern + " (" + regexError + ")");
        }
      }

      auto lineMatches = [&](const std::string& line) {
        if (literal) {
          if (ignoreCase) {
            return detail::toLower(line).find(detail::toLower(pattern)) != std::string::npos;
          }
          return line.find(pattern) != std::string::npos;
        }
        return std::regex_search(line, regex);
      };

      auto searchFile = [&](const fs::path& file, const std::string& displayPath) {
        detail::checkCancelled(cancel);
        std::string content;
        try {
          content = detail::readFileBytes(file);
        } catch (...) {
          return;
        }
        if (content.find('\0') != std::string::npos) return;  // binary
        const auto lines = splitLines(content);
        for (size_t i = 0; i < lines.size(); ++i) {
          detail::checkCancelled(cancel);
          if (!lineMatches(lines[i])) continue;
          if (static_cast<int64_t>(matches.size()) >= limit) {
            matchLimitReached = true;
            return;
          }
          bool truncated = false;
          std::string text = truncateGrepLine(lines[i], truncated);
          if (truncated) linesTruncated = true;
          matches.push_back(MatchRecord{displayPath, static_cast<int>(i + 1), text});
        }
      };

      if (!searchIsDirectory) {
        searchFile(searchPath, searchPath.filename().string());
      } else {
        detail::GitignoreMatcher gitignore;
        if (std::filesystem::exists(searchPath / ".gitignore", ec)) {
          gitignore.loadFile(searchPath / ".gitignore");
        }
        fs::recursive_directory_iterator it(searchPath, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        for (; !ec && it != end; it.increment(ec)) {
          detail::checkCancelled(cancel);
          if (ec) break;
          const fs::path entryPath = it->path();
          const std::string relative = relativePosix(entryPath, searchPath);
          std::error_code entryEc;
          const bool isDir = fs::is_directory(entryPath, entryEc);
          if (isDir) {
            const std::string name = entryPath.filename().string();
            if (name == ".git") {
              it.disable_recursion_pending();
              continue;
            }
            if (gitignore.ignored(relative, true)) {
              it.disable_recursion_pending();
            }
            continue;
          }
          if (gitignore.ignored(relative, false)) continue;
          if (!glob.empty() && !detail::globMatch(glob, relative)) continue;
          std::error_code typeEc;
          if (!fs::is_regular_file(entryPath, typeEc)) continue;
          searchFile(entryPath, relative);
          if (matchLimitReached) break;
        }
      }
    }

    if (matches.empty()) {
      ToolResult result;
      result.content.push_back(ContentBlock::makeText("No matches found"));
      return result;
    }

    // Build output lines with optional context lines.
    std::vector<std::string> outputLines;
    int64_t outputLineCount = 0;
    int64_t outputBytes = 0;
    const int64_t maxStoreBytes = kDefaultMaxBytes + 1024;
    auto pushOutputLine = [&](std::string line) {
      if (outputBytes <= maxStoreBytes) outputLines.push_back(std::move(line));
      outputBytes += static_cast<int64_t>(line.size()) + 1;
      ++outputLineCount;
    };

    if (context <= 0) {
      for (const auto& match : matches) {
        pushOutputLine(match.file + ":" + std::to_string(match.lineNumber) + ": " + match.text);
      }
    } else {
      // Re-read files that have matches, emit matches and surrounding context lines.
      std::vector<size_t> order(matches.size());
      for (size_t i = 0; i < order.size(); ++i) order[i] = i;
      std::map<std::string, std::vector<MatchRecord>> grouped;
      for (const auto& match : matches) grouped[match.file].push_back(match);
      for (const auto& [displayPath, fileMatches] : grouped) {
        fs::path filePath = searchIsDirectory ? (searchPath / displayPath) : searchPath;
        std::string content;
        try {
          content = detail::readFileBytes(filePath);
        } catch (...) {
          continue;
        }
        const auto lines = splitLines(content);
        std::map<int, bool> included;  // line index 0-based -> isMatch
        for (const auto& match : fileMatches) {
          int base = match.lineNumber - 1;
          for (int j = std::max(0, base - context); j <= std::min<int>(static_cast<int>(lines.size()) - 1, base + context); ++j) {
            bool isMatch = j == base;
            auto found = included.find(j);
            if (found == included.end()) included[j] = isMatch;
            else found->second = found->second || isMatch;
          }
        }
        for (const auto& [index, isMatch] : included) {
          const std::string& raw = lines[static_cast<size_t>(index)];
          bool truncated = false;
          std::string text = truncateGrepLine(raw, truncated);
          if (truncated) linesTruncated = true;
          if (isMatch) {
            pushOutputLine(displayPath + ":" + std::to_string(index + 1) + ": " + text);
          } else {
            pushOutputLine(displayPath + "-" + std::to_string(index + 1) + "- " + text);
          }
        }
      }
    }

    const std::string rawOutput = [&]() {
      std::string joined;
      for (size_t i = 0; i < outputLines.size(); ++i) {
        if (i > 0) joined += "\n";
        joined += outputLines[i];
      }
      return joined;
    }();
    TruncationResult truncation = truncateHead(rawOutput, 1 << 30, kDefaultMaxBytes);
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
    const fs::path searchPath = detail::resolveToCwd(inputPath, effectiveCwd);
    std::error_code ec;
    if (!fs::exists(searchPath, ec)) {
      throw std::runtime_error("Path not found: " + searchPath.string());
    }
    if (!fs::is_directory(searchPath, ec)) {
      throw std::runtime_error("Not a directory: " + searchPath.string());
    }

    const bool ignoreCase = pattern == detail::toLower(pattern);
    std::vector<std::string> results;
    bool resultLimitReached = false;

    const std::string fndBinary = findSearchToolBinary("PI_CPP_FND", "fnd");
    if (!fndBinary.empty()) {
      std::vector<std::string> nativeArgs = {"--mode=fd", "--hidden", "--no-require-git",
                                             "--color=never"};
      ProcessCapture capture =
          runCapturedProcess(fndBinary, nativeArgs, searchPath, "fnd", cancel);
      if (capture.exitCode != 0) {
        std::string detail = trimWhitespace(capture.error);
        if (detail.empty()) detail = trimWhitespace(capture.output);
        throw std::runtime_error("find failed: " +
                                 (detail.empty() ? ("exit code " + std::to_string(capture.exitCode))
                                                 : detail));
      }
      for (std::string relative : splitOutputLines(capture.output)) {
        if (!relative.empty() && relative.back() == '/') relative.pop_back();
        relative = normalizeRelativeSearchPath(relative);
        if (relative.empty()) continue;
        if (hasGitComponent(relative)) continue;
        if (!detail::globMatch(pattern, relative, ignoreCase)) continue;
        if (static_cast<int64_t>(results.size()) >= limit) {
          resultLimitReached = true;
          break;
        }
        results.push_back(relative);
      }
    } else {
      detail::GitignoreMatcher gitignore;
      if (fs::exists(searchPath / ".gitignore", ec)) {
        gitignore.loadFile(searchPath / ".gitignore");
      }
      fs::recursive_directory_iterator it(searchPath, fs::directory_options::skip_permission_denied, ec);
      fs::recursive_directory_iterator end;
      for (; !ec && it != end; it.increment(ec)) {
        detail::checkCancelled(cancel);
        if (ec) break;
        const fs::path entryPath = it->path();
        const std::string relative = relativePosix(entryPath, searchPath);
        std::error_code entryEc;
        const bool isDir = fs::is_directory(entryPath, entryEc);
        if (isDir) {
          if (entryPath.filename().string() == ".git") {
            it.disable_recursion_pending();
            continue;
          }
          if (gitignore.ignored(relative, true)) {
            it.disable_recursion_pending();
            continue;
          }
        } else if (gitignore.ignored(relative, false)) {
          continue;
        }
        if (!detail::globMatch(pattern, relative, ignoreCase)) continue;
        if (static_cast<int64_t>(results.size()) >= limit) {
          resultLimitReached = true;
          break;
        }
        results.push_back(relative);
      }
    }
    std::sort(results.begin(), results.end());

    if (results.empty()) {
      ToolResult result;
      result.content.push_back(ContentBlock::makeText("No files found matching pattern"));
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
    if (resultLimitReached) {
      notices.push_back(std::to_string(limit) + " results limit reached");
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
