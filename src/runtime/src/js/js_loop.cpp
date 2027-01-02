#include "js_loop.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace pi::runtime::js {

class JsLoopImpl {
 public:
  struct PendingPromise {
    JSValue resolve = JS_UNDEFINED;
    JSValue reject = JS_UNDEFINED;
  };

  void enqueue(std::function<void(JsRuntime&)> task) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (stopped) return;
      queue.push_back(std::move(task));
      pending_tasks = true;
    }
    cv.notify_all();
  }

  void invokeError(const std::string& message) {
    std::function<void(const std::string&)> handler;
    {
      std::lock_guard<std::mutex> lock(mutex);
      handler = error_handler;
    }
    if (handler) {
      try {
        handler(message);
      } catch (...) {
      }
    } else {
      std::cerr << "[js_loop] uncaught JavaScript error: " << message << "\n";
    }
  }

  std::mutex mutex;
  std::condition_variable cv;
  std::deque<std::function<void(JsRuntime&)>> queue;
  bool pending_tasks = false;
  bool stop_requested = false;
  bool stopped = false;
  bool running = false;
  std::thread::id thread_id{};
  std::string startup_error;
  std::atomic<bool> interrupt_requested{false};
  std::atomic<int64_t> execution_timeout_ms{0};
  std::function<void(const std::string&)> error_handler;
  std::unordered_map<uint64_t, PendingPromise> promises;
  uint64_t next_promise_id = 1;
};

PromiseResolver::PromiseResolver(PromiseResolver&& other) noexcept
    : impl_(std::move(other.impl_)), id_(other.id_) {
  other.id_ = 0;
}

PromiseResolver& PromiseResolver::operator=(PromiseResolver&& other) noexcept {
  if (this != &other) {
    impl_ = std::move(other.impl_);
    id_ = other.id_;
    other.id_ = 0;
  }
  return *this;
}

void PromiseResolver::resolve(const pi::ai::Json& value) {
  auto impl = impl_.lock();
  if (!impl || id_ == 0) return;
  const uint64_t id = id_;
  impl->enqueue([impl, id, value](JsRuntime& runtime) {
    auto it = impl->promises.find(id);
    if (it == impl->promises.end()) return;
    JsLoopImpl::PendingPromise pending = it->second;
    impl->promises.erase(it);
    JsValue converted = runtime.fromJson(value);
    JSValue converted_raw = converted.raw();
    JSValue ret = JS_Call(runtime.context(), pending.resolve, JS_UNDEFINED, 1,
                          &converted_raw);
    if (JS_IsException(ret)) {
      JsError error = runtime.takePendingException();
      impl->invokeError("promise resolve callback failed: " + std::string(error.what()));
    } else {
      JS_FreeValue(runtime.context(), ret);
    }
    JS_FreeValue(runtime.context(), pending.resolve);
    JS_FreeValue(runtime.context(), pending.reject);
  });
}

void PromiseResolver::reject(const std::string& message) {
  auto impl = impl_.lock();
  if (!impl || id_ == 0) return;
  const uint64_t id = id_;
  impl->enqueue([impl, id, message](JsRuntime& runtime) {
    auto it = impl->promises.find(id);
    if (it == impl->promises.end()) return;
    JsLoopImpl::PendingPromise pending = it->second;
    impl->promises.erase(it);
    JSContext* ctx = runtime.context();
    JSValue error = JS_NewError(ctx);
    if (JS_IsException(error)) {
      error = JS_NewString(ctx, message.c_str());
    } else {
      JSValue msg = JS_NewString(ctx, message.c_str());
      JS_SetPropertyStr(ctx, error, "message", msg);
    }
    JSValue ret = JS_Call(ctx, pending.reject, JS_UNDEFINED, 1, &error);
    if (JS_IsException(ret)) {
      JsError thrown = runtime.takePendingException();
      impl->invokeError("promise reject callback failed: " + std::string(thrown.what()));
    } else {
      JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, error);
    JS_FreeValue(ctx, pending.resolve);
    JS_FreeValue(ctx, pending.reject);
  });
}

