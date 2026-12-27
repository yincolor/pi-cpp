#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <vector>

namespace pi::agent {

// Cooperative cancellation primitive (C++17): atomic flag + condition variable,
// intentionally not std::stop_source (C++20).
class CancelToken {
 public:
  CancelToken() = default;
  CancelToken(const CancelToken&) = delete;
  CancelToken& operator=(const CancelToken&) = delete;
  CancelToken(CancelToken&&) = delete;
  CancelToken& operator=(CancelToken&&) = delete;

  bool isCancelled() const;
  void cancel();

  // Registers a callback invoked once when cancel() is called. If the token is
  // already cancelled, the callback is invoked immediately on the caller thread.
  // Callbacks are invoked without holding the internal lock.
  void onCancel(std::function<void()> callback);

  // Blocks until cancelled or the timeout expires. Returns isCancelled().
  bool waitFor(std::chrono::milliseconds timeout);

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool cancelled_ = false;
  std::vector<std::function<void()>> callbacks_;
};

}  // namespace pi::agent
