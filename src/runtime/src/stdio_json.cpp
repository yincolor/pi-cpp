#include "stdio_json.hpp"

#include <algorithm>
#include <mutex>
#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>

#include <reproc++/reproc.hpp>
#ifndef _WIN32
#include <signal.h>
#endif

namespace pi::runtime::detail {

namespace {

bool isWouldBlock(const std::error_code& ec) {
  return ec == std::errc::resource_unavailable_try_again ||
         ec == std::errc::operation_would_block;
}

}  // namespace

struct JsonlProcess::Impl {
  reproc::process process;
  std::string errBuffer;
};

JsonlProcess::JsonlProcess(std::string name, std::string command, std::vector<std::string> args,
                           std::map<std::string, std::string> env, std::filesystem::path cwd,
                           bool captureStderr)
    : name_(std::move(name)),
      command_(std::move(command)),
      args_(std::move(args)),
      env_(std::move(env)),
      cwd_(std::move(cwd)),
      captureStderr_(captureStderr) {}

JsonlProcess::~JsonlProcess() { stop(); }

bool JsonlProcess::start(std::string* error) {
#ifndef _WIN32
  static std::once_flag ignoreSigpipeOnce;
  std::call_once(ignoreSigpipeOnce, []() {
    struct sigaction action {};
    action.sa_handler = SIG_IGN;
    sigemptyset(&action.sa_mask);
    sigaction(SIGPIPE, &action, nullptr);
  });
#endif
  if (started_) return true;
  impl_ = std::make_unique<Impl>();
  std::vector<std::string> argv;
  argv.push_back(command_);
  for (const auto& arg : args_) argv.push_back(arg);

  reproc::options options;
  options.redirect.in.type = reproc::redirect::pipe;
  options.redirect.out.type = reproc::redirect::pipe;
  options.redirect.err.type =
      captureStderr_ ? reproc::redirect::pipe : reproc::redirect::parent;
  if (!env_.empty()) options.env.extra = reproc::env(env_);
  const std::string cwdString = cwd_.string();
  if (!cwdString.empty()) options.working_directory = cwdString.c_str();

  auto ec = impl_->process.start(reproc::arguments(argv), options);
  if (ec) {
    if (error) *error = ec.message();
    impl_.reset();
    return false;
  }
  started_ = true;
  sawExit_ = false;
  outBuffer_.clear();
  impl_->errBuffer.clear();
  return true;
}

void JsonlProcess::stop() {
  if (!started_ || !impl_) return;
  impl_->process.close(reproc::stream::in);
  auto [status, waitEc] = impl_->process.wait(reproc::milliseconds(150));
  (void)status;
  if (waitEc) {
    impl_->process.terminate();
    auto [status2, waitEc2] = impl_->process.wait(reproc::milliseconds(300));
    (void)status2;
    if (waitEc2) {
      impl_->process.kill();
      impl_->process.wait(reproc::milliseconds(1000));
    }
  }
  started_ = false;
}

void JsonlProcess::writeLine(const std::string& payload, TimePoint deadline,
                             pi::agent::CancelToken* cancel) {
  if (!started_ || !impl_) throw std::runtime_error("Process '" + name_ + "' is not running");
  if (sawExit_) throw std::runtime_error("Process '" + name_ + "' exited");
  const std::string data = payload + "\n";
  size_t offset = 0;
  while (offset < data.size()) {
    if (cancel && cancel->isCancelled()) throw std::runtime_error("Operation aborted");
    auto [written, ec] = impl_->process.write(
        reinterpret_cast<const uint8_t*>(data.data() + offset), data.size() - offset);
    if (ec) {
      if (isWouldBlock(ec)) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now());
        if (remaining.count() <= 0) {
          throw std::runtime_error("Process '" + name_ + "' timed out writing request");
        }
        const auto wait = std::min<std::chrono::milliseconds>(
            remaining, std::chrono::milliseconds(50));
        auto [events, pollEc] = impl_->process.poll(
            reproc::event::in, reproc::milliseconds(static_cast<int>(wait.count())));
        (void)events;
        if (pollEc && pollEc != std::errc::timed_out) {
          throw std::runtime_error("Process '" + name_ + "' write failed: " + pollEc.message());
        }
        continue;
      }
      throw std::runtime_error("Process '" + name_ + "' write failed: " + ec.message());
    }
    offset += written;
    if (written == 0) {
      if (Clock::now() >= deadline) {
        throw std::runtime_error("Process '" + name_ + "' timed out writing request");
      }
    }
  }
}

