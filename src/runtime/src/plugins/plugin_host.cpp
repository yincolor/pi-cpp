#ifndef OPENSSL_SUPPRESS_DEPRECATED
#define OPENSSL_SUPPRESS_DEPRECATED 1
#endif
#include "plugin_host.hpp"
#include "plugin_codemode_worker.hpp"


#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#define PI_POPEN _popen
#define PI_PCLOSE _pclose
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#define PI_POPEN popen
#define PI_PCLOSE pclose
#endif

#ifndef _WIN32
extern char** environ;
#endif

#include "js/js_loop.hpp"
#include "js/js_module.hpp"
#include "js/js_runtime.hpp"
#include "pi/ai/http.hpp"
#include "plugin_virtual_modules.hpp"
#include "plugin_sqlite.hpp"

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::agent::AfterToolCallContext;
using pi::agent::AfterToolCallResult;
using pi::agent::BeforeToolCallContext;
using pi::agent::BeforeToolCallResult;
using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolResult;
using pi::agent::ToolUpdateCallback;
using pi::ai::ContentBlock;
using pi::ai::ContentType;
using pi::ai::Json;
using pi::runtime::js::JsError;
using pi::runtime::js::JsLoop;
using pi::runtime::js::JsModuleSystem;
using pi::runtime::js::JsRuntime;
using pi::runtime::js::JsValue;

namespace {

std::string base64Encode(const std::string& bytes) {
  static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 2 < bytes.size()) {
    unsigned int n = (static_cast<unsigned char>(bytes[i]) << 16) |
                     (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                     static_cast<unsigned char>(bytes[i + 2]);
    out.push_back(table[(n >> 18) & 63]);
    out.push_back(table[(n >> 12) & 63]);
    out.push_back(table[(n >> 6) & 63]);
    out.push_back(table[n & 63]);
    i += 3;
  }
  if (i < bytes.size()) {
    unsigned int n = static_cast<unsigned char>(bytes[i]) << 16;
    if (i + 1 < bytes.size()) n |= static_cast<unsigned char>(bytes[i + 1]) << 8;
    out.push_back(table[(n >> 18) & 63]);
    out.push_back(table[(n >> 12) & 63]);
    out.push_back(i + 1 < bytes.size() ? table[(n >> 6) & 63] : '=');
    out.push_back('=');
  }
  return out;
}

std::string base64Decode(const std::string& text) {
  auto value = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string out;
  int val = 0;
  int bits = -8;
  for (unsigned char c : text) {
    if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
    const int d = value(c);
    if (d < 0) continue;
    val = (val << 6) + d;
    bits += 6;
    if (bits >= 0) {
      out.push_back(static_cast<char>((val >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return out;
}

std::string readFileBytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("ENOENT: no such file or directory, open '" + path.string() + "'");
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

void writeFileBytes(const fs::path& path, const std::string& bytes, bool append) {
  std::error_code ec;
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
  if (!out) throw std::runtime_error("EACCES: cannot open '" + path.string() + "' for writing");
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (!out) throw std::runtime_error("EIO: failed writing '" + path.string() + "'");
}

std::string jsonString(const Json& object, const char* key, const std::string& fallback = "") {
  if (const Json* value = object.find(key); value && value->isString()) return value->asString();
  return fallback;
}

bool jsonBool(const Json& object, const char* key, bool fallback = false) {
  if (const Json* value = object.find(key); value && value->isBool()) return value->asBool();
  return fallback;
}

int64_t jsonInt(const Json& object, const char* key, int64_t fallback = 0) {
  if (const Json* value = object.find(key)) {
    if (value->isInt()) return value->asInt();
    if (value->isDouble()) return static_cast<int64_t>(value->asDouble());
  }
  return fallback;
}

std::string jsStringifyUtf8(JSContext* ctx, JSValueConst value) {
  size_t len = 0;
  const char* str = JS_ToCStringLen(ctx, &len, value);
  if (!str) return {};
  std::string out(str, len);
  JS_FreeCString(ctx, str);
  return out;
}

JsError errorFromRejectedValue(JsRuntime& rt, JSValueConst value, const std::string& prefix) {
  JSContext* ctx = rt.context();
  std::string message;
  std::string stack;
  if (JS_IsObject(value)) {
    JSValue m = JS_GetPropertyStr(ctx, value, "message");
    if (!JS_IsException(m)) {
      if (JS_IsString(m)) message = jsStringifyUtf8(ctx, m);
      JS_FreeValue(ctx, m);
    } else {
      JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JSValue s = JS_GetPropertyStr(ctx, value, "stack");
    if (!JS_IsException(s)) {
      if (JS_IsString(s)) stack = jsStringifyUtf8(ctx, s);
      JS_FreeValue(ctx, s);
    } else {
      JS_FreeValue(ctx, JS_GetException(ctx));
    }
  }
  if (message.empty()) {
    JsValue borrowed = JsValue::borrow(ctx, value);
    try {
      message = rt.toString(borrowed);
    } catch (const JsError& e) {
      message = e.what();
    }
  }
  if (message.empty()) message = "JavaScript promise rejected";
  return JsError(prefix + message, stack.empty() ? message : stack);
}

JsValue awaitJsValue(JsRuntime& rt, JsValue value, int timeoutMs = 30000) {
  JSContext* ctx = rt.context();
  if (!JS_IsPromise(value.raw())) return value;
  JS_PromiseMarkAsHandled(ctx, value.raw());
  // Pause the CPU/wall execution watchdog while waiting for external work
  // (host async calls, timers) so I/O latency does not consume the plugin's
  // execution budget. The remaining budget resumes once the promise settles.
  const std::optional<int64_t> suspended = rt.suspendExecutionDeadline();
  struct DeadlineResume {
    JsRuntime& rt;
    std::optional<int64_t> remaining;
    ~DeadlineResume() {
      if (remaining.has_value()) rt.resumeExecutionDeadline(*remaining);
    }
  } resume{rt, suspended};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (;;) {
    rt.runPendingJobs();
    while (js::pumpLoopTasksOnCurrentThread()) {
      rt.runPendingJobs();
    }
    const auto state = JS_PromiseState(ctx, value.raw());
    if (state != JS_PROMISE_PENDING) {
      JSValue result = JS_PromiseResult(ctx, value.raw());
      if (JS_IsException(result)) throw rt.takePendingException();
      JsValue wrapped(ctx, result);
      if (state == JS_PROMISE_REJECTED) {
        throw errorFromRejectedValue(rt, wrapped.raw(), "Extension rejected: ");
      }
      return wrapped;
    }
    if (rt.hasPendingTimers()) {
      const auto due = rt.nextTimerDue();
      const auto now = std::chrono::steady_clock::now();
      if (due && *due <= now) {
        rt.runDueTimers(true);
        continue;
      }
      if (due) {
        auto wait = *due;
        const auto cap = now + std::chrono::milliseconds(10);
        if (wait > cap) wait = cap;
        std::this_thread::sleep_until(wait);
      }
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      throw JsError("Extension JavaScript promise timed out");
    }
  }
}

// Extension execution watchdog: default timeout for one QuickJS entry (model
// load, tool/command call, event dispatch, UI render hook). Prevents an
// extension infinite loop from hanging the harness. Override with
// PI_CPP_PLUGIN_TIMEOUT_MS (milliseconds, 0 disables the watchdog).
int extensionWatchdogTimeoutMs() {
  const char* raw = std::getenv("PI_CPP_PLUGIN_TIMEOUT_MS");
  if (!raw || !*raw) return 30000;
  char* end = nullptr;
  const long value = std::strtol(raw, &end, 10);
  if (!end || *end != '\0' || value < 0) return 30000;
  if (value == 0) return 0;
  if (value > 3600000) return 3600000;
  return static_cast<int>(value);
}

class ExtensionWatchdog {
 public:
  ExtensionWatchdog(JsRuntime& rt, int timeout_ms)
      : rt_(rt), armed_(timeout_ms > 0 && !rt.hasExecutionDeadline()) {
    if (armed_) rt_.setExecutionDeadline(std::chrono::milliseconds(timeout_ms));
  }
  ~ExtensionWatchdog() {
    if (armed_) rt_.clearExecutionDeadline();
  }
  ExtensionWatchdog(const ExtensionWatchdog&) = delete;
  ExtensionWatchdog& operator=(const ExtensionWatchdog&) = delete;

 private:
  JsRuntime& rt_;
  bool armed_;
};

JsValue getGlobalProperty(JsRuntime& rt, const char* name) {
  JSContext* ctx = rt.context();
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue value = JS_GetPropertyStr(ctx, global, name);
  JS_FreeValue(ctx, global);
  if (JS_IsException(value)) throw rt.takePendingException();
  return JsValue(ctx, value);
}

JsValue callGlobal(JsRuntime& rt, const char* name, const std::vector<Json>& args) {
  JSContext* ctx = rt.context();
  JsValue fn = getGlobalProperty(rt, name);
  if (!fn.isFunction()) throw JsError(std::string("Missing host helper: ") + name);
  std::vector<JsValue> values;
  std::vector<JSValue> raw;
  values.reserve(args.size());
  raw.reserve(args.size());
  for (const auto& arg : args) {
    values.push_back(rt.fromJson(arg));
    raw.push_back(values.back().raw());
  }
  JSValue result = JS_Call(ctx, fn.raw(), JS_UNDEFINED, static_cast<int>(raw.size()), raw.data());
  if (JS_IsException(result)) throw rt.takePendingException();
  return JsValue(ctx, result);
}

void parseContentValue(const Json& value, std::vector<ContentBlock>& out) {
  if (value.isString()) {
    out.push_back(ContentBlock::makeText(value.asString()));
    return;
  }
  if (!value.isArray()) {
    if (value.isObject()) {
      const std::string type = value.stringOr("type", "text");
      if (type == "text") {
        out.push_back(ContentBlock::makeText(value.stringOr("text")));
      } else if (type == "image") {
        const std::string data = value.stringOr("data", value.stringOr("imageData"));
        const std::string mime = value.stringOr("mimeType", value.stringOr("mediaType"));
        if (!data.empty()) out.push_back(ContentBlock::makeImage(data, mime));
      }
    }
    return;
  }
  for (const auto& item : value.asArray()) {
    if (item.isString()) {
      out.push_back(ContentBlock::makeText(item.asString()));
      continue;
    }
    if (!item.isObject()) continue;
    const std::string type = item.stringOr("type", "text");
    if (type == "text") {
      out.push_back(ContentBlock::makeText(item.stringOr("text")));
    } else if (type == "image") {
      const std::string data = item.stringOr("data", item.stringOr("imageData"));
      const std::string mime = item.stringOr("mimeType", item.stringOr("mediaType"));
      if (!data.empty()) out.push_back(ContentBlock::makeImage(data, mime));
    }
  }
}

ToolResult toolResultFromJson(const Json& result) {
  ToolResult out;
  if (result.isString()) {
    out.content.push_back(ContentBlock::makeText(result.asString()));
    return out;
  }
  if (!result.isObject()) return out;
  if (const Json* content = result.find("content")) parseContentValue(*content, out.content);
  else if (const Json* text = result.find("text"); text && text->isString()) {
    out.content.push_back(ContentBlock::makeText(text->asString()));
  }
  if (const Json* details = result.find("details")) out.details = *details;
  if (const Json* structured = result.find("structuredContent")) out.structuredContent = *structured;
  out.isError = result.boolOr("isError", false);
  out.terminate = result.boolOr("terminate", false);
  return out;
}

Json contentBlocksToJson(const std::vector<ContentBlock>& content) {
  Json out = Json::array();
  for (const auto& block : content) {
    Json item = Json::object();
    switch (block.type) {
      case ContentType::Text:
        item.set("type", "text");
        item.set("text", block.text);
        break;
      case ContentType::Thinking:
        item.set("type", "thinking");
        item.set("thinking", block.text);
        if (!block.thinkingSignature.empty()) {
          item.set("thinkingSignature", block.thinkingSignature);
        }
        break;
      case ContentType::Image:
        item.set("type", "image");
        item.set("data", block.imageData);
        item.set("mimeType", block.mimeType);
        break;
      case ContentType::ToolCall:
        item.set("type", "toolCall");
        item.set("id", block.toolCallId);
        item.set("name", block.toolName);
        item.set("arguments", block.arguments);
        break;
    }
    out.push(std::move(item));
  }
  return out;
}

#ifdef _WIN32
std::string quoteShell(const std::string& value) {
  std::string out = "'";
  for (char c : value) {
    if (c == '\'') out += "'\\''";
    else out.push_back(c);
  }
  out.push_back('\'');
  return out;
}
#endif

bool globMatch(const std::string& pattern, const std::string& text) {
  size_t p = 0, t = 0, star = std::string::npos, match = 0;
  while (t < text.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      match = t;
    } else if (star != std::string::npos) {
      p = star + 1;
      t = ++match;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

bool pathExcluded(const fs::path& path, const std::vector<std::string>& excludedPaths,
                  const std::vector<std::string>& excludePatterns) {
  const std::string normalized = fs::absolute(path).lexically_normal().generic_string();
  const std::string raw = path.lexically_normal().generic_string();
  for (const auto& item : excludedPaths) {
    if (item.empty()) continue;
    std::string candidate = fs::path(item).lexically_normal().generic_string();
    if (normalized == candidate || normalized.rfind(candidate + "/", 0) == 0 ||
        raw == candidate || raw.rfind(candidate + "/", 0) == 0) {
      return true;
    }
  }
  const std::string fileName = path.filename().string();
  for (const auto& pattern : excludePatterns) {
    if (pattern.empty()) continue;
    if (globMatch(pattern, fileName) || globMatch(pattern, path.generic_string())) return true;
  }
  return false;
}

bool hasExtension(const fs::path& path, std::initializer_list<const char*> exts) {
  const std::string ext = path.extension().string();
  for (const char* e : exts) {
    if (ext == e) return true;
  }
  return false;
}

bool isExtensionSource(const fs::path& path) {
  return hasExtension(path, {".ts", ".js", ".mts", ".cts", ".mjs", ".cjs"});
}

}  // namespace

struct CodemodeJob {
  int id = 0;
  std::unique_ptr<JsLoop> loop;
  std::mutex mutex;
  bool done = false;
  bool ok = false;
  Json result;
  std::string error;
  int timeoutMs = 30000;
  std::chrono::steady_clock::time_point started;
  void* hostCtx = nullptr;
};

struct PluginHost::Core : std::enable_shared_from_this<PluginHost::Core> {
  struct ToolRecord {
    int extIndex = 0;
    int handle = 0;
    std::string name;
    std::string label;
    std::string description;
    Json parameters;
    std::string exposure = "direct";
    std::string namespaceName;
    std::string promptSnippet;
    std::vector<std::string> promptGuidelines;
    Json outputSchema;
    Json reachesTools;
    std::optional<bool> defaultActive;
    bool accepted = true;
  };
  struct CommandRecord {
    int extIndex = 0;
    int handle = 0;
    std::string name;
    std::string description;
    std::string argumentHint;
    std::string path;
    std::string scope;
    std::string extensionName;
  };
  struct ExtInfo {
    std::string path;
    std::string name;
    std::string scope;
    bool project = false;
  };

  std::string cwd;
  std::string processCwd;
  std::string agentDir;
  std::string cacheDir;
  bool projectTrusted = true;
  int executionTimeoutMs = 30000;
  JsLoop* loop = nullptr;
  JsRuntime* runtime = nullptr;
  std::unique_ptr<JsModuleSystem> modules;
  std::mutex mutex;
  std::vector<ToolRecord> toolRecords;
  std::vector<CommandRecord> commandRecords;
  std::vector<ExtInfo> extensions;
  std::set<std::string> reservedToolNames;

  std::mutex uiMutex;
  PluginHost::UiHandler uiHandler;

  std::mutex updateMutex;
  std::map<std::string, ToolUpdateCallback> updateCallbacks;

  mutable std::mutex hostMutex;
  PluginHost::HostBridge hostBridge;
  Json snapshot = Json::object();
  Json flagValues = Json::object();
  std::vector<Json> registeredFlags;
  std::vector<Json> registeredShortcuts;
  std::optional<std::vector<std::string>> pendingActiveTools;
  struct BashExecutionState {
    CancelToken* cancel = nullptr;
    std::function<void(const std::string&)> onData;
  };
  std::mutex bashExecMutex;
  std::map<std::string, BashExecutionState> bashExecutions;
  int64_t nextBashExecId = 1;
  SqliteBridge sqlite;
  std::vector<Json> registeredProviders;
  std::vector<Json> registeredMcpServers;
  std::mutex flagsMutex;

  std::mutex logMutex;
  void logLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(logMutex);
    std::cerr << "pi-cpp: plugin: " << line << "\n";
  }

  std::map<int, std::shared_ptr<CodemodeJob>> codemodeJobs;
  std::mutex codemodeMutex;
  int nextCodemodeId = 1;
  ~Core();
  std::optional<Json> dispatchSync(const std::string& op, const std::vector<Json>& args);
  // Per-call state for asynchronous host operations (plugin.exec,
  // plugin.http.request): cancellation flag + registry key used for progress
  // events delivered back to the plugin loop thread.
  struct AsyncOpState {
    std::string opId;
    std::atomic<bool> cancelled{false};
    // Streamed operations (http stream=true) keep their state registered until
    // the background transfer finishes, not just until the promise settles.
    std::atomic<bool> keepAlive{false};
  };
  std::mutex asyncOpsMutex;
  std::map<std::string, std::shared_ptr<AsyncOpState>> asyncOps;
  mutable std::mutex loopMutex;
  // Posts a progress/event callback to the plugin loop thread, invoking the JS
  // helper globalThis.__pi_cpp_plugin_event(opId, kind, payload). Safe to call
  // from worker threads; no-op after the host loop has stopped.
  void emitPluginEvent(const std::string& opId, const std::string& kind, const Json& payload);
  // Runs a blocking host op (plugin.exec / plugin.http.request) on a worker
  // thread and settles the JS promise via `resolver` on the loop thread.
  void runAsyncHostOp(const std::string& op, std::vector<Json> args,
                      std::shared_ptr<js::PromiseResolver> resolver);
  // Starts a streamed HTTP request (plugin.http.request with stream=true):
  // resolves once response headers arrive (or the request finished), while
  // body chunks are pushed via emitPluginEvent(http.chunk/http.done).
  std::optional<Json> openPluginHttpStream(const Json& call,
                                           const std::shared_ptr<AsyncOpState>& opState);
  Json invokeUi(const std::string& method, const Json& params);
  ToolResult executeTool(int handle, const std::string& toolCallId, const Json& args,
                         CancelToken& cancel, const ToolUpdateCallback& onUpdate);
  Json executeCommand(int handle, const std::string& args, const std::string& rawInput,
                      const Json& context);
  fs::path resolveFsPath(const std::string& input) const {
    std::string decoded = input;
    if (decoded.rfind("file://", 0) == 0) {
      decoded = decoded.substr(7);
      if (!decoded.empty() && decoded[0] != '/') decoded = "/" + decoded;
      std::string out;
      for (size_t i = 0; i < decoded.size(); ++i) {
        if (decoded[i] == '%' && i + 2 < decoded.size()) {
          auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
          };
          int hi = hex(decoded[i + 1]), lo = hex(decoded[i + 2]);
          if (hi >= 0 && lo >= 0) { out.push_back(static_cast<char>((hi << 4) | lo)); i += 2; continue; }
        }
        out.push_back(decoded[i]);
      }
      decoded = out;
    }
    fs::path p(decoded);
    if (p.is_absolute()) return p.lexically_normal();
    return (fs::path(processCwd) / p).lexically_normal();
  }
  std::optional<Json> handlePluginOp(const std::string& op, const Json& params,
                                     const std::shared_ptr<AsyncOpState>& opState = nullptr);
  Json startCodemodeJob(const Json& params);
  Json pollCodemodeJob(int id);
  void disposeCodemodeJob(int id);
  void closeAllCodemodeJobs();
  Json dispatchHostBridgeOnMainLoop(const std::string& op, const Json& params);
  Json snapshotCopy() const;
  Json dispatchHookOnLoop(const std::string& eventName, const Json& event);
  Json callBridge(const std::string& op, const Json& params);
};

namespace {

class ExtTool : public Tool {
 public:
  ExtTool(std::shared_ptr<PluginHost::Core> core, PluginHost::Core::ToolRecord record)
      : core_(std::move(core)), record_(std::move(record)) {}

  std::string name() const override { return record_.name; }
  std::string label() const override { return record_.label; }
  std::string description() const override { return record_.description; }
  Json parameters() const override { return record_.parameters; }
  std::optional<pi::agent::ToolExecutionMode> executionMode() const override {
    return std::nullopt;
  }
  std::string promptSnippet() const override { return record_.promptSnippet; }
  std::vector<std::string> promptGuidelines() const override { return record_.promptGuidelines; }
  Json outputSchema() const override { return record_.outputSchema; }
  std::string namespaceName() const override { return record_.namespaceName; }
  std::string exposure() const override { return record_.exposure; }
  std::optional<bool> defaultActive() const override { return record_.defaultActive; }
  Json reachesTools() const override { return record_.reachesTools; }
  ToolResult execute(const std::string& toolCallId, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback& onUpdate) override {
    return core_->executeTool(record_.handle, toolCallId, args, cancel, onUpdate);
  }

 private:
  std::shared_ptr<PluginHost::Core> core_;
  PluginHost::Core::ToolRecord record_;
};

namespace {
void throwHostError(JSContext* ctx, const std::string& message) {
  JSValue err = JS_NewError(ctx);
  JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message.c_str()));
  size_t colon = message.find(':');
  if (colon != std::string::npos && colon > 0 && colon <= 12) {
    std::string code = message.substr(0, colon);
    bool ok = !code.empty();
    for (char c : code) {
      if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) { ok = false; break; }
    }
    if (ok) {
      JS_SetPropertyStr(ctx, err, "code", JS_NewString(ctx, code.c_str()));
      JS_SetPropertyStr(ctx, err, "errno", JS_NewInt32(ctx, -1));
      std::string rest = message.substr(colon + 2);
      size_t comma = rest.find(',');
      if (comma != std::string::npos) {
        std::string syscall = rest.substr(0, comma);
        JS_SetPropertyStr(ctx, err, "syscall", JS_NewString(ctx, syscall.c_str()));
      }
    }
  }
  JS_Throw(ctx, err);
}
}  // namespace

JSValue hostCallFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                         JSValueConst* func_data) {
  auto* rt = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!rt) return JS_ThrowInternalError(ctx, "pluginHost runtime unavailable");
  int64_t pointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &pointer, func_data[0]) < 0) {
    return JS_ThrowTypeError(ctx, "pluginHost.call expects (kind, op, ...args)");
  }
  auto* core = reinterpret_cast<PluginHost::Core*>(static_cast<intptr_t>(pointer));
  if (!core) return JS_ThrowInternalError(ctx, "pluginHost core unavailable");
  const std::string kind = jsStringifyUtf8(ctx, argv[0]);
  const std::string op = jsStringifyUtf8(ctx, argv[1]);
  (void)kind;
  try {
    std::vector<Json> args;
    args.reserve(static_cast<size_t>(std::max(0, argc - 2)));
    for (int i = 2; i < argc; ++i) {
      JsValue borrowed = JsValue::borrow(ctx, argv[i]);
      args.push_back(rt->toJson(borrowed));
    }
    std::optional<Json> result = core->dispatchSync(op, args);
    if (!result.has_value()) return JS_UNDEFINED;
    return rt->fromJson(*result).release();
  } catch (const std::exception& error) {
    throwHostError(ctx, error.what());
    return JS_EXCEPTION;
  }
}

