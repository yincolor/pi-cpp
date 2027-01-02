#include "js_runtime.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>
#include <utility>

namespace pi::runtime::js {

namespace {

std::string jsStringToStd(JSContext* ctx, JSValueConst value) {
  size_t len = 0;
  const char* str = JS_ToCStringLen(ctx, &len, value);
  if (!str) return std::string();
  std::string out(str, len);
  JS_FreeCString(ctx, str);
  return out;
}

std::string readStringProperty(JSContext* ctx, JSValueConst obj, const char* name) {
  JSValue prop = JS_GetPropertyStr(ctx, obj, name);
  if (JS_IsException(prop)) {
    JS_FreeValue(ctx, JS_GetException(ctx));
    return std::string();
  }
  if (JS_IsUndefined(prop) || JS_IsNull(prop)) {
    JS_FreeValue(ctx, prop);
    return std::string();
  }
  std::string out;
  const char* str = JS_ToCString(ctx, prop);
  if (str) {
    out = str;
    JS_FreeCString(ctx, str);
  } else {
    JS_FreeValue(ctx, JS_GetException(ctx));
  }
  JS_FreeValue(ctx, prop);
  return out;
}

JsError formatPendingException(JSContext* ctx, bool /*clear*/) {
  JSValue exc = JS_GetException(ctx);
  std::string message;
  std::string stack;
  if (JS_IsObject(exc)) {
    message = readStringProperty(ctx, exc, "message");
    stack = readStringProperty(ctx, exc, "stack");
  }
  if (message.empty()) {
    const char* str = JS_ToCString(ctx, exc);
    if (str) {
      message = str;
      JS_FreeCString(ctx, str);
    } else {
      JS_FreeValue(ctx, JS_GetException(ctx));
    }
  }
  if (message.empty()) message = "JavaScript error";
  if (stack.empty()) stack = message;
  JS_FreeValue(ctx, exc);
  auto* owner = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (owner && owner->executionTimedOut()) {
    message = "JavaScript execution timed out after " +
              std::to_string(owner->executionTimeoutMs()) +
              " ms (possible infinite loop)";
    stack = message;
  }
  return JsError(message, stack);
}

}  // namespace

JsError::JsError(std::string message, std::string stack)
    : std::runtime_error(message), stack_(std::move(stack)) {}

JsValue::~JsValue() { reset(); }

JsValue::JsValue(const JsValue& other) : ctx_(other.ctx_), value_(JS_UNDEFINED) {
  if (ctx_ && !JS_IsException(other.value_)) {
    value_ = JS_DupValue(ctx_, other.value_);
  } else if (ctx_) {
    value_ = other.value_;
  }
}

JsValue& JsValue::operator=(const JsValue& other) {
  if (this == &other) return *this;
  reset();
  ctx_ = other.ctx_;
  if (ctx_ && !JS_IsException(other.value_)) {
    value_ = JS_DupValue(ctx_, other.value_);
  } else {
    value_ = other.value_;
  }
  return *this;
}

JsValue::JsValue(JsValue&& other) noexcept : ctx_(other.ctx_), value_(other.value_) {
  other.ctx_ = nullptr;
  other.value_ = JS_UNDEFINED;
}

JsValue& JsValue::operator=(JsValue&& other) noexcept {
  if (this == &other) return *this;
  reset();
  ctx_ = other.ctx_;
  value_ = other.value_;
  other.ctx_ = nullptr;
  other.value_ = JS_UNDEFINED;
  return *this;
}

JsValue JsValue::borrow(JSContext* ctx, JSValueConst value) {
  if (!ctx) return JsValue();
  if (JS_IsException(value)) return JsValue(ctx, JS_EXCEPTION);
  return JsValue(ctx, JS_DupValue(ctx, value));
}

JSValue JsValue::release() noexcept {
  JSValue out = value_;
  ctx_ = nullptr;
  value_ = JS_UNDEFINED;
  return out;
}

void JsValue::reset() noexcept {
  if (ctx_) {
    JS_FreeValue(ctx_, value_);
  }
  ctx_ = nullptr;
  value_ = JS_UNDEFINED;
}

JsRuntime::JsRuntime() : JsRuntime(0) {}

JsRuntime::JsRuntime(std::size_t memory_limit_bytes) {
  runtime_ = JS_NewRuntime();
  if (!runtime_) throw JsError("Failed to create QuickJS runtime");
  if (memory_limit_bytes > 0) {
    JS_SetMemoryLimit(runtime_, memory_limit_bytes);
  }
  JS_SetInterruptHandler(runtime_, &JsRuntime::interruptCallback, this);
  context_ = JS_NewContext(runtime_);
  if (!context_) {
    JS_FreeRuntime(runtime_);
    runtime_ = nullptr;
    throw JsError("Failed to create QuickJS context");
  }
  JS_SetContextOpaque(context_, this);
  installGlobals();
}

JsRuntime::~JsRuntime() {
  clearTimers();
  if (context_) {
    JS_FreeContext(context_);
    context_ = nullptr;
  }
  if (runtime_) {
    JS_SetInterruptHandler(runtime_, nullptr, nullptr);
    JS_FreeRuntime(runtime_);
    runtime_ = nullptr;
  }
}

int JsRuntime::interruptCallback(JSRuntime*, void* opaque) {
  auto* self = static_cast<JsRuntime*>(opaque);
  if (!self) return 0;
  if (self->external_interrupt_) {
    if (self->external_interrupt_->load(std::memory_order_relaxed)) return 1;
  } else if (self->interrupted_.load(std::memory_order_relaxed)) {
    return 1;
  }
  const int64_t deadline = self->deadline_ns_.load(std::memory_order_relaxed);
  if (deadline != 0) {
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    if (now >= deadline) {
      self->timed_out_.store(true, std::memory_order_relaxed);
      return 1;
    }
  }
  return 0;
}

void JsRuntime::setExecutionDeadline(std::chrono::milliseconds timeout) {
  int64_t ms = timeout.count();
  if (ms < 1) ms = 1;
  timeout_ms_.store(ms, std::memory_order_relaxed);
  timed_out_.store(false, std::memory_order_relaxed);
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  deadline_ns_.store(now + ms * 1000000LL, std::memory_order_release);
}

void JsRuntime::clearExecutionDeadline() {
  deadline_ns_.store(0, std::memory_order_relaxed);
  timed_out_.store(false, std::memory_order_relaxed);
  timeout_ms_.store(0, std::memory_order_relaxed);
}

std::optional<int64_t> JsRuntime::suspendExecutionDeadline() {
  const int64_t deadline = deadline_ns_.exchange(0, std::memory_order_acq_rel);
  if (deadline == 0) return std::nullopt;
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  return deadline - now;
}

void JsRuntime::resumeExecutionDeadline(int64_t remaining_ns) {
  if (remaining_ns < 0) remaining_ns = 0;
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  deadline_ns_.store(now + remaining_ns, std::memory_order_release);
}

void JsRuntime::defineGlobalFunction(const char* name, JSCFunction* fn, int length) {
  JSValue global = JS_GetGlobalObject(context_);
  JSValue function = JS_NewCFunction(context_, fn, name, length);
  if (JS_IsException(function)) {
    JS_FreeValue(context_, global);
    throw formatPendingException(context_, true);
  }
  int rc = JS_SetPropertyStr(context_, global, name, function);
  JS_FreeValue(context_, global);
  if (rc < 0) throw formatPendingException(context_, true);
}

void JsRuntime::installGlobals() {
  defineGlobalFunction("setTimeout", &JsRuntime::setTimeoutCallback, 2);
  defineGlobalFunction("clearTimeout", &JsRuntime::clearTimeoutCallback, 1);
}

JSValue JsRuntime::setTimeoutCallback(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv) {
  auto* self = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!self) {
    return JS_ThrowInternalError(ctx, "setTimeout called without runtime");
  }
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) {
    return JS_ThrowTypeError(ctx, "setTimeout callback must be a function");
  }
  double delay_ms = 0.0;
  if (argc >= 2 && !JS_IsUndefined(argv[1])) {
    if (JS_ToFloat64(ctx, &delay_ms, argv[1]) < 0) return JS_EXCEPTION;
    if (!std::isfinite(delay_ms) || delay_ms < 0.0) delay_ms = 0.0;
    if (delay_ms > static_cast<double>(std::numeric_limits<int64_t>::max() / 2)) {
      delay_ms = static_cast<double>(std::numeric_limits<int64_t>::max() / 2);
    }
  }
  auto delay = std::chrono::milliseconds(static_cast<int64_t>(delay_ms));
  Timer timer;
  timer.id = self->next_timer_id_++;
  timer.due = std::chrono::steady_clock::now() + delay;
  timer.callback = JS_DupValue(ctx, argv[0]);
  timer.args.reserve(static_cast<std::size_t>(std::max(0, argc - 2)));
  for (int i = 2; i < argc; ++i) {
    timer.args.push_back(JS_DupValue(ctx, argv[i]));
  }
  self->timers_.push_back(std::move(timer));
  if (self->wake_callback_) self->wake_callback_();
  return JS_NewInt64(ctx, self->next_timer_id_ - 1);
}

