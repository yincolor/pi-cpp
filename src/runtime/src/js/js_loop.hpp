#pragma once

#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

#include "js_runtime.hpp"
#include "pi/ai/json.hpp"

namespace pi::runtime::js {

class JsLoopImpl;

// Handle to a JavaScript Promise created on a JsLoop thread. resolve/reject
// are thread-safe: they enqueue settlement onto the loop thread. The handle
// does not keep the loop alive; calls after the loop is destroyed are no-ops.
class PromiseResolver {
 public:
  PromiseResolver() = default;
  PromiseResolver(const PromiseResolver&) = delete;
  PromiseResolver& operator=(const PromiseResolver&) = delete;
  PromiseResolver(PromiseResolver&& other) noexcept;
  PromiseResolver& operator=(PromiseResolver&& other) noexcept;

  bool valid() const { return id_ != 0 && !impl_.expired(); }
  void resolve(const pi::ai::Json& value);
  void reject(const std::string& message);

 private:
  friend class JsLoop;
  std::weak_ptr<JsLoopImpl> impl_;
  uint64_t id_ = 0;
};

// Dedicated event-loop thread owning a JsRuntime. External threads submit work
// via post()/callSync(); timers, promise jobs and async promise settlement run
// on the loop thread.
// Runs one queued task posted to the current thread's JsLoop (used while
// awaiting a JS promise so host callbacks can be delivered). No-op off-loop.
bool pumpLoopTasksOnCurrentThread();

class JsLoop {
 public:
  JsLoop();
  ~JsLoop();

  JsLoop(const JsLoop&) = delete;
  JsLoop& operator=(const JsLoop&) = delete;

  // Stops the loop thread (draining already queued tasks). Idempotent.
  void stop();
  bool isStopped() const;
  bool isLoopThread() const;
  std::thread::id loopThreadId() const;

  // Enqueues a task to run on the loop thread. Ignored after stop().
  void post(std::function<void(JsRuntime&)> task);

  // Runs a task on the loop thread and waits for completion. Rethrows any
  // exception thrown by the task.
  void runSync(std::function<void(JsRuntime&)> task);

  template <typename F>
  auto callSync(F&& fn) -> decltype(fn(std::declval<JsRuntime&>())) {
    using R = decltype(fn(std::declval<JsRuntime&>()));
    if (isLoopThread()) {
      return fn(runtimeOnLoopThread());
    }
    if (isStopped()) {
      throw std::runtime_error("JsLoop is stopped");
    }
    std::promise<R> promise;
    auto future = promise.get_future();
    postInternal([&fn, &promise](JsRuntime& runtime) {
      try {
        if constexpr (std::is_void<R>::value) {
          fn(runtime);
          promise.set_value();
        } else {
          promise.set_value(fn(runtime));
        }
      } catch (...) {
        promise.set_exception(std::current_exception());
      }
    });
    return future.get();
  }

  // Creates a promise on the loop thread and binds `resolver` to it. Must be
  // called on the loop thread (e.g. from inside callSync). Returns the JS
  // Promise value.
  JsValue newPromise(PromiseResolver* resolver);

  // Cooperative interruption: thread-safe; stops busy JS with an
  // InternalError("interrupted") exception. Clear before running new tasks.
  void requestInterrupt();
  void clearInterrupt();

  // Default per-task watchdog applied to queued tasks and microtask/timer
  // pumps when the runtime has no outer deadline armed (0 disables). Guards
  // against extension infinite loops on the loop thread.
  void setExecutionTimeoutMs(int64_t timeout_ms);

  // Sets the callback invoked for uncaught exceptions from timers/jobs/plain
  // posted tasks. Thread-safe. Without a handler errors are written to stderr.
  void setErrorHandler(std::function<void(const std::string&)> handler);

  // Runtime access for code already running on the loop thread. Calling this
  // from another thread is a programming error.
  JsRuntime& runtimeOnLoopThread();

 private:
  friend class PromiseResolver;
  void postInternal(std::function<void(JsRuntime&)> task);
  void threadMain();

  std::shared_ptr<JsLoopImpl> impl_;
  std::thread thread_;
};

}  // namespace pi::runtime::js