JSValue hostCallAsyncFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                              JSValueConst* func_data) {
  auto* rt = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!rt) return JS_ThrowInternalError(ctx, "pluginHost runtime unavailable");
  int64_t corePointer = 0;
  int64_t loopPointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &corePointer, func_data[0]) < 0 ||
      JS_ToInt64(ctx, &loopPointer, func_data[1]) < 0) {
    return JS_ThrowTypeError(ctx, "pluginHost.callAsync expects (kind, op, ...args)");
  }
  auto* core = reinterpret_cast<PluginHost::Core*>(static_cast<intptr_t>(corePointer));
  auto* loop = reinterpret_cast<js::JsLoop*>(static_cast<intptr_t>(loopPointer));
  if (!core || !loop) return JS_ThrowInternalError(ctx, "pluginHost core unavailable");
  const std::string kind = jsStringifyUtf8(ctx, argv[0]);
  const std::string op = jsStringifyUtf8(ctx, argv[1]);
  (void)kind;
  try {
    std::vector<Json> args;
    args.reserve(static_cast<size_t>(std::max(0, argc - 2)));
    for (int i = 2; i < argc; ++i) {
      JsValue borrowed = JsValue::borrow(ctx, argv[i]);
      args.push_back(rt->toJson(borrowed));
    }
    auto resolver = std::make_shared<js::PromiseResolver>();
    JsValue promise = loop->newPromise(resolver.get());
    core->runAsyncHostOp(op, std::move(args), resolver);
    return promise.release();
  } catch (const std::exception& error) {
    throwHostError(ctx, error.what());
    return JS_EXCEPTION;
  }
}

void installPiHost(JsRuntime& rt, std::shared_ptr<PluginHost::Core> core, js::JsLoop* loop) {
  JSContext* ctx = rt.context();
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue host = JS_NewObject(ctx);
  JSValue pointer = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(core.get())));
  JSValue loopPointer = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(loop)));
  JSValue data[2] = {pointer, loopPointer};
  JSValue fn = JS_NewCFunctionData(ctx, &hostCallFunction, 2, 0, 2, data);
  JSValue asyncFn = JS_NewCFunctionData(ctx, &hostCallAsyncFunction, 2, 0, 2, data);
  JS_FreeValue(ctx, pointer);
  JS_FreeValue(ctx, loopPointer);
  if (JS_IsException(fn) || JS_IsException(asyncFn)) {
    if (!JS_IsException(fn)) JS_FreeValue(ctx, fn);
    if (!JS_IsException(asyncFn)) JS_FreeValue(ctx, asyncFn);
    JS_FreeValue(ctx, host);
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  if (JS_SetPropertyStr(ctx, host, "call", fn) < 0 ||
      JS_SetPropertyStr(ctx, host, "callAsync", asyncFn) < 0 ||
      JS_SetPropertyStr(ctx, global, "pluginHost", host) < 0) {
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  JS_FreeValue(ctx, global);
}

}  // namespace

// ---------------------------------------------------------------------------
// Core operations
// ---------------------------------------------------------------------------

Json PluginHost::Core::snapshotCopy() const {
  std::lock_guard<std::mutex> lock(hostMutex);
  return snapshot;
}

Json PluginHost::Core::callBridge(const std::string& op, const Json& params) {
  PluginHost::HostBridge bridge;
  {
    std::lock_guard<std::mutex> lock(hostMutex);
    bridge = hostBridge;
  }
  if (!bridge) return Json();
  return bridge(op, params);
}

Json PluginHost::Core::dispatchHookOnLoop(const std::string& eventName, const Json& event) {
  if (!loop) return Json();
  return loop->callSync([&](JsRuntime& rt) -> Json {
    ExtensionWatchdog watchdog(rt, executionTimeoutMs);
    JsValue value = callGlobal(rt, "__pi_cpp_dispatch_hook", {Json(eventName), event});
    if (JS_IsPromise(value.raw())) {
      JsValue awaited = awaitJsValue(rt, std::move(value), 300000);
      return rt.toJson(awaited);
    }
    return rt.toJson(value);
  });
}

Json PluginHost::Core::invokeUi(const std::string& method, const Json& params) {
  PluginHost::UiHandler handler;
  {
    std::lock_guard<std::mutex> lock(uiMutex);
    handler = uiHandler;
  }
  if (!handler) return Json::object();
  return handler(method, params);
}

namespace {
struct CodemodeWorkerContext {
  PluginHost::Core* core = nullptr;
  std::shared_ptr<CodemodeJob> job;
};

JSValue codemodeHostCallFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                                 JSValueConst* func_data) {
  auto* rt = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!rt) return JS_ThrowInternalError(ctx, "pluginHost runtime unavailable");
  int64_t pointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &pointer, func_data[0]) < 0) {
    return JS_ThrowTypeError(ctx, "pluginHost.call expects (kind, op, ...args)");
  }
  auto* wctx = reinterpret_cast<CodemodeWorkerContext*>(static_cast<intptr_t>(pointer));
  if (!wctx || !wctx->core) return JS_ThrowInternalError(ctx, "pluginHost codemode context unavailable");
  const std::string op = jsStringifyUtf8(ctx, argv[1]);
  try {
    Json params = Json::object();
    if (argc > 2) {
      JsValue borrowed = JsValue::borrow(ctx, argv[2]);
      params = rt->toJson(borrowed);
      if (!params.isObject()) params = Json::object();
    }
    if (op == "codemode.tool") {
      Json out = wctx->core->dispatchHostBridgeOnMainLoop("tools.execute", params);
      return rt->fromJson(out).release();
    }
    if (op == "codemode.setActiveTools") {
      Json out = wctx->core->dispatchHostBridgeOnMainLoop("tools.setActive", params);
      return rt->fromJson(out).release();
    }
    if (op == "models.classify" || op == "models.generateImages") {
      Json out = wctx->core->dispatchHostBridgeOnMainLoop(op, params);
      return rt->fromJson(out).release();
    }
    return JS_ThrowInternalError(ctx, "operation is not available in codemode sandbox: %s", op.c_str());
  } catch (const std::exception& error) {
    throwHostError(ctx, error.what());
    return JS_EXCEPTION;
  }
}

