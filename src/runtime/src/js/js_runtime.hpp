#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/json.hpp"

extern "C" {
#include "quickjs.h"
}

namespace pi::runtime::js {

// Error raised by the JavaScript runtime. message is the JS exception text and
// stack is the optional JS stack trace (if the exception was an Error object).
class JsError : public std::runtime_error {
 public:
  explicit JsError(std::string message, std::string stack = "");
  const std::string& stack() const { return stack_; }

 private:
  std::string stack_;
};

// RAII wrapper around a JSValue. Every JsValue owns one reference; copies
// duplicate the reference and the destructor releases it. The wrapper is bound
// to one JSContext (and must not outlive it).
class JsValue {
 public:
  JsValue() noexcept : ctx_(nullptr), value_(JS_UNDEFINED) {}
  // Takes ownership of `value`.
  JsValue(JSContext* ctx, JSValue value) noexcept : ctx_(ctx), value_(value) {}
  ~JsValue();

  JsValue(const JsValue& other);
  JsValue& operator=(const JsValue& other);
  JsValue(JsValue&& other) noexcept;
  JsValue& operator=(JsValue&& other) noexcept;

  // Duplicates a borrowed (const) QuickJS value so the wrapper owns a ref.
  static JsValue borrow(JSContext* ctx, JSValueConst value);

  bool valid() const { return ctx_ != nullptr; }
  JSContext* context() const { return ctx_; }
  // Borrowed view, valid while this wrapper is alive.
  JSValue raw() const { return value_; }
  // Transfers ownership of the underlying QuickJS value to the caller.
  JSValue release() noexcept;

  bool isUndefined() const { return JS_IsUndefined(value_); }
  bool isNull() const { return JS_IsNull(value_); }
  bool isBool() const { return JS_IsBool(value_); }
  bool isNumber() const { return JS_IsNumber(value_); }
  bool isString() const { return JS_IsString(value_); }
  bool isArray() const { return JS_IsArray(value_); }
  bool isObject() const { return JS_IsObject(value_); }
  bool isFunction() const { return ctx_ && JS_IsFunction(ctx_, value_); }
  bool isException() const { return JS_IsException(value_); }

 private:
  void reset() noexcept;

  JSContext* ctx_ = nullptr;
  JSValue value_ = JS_UNDEFINED;
};

// Embedded QuickJS runtime/context with RAII lifecycle, JSON conversion,
// promise/microtask pumping, minimal setTimeout/clearTimeout support, and
// cooperative interruption.
//
// Threading: not thread-safe. All methods must be called from the thread that
// created the runtime (M1 will add a dedicated loop thread and a thread-safe
// scheduling bridge on top of this class).
class JsRuntime {
 public:
  JsRuntime();
  explicit JsRuntime(std::size_t memory_limit_bytes);
  ~JsRuntime();

  JsRuntime(const JsRuntime&) = delete;
  JsRuntime& operator=(const JsRuntime&) = delete;

  JSRuntime* runtime() const { return runtime_; }
  JSContext* context() const { return context_; }

  // Evaluates a global script. Throws JsError on JS exception.
  JsValue eval(const std::string& source, const std::string& filename = "<eval>");
  // Evaluates an ES module source (no host module loader yet; static imports
  // are handled by M1). Throws JsError on JS exception.
  JsValue evalModule(const std::string& source, const std::string& filename = "<module>");

  JsValue globalObject();

  // Conversions between pi::ai::Json and JS. `toJson` follows JSON.stringify
  // semantics for undefined/function/symbol members (omitted from objects,
  // null in arrays) and rejects BigInt; top-level non-JSON values become null.
  pi::ai::Json toJson(const JsValue& value) const;
  JsValue fromJson(const pi::ai::Json& value);

  // Runs queued promise jobs (microtasks). Throws JsError if a job throws.
  // Returns true if at least one job ran.
  bool runPendingJobs();

  // Runs one due timer callback (or all due callbacks when `allDue` is true).
  // Throws JsError if a callback throws.
  bool runDueTimers(bool all_due = true);

