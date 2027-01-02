#include "internal.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <thread>

#include <reproc++/reproc.hpp>

#ifdef _WIN32
#include <io.h>
#else
#include <sys/wait.h>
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

bool isExecutableFile(const fs::path& path, bool windows) {
  std::error_code ec;
  if (!fs::exists(path, ec) || ec) return false;
  if (fs::is_directory(path, ec) || ec) return false;
  if (windows) return true;
#ifndef _WIN32
  return ::access(path.c_str(), X_OK) == 0;
#else
  return true;
#endif
}

BashResolution resolutionError(std::string detail) {
  BashResolution result;
  result.found = false;
  result.error =
      "Could not find bash. Install WSL or Git Bash and configure bash.path in settings.json "
      "or set PI_CPP_BASH. On Windows, commands use POSIX shell semantics and never fall back "
      "to cmd/PowerShell." +
      (detail.empty() ? std::string() : (" (" + detail + ")"));
  return result;
}

BashResolution foundBash(std::string executable, std::string source,
                         std::vector<std::string> prefixArgs = {}) {
  BashResolution result;
  result.found = true;
  result.executable = std::move(executable);
  result.source = std::move(source);
  result.prefixArgs = std::move(prefixArgs);
  return result;
}

std::vector<std::string> splitPathList(const std::string& value, char separator) {
  std::vector<std::string> parts;
  size_t start = 0;
  while (start <= value.size()) {
    size_t sep = value.find(separator, start);
    std::string part =
        sep == std::string::npos ? value.substr(start) : value.substr(start, sep - start);
    if (!part.empty()) parts.push_back(part);
    if (sep == std::string::npos) break;
    start = sep + 1;
  }
  return parts;
}

std::string formatTimeoutSeconds(double seconds) {
  std::ostringstream out;
  if (std::floor(seconds) == seconds) {
    out << static_cast<long long>(seconds);
  } else {
    out << seconds;
  }
  return out.str();
}

}  // namespace

BashResolution resolveBash(const BashOptions& options) {
  const bool windows =
      options.windows.value_or(
#ifdef _WIN32
          true
#else
          false
#endif
      );

  // Priority 1: explicit configured path (settings.json bash.path).
  if (!options.configuredPath.empty()) {
    const std::string configured = expandHome(options.configuredPath);
    if (isExecutableFile(configured, windows)) {
      return foundBash(configured, "config");
    }
    return resolutionError("configured bash.path is not an executable file: " + configured);
  }

  // Priority 2: PI_CPP_BASH.
  std::string envPath = options.envPath;
  if (envPath.empty() && options.useEnvironment) envPath = envValue("PI_CPP_BASH");
  if (!envPath.empty()) {
    envPath = expandHome(envPath);
    if (isExecutableFile(envPath, windows)) {
      return foundBash(envPath, "env");
    }
    return resolutionError("PI_CPP_BASH is not an executable file: " + envPath);
  }

  // Priority 3: PATH lookup.
  std::string pathValue = options.pathEnv;
  if (pathValue.empty() && options.useEnvironment) pathValue = envValue("PATH");
  const char separator = windows ? ';' : ':';
  const std::vector<std::string> names =
      windows ? std::vector<std::string>{"bash.exe", "bash"} : std::vector<std::string>{"bash"};
  for (const auto& dir : splitPathList(pathValue, separator)) {
    for (const auto& name : names) {
      fs::path candidate = fs::path(dir) / name;
      if (isExecutableFile(candidate, windows)) {
        return foundBash(candidate.string(), "path");
      }
    }
  }

  // Priority 4: common install paths and WSL probing.
  if (options.enableSystemProbes) {
    if (windows) {
      std::vector<std::string> commonPaths;
      std::string programFiles = envValue("ProgramFiles");
      if (programFiles.empty()) programFiles = "C:\\Program Files";
      std::string programFilesX86 = envValue("ProgramFiles(x86)");
      if (programFilesX86.empty()) programFilesX86 = "C:\\Program Files (x86)";
      std::string localAppData = envValue("LOCALAPPDATA");
      commonPaths.push_back(programFiles + "\\Git\\bin\\bash.exe");
      commonPaths.push_back(programFiles + "\\Git\\usr\\bin\\bash.exe");
      commonPaths.push_back(programFilesX86 + "\\Git\\bin\\bash.exe");
      commonPaths.push_back(programFilesX86 + "\\Git\\usr\\bin\\bash.exe");
      if (!localAppData.empty()) {
        commonPaths.push_back(localAppData + "\\Programs\\Git\\bin\\bash.exe");
        commonPaths.push_back(localAppData + "\\Programs\\Git\\usr\\bin\\bash.exe");
      }
      for (const auto& path : commonPaths) {
        if (isExecutableFile(path, windows)) return foundBash(path, "common");
      }

      std::string windir = envValue("WINDIR");
      if (windir.empty()) windir = "C:\\Windows";
      std::vector<std::string> wslPaths = {windir + "\\System32\\wsl.exe",
                                           "C:\\Windows\\System32\\wsl.exe"};
      for (const auto& path : wslPaths) {
        if (isExecutableFile(path, windows)) {
          return foundBash(path, "wsl", {"bash"});
        }
      }
    } else {
      const std::vector<std::string> commonPaths = {"/bin/bash", "/usr/bin/bash",
                                                    "/usr/local/bin/bash",
                                                    "/opt/homebrew/bin/bash"};
      for (const auto& path : commonPaths) {
        if (isExecutableFile(path, windows)) return foundBash(path, "common");
      }
    }
  }

  return resolutionError("no bash executable found");
}