void installCodemodePiHost(JsRuntime& rt, CodemodeWorkerContext* wctx) {
  JSContext* ctx = rt.context();
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue host = JS_NewObject(ctx);
  JSValue pointer = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(wctx)));
  JSValue data[1] = {pointer};
  JSValue fn = JS_NewCFunctionData(ctx, &codemodeHostCallFunction, 2, 0, 1, data);
  JS_FreeValue(ctx, pointer);
  if (JS_IsException(fn)) {
    JS_FreeValue(ctx, host);
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  if (JS_SetPropertyStr(ctx, host, "call", fn) < 0 ||
      JS_SetPropertyStr(ctx, global, "pluginHost", host) < 0) {
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  JS_FreeValue(ctx, global);
}
}  // namespace

Json PluginHost::Core::dispatchHostBridgeOnMainLoop(const std::string& op, const Json& params) {
  if (loop && !loop->isLoopThread()) {
    return loop->callSync([&](JsRuntime&) { return callBridge(op, params); });
  }
  return callBridge(op, params);
}

Json PluginHost::Core::startCodemodeJob(const Json& params) {
  auto job = std::make_shared<CodemodeJob>();
  int timeoutMs = static_cast<int>(jsonInt(params, "timeoutMs", 30000));
  if (timeoutMs < 100) timeoutMs = 100;
  if (timeoutMs > 600000) timeoutMs = 600000;
  int memoryLimitMb = static_cast<int>(jsonInt(params, "memoryLimitMb", 256));
  if (memoryLimitMb < 16) memoryLimitMb = 16;
  if (memoryLimitMb > 2048) memoryLimitMb = 2048;
  job->timeoutMs = timeoutMs;
  job->started = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lock(codemodeMutex);
    job->id = nextCodemodeId++;
    codemodeJobs[job->id] = job;
  }
  auto* wctx = new CodemodeWorkerContext();
  wctx->core = this;
  wctx->job = job;
  job->hostCtx = wctx;
  try {
    job->loop = std::make_unique<JsLoop>();
    JsLoop* jobLoop = job->loop.get();
    jobLoop->setErrorHandler([job](const std::string& message) {
      std::lock_guard<std::mutex> lock(job->mutex);
      if (!job->done) {
        job->done = true;
        job->ok = false;
        job->error = message;
      }
    });
    const std::size_t memoryBytes = static_cast<std::size_t>(memoryLimitMb) * 1024u * 1024u;
    jobLoop->post([job, params, wctx, memoryBytes](JsRuntime& rt) {
      try {
        rt.setMemoryLimit(memoryBytes);
        installCodemodePiHost(rt, wctx);
        rt.eval(pluginCodemodeWorkerSource(), "<pi-codemode-worker>");
        JsValue value = callGlobal(rt, "__pi_cpp_run_codemode_job", {params});
        JsValue awaited = awaitJsValue(rt, std::move(value), 86400000);
        Json result = rt.toJson(awaited);
        std::lock_guard<std::mutex> lock(job->mutex);
        if (!job->done) {
          job->result = std::move(result);
          job->ok = true;
          job->done = true;
        }
      } catch (const JsError& error) {
        std::lock_guard<std::mutex> lock(job->mutex);
        if (!job->done) {
          job->done = true;
          job->ok = false;
          job->error = error.what();
        }
      } catch (const std::exception& error) {
        std::lock_guard<std::mutex> lock(job->mutex);
        if (!job->done) {
          job->done = true;
          job->ok = false;
          job->error = error.what();
        }
      }
    });
  } catch (const std::exception& error) {
    {
      std::lock_guard<std::mutex> lock(codemodeMutex);
      codemodeJobs.erase(job->id);
    }
    job->loop.reset();
    delete wctx;
    job->hostCtx = nullptr;
    Json out = Json::object();
    out.set("error", error.what());
    return out;
  }
  Json out = Json::object();
  out.set("jobId", static_cast<int64_t>(job->id));
  return out;
}

Json PluginHost::Core::pollCodemodeJob(int id) {
  std::shared_ptr<CodemodeJob> job;
  {
    std::lock_guard<std::mutex> lock(codemodeMutex);
    auto it = codemodeJobs.find(id);
    if (it != codemodeJobs.end()) job = it->second;
  }
  if (!job) {
    Json out = Json::object();
    out.set("done", true);
    out.set("ok", false);
    out.set("error", "codemode: job not found");
    return out;
  }
  bool timedOut = false;
  {
    std::lock_guard<std::mutex> lock(job->mutex);
    if (job->done) {
      Json out = Json::object();
      out.set("done", true);
      out.set("ok", job->ok);
      if (job->ok) out.set("result", job->result);
      if (!job->ok) out.set("error", job->error.empty() ? "codemode: script failed" : job->error);
      return out;
    }
    const auto elapsed = std::chrono::steady_clock::now() - job->started;
    if (elapsed > std::chrono::milliseconds(job->timeoutMs)) timedOut = true;
  }
  if (timedOut) {
    if (job->loop) job->loop->requestInterrupt();
    Json out = Json::object();
    out.set("done", true);
    out.set("ok", false);
    out.set("timedOut", true);
    out.set("error", "codemode: script timed out after " + std::to_string(job->timeoutMs) + " ms");
    return out;
  }
  Json out = Json::object();
  out.set("done", false);
  return out;
}

void PluginHost::Core::disposeCodemodeJob(int id) {
  std::shared_ptr<CodemodeJob> job;
  {
    std::lock_guard<std::mutex> lock(codemodeMutex);
    auto it = codemodeJobs.find(id);
    if (it != codemodeJobs.end()) {
      job = it->second;
      codemodeJobs.erase(it);
    }
  }
  if (!job) return;
  if (job->loop) job->loop->requestInterrupt();
  std::unique_ptr<JsLoop> jobLoop = std::move(job->loop);
  auto* wctx = static_cast<CodemodeWorkerContext*>(job->hostCtx);
  job->hostCtx = nullptr;
  if (jobLoop) {
    std::thread([workerLoop = std::move(jobLoop), wctx]() mutable {
      workerLoop->requestInterrupt();
      workerLoop->stop();
      workerLoop.reset();
      delete wctx;
    }).detach();
  } else {
    delete wctx;
  }
}

void PluginHost::Core::closeAllCodemodeJobs() {
  std::map<int, std::shared_ptr<CodemodeJob>> list;
  {
    std::lock_guard<std::mutex> lock(codemodeMutex);
    list.swap(codemodeJobs);
  }
  for (auto& kv : list) {
    auto job = kv.second;
    if (job->loop) job->loop->requestInterrupt();
    std::unique_ptr<JsLoop> jobLoop = std::move(job->loop);
    auto* wctx = static_cast<CodemodeWorkerContext*>(job->hostCtx);
    job->hostCtx = nullptr;
    if (jobLoop) {
      std::thread([workerLoop = std::move(jobLoop), wctx]() mutable {
        workerLoop->requestInterrupt();
        workerLoop->stop();
        workerLoop.reset();
        delete wctx;
      }).detach();
    } else {
      delete wctx;
    }
  }
}

PluginHost::Core::~Core() {
  closeAllCodemodeJobs();
}

struct PluginExecResult {
  std::string out;
  std::string err;
  int code = 0;
  bool aborted = false;
  bool timedOut = false;
};

// Runs a command for ctx.exec with optional streaming output and cancellation.
// Output is returned buffered AND delivered chunk-by-chunk to `onData`.
PluginExecResult runPluginExec(const Json& params,
                               const std::function<void(bool, const std::string&)>& onData,
                               const std::function<bool()>& isCancelled) {
  PluginExecResult result;
  const std::string command = jsonString(params, "command");
  const std::string directFile = jsonString(params, "file");
  std::vector<std::string> directArgs;
  std::vector<char*> directArgv;
  if (const Json* argsVal = params.find("args"); argsVal && argsVal->isArray()) {
    for (const auto& item : argsVal->asArray()) {
      directArgs.push_back(item.isString() ? item.asString() : item.dump());
    }
  }
  if (!directFile.empty()) {
    directArgs.insert(directArgs.begin(), directFile);
    for (auto& item : directArgs) directArgv.push_back(const_cast<char*>(item.c_str()));
    directArgv.push_back(nullptr);
  }
  const std::string execCwd = jsonString(params, "cwd");
  const std::string input = jsonString(params, "input");
  const int64_t timeoutMs = jsonInt(params, "timeout", 0);
  const auto deadline = timeoutMs > 0
                            ? std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(timeoutMs)
                            : std::chrono::steady_clock::time_point::max();
#ifndef _WIN32
  int outPipe[2] = {-1, -1};
  int errPipe[2] = {-1, -1};
  int inPipe[2] = {-1, -1};
  if (pipe(outPipe) != 0 || pipe(errPipe) != 0 || pipe(inPipe) != 0) {
    if (outPipe[0] >= 0) { ::close(outPipe[0]); ::close(outPipe[1]); }
    if (errPipe[0] >= 0) { ::close(errPipe[0]); ::close(errPipe[1]); }
    if (inPipe[0] >= 0) { ::close(inPipe[0]); ::close(inPipe[1]); }
    throw std::runtime_error("Failed to create pipes for child process");
  }
  const pid_t pid = fork();
  if (pid < 0) {
    ::close(outPipe[0]); ::close(outPipe[1]);
    ::close(errPipe[0]); ::close(errPipe[1]);
    ::close(inPipe[0]); ::close(inPipe[1]);
    throw std::runtime_error("Failed to fork shell command");
  }
  if (pid == 0) {
    dup2(inPipe[0], STDIN_FILENO);
    dup2(outPipe[1], STDOUT_FILENO);
    dup2(errPipe[1], STDERR_FILENO);
    ::close(outPipe[0]); ::close(outPipe[1]);
    ::close(errPipe[0]); ::close(errPipe[1]);
    ::close(inPipe[0]); ::close(inPipe[1]);
    if (!execCwd.empty()) {
      if (chdir(execCwd.c_str()) != 0) _exit(127);
    }
    if (const Json* envVal = params.find("env"); envVal && envVal->isObject()) {
      for (const auto& kv : envVal->asObject()) {
        if (!kv.second.isString()) continue;
        setenv(kv.first.c_str(), kv.second.asString().c_str(), 1);
      }
    }
    if (!directFile.empty()) {
      execvp(directFile.c_str(), directArgv.data());
      _exit(127);
    }
    execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  ::close(outPipe[1]);
  ::close(errPipe[1]);
  ::close(inPipe[0]);
  size_t inputOffset = 0;
  bool killed = false;
  int openFds = 3;
  while (openFds > 0) {
    if (isCancelled && isCancelled()) {
      result.aborted = true;
      killed = true;
      break;
    }
    if (deadline != std::chrono::steady_clock::time_point::max() &&
        std::chrono::steady_clock::now() >= deadline) {
      result.timedOut = true;
      killed = true;
      break;
    }
    struct pollfd fds[3];
    int count = 0;
    int outIdx = -1, errIdx = -1, inIdx = -1;
    if (outPipe[0] >= 0) { fds[count] = {outPipe[0], POLLIN, 0}; outIdx = count++; }
    if (errPipe[0] >= 0) { fds[count] = {errPipe[0], POLLIN, 0}; errIdx = count++; }
    if (inPipe[1] >= 0) { fds[count] = {inPipe[1], POLLOUT, 0}; inIdx = count++; }
    int waitMs = 50;
    if (deadline != std::chrono::steady_clock::time_point::max()) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 deadline - std::chrono::steady_clock::now())
                                 .count();
      if (remaining <= 0) {
        result.timedOut = true;
        killed = true;
        break;
      }
      waitMs = static_cast<int>(std::min<int64_t>(remaining, 50));
    }
    const int rc = poll(fds, static_cast<nfds_t>(count), waitMs);
    if (rc < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (rc == 0) continue;
    if (outIdx >= 0 && (fds[outIdx].revents & (POLLIN | POLLHUP | POLLERR))) {
      char buffer[8192];
      const ssize_t n = read(outPipe[0], buffer, sizeof(buffer));
      if (n > 0) {
        const std::string chunk(buffer, static_cast<size_t>(n));
        result.out.append(chunk);
        if (onData) onData(false, chunk);
      } else if (n == 0) {
        ::close(outPipe[0]);
        outPipe[0] = -1;
        --openFds;
      }
    }
    if (errIdx >= 0 && (fds[errIdx].revents & (POLLIN | POLLHUP | POLLERR))) {
      char buffer[8192];
      const ssize_t n = read(errPipe[0], buffer, sizeof(buffer));
      if (n > 0) {
        const std::string chunk(buffer, static_cast<size_t>(n));
        result.err.append(chunk);
        if (onData) onData(true, chunk);
      } else if (n == 0) {
        ::close(errPipe[0]);
        errPipe[0] = -1;
        --openFds;
      }
    }
    if (inIdx >= 0 && (fds[inIdx].revents & (POLLOUT | POLLHUP | POLLERR))) {
      if (inputOffset < input.size()) {
        const ssize_t n = write(inPipe[1], input.data() + inputOffset, input.size() - inputOffset);
        if (n > 0) inputOffset += static_cast<size_t>(n);
      }
      if (inputOffset >= input.size() || (fds[inIdx].revents & (POLLHUP | POLLERR))) {
        ::close(inPipe[1]);
        inPipe[1] = -1;
        --openFds;
      }
    }
  }
  if (killed) kill(pid, SIGKILL);
  if (outPipe[0] >= 0) ::close(outPipe[0]);
  if (errPipe[0] >= 0) ::close(errPipe[0]);
  if (inPipe[1] >= 0) ::close(inPipe[1]);
  int status = 0;
  waitpid(pid, &status, 0);
  if (WIFEXITED(status)) result.code = WEXITSTATUS(status);
  else if (WIFSIGNALED(status)) result.code = 128 + WTERMSIG(status);
  return result;
#else
  (void)onData;
  (void)isCancelled;
  std::string full = command;
  if (!execCwd.empty()) full = "cd " + quoteShell(execCwd) + " && " + full;
  full += " 2>&1";
  FILE* pipe = PI_POPEN(full.c_str(), "r");
  if (!pipe) throw std::runtime_error("Failed to spawn shell command");
  char buffer[4096];
  while (true) {
    const size_t n = std::fread(buffer, 1, sizeof(buffer), pipe);
    if (n > 0) result.out.append(buffer, n);
    if (n < sizeof(buffer)) break;
  }
  const int closeStatus = PI_PCLOSE(pipe);
  result.code = closeStatus;
  return result;
#endif
}