JSValue JsRuntime::clearTimeoutCallback(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv) {
  auto* self = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!self || argc < 1) return JS_UNDEFINED;
  int64_t id = 0;
  if (JS_ToInt64(ctx, &id, argv[0]) < 0) return JS_EXCEPTION;
  for (auto it = self->timers_.begin(); it != self->timers_.end(); ++it) {
    if (it->id == id) {
      JS_FreeValue(ctx, it->callback);
      for (JSValue arg : it->args) JS_FreeValue(ctx, arg);
      self->timers_.erase(it);
      break;
    }
  }
  if (self->wake_callback_) self->wake_callback_();
  return JS_UNDEFINED;
}

void JsRuntime::clearTimers() noexcept {
  for (auto& timer : timers_) {
    JS_FreeValue(context_, timer.callback);
    for (JSValue arg : timer.args) JS_FreeValue(context_, arg);
  }
  timers_.clear();
}

JsValue JsRuntime::evalImpl(const std::string& source, const std::string& filename, int flags) {
  JSValue result = JS_Eval(context_, source.data(), source.size(), filename.c_str(), flags);
  if (JS_IsException(result)) {
    throw formatPendingException(context_, true);
  }
  return JsValue(context_, result);
}

JsValue JsRuntime::eval(const std::string& source, const std::string& filename) {
  return evalImpl(source, filename, JS_EVAL_TYPE_GLOBAL);
}

