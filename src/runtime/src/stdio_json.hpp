#pragma once

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "pi/agent/cancel.hpp"
#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

// Shared newline-delimited JSON process channel used by the executable
// extension host (Phase 2A) and the MCP stdio client (Phase 2B).
//
// The channel is intentionally not internally locked: callers serialize a
// complete request/response exchange with their own mutex.
class JsonlProcess {
 public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;

  JsonlProcess(std::string name, std::string command, std::vector<std::string> args,
               std::map<std::string, std::string> env, std::filesystem::path cwd,
               bool captureStderr = false);
  ~JsonlProcess();

  JsonlProcess(const JsonlProcess&) = delete;
  JsonlProcess& operator=(const JsonlProcess&) = delete;

  bool start(std::string* error = nullptr);
  void stop();
  bool started() const { return started_; }

  void writeLine(const std::string& payload, TimePoint deadline,
                 pi::agent::CancelToken* cancel = nullptr);
  // Returns false on deadline timeout. Throws on EOF/exit/process error/cancel.
  bool readLine(std::string& line, TimePoint deadline, pi::agent::CancelToken* cancel = nullptr);
  // Non-blocking read of one captured stderr line (requires captureStderr=true).
  // Returns false when no complete line is currently available.
  bool readStderrLine(std::string& line);

 private:
  struct Impl;

  std::string name_;
  std::string command_;
  std::vector<std::string> args_;
  std::map<std::string, std::string> env_;
  std::filesystem::path cwd_;
  bool captureStderr_ = false;
  std::unique_ptr<Impl> impl_;
  std::string outBuffer_;
  bool started_ = false;
  bool sawExit_ = false;
};

}  // namespace pi::runtime::detail