void PluginHost::Core::emitPluginEvent(const std::string& opId, const std::string& kind,
                                       const Json& payload) {
  if (opId.empty()) return;
  std::lock_guard<std::mutex> lock(loopMutex);
  if (!loop) return;
  loop->post([opId, kind, payload](JsRuntime& runtime) {
    try {
      JsValue fn = getGlobalProperty(runtime, "__pi_cpp_plugin_event");
      if (!fn.isFunction()) return;
      callGlobal(runtime, "__pi_cpp_plugin_event", {Json(opId), Json(kind), payload});
    } catch (...) {
    }
  });
}

std::optional<Json> PluginHost::Core::openPluginHttpStream(
    const Json& call, const std::shared_ptr<AsyncOpState>& opState) {
  struct StreamState {
    std::mutex mutex;
    std::condition_variable cv;
    bool headersReady = false;
    bool finished = false;
    long status = 0;
    std::string error;
    std::vector<std::pair<std::string, std::string>> headers;
  };
  pi::ai::PreparedRequest request;
  request.url = jsonString(call, "url");
  request.body = base64Decode(jsonString(call, "bodyBase64"));
  if (const Json* headers = call.find("headers"); headers && headers->isArray()) {
    for (const auto& item : headers->asArray()) {
      if (item.isObject()) {
        request.headers.emplace_back(jsonString(item, "name"), jsonString(item, "value"));
      }
    }
  }
  const int64_t timeoutMs = jsonInt(call, "timeoutMs", 30000);
  const std::string method = jsonString(call, "method", "GET");
  const std::string opId = opState ? opState->opId : "";
  if (opState) opState->keepAlive.store(true);
  auto state = std::make_shared<StreamState>();
  auto self = shared_from_this();
  std::thread([self, state, opState, opId, method, request, timeoutMs]() {
    pi::ai::HttpOptions options;
    options.timeoutMs = timeoutMs > 0 ? static_cast<long>(timeoutMs) : 30000L;
    options.connectTimeoutMs = std::min<long>(options.timeoutMs, 30000L);
    options.isCancelled = [opState]() { return opState && opState->cancelled.load(); };
    pi::ai::HttpClient client;
    bool aborted = false;
    pi::ai::HttpResult result = client.requestStream(
        method, request,
        [&self, &opId, &opState, &aborted](const char* data, size_t size) {
          if (opState && opState->cancelled.load()) {
            aborted = true;
            return false;
          }
          if (!opId.empty() && size > 0) {
            self->emitPluginEvent(opId, "http.chunk",
                                  Json(base64Encode(std::string(data, size))));
          }
          return true;
        },
        [&state](long status, const std::vector<std::pair<std::string, std::string>>& headers) {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->status = status;
          state->headers = headers;
          state->headersReady = true;
          state->cv.notify_all();
        },
        options);
    bool wasAborted = aborted;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      if (result.status > 0) state->status = result.status;
      state->error = result.error;
      state->headersReady = true;
      state->finished = true;
      state->cv.notify_all();
      if (!state->error.empty() && result.error.rfind("aborted", 0) != 0 &&
          opState && opState->cancelled.load()) {
        wasAborted = true;
      }
    }
    if (opState && opState->cancelled.load()) wasAborted = true;
    if (!opId.empty()) {
      Json done = Json::object();
      done.set("status", static_cast<int64_t>(state->status));
      done.set("error", wasAborted ? std::string("aborted") : state->error);
      done.set("aborted", wasAborted);
      self->emitPluginEvent(opId, "http.done", done);
      std::lock_guard<std::mutex> lock(self->asyncOpsMutex);
      auto it = self->asyncOps.find(opId);
      if (it != self->asyncOps.end() && (!opState || it->second == opState)) {
        self->asyncOps.erase(it);
      }
    }
  }).detach();
  std::unique_lock<std::mutex> lock(state->mutex);
  const int64_t waitMs =
      std::min<int64_t>(timeoutMs > 0 ? timeoutMs : 30000, 3600000) + 5000;
  state->cv.wait_for(lock, std::chrono::milliseconds(waitMs),
                     [&state]() { return state->headersReady || state->finished; });
  const bool aborted = opState && opState->cancelled.load();
  Json out = Json::object();
  out.set("streamed", true);
  out.set("ok", state->error.empty() && state->status >= 200 && state->status < 300);
  out.set("status", static_cast<int64_t>(state->status));
  out.set("error", aborted ? std::string("aborted") : state->error);
  if (aborted) out.set("aborted", true);
  Json headers = Json::array();
  for (const auto& h : state->headers) {
    Json item = Json::object();
    item.set("name", h.first);
    item.set("value", h.second);
    headers.push(std::move(item));
  }
  out.set("headers", std::move(headers));
  return out;
}

std::optional<Json> PluginHost::Core::handlePluginOp(const std::string& op,
                                                     const Json& params,
                                                     const std::shared_ptr<AsyncOpState>& opState) {
  if (op == "plugin.host.info") {
    Json out = Json::object();
    out.set("cwd", processCwd);
    return out;
  }
  if (op == "plugin.session.info") {
    const Json snap = snapshotCopy();
    const Json* session = snap.find("session");
    Json out = Json::object();
    if (session && session->isObject()) {
      out.set("sessionId", session->stringOr("id"));
      out.set("name", session->stringOr("name"));
      const Json* entries = session->find("entries");
      out.set("entries", entries && entries->isArray() ? *entries : Json::array());
    } else {
      out.set("sessionId", "");
      out.set("entries", Json::array());
    }
    return out;
  }
  if (op == "plugin.log") {
    const std::string message = jsonString(params, "message");
    std::cerr << "pi-cpp: plugin: " << message << "\n";
    return std::nullopt;
  }
  if (op == "plugin.fs.readText") {
    return Json(readFileBytes(resolveFsPath(jsonString(params, "path"))));
  }
  if (op == "plugin.fs.writeText") {
    const fs::path path = resolveFsPath(jsonString(params, "path"));
    const std::string data = jsonString(params, "data");
    writeFileBytes(path, data, jsonBool(params, "append"));
    return Json(true);
  }
  if (op == "plugin.fs.exists") {
    std::error_code ec;
    const bool exists = fs::exists(resolveFsPath(jsonString(params, "path")), ec);
    return Json(exists && !ec);
  }
  if (op == "plugin.fs.readdir") {
    const fs::path path = resolveFsPath(jsonString(params, "path"));
    std::error_code ec;
    if (!fs::exists(path, ec) || ec) {
      throw std::runtime_error("ENOENT: no such directory, opendir '" + path.string() + "'");
    }
    std::vector<std::string> names;
    for (const auto& item : fs::directory_iterator(path, ec)) {
      if (ec) break;
      names.push_back(item.path().filename().string());
    }
    if (ec) throw std::runtime_error("EIO: cannot read directory '" + path.string() + "'");
    std::sort(names.begin(), names.end());
    Json out = Json::array();
    for (const auto& name : names) out.push(Json(name));
    return out;
  }
  if (op == "plugin.cancel") {
    const std::string opId = jsonString(params, "opId");
    std::shared_ptr<AsyncOpState> state;
    {
      std::lock_guard<std::mutex> lock(asyncOpsMutex);
      auto it = asyncOps.find(opId);
      if (it != asyncOps.end()) state = it->second;
    }
    if (!state) return Json(false);
    state->cancelled.store(true);
    return Json(true);
  }
  if (op == "plugin.fs.stat") {
    const fs::path path = resolveFsPath(jsonString(params, "path"));
    std::error_code ec;
    const fs::file_status linkStatus = fs::symlink_status(path, ec);
    if (ec || linkStatus.type() == fs::file_type::not_found ||
        linkStatus.type() == fs::file_type::none) {
      return Json(nullptr);
    }
    std::error_code statusEc;
    const fs::file_status targetStatus = fs::status(path, statusEc);
    const bool isDirectory = fs::is_directory(targetStatus);
    const bool isFile = fs::is_regular_file(targetStatus);
    int64_t size = 0;
    if (isFile) {
      std::error_code sizeEc;
      const auto bytes = fs::file_size(path, sizeEc);
      if (!sizeEc) size = static_cast<int64_t>(bytes);
    }
    double mtimeMs = 0.0;
    std::error_code timeEc;
    const auto ftime = fs::last_write_time(path, timeEc);
    if (!timeEc) {
      const auto sctp = std::chrono::time_point_cast<std::chrono::milliseconds>(
          ftime - decltype(ftime)::clock::now() + std::chrono::system_clock::now());
      mtimeMs = static_cast<double>(sctp.time_since_epoch().count());
    }
    Json out = Json::object();
    out.set("isFile", isFile);
    out.set("isDirectory", isDirectory);
    out.set("isSymlink", linkStatus.type() == fs::file_type::symlink);
    out.set("size", size);
    out.set("mtimeMs", mtimeMs);
    return out;
  }
  if (op == "plugin.fs.mkdir") {
    const fs::path path = resolveFsPath(jsonString(params, "path"));
    const bool recursive = jsonBool(params, "recursive");
    std::error_code ec;
    if (recursive) {
      fs::create_directories(path, ec);
    } else {
      if (fs::exists(path, ec)) {
        throw std::runtime_error("EEXIST: file already exists, mkdir '" + path.string() + "'");
      }
      fs::create_directory(path, ec);
    }
    if (ec) {
      throw std::runtime_error("EIO: cannot create directory '" + path.string() +
                               "': " + ec.message());
    }
    return Json(true);
  }
  if (op == "plugin.fs.remove") {
    const fs::path path = resolveFsPath(jsonString(params, "path"));
    const bool recursive = jsonBool(params, "recursive");
    std::error_code ec;
    const fs::file_status linkStatus = fs::symlink_status(path, ec);
    if (ec || linkStatus.type() == fs::file_type::not_found ||
        linkStatus.type() == fs::file_type::none) {
      return Json(false);
    }
    if (linkStatus.type() == fs::file_type::directory) {
      if (recursive) {
        fs::remove_all(path, ec);
      } else {
        const bool empty = fs::is_empty(path, ec);
        if (ec) throw std::runtime_error("EIO: cannot inspect directory '" + path.string() + "'");
        if (!empty) {
          throw std::runtime_error("ENOTEMPTY: directory not empty, rmdir '" + path.string() + "'");
        }
        fs::remove(path, ec);
      }
    } else {
      fs::remove(path, ec);
    }
    if (ec) {
      throw std::runtime_error("EIO: cannot remove '" + path.string() + "': " + ec.message());
    }
    return Json(true);
  }
  if (op == "plugin.fs.rename") {
    const fs::path from = resolveFsPath(jsonString(params, "from"));
    const fs::path to = resolveFsPath(jsonString(params, "to"));
    std::error_code ec;
    if (!fs::exists(from, ec)) {
      throw std::runtime_error("ENOENT: no such file or directory, rename '" + from.string() + "'");
    }
    if (to.has_parent_path()) fs::create_directories(to.parent_path(), ec);
    ec.clear();
    fs::rename(from, to, ec);
    if (ec) {
      throw std::runtime_error("EIO: cannot rename '" + from.string() + "' to '" + to.string() +
                               "': " + ec.message());
    }
    return Json(true);
  }
  if (op == "plugin.fs.readBytes") {
    return Json(base64Encode(readFileBytes(resolveFsPath(jsonString(params, "path")))));
  }
  if (op == "plugin.fs.writeBytes") {
    const fs::path path = resolveFsPath(jsonString(params, "path"));
    const std::string data = base64Decode(jsonString(params, "dataBase64"));
    writeFileBytes(path, data, jsonBool(params, "append"));
    return Json(true);
  }
  if (op == "plugin.env.get") {
    const char* value = std::getenv(jsonString(params, "name").c_str());
    if (!value) return Json(nullptr);
    return Json(std::string(value));
  }
  if (op == "plugin.exec") {
    Json call = Json::object();
    const Json* argv = params.find("argv");
    if (argv && argv->isArray() && !argv->asArray().empty()) {
      const auto& items = argv->asArray();
      const Json& file = items.front();
      if (!file.isString() || file.asString().empty()) {
        throw std::runtime_error("plugin.exec argv must start with a command string");
      }
      call.set("file", file.asString());
      Json argsJson = Json::array();
      for (size_t i = 1; i < items.size(); ++i) {
        argsJson.push(Json(items[i].isString() ? items[i].asString() : items[i].dump()));
      }
      call.set("args", std::move(argsJson));
    } else {
      call.set("command", jsonString(params, "command"));
    }
    call.set("cwd", jsonString(params, "cwd", processCwd));
    call.set("timeout", jsonInt(params, "timeoutMs", 0));
    if (const Json* env = params.find("env"); env && env->isObject()) call.set("env", *env);
    const std::string input = jsonString(params, "input");
    if (!input.empty()) call.set("input", input);
    const std::string eventOpId = opState ? opState->opId : "";
    auto onData = [this, &eventOpId](bool isStderr, const std::string& chunk) {
      if (eventOpId.empty() || chunk.empty()) return;
      emitPluginEvent(eventOpId, isStderr ? "exec.stderr" : "exec.stdout",
                      Json(base64Encode(chunk)));
    };
    auto cancelled = [&opState]() { return opState && opState->cancelled.load(); };
    PluginExecResult result = runPluginExec(call, onData, cancelled);
    Json out = Json::object();
    out.set("code", static_cast<int64_t>(result.timedOut ? 124 : result.code));
    out.set("stdout", result.out);
    out.set("stderr", result.err);
    if (result.aborted) out.set("aborted", true);
    if (result.timedOut) out.set("timedOut", true);
    return out;
  }
  if (op == "plugin.http.request") {
    Json call = Json::object();
    call.set("url", jsonString(params, "url"));
    call.set("method", jsonString(params, "method", "GET"));
    call.set("bodyBase64", jsonString(params, "bodyBase64"));
    if (const Json* headers = params.find("headers"); headers && headers->isArray()) {
      call.set("headers", *headers);
    }
    call.set("timeoutMs", jsonInt(params, "timeoutMs", 30000));
    if (jsonBool(params, "stream", false)) return openPluginHttpStream(call, opState);
    pi::ai::PreparedRequest request;
    request.url = jsonString(call, "url");
    request.body = base64Decode(jsonString(call, "bodyBase64"));
    if (const Json* headers = call.find("headers"); headers && headers->isArray()) {
      for (const auto& item : headers->asArray()) {
        if (item.isObject()) {
          request.headers.emplace_back(jsonString(item, "name"), jsonString(item, "value"));
        }
      }
    }
    pi::ai::HttpOptions options;
    const int64_t timeoutMs = jsonInt(call, "timeoutMs", 30000);
    options.timeoutMs = timeoutMs > 0 ? static_cast<long>(timeoutMs) : 30000L;
    options.connectTimeoutMs = std::min<long>(options.timeoutMs, 30000L);
    if (opState) {
      auto state = opState;
      options.isCancelled = [state]() { return state->cancelled.load(); };
    }
    pi::ai::HttpClient client;
    pi::ai::HttpResult result =
        client.request(jsonString(call, "method", "GET"), request, options);
    const bool aborted = opState && opState->cancelled.load();
    Json out = Json::object();
    out.set("ok", result.error.empty() && result.status >= 200 && result.status < 300);
    out.set("status", static_cast<int64_t>(result.status));
    out.set("error", aborted ? std::string("aborted") : result.error);
    out.set("bodyBase64", base64Encode(result.body));
    Json headers = Json::array();
    for (const auto& h : result.headers) {
      Json item = Json::object();
      item.set("name", h.first);
      item.set("value", h.second);
      headers.push(std::move(item));
    }
    out.set("headers", std::move(headers));
    if (aborted) out.set("aborted", true);
    return out;
  }
  return std::nullopt;
}