JsLoop::JsLoop() : impl_(std::make_shared<JsLoopImpl>()) {
  thread_ = std::thread([this] { threadMain(); });
}

JsLoop::~JsLoop() { stop(); }

void JsLoop::stop() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->stop_requested = true;
  }
  impl_->cv.notify_all();
  if (thread_.joinable()) {
    if (std::this_thread::get_id() != thread_.get_id()) {
      thread_.join();
    } else {
      thread_.detach();
    }
  }
}

bool JsLoop::isStopped() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->stopped || impl_->stop_requested;
}

bool JsLoop::isLoopThread() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->running && impl_->thread_id == std::this_thread::get_id();
}

std::thread::id JsLoop::loopThreadId() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->thread_id;
}

void JsLoop::postInternal(std::function<void(JsRuntime&)> task) {
  impl_->enqueue(std::move(task));
}

void JsLoop::post(std::function<void(JsRuntime&)> task) {
  impl_->enqueue(std::move(task));
}

void JsLoop::runSync(std::function<void(JsRuntime&)> task) {
  if (isLoopThread()) {
    task(runtimeOnLoopThread());
    return;
  }
  if (isStopped()) {
    throw std::runtime_error("JsLoop is stopped");
  }
  std::promise<void> promise;
  auto future = promise.get_future();
  auto shared_task = std::move(task);
  postInternal([task = std::move(shared_task), &promise](JsRuntime& runtime) {
    try {
      task(runtime);
      promise.set_value();
    } catch (...) {
      promise.set_exception(std::current_exception());
    }
  });
  future.get();
}

namespace {
thread_local JsRuntime* tls_current_runtime = nullptr;
thread_local JsLoopImpl* tls_current_impl = nullptr;
}

bool pumpLoopTasksOnCurrentThread() {
  if (!tls_current_runtime || !tls_current_impl) return false;
  JsLoopImpl* impl = tls_current_impl;
  std::function<void(JsRuntime&)> task;
  {
    std::lock_guard<std::mutex> lock(impl->mutex);
    if (impl->queue.empty()) return false;
    task = std::move(impl->queue.front());
    impl->queue.pop_front();
  }
  try {
    task(*tls_current_runtime);
  } catch (const JsError& error) {
    impl->invokeError(error.what());
  } catch (const std::exception& error) {
    impl->invokeError(error.what());
  } catch (...) {
    impl->invokeError("unknown exception in JsLoop task");
  }
  return true;
}

JsRuntime& JsLoop::runtimeOnLoopThread() {
  // The runtime lives on the stack in threadMain and is published here for
  // tasks executing on the loop thread.
  if (!tls_current_runtime) {
    throw std::logic_error("JsLoop::runtimeOnLoopThread called off the loop thread");
  }
  return *tls_current_runtime;
}

JsValue JsLoop::newPromise(PromiseResolver* resolver) {
  if (!isLoopThread()) {
    throw std::logic_error("JsLoop::newPromise must be called on the loop thread");
  }
  if (!resolver) {
    throw std::invalid_argument("JsLoop::newPromise requires a resolver");
  }
  JsRuntime& runtime = runtimeOnLoopThread();
  JSContext* ctx = runtime.context();
  JSValue funcs[2] = {JS_UNDEFINED, JS_UNDEFINED};
  JSValue promise = JS_NewPromiseCapability(ctx, funcs);
  if (JS_IsException(promise)) {
    throw runtime.takePendingException();
  }
  const uint64_t id = impl_->next_promise_id++;
  impl_->promises[id] = JsLoopImpl::PendingPromise{funcs[0], funcs[1]};
  resolver->impl_ = impl_;
  resolver->id_ = id;
  return JsValue(ctx, promise);
}

void JsLoop::requestInterrupt() {
  impl_->interrupt_requested.store(true, std::memory_order_relaxed);
  impl_->cv.notify_all();
}

void JsLoop::clearInterrupt() {
  impl_->interrupt_requested.store(false, std::memory_order_relaxed);
}

