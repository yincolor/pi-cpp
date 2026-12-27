#include "pi/ai/config_value.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <reproc++/reproc.hpp>

namespace pi::ai {

namespace {

std::string envValue(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string trimWhitespace(std::string value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool runShellCommand(const std::string& command, std::string* output, std::string* error) {
  std::vector<std::string> argv;
#ifdef _WIN32
  argv = {"cmd.exe", "/d", "/s", "/c", command};
#else
  argv = {"/bin/sh", "-c", command};
#endif
  reproc::process process;
  reproc::options procOptions;
  procOptions.nonblocking = false;
  procOptions.redirect.in.type = reproc::redirect::discard;
  procOptions.redirect.out.type = reproc::redirect::pipe;
  procOptions.redirect.err.type = reproc::redirect::discard;
  std::error_code ec = process.start(reproc::arguments(argv), procOptions);
  if (ec) {
    if (error) *error = ec.message();
    return false;
  }
  std::string collected;
  bool outOpen = true;
  bool exited = false;
  int exitStatus = -1;
  uint8_t buffer[4096];
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  bool timedOut = false;

  auto readOut = [&]() {
    if (!outOpen) return;
    for (int i = 0; i < 64; ++i) {
      auto [bytes, readEc] = process.read(reproc::stream::out, buffer, sizeof(buffer));
      if (readEc == std::errc::broken_pipe) {
        process.close(reproc::stream::out);
        outOpen = false;
        return;
      }
      if (readEc) {
        if (readEc.value() == EAGAIN || readEc.value() == EWOULDBLOCK) return;
        process.close(reproc::stream::out);
        outOpen = false;
        return;
      }
      if (bytes == 0) {
        process.close(reproc::stream::out);
        outOpen = false;
        return;
      }
      collected.append(reinterpret_cast<const char*>(buffer), bytes);
    }
  };

  while (true) {
    if (std::chrono::steady_clock::now() >= deadline) {
      timedOut = true;
      process.terminate();
      auto [statusValue, waitEc] = process.wait(reproc::milliseconds(200));
      if (waitEc) {
        process.kill();
        std::tie(statusValue, waitEc) = process.wait(reproc::infinite);
      }
      exitStatus = statusValue;
      break;
    }
    int interests = 0;
    if (outOpen) interests |= reproc::event::out;
    if (!exited) interests |= reproc::event::exit;
    if (interests == 0) break;
    auto [events, pollEc] = process.poll(interests, reproc::milliseconds(25));
    if (pollEc) {
      if (pollEc == std::errc::broken_pipe) {
        exited = true;
        break;
      }
      if (error) *error = pollEc.message();
      process.kill();
      process.wait(reproc::infinite);
      return false;
    }
    if (events & reproc::event::out) readOut();
    if (events & reproc::event::exit) {
      exited = true;
      if (!outOpen) break;
    }
  }
  if (!timedOut) readOut();
  if (!timedOut) {
    auto [statusValue, waitEc] = process.wait(reproc::milliseconds(1000));
    if (waitEc) {
      process.kill();
      std::tie(statusValue, waitEc) = process.wait(reproc::infinite);
    }
    if (!waitEc) exitStatus = statusValue;
  }
  if (outOpen) process.close(reproc::stream::out);
  if (timedOut) {
    if (error) *error = "command timed out";
    return false;
  }
  if (exitStatus != 0) {
    if (error) *error = "command exited with status " + std::to_string(exitStatus);
    return false;
  }
  std::string value = trimWhitespace(collected);
  if (value.empty()) {
    if (error) *error = "command returned empty output";
    return false;
  }
  if (output) *output = value;
  return true;
}

bool executeCommand(const std::string& fullConfig, bool cacheCommands, std::string* out,
                    std::string* error) {
  struct CacheEntry {
    bool ok = false;
    std::string value;
    std::string error;
  };
  static std::mutex cacheMutex;
  static std::map<std::string, CacheEntry> cache;
  if (cacheCommands) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto found = cache.find(fullConfig);
    if (found != cache.end()) {
      if (!found->second.ok) {
        if (error) *error = found->second.error;
        return false;
      }
      if (out) *out = found->second.value;
      return true;
    }
  }
  std::string value;
  std::string commandError;
  const bool ok = runShellCommand(fullConfig.substr(1), &value, &commandError);
  if (cacheCommands) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    CacheEntry entry;
    entry.ok = ok;
    entry.value = value;
    entry.error = commandError;
    cache.emplace(fullConfig, entry);
  }
  if (!ok) {
    if (error) *error = commandError;
    return false;
  }
  if (out) *out = value;
  return true;
}

bool isEnvNameStart(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
bool isEnvNameChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string lookupEnv(const std::string& name, const std::map<std::string, std::string>& envOverride) {
  auto found = envOverride.find(name);
  if (found != envOverride.end() && !found->second.empty()) return found->second;
  return envValue(name.c_str());
}

}  // namespace

bool isCommandConfigValue(const std::string& config) {
  return !config.empty() && config[0] == '!';
}

bool resolveConfigValue(const std::string& config,
                        const std::map<std::string, std::string>& envOverride,
                        std::string* out, bool* wasCommand, std::string* error,
                        bool cacheCommands) {
  if (wasCommand) *wasCommand = false;
  if (error) error->clear();
  if (config.empty()) {
    if (out) out->clear();
    return true;
  }
  if (config[0] == '!') {
    if (wasCommand) *wasCommand = true;
    return executeCommand(config, cacheCommands, out, error);
  }
  std::string resolved;
  size_t i = 0;
  while (i < config.size()) {
    const char c = config[i];
    if (c != '$') {
      resolved.push_back(c);
      ++i;
      continue;
    }
    if (i + 1 >= config.size()) {
      resolved.push_back('$');
      ++i;
      continue;
    }
    const char next = config[i + 1];
    if (next == '$' || next == '!') {
      resolved.push_back(next);
      i += 2;
      continue;
    }
    if (next == '{') {
      const size_t end = config.find('}', i + 2);
      if (end == std::string::npos) {
        resolved.push_back('$');
        ++i;
        continue;
      }
      const std::string name = config.substr(i + 2, end - i - 2);
      if (!name.empty() && isEnvNameStart(name[0])) {
        bool valid = true;
        for (char ch : name) {
          if (!isEnvNameChar(ch)) {
            valid = false;
            break;
          }
        }
        if (valid) {
          const std::string value = lookupEnv(name, envOverride);
          if (value.empty()) {
            if (error) *error = "environment variable " + name + " is not set";
            return false;
          }
          resolved += value;
          i = end + 1;
          continue;
        }
      }
      resolved += config.substr(i, end - i + 1);
      i = end + 1;
      continue;
    }
    if (isEnvNameStart(next)) {
      size_t end = i + 1;
      while (end < config.size() && isEnvNameChar(config[end])) ++end;
      const std::string name = config.substr(i + 1, end - i - 1);
      const std::string value = lookupEnv(name, envOverride);
      if (value.empty()) {
        if (error) *error = "environment variable " + name + " is not set";
        return false;
      }
      resolved += value;
      i = end;
      continue;
    }
    resolved.push_back('$');
    ++i;
  }
  if (out) *out = resolved;
  return true;
}

}  // namespace pi::ai