void PluginHost::Core::runAsyncHostOp(const std::string& op, std::vector<Json> args,
                                      std::shared_ptr<js::PromiseResolver> resolver) {
  if (!resolver) return;
  if (op != "plugin.exec" && op != "plugin.http.request") {
    resolver->reject("operation is not supported via callAsync: " + op);
    return;
  }
  const Json params = args.empty() ? Json::object() : args[0];
  auto opState = std::make_shared<AsyncOpState>();
  opState->opId = jsonString(params, "_opId");
  if (!opState->opId.empty()) {
    std::lock_guard<std::mutex> lock(asyncOpsMutex);
    asyncOps[opState->opId] = opState;
  }
  auto self = shared_from_this();
  std::thread([self, op, opState, args = std::move(args),
               resolver = std::move(resolver)]() mutable {
    try {
      const Json params = args.empty() ? Json::object() : args[0];
      const std::optional<Json> result = self->handlePluginOp(op, params, opState);
      resolver->resolve(result.has_value() ? *result : Json());
    } catch (const std::exception& error) {
      resolver->reject(error.what());
    } catch (...) {
      resolver->reject("unknown host operation error");
    }
    if (!opState->opId.empty() && !opState->keepAlive.load()) {
      std::lock_guard<std::mutex> lock(self->asyncOpsMutex);
      auto it = self->asyncOps.find(opState->opId);
      if (it != self->asyncOps.end() && it->second == opState) self->asyncOps.erase(it);
    }
  }).detach();
}

std::optional<Json> PluginHost::Core::dispatchSync(const std::string& op,
                                                  const std::vector<Json>& args) {
  const Json params = args.empty() ? Json::object() : args[0];
  if (op == "tool.register") {
    ToolRecord record;
    record.extIndex = static_cast<int>(jsonInt(params, "extensionIndex"));
    record.handle = static_cast<int>(jsonInt(params, "handle"));
    record.name = jsonString(params, "name");
    record.label = jsonString(params, "label", record.name);
    record.description = jsonString(params, "description");
    record.exposure = jsonString(params, "exposure", "direct");
    record.namespaceName = jsonString(params, "namespace");
    record.promptSnippet = jsonString(params, "promptSnippet");
    if (const Json* guidelines = params.find("promptGuidelines");
        guidelines && guidelines->isArray()) {
      for (const auto& item : guidelines->asArray()) {
        if (item.isString()) record.promptGuidelines.push_back(item.asString());
      }
    }
    if (const Json* outputSchema = params.find("outputSchema");
        outputSchema && !outputSchema->isNull()) {
      record.outputSchema = *outputSchema;
    }
    if (const Json* reaches = params.find("reachesTools"); reaches && !reaches->isNull()) {
      record.reachesTools = *reaches;
    }
    if (const Json* defaultActive = params.find("defaultActive");
        defaultActive && defaultActive->isBool()) {
      record.defaultActive = defaultActive->asBool();
    }
    if (const Json* parameters = params.find("parameters"); parameters && parameters->isObject()) {
      record.parameters = *parameters;
    } else {
      record.parameters = Json::object();
      record.parameters.set("type", "object");
      record.parameters.set("properties", Json::object());
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (record.name.empty()) return std::nullopt;
    if (reservedToolNames.count(record.name)) {
      logLine("tool '" + record.name + "' conflicts with a built-in tool; skipped");
      return std::nullopt;
    }
    for (const auto& existing : toolRecords) {
      if (existing.accepted && existing.name == record.name) {
        logLine("duplicate plugin tool '" + record.name + "'; skipped");
        return std::nullopt;
      }
    }
    toolRecords.push_back(std::move(record));
    return std::nullopt;
  }
  if (op == "tool.update") {
    const std::string toolCallId = jsonString(params, "toolCallId");
    ToolUpdateCallback callback;
    {
      std::lock_guard<std::mutex> lock(updateMutex);
      auto it = updateCallbacks.find(toolCallId);
      if (it != updateCallbacks.end()) callback = it->second;
    }
    if (callback) {
      const Json* partial = params.find("partial");
      if (partial) callback(toolResultFromJson(*partial));
    }
    return std::nullopt;
  }
  if (op == "command.register") {
    CommandRecord record;
    record.extIndex = static_cast<int>(jsonInt(params, "extensionIndex"));
    record.handle = static_cast<int>(jsonInt(params, "handle"));
    record.name = jsonString(params, "name");
    record.description = jsonString(params, "description");
    record.argumentHint = jsonString(params, "argumentHint");
    std::lock_guard<std::mutex> lock(mutex);
    if (record.name.empty()) return std::nullopt;
    for (const auto& existing : commandRecords) {
      if (existing.name == record.name) {
        logLine("duplicate plugin command '" + record.name + "'; skipped");
        return std::nullopt;
      }
    }
    if (record.extIndex >= 0 && static_cast<size_t>(record.extIndex) < extensions.size()) {
      record.path = extensions[static_cast<size_t>(record.extIndex)].path;
      record.scope = extensions[static_cast<size_t>(record.extIndex)].scope;
      record.extensionName = extensions[static_cast<size_t>(record.extIndex)].name;
    }
    commandRecords.push_back(std::move(record));
    return std::nullopt;
  }
  if (op == "tools.listActive") {
    const Json currentSnapshot = snapshotCopy();
    if (const Json* active = currentSnapshot.find("activeToolNames"); active && active->isArray()) {
      return *active;
    }
    Json out = Json::array();
    if (const Json* tools = currentSnapshot.find("tools"); tools && tools->isArray()) {
      for (const auto& tool : tools->asArray()) {
        if (tool.isObject()) {
          const std::string name = tool.stringOr("name");
          if (!name.empty()) out.push(name);
        }
      }
      return out;
    }
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& record : toolRecords) {
      if (record.accepted) out.push(record.name);
    }
    return out;
  }
  if (op == "host.snapshot") return snapshotCopy();
  if (op == "tools.listAll") {
    const Json currentSnapshot = snapshotCopy();
    if (const Json* tools = currentSnapshot.find("allTools"); tools && tools->isArray()) return *tools;
    if (const Json* tools = currentSnapshot.find("tools")) return *tools;
    return Json::array();
  }
  if (op == "tools.setActive") {
    bool hasBridge = false;
    {
      std::lock_guard<std::mutex> lock(hostMutex);
      hasBridge = static_cast<bool>(hostBridge);
      if (!hasBridge) {
        std::vector<std::string> names;
        if (const Json* list = params.find("names"); list && list->isArray()) {
          for (const auto& item : list->asArray()) {
            if (item.isString()) names.push_back(item.asString());
          }
        }
        pendingActiveTools = std::move(names);
        return Json::object();
      }
    }
    return callBridge("tools.setActive", params);
  }
  if (op == "flag.register") {
    Json flag = params;
    const std::string name = jsonString(params, "name");
    std::lock_guard<std::mutex> lock(flagsMutex);
    bool found = false;
    for (auto& existing : registeredFlags) {
      if (existing.stringOr("name") == name) {
        existing = flag;
        found = true;
        break;
      }
    }
    if (!found) registeredFlags.push_back(flag);
    if (!flagValues.has(name)) {
      if (const Json* def = params.find("defaultValue"); def) flagValues.set(name, *def);
    }
    return std::nullopt;
  }
  if (op == "flag.get") {
    const std::string name = jsonString(params, "name");
    const Json currentSnapshot = snapshotCopy();
    if (const Json* values = currentSnapshot.find("flagValues"); values && values->isObject()) {
      if (const Json* value = values->find(name)) return *value;
    }
    std::lock_guard<std::mutex> lock(flagsMutex);
    if (const Json* value = flagValues.find(name)) return *value;
    return Json();
  }
  if (op == "flag.list") {
    std::lock_guard<std::mutex> lock(flagsMutex);
    return Json(registeredFlags);
  }
  if (op == "shortcut.register") {
    std::lock_guard<std::mutex> lock(flagsMutex);
    registeredShortcuts.push_back(params);
    return std::nullopt;
  }
  if (op == "shortcut.list") {
    std::lock_guard<std::mutex> lock(flagsMutex);
    return Json(registeredShortcuts);
  }
  if (op == "provider.register") {
    Json provider = params;
    const std::string name = jsonString(params, "name");
    if (!name.empty()) {
      std::lock_guard<std::mutex> lock(flagsMutex);
      bool updated = false;
      for (auto& existing : registeredProviders) {
        if (existing.stringOr("name") == name) {
          existing = provider;
          updated = true;
          break;
        }
      }
      if (!updated) registeredProviders.push_back(provider);
    }
    return callBridge("provider.register", params);
  }
  if (op == "provider.unregister") {
    const std::string name = jsonString(params, "name");
    {
      std::lock_guard<std::mutex> lock(flagsMutex);
      registeredProviders.erase(
          std::remove_if(registeredProviders.begin(), registeredProviders.end(),
                         [&](const Json& item) { return item.stringOr("name") == name; }),
          registeredProviders.end());
    }
    return callBridge("provider.unregister", params);
  }
  if (op == "provider.list") {
    std::lock_guard<std::mutex> lock(flagsMutex);
    return Json(registeredProviders);
  }
  if (op == "mcp.register") {
    {
      std::lock_guard<std::mutex> lock(flagsMutex);
      const std::string name = jsonString(params, "name");
      registeredMcpServers.erase(
          std::remove_if(registeredMcpServers.begin(), registeredMcpServers.end(),
                         [&](const Json& item) { return item.stringOr("name") == name; }),
          registeredMcpServers.end());
      registeredMcpServers.push_back(params);
    }
    return callBridge("mcp.register", params);
  }
  if (op == "mcp.unregister") {
    {
      std::lock_guard<std::mutex> lock(flagsMutex);
      const std::string name = jsonString(params, "name");
      registeredMcpServers.erase(
          std::remove_if(registeredMcpServers.begin(), registeredMcpServers.end(),
                         [&](const Json& item) { return item.stringOr("name") == name; }),
          registeredMcpServers.end());
    }
    return callBridge("mcp.unregister", params);
  }
  if (op == "mcp.list") {
    std::lock_guard<std::mutex> lock(flagsMutex);
    return Json(registeredMcpServers);
  }
  if (op == "bash.onData") {
    const std::string execId = jsonString(params, "execId");
    const std::string data = jsonString(params, "data");
    std::function<void(const std::string&)> callback;
    {
      std::lock_guard<std::mutex> lock(bashExecMutex);
      auto it = bashExecutions.find(execId);
      if (it != bashExecutions.end()) callback = it->second.onData;
    }
    if (callback && !data.empty()) callback(data);
    return std::nullopt;
  }
  if (op == "bash.isCancelled") {
    const std::string execId = jsonString(params, "execId");
    bool cancelled = false;
    {
      std::lock_guard<std::mutex> lock(bashExecMutex);
      auto it = bashExecutions.find(execId);
      if (it != bashExecutions.end() && it->second.cancel) {
        cancelled = it->second.cancel->isCancelled();
      }
    }
    return Json(cancelled);
  }
  if (op == "codemode.start") return startCodemodeJob(params);
  if (op == "codemode.poll") return pollCodemodeJob(static_cast<int>(jsonInt(params, "jobId", 0)));
  if (op == "codemode.dispose") {
    disposeCodemodeJob(static_cast<int>(jsonInt(params, "jobId", 0)));
    return std::nullopt;
  }
  if (op.rfind("sqlite.", 0) == 0) return sqlite.handle(op, params);
  if (op == "session.setLabel") return callBridge(op, params);
  if (op == "session.appendEntry" || op == "session.appendUsage" || op == "session.setName" ||
      op == "host.sendMessage" || op == "host.sendUserMessage" ||
      op == "tools.execute" || op == "models.classify" || op == "models.generateImages" ||
      op == "settings.get") {
    if (op == "settings.get") {
      const Json currentSnapshot = snapshotCopy();
      if (const Json* settings = currentSnapshot.find("settings")) return *settings;
      return Json::object();
    }
    return callBridge(op, params);
  }
  if (op == "log.error") {
    logLine(jsonString(params, "message"));
    return std::nullopt;
  }
  if (op == "ui.setWorkingMessage" || op == "ui.setWorkingVisible" ||
      op == "ui.getEditorText") {
    const std::string method = "ui/" + op.substr(3);
    Json result = invokeUi(method, params);
    if (op == "ui.getEditorText") return result;
    return std::nullopt;
  }
  if (op == "ui.select" || op == "ui.confirm" || op == "ui.input" || op == "ui.editor" ||
      op == "ui.notify" || op == "ui.setStatus" || op == "ui.setWidget" ||
      op == "ui.setTitle" || op == "ui.setEditorText") {
    const std::string method = "ui/" + op.substr(3);
    Json request = Json::object();
    if (op == "ui.select") {
      request.set("title", jsonString(params, "title"));
      Json options = Json::array();
      if (const Json* raw = params.find("options"); raw && raw->isArray()) {
        for (const auto& item : raw->asArray()) {
          if (item.isString()) options.push(std::string(item.asString()));
        }
      }
      request.set("options", std::move(options));
      if (const Json* timeout = params.find("timeout"); timeout && timeout->isNumber()) {
        request.set("timeout", *timeout);
      }
      Json result = invokeUi(method, request);
      if (result.isObject()) {
        if (result.find("value") && result.find("value")->isString()) {
          return Json(result.find("value")->asString());
        }
        return Json();
      }
      return Json();
    }
    if (op == "ui.confirm") {
      request.set("title", jsonString(params, "title"));
      request.set("message", jsonString(params, "message"));
      if (const Json* timeout = params.find("timeout"); timeout && timeout->isNumber()) {
        request.set("timeout", *timeout);
      }
      Json result = invokeUi(method, request);
      return Json(result.isObject() && result.boolOr("confirmed", false));
    }
    if (op == "ui.input") {
      request.set("title", jsonString(params, "title"));
      if (const Json* placeholder = params.find("placeholder");
          placeholder && placeholder->isString()) {
        request.set("placeholder", placeholder->asString());
      }
      if (const Json* timeout = params.find("timeout"); timeout && timeout->isNumber()) {
        request.set("timeout", *timeout);
      }
      Json result = invokeUi(method, request);
      if (result.isObject() && result.find("value") && result.find("value")->isString()) {
        return Json(result.find("value")->asString());
      }
      return Json();
    }
    if (op == "ui.editor") {
      request.set("title", jsonString(params, "title"));
      if (const Json* prefill = params.find("prefill"); prefill && prefill->isString()) {
        request.set("prefill", prefill->asString());
      }
      Json result = invokeUi(method, request);
      if (result.isObject() && result.find("value") && result.find("value")->isString()) {
        return Json(result.find("value")->asString());
      }
      return Json();
    }
    if (op == "ui.notify") {
      request.set("message", jsonString(params, "message"));
      if (const Json* notifyType = params.find("notifyType");
          notifyType && notifyType->isString()) {
        request.set("notifyType", notifyType->asString());
      }
    } else if (op == "ui.setStatus") {
      request.set("statusKey", jsonString(params, "statusKey"));
      if (const Json* statusText = params.find("statusText");
          statusText && statusText->isString()) {
        request.set("statusText", statusText->asString());
      }
    } else if (op == "ui.setWidget") {
      request.set("widgetKey", jsonString(params, "widgetKey"));
      if (const Json* lines = params.find("widgetLines"); lines && lines->isArray()) {
        request.set("widgetLines", *lines);
      }
      if (const Json* placement = params.find("widgetPlacement");
          placement && placement->isString()) {
        request.set("widgetPlacement", placement->asString());
      }
    } else if (op == "ui.setTitle") {
      request.set("title", jsonString(params, "title"));
    } else {
      request.set("text", jsonString(params, "text"));
    }
    invokeUi(method, request);
    return std::nullopt;
  }
  if (op.rfind("plugin.", 0) == 0) return handlePluginOp(op, params);
  return std::nullopt;
}