JsValue JsRuntime::evalModule(const std::string& source, const std::string& filename) {
  return evalImpl(source, filename, JS_EVAL_TYPE_MODULE);
}

JsValue JsRuntime::globalObject() {
  return JsValue(context_, JS_GetGlobalObject(context_));
}

JsError JsRuntime::currentExceptionError() const {
  return formatPendingException(context_, true);
}

JsError JsRuntime::takePendingException() const {
  if (!JS_HasException(context_)) {
    return JsError("No pending JavaScript exception");
  }
  return formatPendingException(context_, true);
}

std::string JsRuntime::toString(const JsValue& value) const {
  if (!value.valid()) return std::string();
  if (value.context() != context_) {
    throw JsError("JsValue belongs to a different JS context");
  }
  JSValue converted = JS_ToString(context_, value.raw());
  if (JS_IsException(converted)) {
    throw formatPendingException(context_, true);
  }
  std::string out = jsStringToStd(context_, converted);
  JS_FreeValue(context_, converted);
  return out;
}

namespace {

using pi::ai::Json;

Json jsonFromValue(JSContext* ctx, JSValueConst value, int depth,
                   const std::string& path) {
  if (depth > 128) {
    throw JsError("JSON conversion exceeded maximum nesting depth at " + path);
  }
  if (JS_IsNull(value) || JS_IsUndefined(value)) return Json(nullptr);
  if (JS_IsBool(value)) return Json(JS_ToBool(ctx, value) != 0);
  if (JS_IsNumber(value)) {
    const int tag = JS_VALUE_GET_TAG(value);
    if (tag == JS_TAG_INT) {
      int32_t int_val = 0;
      if (JS_ToInt32(ctx, &int_val, value) < 0) {
        throw formatPendingException(ctx, true);
      }
      return Json(static_cast<int64_t>(int_val));
    }
    double number = 0.0;
    if (JS_ToFloat64(ctx, &number, value) < 0) {
      throw formatPendingException(ctx, true);
    }
    if (std::isfinite(number) && std::trunc(number) == number &&
        number >= static_cast<double>(std::numeric_limits<int64_t>::min()) &&
        number <= static_cast<double>(std::numeric_limits<int64_t>::max())) {
      const auto as_int = static_cast<int64_t>(number);
      if (static_cast<double>(as_int) == number) return Json(as_int);
    }
    return Json(number);
  }
  if (JS_IsString(value)) {
    size_t len = 0;
    const char* str = JS_ToCStringLen(ctx, &len, value);
    if (!str) throw formatPendingException(ctx, true);
    std::string out(str, len);
    JS_FreeCString(ctx, str);
    return Json(std::move(out));
  }
  if (JS_IsBigInt(value)) {
    throw JsError("BigInt is not JSON-serializable at " + path);
  }
  if (JS_IsObject(value) && !JS_IsFunction(ctx, value)) {
    if (JS_IsArray(value)) {
      int64_t length = 0;
      if (JS_GetLength(ctx, value, &length) < 0) {
        throw formatPendingException(ctx, true);
      }
      if (length < 0) length = 0;
      Json::Array out;
      out.reserve(static_cast<std::size_t>(std::min<int64_t>(length, 1000000)));
      for (int64_t i = 0; i < length; ++i) {
        JsValue element(ctx, JS_GetPropertyUint32(ctx, value, static_cast<uint32_t>(i)));
        if (element.isException()) throw formatPendingException(ctx, true);
        Json converted;
        const bool skip = element.isUndefined() || element.isFunction() ||
                          JS_IsSymbol(element.raw());
        if (!skip) {
          converted = jsonFromValue(ctx, element.raw(), depth + 1,
                                    path + "[" + std::to_string(i) + "]");
        }
        out.push_back(std::move(converted));
      }
      return Json(std::move(out));
    }
    JSPropertyEnum* props = nullptr;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &props, &count, value,
                               JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
      throw formatPendingException(ctx, true);
    }
    struct PropertyEnumGuard {
      JSContext* ctx;
      JSPropertyEnum* props;
      uint32_t count;
      ~PropertyEnumGuard() { JS_FreePropertyEnum(ctx, props, count); }
    } guard{ctx, props, count};
    Json::Object out;
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
      const char* key_c = JS_AtomToCString(ctx, props[i].atom);
      if (!key_c) throw formatPendingException(ctx, true);
      std::string key(key_c);
      JS_FreeCString(ctx, key_c);
      JsValue prop(ctx, JS_GetProperty(ctx, value, props[i].atom));
      if (prop.isException()) throw formatPendingException(ctx, true);
      const bool skip = prop.isUndefined() || prop.isFunction() ||
                        JS_IsSymbol(prop.raw());
      Json converted;
      if (!skip) {
        converted = jsonFromValue(ctx, prop.raw(), depth + 1, path + "." + key);
      }
      if (!skip) out.emplace_back(std::move(key), std::move(converted));
    }
    return Json(std::move(out));
  }
  throw JsError("Unsupported JavaScript value for JSON conversion at " + path);
}

}  // namespace

