#include <chrono>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include <reproc++/reproc.hpp>

#include "internal.hpp"
#include "pi/tools/tools.hpp"

namespace pi::tools {

using pi::agent::CancelToken;
namespace fs = std::filesystem;

BashCommandResult finalizeBashCommandResult(const std::string& output,
                                            std::optional<int> exitCode,
                                            bool cancelled) {
  BashCommandResult result;
  result.cancelled = cancelled;
  result.exitCode = cancelled ? std::nullopt : exitCode;
  TruncationResult truncation = truncateTail(output);
  result.output = truncation.content;
  result.truncated = truncation.truncated;
  if (truncation.truncated) {
    try {
      const std::string fullPath = detail::tempFilePath("pi-bash", ".log");
      detail::writeFileBytes(fullPath, output);
      result.fullOutputPath = fullPath;
    } catch (const std::exception& error) {
      result.fullOutputError = error.what();
    }
  }
  return result;
}

BashCommandResult executeBashCommand(const std::string& command, const BashOptions& options,
                                     CancelToken& cancel,
                                     const std::function<void(const std::string&)>& onChunk) {
  BashResolution resolved = resolveBash(options);
  if (!resolved.found) throw std::runtime_error(resolved.error);

  std::vector<std::string> argv;
  argv.push_back(resolved.executable);
  for (const auto& arg : resolved.prefixArgs) argv.push_back(arg);
  argv.push_back("-c");
  argv.push_back(options.commandPrefix.empty() ? command
                                                : options.commandPrefix + "\n" + command);

  const fs::path cwd = options.cwd.empty() ? fs::current_path() : options.cwd;
  const std::string cwdString = cwd.string();
  reproc::process process;
  reproc::options procOptions;
  procOptions.working_directory = cwdString.c_str();
  procOptions.nonblocking = false;
  procOptions.redirect.in.type = reproc::redirect::discard;
  procOptions.redirect.out.type = reproc::redirect::pipe;
  procOptions.redirect.err.type = reproc::redirect::pipe;

  std::error_code ec = process.start(reproc::arguments(argv), procOptions);
  if (ec) throw std::runtime_error("Failed to start bash: " + ec.message());

  std::string output;
  bool cancelled = false;
  int exitStatus = -1;
  bool outOpen = true;
  bool errOpen = true;
  bool exited = false;
  uint8_t buffer[4096];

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
      std::string chunk(reinterpret_cast<const char*>(buffer), bytesRead);
      // Normalize CRLF-ish carriage returns like pi's bash executor.
      std::string cleaned;
      cleaned.reserve(chunk.size());
      for (char c : chunk) {
        if (c == '\r') continue;
        cleaned.push_back(c);
      }
      if (!cleaned.empty()) {
        output += cleaned;
        if (onChunk) onChunk(cleaned);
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
      cancelled = true;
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
      throw std::runtime_error("Failed to poll bash output: " + pollEc.message());
    }
    if (events & reproc::event::out) readStream(reproc::stream::out, outOpen);
    if (events & reproc::event::err) readStream(reproc::stream::err, errOpen);
    if (events & reproc::event::exit) {
      exited = true;
      if (!outOpen && !errOpen) break;
    }
    if (exited && !outOpen && !errOpen) break;
  }

  if (!cancelled) {
    auto [statusValue, waitEc] = process.wait(reproc::milliseconds(0));
    if (waitEc) {
      auto [infiniteStatus, infiniteEc] = process.wait(reproc::infinite);
      if (!infiniteEc) exitStatus = infiniteStatus;
    } else {
      exitStatus = statusValue;
    }
  }

  return finalizeBashCommandResult(output, std::optional<int>(exitStatus), cancelled);
}

}  // namespace pi::tools