ToolResult PluginHost::Core::executeTool(int handle, const std::string& toolCallId,
                                        const Json& args, CancelToken& cancel,
                                        const ToolUpdateCallback& onUpdate) {
  if (cancel.isCancelled()) throw std::runtime_error("Tool aborted");
  if (!loop) throw std::runtime_error("Extension runtime is not running");
  if (onUpdate) {
    std::lock_guard<std::mutex> lock(updateMutex);
    updateCallbacks[toolCallId] = onUpdate;
  }
  struct Cleanup {
    Core* core;
    const std::string& id;
    ~Cleanup() {
      std::lock_guard<std::mutex> lock(core->updateMutex);
      core->updateCallbacks.erase(id);
    }
  } cleanup{this, toolCallId};
  std::string processPath = processCwd;
  ToolResult result = loop->callSync([&](JsRuntime& rt) -> ToolResult {
    if (cancel.isCancelled()) throw std::runtime_error("Tool aborted");
    ExtensionWatchdog watchdog(rt, executionTimeoutMs);
    Json context = Json::object();
    context.set("cwd", processPath);
    std::vector<Json> callArgs{Json(handle), Json(toolCallId), args, context};
    JsValue value = callGlobal(rt, "__pi_cpp_call_tool", callArgs);
    JsValue awaited = awaitJsValue(rt, std::move(value), 300000);
    return toolResultFromJson(rt.toJson(awaited));
  });
  return result;
}

Json PluginHost::Core::executeCommand(int handle, const std::string& args,
                                     const std::string& rawInput, const Json& context) {
  if (!loop) throw std::runtime_error("Extension loop is not running");
  try {
    return loop->callSync([&](JsRuntime& rt) -> Json {
      ExtensionWatchdog watchdog(rt, executionTimeoutMs);
      std::vector<Json> callArgs{Json(handle), Json(args), Json(rawInput), context};
      JsValue value = callGlobal(rt, "__pi_cpp_call_command", callArgs);
      JsValue awaited = awaitJsValue(rt, std::move(value), 300000);
      return rt.toJson(awaited);
    });
  } catch (const JsError& e) {
    logLine(std::string("command failed: ") + e.what() + (e.stack().empty() ? "" : "\n" + e.stack()));
    throw;
  }
}

// ---------------------------------------------------------------------------
// PluginHost
// ---------------------------------------------------------------------------

PluginHost::PluginHost(std::string cwd, std::string agentDir, bool enabled,
                     const std::set<std::string>& reservedToolNames,
                     const std::vector<std::string>& extraPaths,
                     const std::vector<std::string>& excludedPaths,
                     const std::vector<std::string>& excludePatterns,
                     bool projectTrusted,
                     const std::vector<std::string>& cliPaths)
    : cwd_(std::move(cwd)),
      agentDir_(std::move(agentDir)),
      enabled_(enabled),
      cliPaths_(cliPaths) {
  // Extension load profiling (`PI_CPP_PLUGIN_PROFILE=1`): stage timings to stderr.
  Profile profile;
  if (const char* env = std::getenv("PI_CPP_PLUGIN_PROFILE")) {
    profile.enabled = *env != '\0' && std::string(env) != "0";
  }
  auto profileNow = [&]() -> std::chrono::steady_clock::time_point {
    return profile.enabled ? std::chrono::steady_clock::now()
                           : std::chrono::steady_clock::time_point{};
  };
  auto profileElapsedMs = [](std::chrono::steady_clock::time_point start) {
    if (start == std::chrono::steady_clock::time_point{}) return 0.0;
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  };
  auto formatMs = [](double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f", value);
    return std::string(buffer);
  };
  const auto profileStart = profileNow();
  // Explicit CLI paths keep loading under --no-plugins.
  if (!enabled_ && cliPaths_.empty()) return;
  auto makeCore = [&]() {
    auto core = std::make_shared<Core>();
    core->cwd = cwd_;
    core->processCwd = cwd_;
    core->agentDir = agentDir_;
    core->cacheDir = (fs::path(agentDir_) / "cache" / "plugins").generic_string();
    core->projectTrusted = projectTrusted;
    core->reservedToolNames = reservedToolNames;
    core->executionTimeoutMs = extensionWatchdogTimeoutMs();
    return core;
  };
  core_ = makeCore();
  const auto discoverStart = profileNow();
  std::vector<Entry> entries =
      discoverEntries(extraPaths, excludedPaths, excludePatterns, projectTrusted);
  if (profile.enabled) profile.discoverMs = profileElapsedMs(discoverStart);
  if (entries.empty()) return;
  auto printLine = [](const std::string& line) {
    std::cerr << "pi-cpp: plugin: " << line << "\n";
  };
  auto measureSnapshots = [&]() {
    const auto start = profileNow();
    buildSnapshots();
    if (profile.enabled) profile.snapshotsMs += profileElapsedMs(start);
  };
  struct ProfileReport {
    bool active = false;
    std::function<void()> report;
    ~ProfileReport() {
      if (active && report) {
        try {
          report();
        } catch (...) {
        }
      }
    }
  };
  ProfileReport profileReport;
  profileReport.active = profile.enabled;
  profileReport.report = [&]() {
    if (profile.runtime.empty()) return;
    const double total = profileElapsedMs(profileStart);
    std::cerr << "pi-cpp: plugin-profile: runtime=" << profile.runtime
              << " plugins=" << entries.size() << " loaded=" << loadedCount_
              << " total=" << formatMs(total)
              << "ms discover=" << formatMs(profile.discoverMs)
              << " setup=" << formatMs(profile.setupMs)
              << " bootstrap=" << formatMs(profile.bootstrapMs)
              << " crypto=" << formatMs(profile.cryptoMs)
              << " imports=" << formatMs(profile.importsMs)
              << " apply=" << formatMs(profile.applyMs)
              << " snapshots=" << formatMs(profile.snapshotsMs)
              << " transpile=" << formatMs(profile.transpileMs)
              << "ms(files=" << profile.transpileFiles
              << ",cache_hits=" << profile.transpileCacheHits
              << ") bytecode(hits=" << profile.bytecodeHits
              << ",writes=" << profile.bytecodeWrites << ")\n";
    auto slowest = profile.perExtension;
    std::sort(slowest.begin(), slowest.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    if (!slowest.empty()) {
      std::cerr << "pi-cpp: plugin-profile: slowest:";
      for (size_t i = 0; i < slowest.size() && i < 5; ++i) {
        std::cerr << " " << slowest[i].first << "=" << formatMs(slowest[i].second) << "ms";
      }
      std::cerr << "\n";
    }
  };

  auto startQuickJs = [&](std::vector<std::string>& loadErrors) -> bool {
    profile.runtime = "quickjs";
    loop_ = std::make_unique<JsLoop>();
    loop_->setExecutionTimeoutMs(core_->executionTimeoutMs);
    core_->loop = loop_.get();
    loop_->setErrorHandler([](const std::string& message) {
      std::cerr << "pi-cpp: plugin runtime error: " << message << "\n";
    });
    try {
      loop_->callSync([this, &entries, &loadErrors, &profile](JsRuntime& runtime) {
        loadErrors = loadAll(runtime, entries, &profile);
      });
    } catch (const JsError& error) {
      std::string message = "plugin load failed: " + std::string(error.what());
      if (!error.stack().empty() && error.stack() != error.what()) message += "\n" + error.stack();
      loadErrors.push_back(std::move(message));
    } catch (const std::exception& error) {
      loadErrors.push_back(std::string("plugin load failed: ") + error.what());
    }
    return loadErrors.empty();
  };

  core_ = makeCore();
  std::vector<std::string> quickErrors;
  if (startQuickJs(quickErrors)) {
    measureSnapshots();
    return;
  }
  for (const auto& line : quickErrors) printLine(line);
  measureSnapshots();
}

PluginHost::~PluginHost() {
  if (core_) {
    std::lock_guard<std::mutex> lock(core_->loopMutex);
    core_->loop = nullptr;
  }
  if (loop_ && !loop_->isStopped()) {
    try {
      loop_->runSync([this](JsRuntime&) {
        if (core_) {
          core_->modules.reset();
          core_->runtime = nullptr;
        }
      });
    } catch (...) {
    }
    loop_->stop();
  }
}

std::vector<PluginHost::Entry> PluginHost::discoverEntries(
    const std::vector<std::string>& extraPaths,
    const std::vector<std::string>& excludedPaths,
    const std::vector<std::string>& excludePatterns, bool projectTrusted) const {
  std::vector<Entry> entries;
  std::set<std::string> seen;
  // Explicit `-e` paths are exempt from `extensions` exclude entries, including
  // files discovered inside a CLI directory.
  auto withinCliPaths = [&](const fs::path& path) {
    if (cliPaths_.empty()) return false;
    std::error_code absEc;
    const fs::path abs = fs::absolute(path, absEc).lexically_normal();
    for (const auto& root : cliPaths_) {
      std::error_code rootEc;
      const fs::path rootAbs = fs::absolute(fs::path(root), rootEc).lexically_normal();
      if (abs == rootAbs) return true;
      const fs::path rel = abs.lexically_relative(rootAbs);
      if (!rel.empty() && rel != ".." && rel.generic_string().rfind("..", 0) != 0 &&
          !rel.is_absolute()) {
        return true;
      }
    }
    return false;
  };
  auto excludePath = [&](const fs::path& path) {
    if (withinCliPaths(path)) return false;
    return pathExcluded(path, excludedPaths, excludePatterns);
  };
  auto addEntry = [&](const fs::path& rawPath, const std::string& scope, bool project) {
    if (rawPath.empty()) return;
    if (excludePath(rawPath)) return;
    fs::path path = rawPath;
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
      fs::path resolved;
      for (const char* indexName : {"index.ts", "index.js", "index.mts", "index.cts", "index.mjs", "index.cjs"}) {
        const fs::path candidate = path / indexName;
        std::error_code iec;
        if (fs::is_regular_file(candidate, iec)) {
          resolved = candidate;
          break;
        }
      }
      if (resolved.empty()) return;
      path = resolved;
    }
    if (!fs::is_regular_file(path, ec)) return;
    const std::string key = fs::absolute(path, ec).lexically_normal().generic_string();
    if (!seen.insert(key).second) return;
    Entry entry;
    entry.path = key;
    entry.name = path.stem().string();
    if (entry.name == "index") {
      // Directory plugins (dir/index.ts) are named after their directory.
      const std::string parentName = path.parent_path().filename().string();
      if (!parentName.empty()) entry.name = parentName;
    }
    entry.scope = scope;
    entry.project = project;
    entries.push_back(std::move(entry));
  };
  // Discover one level of extension files/subdirectories inside a container dir.
  auto scanExtensionsContainer = [&](const fs::path& dir, const std::string& scope, bool project) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<fs::directory_entry> items;
    for (const auto& item : fs::directory_iterator(dir, ec)) items.push_back(item);
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
      return a.path().filename().string() < b.path().filename().string();
    });
    for (const auto& item : items) {
      const fs::path child = item.path();
      if (excludePath(child)) continue;
      std::error_code cec;
      if (item.is_regular_file(cec)) {
        if (isExtensionSource(child)) addEntry(child, scope, project);
        continue;
      }
      if (!item.is_directory(cec)) continue;
      const fs::path packageJson = child / "package.json";
      bool handled = false;
      std::error_code pec;
      if (fs::is_regular_file(packageJson, pec)) {
        std::string parseError;
        Json manifest = Json::parse(readFileBytes(packageJson), &parseError);
        if (parseError.empty() && manifest.isObject()) {
          const Json* pluginManifest = manifest.find("pi-cpp");
          if (pluginManifest && pluginManifest->isObject()) {
            if (const Json* pluginArray = pluginManifest->find("plugins");
                pluginArray && pluginArray->isArray()) {
              for (const auto& ext : pluginArray->asArray()) {
                if (ext.isString() && !ext.asString().empty() && ext.asString()[0] != '!' &&
                    ext.asString().find('*') == std::string::npos) {
                  addEntry(child / ext.asString(), scope, project);
                }
              }
              handled = true;
            }
          } else if (const Json* legacyPi = manifest.find("pi");
                     legacyPi && legacyPi->isObject() && !legacyPi->asObject().empty()) {
            std::cerr << "pi-cpp: plugin: package '" << child.filename().string()
                      << "' uses legacy package.json \"pi\" manifest; use \"pi-cpp\" with "
                         "plugins/skills/prompts\n";
          }
        }
      }
      if (handled) continue;
      addEntry(child, scope, project);
    }
  };
  auto scanDirectory = [&](const fs::path& dir, const std::string& scope, bool project) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<fs::directory_entry> items;
    for (const auto& item : fs::directory_iterator(dir, ec)) items.push_back(item);
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
      return a.path().filename().string() < b.path().filename().string();
    });
    for (const auto& item : items) {
      const fs::path path = item.path();
      if (excludePath(path)) continue;
      std::error_code ec2;
      if (item.is_regular_file(ec2)) {
        if (isExtensionSource(path)) addEntry(path, scope, project);
        continue;
      }
      if (!item.is_directory(ec2)) continue;
      const fs::path packageJson = path / "package.json";
      bool handled = false;
      std::error_code pec;
      if (fs::is_regular_file(packageJson, pec)) {
        std::string parseError;
        Json manifest = Json::parse(readFileBytes(packageJson), &parseError);
        if (parseError.empty() && manifest.isObject()) {
          const Json* pluginManifest = manifest.find("pi-cpp");
          if (pluginManifest && pluginManifest->isObject()) {
            if (const Json* pluginArray = pluginManifest->find("plugins");
                pluginArray && pluginArray->isArray()) {
              for (const auto& ext : pluginArray->asArray()) {
                if (ext.isString() && !ext.asString().empty() && ext.asString()[0] != '!' &&
                    ext.asString().find('*') == std::string::npos) {
                  addEntry(path / ext.asString(), scope, project);
                }
              }
              handled = true;
            }
            if (pluginManifest->find("native")) {
              std::cerr << "pi-cpp: plugin: package '" << path.filename().string()
                        << "' declares pi-cpp.native which is not supported\n";
            }
          } else if (const Json* legacyPi = manifest.find("pi");
                     legacyPi && legacyPi->isObject() && !legacyPi->asObject().empty()) {
            std::cerr << "pi-cpp: plugin: package '" << path.filename().string()
                      << "' uses legacy package.json \"pi\" manifest; use \"pi-cpp\" with "
                         "plugins/skills/prompts\n";
          }
        }
      }
      if (handled) continue;
      bool hasRootIndex = false;
      for (const char* indexName : {"index.ts", "index.js", "index.mts", "index.cts", "index.mjs", "index.cjs"}) {
        const fs::path candidate = path / indexName;
        std::error_code iec;
        if (fs::is_regular_file(candidate, iec)) {
          addEntry(candidate, scope, project);
          hasRootIndex = true;
          break;
        }
      }
      if (!hasRootIndex) {
        // Container package: package root with a plugins/ directory.
        scanExtensionsContainer(path / "plugins", scope, project);
      }
    }
  };

  const fs::path projectPluginsDir = fs::path(cwd_) / ".pi-cpp" / "plugins";
  std::error_code projectEc;
  if (enabled_) {
    if (fs::is_directory(projectPluginsDir, projectEc)) {
      if (projectTrusted) scanDirectory(projectPluginsDir, "project", true);
      else {
        std::cerr << "pi-cpp: plugin: project .pi-cpp/plugins ignored because project is not trusted\n";
      }
    }
    scanDirectory(fs::path(agentDir_) / "plugins", "user", false);
    for (const auto& extra : extraPaths) {
      if (extra.empty()) continue;
      fs::path path(extra);
      std::error_code ec;
      if (fs::is_regular_file(path, ec)) {
        if (isExtensionSource(path)) addEntry(path, "user", false);
      } else if (fs::is_directory(path, ec)) {
        scanDirectory(path, "user", false);
      }
    }
  }
  // `--plugin` resources use temporary scope and keep loading under
  // --no-plugins.
  for (const auto& cliPath : cliPaths_) {
    if (cliPath.empty()) continue;
    fs::path path(cliPath);
    std::error_code ec;
    if (fs::is_regular_file(path, ec)) {
      if (isExtensionSource(path)) addEntry(path, "temporary", false);
    } else if (fs::is_directory(path, ec)) {
      scanDirectory(path, "temporary", false);
    }
  }
  return entries;
}