namespace {

class BashTool : public Tool {
 public:
  explicit BashTool(BashOptions options) : options_(std::move(options)) {
    if (options_.cwd.empty()) {
      std::error_code ec;
      options_.cwd = fs::current_path(ec);
    }
  }

  std::string name() const override { return "bash"; }
  std::string promptSnippet() const override { return "Execute bash commands (ls, grep, find, etc.)"; }
  std::vector<std::string> promptGuidelines() const override {
    return {"You can inspect PI_* environment variables for current model and session details."};
  }
  std::string description() const override {
    std::string description =
        "Execute a bash command in the current working directory. Returns stdout and stderr. "
        "Output is truncated to last 2000 lines or 50KB (whichever is hit first). If truncated, "
        "full output is saved to a temp file. Optionally provide a timeout in seconds.";
    const bool windows =
        options_.windows.value_or(
#ifdef _WIN32
            true
#else
            false
#endif
        );
    if (windows) {
      description +=
          " On Windows, commands use POSIX shell semantics and must be executed through WSL or "
          "Git Bash (configure bash.path or PI_CPP_BASH).";
    }
    return description;
  }
  Json parameters() const override {
    return Json::parse(
        R"json({"type":"object","properties":{"command":{"type":"string","description":"Shell command to execute"},"timeout":{"type":"number","description":"Timeout in seconds (optional, no default timeout)"}},"required":["command"]})json");
  }

  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return execute(toolCallId, args, cancel, onUpdate, ToolExecutionContext{});
  }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate, const ToolExecutionContext& context) override {
    detail::checkCancelled(cancel);
    const std::string command = detail::requireString(args, "command");
    auto timeoutOpt = detail::optionalNumber(args, "timeout");

    double timeoutSeconds = 0.0;
    bool hasTimeout = false;
    if (timeoutOpt) {
      const double value = *timeoutOpt;
      if (!std::isfinite(value) || value <= 0) {
        throw std::runtime_error("Invalid timeout: must be a finite number of seconds");
      }
      const double maxSeconds = 2147483.647;
      if (value > maxSeconds) {
        throw std::runtime_error("Invalid timeout: maximum is 2147483.647 seconds");
      }
      timeoutSeconds = value;
      hasTimeout = true;
    }

    BashResolution resolved = resolveBash(options_);
    if (!resolved.found) {
      throw std::runtime_error(resolved.error);
    }

    std::vector<std::string> argv;
    argv.push_back(resolved.executable);
    for (const auto& arg : resolved.prefixArgs) argv.push_back(arg);
    argv.push_back("-c");
    argv.push_back(options_.commandPrefix.empty() ? command
                                                   : options_.commandPrefix + "\n" + command);

    const std::string cwdString =
        (context.cwd.empty() ? options_.cwd : context.cwd).string();
    reproc::process process;
    reproc::options procOptions;
    procOptions.working_directory = cwdString.c_str();
    procOptions.nonblocking = false;
    procOptions.redirect.in.type = reproc::redirect::discard;
    procOptions.redirect.out.type = reproc::redirect::pipe;
    procOptions.redirect.err.type = reproc::redirect::pipe;

    std::error_code ec = process.start(reproc::arguments(argv), procOptions);
    if (ec) {
      throw std::runtime_error("Failed to start bash: " + ec.message());
    }

    std::string output;
    std::string streamError;
    int exitStatus = -1;
    bool aborted = false;
    bool timedOut = false;
    bool exited = false;
    bool outOpen = true;
    bool errOpen = true;
    // When the shell itself exits before the deadline while a background
    // process keeps its pipes open, the timeout message reports the shell's
    // real exit (upstream #11613). reproc only signals exit once every process
    // holding its markers has closed them, so on POSIX we watch the shell pid
    // directly with `waitid(..., WNOWAIT)` (status observed, not reaped).
    bool shellExitKnown = false;
    int shellExitCode = -1;
    std::chrono::steady_clock::time_point shellExitedAt;
    int shellPid = -1;
    {
      auto [pid, pidEc] = process.pid();
      if (!pidEc) shellPid = pid;
    }
    auto probeShellExit = [&]() {
#ifndef _WIN32
      if (shellExitKnown || shellPid <= 0) return;
      siginfo_t info{};
      if (::waitid(P_PID, static_cast<id_t>(shellPid), &info,
                   WEXITED | WNOHANG | WNOWAIT) != 0 ||
          info.si_pid != shellPid) {
        return;
      }
      if (info.si_code == CLD_EXITED) {
        shellExitCode = info.si_status;
      } else if (info.si_code == CLD_KILLED || info.si_code == CLD_DUMPED) {
        shellExitCode = 128 + info.si_status;
      } else {
        return;
      }
      shellExitedAt = std::chrono::steady_clock::now();
      shellExitKnown = true;
#endif
    };
    const auto startedAt = std::chrono::steady_clock::now();
    auto lastUpdateAt = startedAt;
    uint8_t buffer[4096];

    auto emitUpdate = [&](bool force) {
      if (!onUpdate) return;
      auto now = std::chrono::steady_clock::now();
      if (!force && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastUpdateAt).count() <
                       100) {
        return;
      }
      lastUpdateAt = now;
      ToolResult partial;
      partial.content.push_back(ContentBlock::makeText(output));
      onUpdate(partial);
    };

    auto appendOutput = [&](const uint8_t* data, size_t size) {
      output.append(reinterpret_cast<const char*>(data), size);
      emitUpdate(false);
    };

    auto readStream = [&](reproc::stream which, bool& open) {
      if (!open) return;
      for (int iteration = 0; iteration < 64; ++iteration) {
        auto [bytesRead, readEc] = process.read(which, buffer, sizeof(buffer));
        if (readEc == std::errc::broken_pipe) {
          process.close(which);
          open = false;
          return;
        }
        if (readEc) {
          if (readEc.value() == EAGAIN || readEc.value() == EWOULDBLOCK) {
            return;
          }
          process.close(which);
          open = false;
          streamError = readEc.message();
          return;
        }
        if (bytesRead == 0) {
          process.close(which);
          open = false;
          return;
        }
        appendOutput(buffer, bytesRead);
        if (bytesRead < sizeof(buffer)) {
          // Keep reading until the pipe would block or closes.
        }
      }
    };

    auto stopProcess = [&]() {
      process.terminate();
      auto [statusValue, waitEc] = process.wait(reproc::milliseconds(500));
      if (waitEc) {
        process.kill();
        std::tie(statusValue, waitEc) = process.wait(reproc::infinite);
      }
      exitStatus = statusValue;
    };

    while (true) {
      if (cancel.isCancelled()) {
        aborted = true;
        stopProcess();
        break;
      }
      if (hasTimeout) {
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - startedAt)
                           .count();
        if (elapsed >= static_cast<long long>(timeoutSeconds * 1000.0)) {
          timedOut = true;
          stopProcess();
          break;
        }
      }
      int interests = 0;
      if (outOpen) interests |= reproc::event::out;
      if (errOpen) interests |= reproc::event::err;
      if (!exited) interests |= reproc::event::exit;
      if (interests == 0) break;

      auto [events, pollEc] = process.poll(interests, reproc::milliseconds(25));
      probeShellExit();
      if (pollEc) {
        if (pollEc == std::errc::broken_pipe) {
          exited = true;
          break;
        }
        streamError = pollEc.message();
        break;
      }
      if (events & reproc::event::out) readStream(reproc::stream::out, outOpen);
      if (events & reproc::event::err) readStream(reproc::stream::err, errOpen);
      if (events & reproc::event::exit) {
        exited = true;
        if (!shellExitKnown) {
          auto [exitValue, exitEc] = process.wait(reproc::milliseconds(0));
          if (!exitEc) {
            shellExitCode = exitValue;
            shellExitedAt = std::chrono::steady_clock::now();
            shellExitKnown = true;
          }
        }
        if (!outOpen && !errOpen) break;
      }
      if (exited && !outOpen && !errOpen) break;
    }

    if (!aborted && !timedOut) {
      if (streamError.empty()) {
        auto [statusValue, waitEc] = process.wait(reproc::milliseconds(0));
        if (waitEc) {
          auto [infiniteStatus, infiniteEc] = process.wait(reproc::infinite);
          if (!infiniteEc) exitStatus = infiniteStatus;
        } else {
          exitStatus = statusValue;
        }
      }
    }
    emitUpdate(true);

    auto formatOutput = [&](const std::string& emptyText) {
      TruncationResult truncation = truncateTail(output);
      ToolResult shaped;
      std::string text = truncation.content;
      if (text.empty()) text = emptyText;
      if (truncation.truncated) {
        Json details = Json::object();
        details.set("truncation", detail::truncationToJson(truncation));
        std::string fullOutputNotice;
        const std::string fullPath = detail::tempFilePath("pi-bash", ".log");
        try {
          detail::writeFileBytes(fullPath, output);
          details.set("fullOutputPath", fullPath);
          fullOutputNotice = "Full output: " + fullPath;
        } catch (const std::exception& error) {
          details.set("fullOutputError", error.what());
          fullOutputNotice = std::string("Could not save the full output: ") + error.what();
        }
        shaped.details = details;
        const int64_t startLine = truncation.totalLines - truncation.outputLines + 1;
        const int64_t endLine = truncation.totalLines;
        if (truncation.lastLinePartial) {
          text += "\n\n[Showing last " + formatSize(truncation.outputBytes) + " of line " +
                  std::to_string(startLine) + ". " + fullOutputNotice + "]";
        } else if (truncation.truncatedBy == "lines") {
          text += "\n\n[Showing lines " + std::to_string(startLine) + "-" +
                  std::to_string(endLine) + " of " + std::to_string(truncation.totalLines) + ". " +
                  fullOutputNotice + "]";
        } else {
          text += "\n\n[Showing lines " + std::to_string(startLine) + "-" +
                  std::to_string(endLine) + " of " + std::to_string(truncation.totalLines) + " (" +
                  formatSize(kDefaultMaxBytes) + " limit). " + fullOutputNotice + "]";
        }
      }
      shaped.content.push_back(ContentBlock::makeText(text));
      return shaped;
    };

    if (aborted) {
      ToolResult shaped = formatOutput("");
      std::string text = shaped.content.empty() ? "" : shaped.content[0].text;
      if (text.empty() || text == "(no output)") text.clear();
      throw std::runtime_error(text.empty() ? "Command aborted"
                                            : (text + "\n\nCommand aborted"));
    }
    if (timedOut) {
      ToolResult shaped = formatOutput("");
      std::string text = shaped.content.empty() ? "" : shaped.content[0].text;
      if (text == "(no output)") text.clear();
      std::string status =
          "Command timed out after " + formatTimeoutSeconds(timeoutSeconds) + " seconds";
      if (shellExitKnown) {
        const double seconds =
            std::chrono::duration<double>(shellExitedAt - startedAt).count();
        const double rounded = std::round(seconds * 10.0) / 10.0;
        char secondsText[32];
        std::snprintf(secondsText, sizeof(secondsText), "%.1f", rounded);
        std::string secondsLabel(secondsText);
        if (secondsLabel.size() > 2 &&
            secondsLabel.compare(secondsLabel.size() - 2, 2, ".0") == 0) {
          secondsLabel.resize(secondsLabel.size() - 2);
        }
        status += ". The shell exited with code " + std::to_string(shellExitCode) + " after " +
                  secondsLabel +
                  " seconds, but background processes it started kept writing output until the "
                  "timeout.";
      }
      throw std::runtime_error(text.empty() ? status : (text + "\n\n" + status));
    }
    if (!streamError.empty()) {
      throw std::runtime_error("Failed to read bash output: " + streamError);
    }

    ToolResult result = formatOutput("(no output)");
    if (exitStatus != 0) {
      std::string text = result.content.empty() ? "" : result.content[0].text;
      if (text.empty()) text = "(no output)";
      text += "\n\nCommand exited with code " + std::to_string(exitStatus);
      result.content.clear();
      result.content.push_back(ContentBlock::makeText(text));
      result.isError = true;
    }
    constexpr size_t kStructuredOutputMaxBytes = 1024 * 1024;
    const bool structuredTruncated = output.size() > kStructuredOutputMaxBytes;
    Json structured = Json::object();
    structured.set("output", structuredTruncated ? output.substr(0, kStructuredOutputMaxBytes)
                                                  : output);
    structured.set("truncated", structuredTruncated);
    if (structuredTruncated && result.details.isObject()) {
      if (const Json* fullPath = result.details.find("fullOutputPath");
          fullPath && fullPath->isString()) {
        structured.set("full_output_path", fullPath->asString());
      }
      if (const Json* fullError = result.details.find("fullOutputError");
          fullError && fullError->isString()) {
        structured.set("full_output_error", fullError->asString());
      }
    }
    structured.set("exit_code", static_cast<int64_t>(exitStatus));
    // Upstream rounds to 0.1s precision: Math.round(ms / 100) / 10.
    const double elapsedMs = std::chrono::duration_cast<std::chrono::microseconds>(
                                 std::chrono::steady_clock::now() - startedAt)
                                 .count() /
                             1000.0;
    const double wallSeconds = std::round(elapsedMs / 100.0) / 10.0;
    structured.set("wall_time_seconds", wallSeconds);
    result.structuredContent = std::move(structured);
    return result;
  }

 private:
  BashOptions options_;
};

}  // namespace

std::shared_ptr<pi::agent::Tool> createBashTool(BashOptions options) {
  return std::make_shared<BashTool>(std::move(options));
}

}  // namespace pi::tools