Json JsRuntime::toJson(const JsValue& value) const {
  if (!value.valid()) return Json(nullptr);
  if (value.context() != context_) {
    throw JsError("JsValue belongs to a different JS context");
  }
  return jsonFromValue(context_, value.raw(), 0, "$");
}

JsValue JsRuntime::fromJson(const Json& value) {
  switch (value.type()) {
    case Json::Type::Null:
      return JsValue(context_, JS_NULL);
    case Json::Type::Bool:
      return JsValue(context_, JS_NewBool(context_, value.asBool()));
    case Json::Type::Int:
      return JsValue(context_, JS_NewInt64(context_, value.asInt()));
    case Json::Type::Double:
      return JsValue(context_, JS_NewFloat64(context_, value.asDouble()));
    case Json::Type::String: {
      const std::string& str = value.asString();
      JSValue out = JS_NewStringLen(context_, str.data(), str.size());
      if (JS_IsException(out)) throw formatPendingException(context_, true);
      return JsValue(context_, out);
    }
    case Json::Type::Array: {
      JSValue array = JS_NewArray(context_);
      if (JS_IsException(array)) throw formatPendingException(context_, true);
      JsValue holder(context_, array);
      uint32_t index = 0;
      for (const auto& item : value.asArray()) {
        JsValue converted = fromJson(item);
        if (JS_SetPropertyUint32(context_, holder.raw(), index++, converted.release()) < 0) {
          throw formatPendingException(context_, true);
        }
      }
      return holder;
    }
    case Json::Type::Object: {
      JSValue object = JS_NewObject(context_);
      if (JS_IsException(object)) throw formatPendingException(context_, true);
      JsValue holder(context_, object);
      for (const auto& entry : value.asObject()) {
        JsValue converted = fromJson(entry.second);
        JSAtom atom = JS_NewAtomLen(context_, entry.first.data(), entry.first.size());
        if (atom == JS_ATOM_NULL) {
          JS_FreeValue(context_, converted.release());
          throw formatPendingException(context_, true);
        }
        int rc = JS_SetProperty(context_, holder.raw(), atom, converted.release());
        JS_FreeAtom(context_, atom);
        if (rc < 0) throw formatPendingException(context_, true);
      }
      return holder;
    }
  }
  return JsValue(context_, JS_NULL);
}