std::vector<std::string> PluginHost::loadAll(JsRuntime& runtime, const std::vector<Entry>& entries,
                                            Profile* profile) {
  auto now = [] { return std::chrono::steady_clock::now(); };
  auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  };
  std::vector<std::string> errors;
  core_->runtime = &runtime;
  const auto stageStart = now();
  core_->modules = std::make_unique<JsModuleSystem>(runtime, core_->processCwd, core_->cacheDir);
  registerPluginVirtualModules(core_->modules->virtualModules());
  installPiHost(runtime, core_, loop_.get());
  if (profile && profile->enabled) profile->setupMs += elapsedMs(stageStart);
  auto bootstrapStart = now();
  runtime.eval(pluginRuntimePreludeSource(), "<pi-runtime-prelude>");
  runtime.eval(pluginHostBootstrapSource(), "<pi-host-bootstrap>");
  if (profile && profile->enabled) profile->bootstrapMs += elapsedMs(bootstrapStart);
  for (const auto& entry : entries) {
    const int extIndex = static_cast<int>(core_->extensions.size());
    core_->extensions.push_back({entry.path, entry.name, entry.scope, entry.project});
    const auto extensionStart = now();
    double importMs = 0;
    auto profileLabel = [&]() {
      const fs::path path(entry.path);
      const std::string parent = path.parent_path().filename().string();
      const std::string file = path.filename().string();
      if (file.rfind("index.", 0) == 0 && !parent.empty()) return parent + "/" + file;
      return file.empty() ? entry.name : file;
    }();
    try {
      ExtensionWatchdog watchdog(runtime, core_->executionTimeoutMs);
      JsValue namespaceValue = core_->modules->importModule(entry.path);
      if (profile && profile->enabled) importMs = elapsedMs(extensionStart);
      JSContext* ctx = runtime.context();
      JSValue defRaw = JS_GetPropertyStr(ctx, namespaceValue.raw(), "default");
      if (JS_IsException(defRaw)) throw runtime.takePendingException();
      JsValue def(ctx, defRaw);
      bool isOwnPlugin = false;
      if (def.isFunction()) {
        // Legacy pi-style default function extensions are no longer loaded.
        const std::string message =
            "plugin '" + entry.path +
            "' uses a default function; use definePlugin({ setup(api) { ... } }) from \"pi-cpp\"";
        core_->logLine(message);
        PluginDiagnostic diagnostic;
        diagnostic.name = entry.name;
        diagnostic.path = entry.path;
        diagnostic.scope = entry.scope;
        diagnostic.project = entry.project;
        diagnostic.status = "skipped";
        diagnostic.loadMs = elapsedMs(extensionStart);
        diagnostic.error = message;
        diagnostics_.push_back(std::move(diagnostic));
        continue;
      }
      JSValue marker = JS_GetPropertyStr(ctx, def.raw(), "__piCppPlugin");
      if (JS_IsException(marker)) {
        JS_FreeValue(ctx, marker);
        JS_FreeValue(ctx, JS_GetException(ctx));
      } else {
        isOwnPlugin = JS_ToBool(ctx, marker) > 0;
        JS_FreeValue(ctx, marker);
      }
      if (!isOwnPlugin) {
        const std::string message =
            "module '" + entry.path + "' has no definePlugin(...) default export; skipped";
        core_->logLine(message);
        PluginDiagnostic diagnostic;
        diagnostic.name = entry.name;
        diagnostic.path = entry.path;
        diagnostic.scope = entry.scope;
        diagnostic.project = entry.project;
        diagnostic.status = "skipped";
        diagnostic.loadMs = elapsedMs(extensionStart);
        diagnostic.error = message;
        diagnostics_.push_back(std::move(diagnostic));
        continue;
      }
      JsValue activate = getGlobalProperty(runtime, "__pi_cpp_activate_plugin");
      if (!activate.isFunction()) {
        throw JsError("pi-cpp plugin API is not initialized (import { definePlugin } from \"pi-cpp\")");
      }
      JsValue args[5] = {
          JsValue(ctx, JS_NewInt32(ctx, extIndex)),
          JsValue(ctx, JS_NewString(ctx, entry.path.c_str())),
          JsValue(ctx, JS_NewString(ctx, entry.name.c_str())),
          JsValue(ctx, JS_NewBool(ctx, core_->projectTrusted ? 1 : 0)),
          JsValue::borrow(ctx, def.raw()),
      };
      JSValue rawArgs[5];
      for (int i = 0; i < 5; ++i) rawArgs[i] = args[i].raw();
      JSValue result = JS_Call(ctx, activate.raw(), JS_UNDEFINED, 5, rawArgs);
      if (JS_IsException(result)) throw runtime.takePendingException();
      JsValue resultValue(ctx, result);
      awaitJsValue(runtime, std::move(resultValue), 300000);
      ++loadedCount_;
      {
        PluginDiagnostic diagnostic;
        diagnostic.name = entry.name;
        diagnostic.path = entry.path;
        diagnostic.scope = entry.scope;
        diagnostic.project = entry.project;
        diagnostic.status = "loaded";
        diagnostic.loadMs = elapsedMs(extensionStart);
        diagnostics_.push_back(std::move(diagnostic));
      }
      if (profile && profile->enabled) {
        const double applyMs = elapsedMs(extensionStart) - importMs;
        profile->importsMs += importMs;
        profile->applyMs += applyMs;
        profile->perExtension.emplace_back(profileLabel, importMs + applyMs);
      }
    } catch (const JsError& error) {
      std::string message = "failed to load plugin '" + entry.path + "': " + error.what();
      if (!error.stack().empty() && error.stack() != error.what()) message += "\n" + error.stack();
      errors.push_back(std::move(message));
      {
        PluginDiagnostic diagnostic;
        diagnostic.name = entry.name;
        diagnostic.path = entry.path;
        diagnostic.scope = entry.scope;
        diagnostic.project = entry.project;
        diagnostic.status = "failed";
        diagnostic.loadMs = elapsedMs(extensionStart);
        diagnostic.error = errors.back();
        diagnostics_.push_back(std::move(diagnostic));
      }
      if (profile && profile->enabled) {
        const double totalMs = elapsedMs(extensionStart);
        if (importMs > 0) {
          profile->importsMs += importMs;
          profile->applyMs += totalMs - importMs;
        } else {
          profile->importsMs += totalMs;
        }
        profile->perExtension.emplace_back(profileLabel + "(failed)", totalMs);
      }
    } catch (const std::exception& error) {
      const std::string message =
          "failed to load plugin '" + entry.path + "': " + error.what();
      errors.push_back(message);
      PluginDiagnostic diagnostic;
      diagnostic.name = entry.name;
      diagnostic.path = entry.path;
      diagnostic.scope = entry.scope;
      diagnostic.project = entry.project;
      diagnostic.status = "failed";
      diagnostic.loadMs = elapsedMs(extensionStart);
      diagnostic.error = message;
      diagnostics_.push_back(std::move(diagnostic));
    }
  }
  if (core_->modules) {
    cacheStats_.transpileFiles = core_->modules->transpileFiles();
    cacheStats_.transpileCacheHits = core_->modules->transpileCacheHits();
    cacheStats_.bytecodeHits = core_->modules->bytecodeCacheHits();
    cacheStats_.bytecodeWrites = core_->modules->bytecodeCacheWrites();
  }
  if (profile && profile->enabled && core_->modules) {
    profile->transpileMs = core_->modules->transpileMs();
    profile->transpileFiles = cacheStats_.transpileFiles;
    profile->transpileCacheHits = cacheStats_.transpileCacheHits;
    profile->bytecodeHits = cacheStats_.bytecodeHits;
    profile->bytecodeWrites = cacheStats_.bytecodeWrites;
  }
  return errors;
}

void PluginHost::buildSnapshots() {
  if (!core_) return;
  std::lock_guard<std::mutex> lock(core_->mutex);
  tools_.clear();
  toolExposures_.clear();
  commandInfos_.clear();
  for (const auto& record : core_->toolRecords) {
    if (!record.accepted) continue;
    auto tool = std::make_shared<ExtTool>(core_, record);
    tools_.push_back(tool);
    toolExposures_[record.name] = record.exposure.empty() ? "direct" : record.exposure;
  }
  for (const auto& record : core_->commandRecords) {
    CommandInfo info;
    info.name = record.name;
    info.baseName = record.name;
    info.description = record.description;
    info.argumentHint = record.argumentHint;
    info.extensionName = record.extensionName;
    info.manifestPath = record.path;
    info.scope = record.scope;
    commandInfos_.push_back(std::move(info));
  }
}

std::vector<pi::agent::ToolPtr> PluginHost::tools() const { return tools_; }