  // Pumps microtasks and timers until there is no pending work. Future timers
  // are waited for using steady_clock. Returns the number of jobs/timers run.
  // `max_steps` guards against runaway loops (0 means no limit).
  std::size_t runUntilIdle(std::size_t max_steps = 0);

  // Cooperative interruption: while set, JS execution stops with an
  // InternalError("interrupted") exception at the next interrupt check.
  void requestInterrupt() { interrupted_.store(true, std::memory_order_relaxed); }
  void clearInterrupt() { interrupted_.store(false, std::memory_order_relaxed); }
  bool isInterruptRequested() const { return interrupted_.load(std::memory_order_relaxed); }

  // Wall-clock execution watchdog: while armed, the interrupt handler aborts
  // JS execution once the deadline passes (used to stop extension infinite
  // loops). The exception raised on timeout is replaced with a timeout error.
  // Not thread-safe: call on the runtime's own thread.
  void setExecutionDeadline(std::chrono::milliseconds timeout);
  void clearExecutionDeadline();
  bool hasExecutionDeadline() const {
    return deadline_ns_.load(std::memory_order_relaxed) != 0;
  }
  bool executionTimedOut() const { return timed_out_.load(std::memory_order_relaxed); }
  int64_t executionTimeoutMs() const { return timeout_ms_.load(std::memory_order_relaxed); }
  // Temporarily suspends the wall-clock execution deadline while JS awaits
  // external I/O (host calls, timers), returning the remaining budget in
  // nanoseconds (std::nullopt when no deadline is armed). Call
  // resumeExecutionDeadline() with the returned value to continue the budget.
  std::optional<int64_t> suspendExecutionDeadline();
  void resumeExecutionDeadline(int64_t remaining_ns);
  // Allows an owning event loop to provide a thread-safe interrupt flag that is
  // checked by the QuickJS interrupt handler (must outlive this runtime or be
  // cleared before destruction).
  void setInterruptFlag(std::atomic<bool>* flag) { external_interrupt_ = flag; }

  void setMemoryLimit(std::size_t bytes);
  void setMaxStackSize(std::size_t bytes);

  // Timer scheduling hooks used by JsLoop: called (on the JS thread) whenever
  // the timer queue changes, so an event loop can wake up immediately.
  void setWakeCallback(std::function<void()> callback) { wake_callback_ = std::move(callback); }
  bool hasPendingTimers() const { return !timers_.empty(); }
  std::optional<std::chrono::steady_clock::time_point> nextTimerDue() const;

  // Formats the currently pending JS exception and clears it (throws a
  // generic JsError if nothing is pending).
  JsError takePendingException() const;

  // Converts a JS value to a UTF-8 string (JS ToString semantics).
  std::string toString(const JsValue& value) const;

 private:
  struct Timer {
    int64_t id = 0;
    std::chrono::steady_clock::time_point due;
    JSValue callback = JS_UNDEFINED;
    std::vector<JSValue> args;
  };

  static int interruptCallback(JSRuntime* rt, void* opaque);
  static JSValue setTimeoutCallback(JSContext* ctx, JSValueConst this_val, int argc,
                                    JSValueConst* argv);
  static JSValue clearTimeoutCallback(JSContext* ctx, JSValueConst this_val, int argc,
                                      JSValueConst* argv);

  void installGlobals();
  JsValue evalImpl(const std::string& source, const std::string& filename, int flags);
  JsError currentExceptionError() const;
  void clearTimers() noexcept;
  void defineGlobalFunction(const char* name, JSCFunction* fn, int length);

  JSRuntime* runtime_ = nullptr;
  JSContext* context_ = nullptr;
  std::atomic<bool> interrupted_{false};
  std::atomic<bool>* external_interrupt_ = nullptr;
  std::atomic<int64_t> deadline_ns_{0};
  std::atomic<bool> timed_out_{false};
  std::atomic<int64_t> timeout_ms_{0};
  int64_t next_timer_id_ = 1;
  std::vector<Timer> timers_;
  std::function<void()> wake_callback_;
};

}  // namespace pi::runtime::js