bool JsonlProcess::readLine(std::string& line, TimePoint deadline,
                            pi::agent::CancelToken* cancel) {
  if (!started_ || !impl_) throw std::runtime_error("Process '" + name_ + "' is not running");
  for (;;) {
    if (cancel && cancel->isCancelled()) throw std::runtime_error("Operation aborted");
    const size_t newline = outBuffer_.find('\n');
    if (newline != std::string::npos) {
      line = outBuffer_.substr(0, newline);
      outBuffer_.erase(0, newline + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      return true;
    }

    bool readAny = false;
    for (int iteration = 0; iteration < 64; ++iteration) {
      uint8_t buffer[4096];
      auto [bytesRead, readEc] = impl_->process.read(reproc::stream::out, buffer, sizeof(buffer));
      if (readEc) {
        if (isWouldBlock(readEc)) break;
        if (readEc == std::errc::broken_pipe) {
          sawExit_ = true;
          break;
        }
        throw std::runtime_error("Process '" + name_ + "' read failed: " + readEc.message());
      }
      if (bytesRead == 0) {
        sawExit_ = true;
        break;
      }
      outBuffer_.append(reinterpret_cast<const char*>(buffer), bytesRead);
      readAny = true;
      if (bytesRead < sizeof(buffer)) break;
    }
    if (!outBuffer_.empty() && outBuffer_.back() == '\n') continue;
    if (sawExit_) {
      bool hasNewlineAfter = outBuffer_.find('\n') != std::string::npos;
      if (hasNewlineAfter) continue;
      auto [status, waitEc] = impl_->process.wait(reproc::milliseconds(0));
      std::string detail = waitEc ? std::string() : " (exit code " + std::to_string(status) + ")";
      throw std::runtime_error("Process '" + name_ + "' exited before responding" + detail);
    }
    if (readAny) continue;

    auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    if (remainingMs.count() <= 0) return false;
    const auto wait = std::min<std::chrono::milliseconds>(
        remainingMs, std::chrono::milliseconds(50));
    auto [events, pollEc] = impl_->process.poll(
        reproc::event::out | reproc::event::exit,
        reproc::milliseconds(static_cast<int>(wait.count())));
    if (pollEc) {
      if (pollEc == std::errc::timed_out) continue;
      throw std::runtime_error("Process '" + name_ + "' poll failed: " + pollEc.message());
    }
    if (events & reproc::event::exit) sawExit_ = true;
  }
}

bool JsonlProcess::readStderrLine(std::string& line) {
  if (!captureStderr_ || !started_ || !impl_) return false;
  for (;;) {
    const size_t newline = impl_->errBuffer.find('\n');
    if (newline != std::string::npos) {
      line = impl_->errBuffer.substr(0, newline);
      impl_->errBuffer.erase(0, newline + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      return true;
    }
    auto [events, pollEc] = impl_->process.poll(reproc::event::err, reproc::milliseconds(0));
    if (pollEc && pollEc != std::errc::timed_out) break;
    if ((events & reproc::event::err) == 0) break;
    uint8_t buffer[4096];
    auto [bytesRead, readEc] = impl_->process.read(reproc::stream::err, buffer, sizeof(buffer));
    if (readEc) {
      if (isWouldBlock(readEc)) break;
      break;
    }
    if (bytesRead == 0) break;
    impl_->errBuffer.append(reinterpret_cast<const char*>(buffer), bytesRead);
  }
  const size_t newline = impl_->errBuffer.find('\n');
  if (newline != std::string::npos) {
    line = impl_->errBuffer.substr(0, newline);
    impl_->errBuffer.erase(0, newline + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
  }
  return false;
}

}  // namespace pi::runtime::detail