pi::agent::BeforeToolCallHook PluginHost::beforeToolCallHook() const {
  auto core = core_;
  if (!core) return pi::agent::BeforeToolCallHook();
  return [core](const BeforeToolCallContext& context, CancelToken& cancel) {
    BeforeToolCallResult out;
    if (!core->loop || core->loop->isStopped()) return out;
    if (cancel.isCancelled()) return out;
    Json event = Json::object();
    event.set("type", "tool_call");
    const std::string toolCallId =
        context.toolCall ? context.toolCall->toolCallId : std::string();
    const std::string toolName =
        context.toolCall ? context.toolCall->toolName : std::string();
    event.set("toolCallId", toolCallId);
    event.set("toolName", toolName);
    // Set when another tool (for example a codemode script) made this call.
    if (!context.parentToolCallId.empty()) {
      event.set("parentToolCallId", context.parentToolCallId);
    }
    const Json input = context.args ? *context.args : Json::object();
    event.set("input", input);
    try {
      Json result = core->dispatchHookOnLoop("tool_call", event);
      if (!result.isObject()) return out;
      if (result.boolOr("block", false)) {
        out.block = true;
        out.reason = result.stringOr("reason");
        out.terminate = result.boolOr("terminate", false);
        return out;
      }
      if (const Json* nextInput = result.find("input"); nextInput && nextInput->isObject()) {
        if (nextInput->dump() != input.dump()) out.args = *nextInput;
      }
      if (result.boolOr("terminate", false)) out.terminate = true;
    } catch (const std::exception& error) {
      core->logLine(std::string("tool_call hook failed: ") + error.what());
    }
    return out;
  };
}

pi::agent::AfterToolCallHook PluginHost::afterToolCallHook() const {
  auto core = core_;
  if (!core) return pi::agent::AfterToolCallHook();
  return [core](const AfterToolCallContext& context, CancelToken&) {
    AfterToolCallResult out;
    if (!core->loop || core->loop->isStopped()) return out;
    if (!context.result) return out;
    Json event = Json::object();
    event.set("type", "tool_result");
    event.set("toolCallId",
              context.toolCall ? context.toolCall->toolCallId : std::string());
    event.set("toolName", context.toolCall ? context.toolCall->toolName : std::string());
    // Set when another tool (for example a codemode script) made this call.
    if (!context.parentToolCallId.empty()) {
      event.set("parentToolCallId", context.parentToolCallId);
    }
    event.set("input", context.args ? *context.args : Json::object());
    event.set("content", contentBlocksToJson(context.result->content));
    if (!context.result->details.isNull()) event.set("details", context.result->details);
    if (context.result->structuredContent) {
      event.set("structuredContent", *context.result->structuredContent);
    }
    event.set("isError", context.isError || context.result->isError);
    try {
      Json result = core->dispatchHookOnLoop("tool_result", event);
      if (!result.isObject()) return out;
      if (const Json* content = result.find("content")) {
        std::vector<ContentBlock> blocks;
        parseContentValue(*content, blocks);
        out.content = std::move(blocks);
      }
      if (const Json* details = result.find("details")) out.details = *details;
      if (const Json* structured = result.find("structuredContent")) {
        out.structuredContent = *structured;
      }
      if (const Json* isError = result.find("isError"); isError && isError->isBool()) {
        out.isError = isError->asBool();
      }
      if (const Json* usage = result.find("usage"); usage && usage->isObject()) {
        pi::ai::Usage parsed;
        parsed.input = usage->intOr("input", 0);
        parsed.output = usage->intOr("output", 0);
        parsed.cacheRead = usage->intOr("cacheRead", 0);
        parsed.cacheWrite = usage->intOr("cacheWrite", 0);
        parsed.totalTokens = usage->intOr("totalTokens", 0);
        if (const Json* value = usage->find("cacheWrite1h");
            value && value->isInt()) {
          parsed.cacheWrite1h = value->asInt();
        }
        if (const Json* value = usage->find("reasoning"); value && value->isInt()) {
          parsed.reasoning = value->asInt();
        }
        if (const Json* value = usage->find("imageOutput"); value && value->isInt()) {
          parsed.imageOutput = value->asInt();
        }
        if (const Json* cost = usage->find("cost"); cost && cost->isObject()) {
          parsed.cost.input = cost->doubleOr("input", 0.0);
          parsed.cost.output = cost->doubleOr("output", 0.0);
          parsed.cost.cacheRead = cost->doubleOr("cacheRead", 0.0);
          parsed.cost.cacheWrite = cost->doubleOr("cacheWrite", 0.0);
          parsed.cost.total = cost->doubleOr("total", 0.0);
          parsed.cost.totalFromProvider = cost->boolOr("totalFromProvider", false);
        }
        out.usage = parsed;
      }
      if (result.boolOr("terminate", false)) out.terminate = true;
    } catch (const std::exception& error) {
      core->logLine(std::string("tool_result hook failed: ") + error.what());
    }
    return out;
  };
}

void PluginHost::setUiHandler(UiHandler handler) {
  if (!core_) return;
  std::lock_guard<std::mutex> lock(core_->uiMutex);
  core_->uiHandler = std::move(handler);
}

void PluginHost::setHostBridge(HostBridge bridge) {
  if (!core_) return;
  std::lock_guard<std::mutex> lock(core_->hostMutex);
  core_->hostBridge = std::move(bridge);
}

void PluginHost::updateHostSnapshot(const Json& patch) {
  if (!core_ || !patch.isObject()) return;
  std::lock_guard<std::mutex> lock(core_->hostMutex);
  if (!core_->snapshot.isObject()) core_->snapshot = Json::object();
  for (const auto& entry : patch.asObject()) {
    core_->snapshot.set(entry.first, entry.second);
  }
}

Json PluginHost::hostSnapshot() const {
  if (!core_) return Json::object();
  return core_->snapshotCopy();
}

Json PluginHost::runHook(const std::string& eventName, const Json& event) const {
  if (!core_) return Json();
  if (!core_->loop || core_->loop->isStopped()) return Json();
  try {
    return core_->dispatchHookOnLoop(eventName, event);
  } catch (const std::exception& error) {
    core_->logLine(eventName + " hook failed: " + error.what());
    return Json();
  }
}

Json PluginHost::runUserBashHook(const Json& event) const {
  if (!core_) return Json();
  if (!core_->loop || core_->loop->isStopped()) return Json();
  return core_->dispatchHookOnLoop("user_bash", event);
}

void PluginHost::emitEvent(const std::string& eventName, const Json& payload) {
  if (!core_) return;
  if (!loop_ || loop_->isStopped()) return;
  auto core = core_;
  loop_->post([core, eventName, payload](JsRuntime& runtime) {
    try {
      ExtensionWatchdog watchdog(runtime, core->executionTimeoutMs);
      JsValue value = callGlobal(runtime, "__pi_cpp_dispatch_event", {Json(eventName), payload});
      awaitJsValue(runtime, std::move(value), 30000);
    } catch (const std::exception& error) {
      core->logLine("event '" + eventName + "' dispatch failed: " + error.what());
    }
  });
}

bool PluginHost::hasCommand(const std::string& invocationName) const {
  for (const auto& info : commandInfos_) {
    if (info.name == invocationName) return true;
  }
  return false;
}

namespace {
Json callGlobalJsonSync(PluginHost::Core* core, const char* globalName,
                        const std::vector<Json>& args, int timeoutMs = 300000,
                        bool strict = false) {
  if (!core) {
    if (strict) throw std::runtime_error("Extension host is not available");
    return Json();
  }
  if (!core->loop || core->loop->isStopped()) {
    if (strict) throw std::runtime_error("QuickJS plugin runtime is not running");
    return Json();
  }
  const int watchdogMs = timeoutMs > 0 ? timeoutMs : core->executionTimeoutMs;
  return core->loop->callSync([&](JsRuntime& rt) -> Json {
    ExtensionWatchdog watchdog(rt, watchdogMs);
    JsValue value = callGlobal(rt, globalName, args);
    if (JS_IsPromise(value.raw())) {
      JsValue awaited = awaitJsValue(rt, std::move(value), timeoutMs);
      return rt.toJson(awaited);
    }
    return rt.toJson(value);
  });
}
}  // namespace

Json PluginHost::routeVirtualModel(const Json& request) const {
  (void)request;
  // Virtual model routing is not part of the pi-cpp plugin API.
  Json out = Json::object();
  out.set("error", "Virtual model routing is not supported by pi-cpp");
  return out;
}

std::vector<Json> PluginHost::registeredFlags() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredFlags;
}

std::vector<Json> PluginHost::registeredShortcuts() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredShortcuts;
}

std::vector<std::string> PluginHost::applyFlagValues(
    const std::map<std::string, std::optional<std::string>>& provided) {
  std::vector<std::string> diagnostics;
  if (!core_ || provided.empty()) return diagnostics;
  std::vector<std::string> unknown;
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  for (const auto& entry : provided) {
    const std::string& name = entry.first;
    const Json* spec = nullptr;
    for (const auto& flag : core_->registeredFlags) {
      if (flag.stringOr("name") == name) {
        spec = &flag;
        break;
      }
    }
    if (!spec) {
      unknown.push_back("--" + name);
      continue;
    }
    const std::string type = spec->stringOr("type", "boolean");
    if (type == "string") {
      if (!entry.second.has_value()) {
        diagnostics.push_back("Extension flag --" + name + " requires a value");
        continue;
      }
      core_->flagValues.set(name, *entry.second);
    } else if (type == "boolean") {
      core_->flagValues.set(name, true);
    } else if (entry.second.has_value()) {
      core_->flagValues.set(name, *entry.second);
    } else {
      core_->flagValues.set(name, true);
    }
  }
  if (!unknown.empty()) {
    std::string message = "Unknown option(s): ";
    for (size_t i = 0; i < unknown.size(); ++i) {
      if (i) message += ", ";
      message += unknown[i];
    }
    diagnostics.push_back(message);
  }
  return diagnostics;
}

Json PluginHost::effectiveFlagValues() const {
  Json out = Json::object();
  if (!core_) return out;
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  if (core_->snapshot.isObject()) {
    if (const Json* values = core_->snapshot.find("flagValues"); values && values->isObject()) {
      out = *values;
    }
  }
  if (core_->flagValues.isObject()) {
    for (const auto& kv : core_->flagValues.asObject()) out.set(kv.first, kv.second);
  }
  return out;
}

std::optional<std::vector<std::string>> PluginHost::takePendingActiveTools() {
  if (!core_) return std::nullopt;
  std::lock_guard<std::mutex> lock(core_->hostMutex);
  auto pending = std::move(core_->pendingActiveTools);
  core_->pendingActiveTools.reset();
  return pending;
}

Json PluginHost::startCodemodeJob(const Json& params) const {
  if (!core_) throw std::runtime_error("Extension host is not available");
  return core_->startCodemodeJob(params);
}

Json PluginHost::pollCodemodeJob(int jobId) const {
  if (!core_) throw std::runtime_error("Extension host is not available");
  return core_->pollCodemodeJob(jobId);
}

void PluginHost::disposeCodemodeJob(int jobId) const {
  if (!core_) return;
  core_->disposeCodemodeJob(jobId);
}

Json PluginHost::invokeShortcut(const std::string& shortcut, const Json& context) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_call_shortcut", {Json(shortcut), context});
  } catch (const std::exception& error) {
    core_->logLine(std::string("shortcut failed: ") + error.what());
    Json out = Json::object();
    out.set("error", error.what());
    return out;
  }
}

Json PluginHost::executeUserBashOperations(
    const std::string& handle, const std::string& command, const std::string& cwd,
    CancelToken* cancel, const std::function<void(const std::string&)>& onData) const {
  if (!core_) throw std::runtime_error("Extension host is not available");
  std::string execId;
  {
    std::lock_guard<std::mutex> lock(core_->bashExecMutex);
    execId = "bash_" + std::to_string(core_->nextBashExecId++);
    core_->bashExecutions[execId] = Core::BashExecutionState{cancel, onData};
  }
  struct Cleanup {
    PluginHost::Core* core = nullptr;
    std::string id;
    ~Cleanup() {
      if (!core) return;
      std::lock_guard<std::mutex> lock(core->bashExecMutex);
      core->bashExecutions.erase(id);
    }
  } cleanup{core_.get(), execId};
  constexpr int kTimeoutMs = 24 * 60 * 60 * 1000;
  return callGlobalJsonSync(
      core_.get(), "__pi_cpp_run_user_bash_operations",
      {Json(handle), Json(command), Json(cwd), Json(execId)}, kTimeoutMs, true);
}

std::vector<Json> PluginHost::registeredProviders() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredProviders;
}

std::vector<Json> PluginHost::registeredVirtualModels() const {
  return {};
}

std::vector<Json> PluginHost::registeredMcpServers() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredMcpServers;
}

Json PluginHost::renderCustomMessage(const std::string& customType, const Json& message,
                                    const Json& options, int width) const {
  (void)customType; (void)message; (void)options; (void)width;
  return Json::object();
}

Json PluginHost::renderCustomEntry(const std::string& customType, const Json& entry,
                                  const Json& options, int width) const {
  (void)customType; (void)entry; (void)options; (void)width;
  return Json::object();
}

Json PluginHost::renderTool(const std::string& toolName, const std::string& phase,
                           const Json& payload, const Json& options, const Json& context,
                           int width) const {
  (void)toolName; (void)phase; (void)payload; (void)options; (void)context; (void)width;
  return Json::object();
}

std::string PluginHost::transformMarkdown(const std::string& text, const Json& context) const {
  (void)context;
  return text;
}

Json PluginHost::autocompleteGet(const Json& lines, int cursorLine, int cursorCol,
                                bool force) const {
  (void)lines; (void)cursorLine; (void)cursorCol; (void)force;
  return Json();
}

Json PluginHost::autocompleteApply(const Json& lines, int cursorLine, int cursorCol,
                                  const Json& item, const std::string& prefix) const {
  (void)item; (void)prefix;
  Json out = Json::object();
  out.set("lines", lines.isArray() ? lines : Json::array());
  out.set("cursorLine", cursorLine);
  out.set("cursorCol", cursorCol);
  return out;
}

Json PluginHost::terminalInput(const std::string& data) const {
  (void)data;
  return Json();
}

bool PluginHost::customInput(int64_t customId, const std::string& data) const {
  (void)customId; (void)data;
  return false;
}

bool PluginHost::customCancel(int64_t customId) const {
  (void)customId;
  return false;
}

Json PluginHost::renderEditor(int width, const Json& context) const {
  (void)width; (void)context;
  return Json();
}

bool PluginHost::editorInput(const std::string& data) const {
  (void)data;
  return false;
}

Json PluginHost::executeCommand(const std::string& invocationName, const std::string& args,
                               const std::string& rawInput, const Json& context,
                               CancelToken*) {
  if (!core_ || !loop_) throw std::runtime_error("No plugins loaded");
  int handle = -1;
  {
    std::lock_guard<std::mutex> lock(core_->mutex);
    for (const auto& record : core_->commandRecords) {
      if (record.name == invocationName) {
        handle = record.handle;
        break;
      }
    }
  }
  if (handle < 0) throw std::runtime_error("Unknown plugin command: " + invocationName);
  return core_->executeCommand(handle, args, rawInput, context);
}

}  // namespace pi::runtime::detail