void JsLoop::setExecutionTimeoutMs(int64_t timeout_ms) {
  impl_->execution_timeout_ms.store(timeout_ms, std::memory_order_relaxed);
}

void JsLoop::setErrorHandler(std::function<void(const std::string&)> handler) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->error_handler = std::move(handler);
}

void JsLoop::threadMain() {
  try {
    JsRuntime runtime;
    tls_current_runtime = &runtime;
    tls_current_impl = impl_.get();
    runtime.setInterruptFlag(&impl_->interrupt_requested);
    runtime.setWakeCallback([this] { impl_->cv.notify_all(); });
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      impl_->thread_id = std::this_thread::get_id();
      impl_->running = true;
    }
    impl_->cv.notify_all();

    for (;;) {
      bool have_task = false;
      std::function<void(JsRuntime&)> task;
      {
        std::unique_lock<std::mutex> lock(impl_->mutex);
        for (;;) {
          if (impl_->stop_requested && impl_->queue.empty()) {
            break;
          }
          if (!impl_->queue.empty()) {
            task = std::move(impl_->queue.front());
            impl_->queue.pop_front();
            have_task = true;
            break;
          }
          auto due = runtime.nextTimerDue();
          if (due) {
            const auto now = std::chrono::steady_clock::now();
            if (*due <= now) break;
            impl_->cv.wait_until(lock, *due);
          } else {
            impl_->cv.wait(lock);
          }
        }
        if (impl_->stop_requested && impl_->queue.empty() && !have_task) {
          break;
        }
      }

      auto armWatchdog = [&]() {
        const int64_t timeout_ms =
            impl_->execution_timeout_ms.load(std::memory_order_relaxed);
        if (timeout_ms <= 0 || runtime.hasExecutionDeadline()) return false;
        runtime.setExecutionDeadline(std::chrono::milliseconds(timeout_ms));
        return true;
      };

      if (have_task) {
        // Host tasks arm their own watchdog scope around extension entry
        // points (so a long multi-extension load keeps a per-extension
        // budget); the pumps below cover async continuations and timers.
        try {
          task(runtime);
        } catch (const JsError& error) {
          impl_->invokeError(error.what());
        } catch (const std::exception& error) {
          impl_->invokeError(error.what());
        } catch (...) {
          impl_->invokeError("unknown exception in JsLoop task");
        }
      }

      // Pump microtasks.
      {
        const bool armed = armWatchdog();
        try {
          while (runtime.runPendingJobs()) {
          }
        } catch (const JsError& error) {
          impl_->invokeError(error.what());
        } catch (const std::exception& error) {
          impl_->invokeError(error.what());
        }
        if (armed) runtime.clearExecutionDeadline();
      }

      // Pump all currently due timers; each callback runs a task-like step.
      {
        const bool armed = armWatchdog();
        for (;;) {
          bool ran = false;
          try {
            ran = runtime.runDueTimers(false);
          } catch (const JsError& error) {
            impl_->invokeError(error.what());
            ran = false;
          } catch (const std::exception& error) {
            impl_->invokeError(error.what());
            ran = false;
          }
          if (!ran) break;
          try {
            while (runtime.runPendingJobs()) {
            }
          } catch (const JsError& error) {
            impl_->invokeError(error.what());
          }
        }
        if (armed) runtime.clearExecutionDeadline();
      }
    }

    // Clean up pending promises and resolving functions on the loop thread.
    for (auto& entry : impl_->promises) {
      JS_FreeValue(runtime.context(), entry.second.resolve);
      JS_FreeValue(runtime.context(), entry.second.reject);
    }
    impl_->promises.clear();
    runtime.setInterruptFlag(nullptr);
    runtime.setWakeCallback(nullptr);
    tls_current_runtime = nullptr;
    tls_current_impl = nullptr;
  } catch (const std::exception& error) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->startup_error = error.what();
  } catch (...) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->startup_error = "unknown error creating JsLoop runtime";
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->running = false;
    impl_->stopped = true;
  }
  impl_->cv.notify_all();
}

}  // namespace pi::runtime::js