bool JsRuntime::runPendingJobs() {
  bool ran = false;
  while (JS_IsJobPending(runtime_)) {
    JSContext* job_ctx = nullptr;
    int ret = JS_ExecutePendingJob(runtime_, &job_ctx);
    if (ret < 0) {
      if (job_ctx && JS_HasException(job_ctx)) {
        throw formatPendingException(job_ctx, true);
      }
      throw JsError("Unhandled JavaScript job exception");
    }
    if (ret == 0) break;
    ran = true;
  }
  return ran;
}

bool JsRuntime::runDueTimers(bool all_due) {
  bool ran = false;
  for (;;) {
    const auto now = std::chrono::steady_clock::now();
    auto earliest = timers_.end();
    for (auto it = timers_.begin(); it != timers_.end(); ++it) {
      if (it->due <= now) {
        earliest = it;
        break;
      }
    }
    if (earliest == timers_.end()) break;
    Timer timer = std::move(*earliest);
    timers_.erase(earliest);

    std::vector<JSValue> args = timer.args;
    JSValue result = JS_Call(context_, timer.callback, JS_UNDEFINED,
                             static_cast<int>(args.size()), args.data());
    JS_FreeValue(context_, timer.callback);
    for (JSValue arg : timer.args) JS_FreeValue(context_, arg);
    if (JS_IsException(result)) {
      throw formatPendingException(context_, true);
    }
    JS_FreeValue(context_, result);
    ran = true;
    if (!all_due) break;
  }
  return ran;
}

std::size_t JsRuntime::runUntilIdle(std::size_t max_steps) {
  std::size_t steps = 0;
  for (;;) {
    if (runPendingJobs()) {
      ++steps;
      if (max_steps > 0 && steps > max_steps) {
        throw JsError("runUntilIdle exceeded maximum steps");
      }
      continue;
    }
    if (timers_.empty()) break;
    auto earliest = timers_.begin();
    for (auto it = timers_.begin(); it != timers_.end(); ++it) {
      if (it->due < earliest->due) earliest = it;
    }
    const auto now = std::chrono::steady_clock::now();
    if (earliest->due > now) {
      std::this_thread::sleep_until(earliest->due);
    }
    if (runDueTimers(false)) {
      ++steps;
      if (max_steps > 0 && steps > max_steps) {
        throw JsError("runUntilIdle exceeded maximum steps");
      }
    }
  }
  return steps;
}

void JsRuntime::setMemoryLimit(std::size_t bytes) {
  if (runtime_) JS_SetMemoryLimit(runtime_, bytes);
}

void JsRuntime::setMaxStackSize(std::size_t bytes) {
  if (runtime_) JS_SetMaxStackSize(runtime_, bytes);
}

std::optional<std::chrono::steady_clock::time_point> JsRuntime::nextTimerDue() const {
  if (timers_.empty()) return std::nullopt;
  auto earliest = timers_.front().due;
  for (const auto& timer : timers_) {
    if (timer.due < earliest) earliest = timer.due;
  }
  return earliest;
}

}  // namespace pi::runtime::js
