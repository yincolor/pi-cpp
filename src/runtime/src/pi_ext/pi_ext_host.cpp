#include "pi_ext_host.hpp"
#include "pi_ext_codemode_worker.hpp"
#include "builtin_catalog.hpp"

#include "pi/ai/image.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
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
#ifdef PI_CPP_HAS_OPENSSL
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>
#endif
#ifdef PI_CPP_HAS_ZLIB
#include <zlib.h>
#endif
#ifdef PI_CPP_HAS_OPENSSL_SSL
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#endif

#ifndef _WIN32
extern char** environ;
#endif

#include "js/js_loop.hpp"
#include "js/js_module.hpp"
#include "js/js_runtime.hpp"
#include "pi/ai/http.hpp"
#include "pi/ai/sha256.hpp"
#include "pi_ext_virtual_modules.hpp"
#include "pi_ext_sqlite.hpp"
#include "ts_strip.hpp"
#include "node_backend.hpp"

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

std::string getEnvOr(const char* name, const char* fallback = "") {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string(fallback);
}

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

std::string hexEncode(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (unsigned char c : bytes) {
    out.push_back(digits[c >> 4]);
    out.push_back(digits[c & 0xF]);
  }
  return out;
}

struct FetchStreamHandle {
  std::mutex mutex;
  std::vector<std::string> chunks;
  bool headersReady = false;
  long status = 0;
  std::vector<std::pair<std::string, std::string>> headers;
  bool done = false;
  std::string error;
  std::atomic<bool> aborted{false};
};

std::mutex gFetchStreamsMutex;
std::map<int64_t, std::shared_ptr<FetchStreamHandle>> gFetchStreams;
int64_t gNextFetchStreamId = 1;

std::string zlibTransform(const std::string& op, const std::string& input, std::string& error) {
#ifdef PI_CPP_HAS_ZLIB
  int windowBits = MAX_WBITS;
  if (op == "gzip") windowBits = MAX_WBITS + 16;
  else if (op == "gunzip" || op == "unzip") windowBits = MAX_WBITS + 32;
  else if (op == "deflateRaw" || op == "inflateRaw") windowBits = -MAX_WBITS;
  const bool compress = op == "gzip" || op == "deflate" || op == "deflateRaw";
  z_stream stream{};
  const int initRc = compress
                         ? deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, windowBits, 8,
                                        Z_DEFAULT_STRATEGY)
                         : inflateInit2(&stream, windowBits);
  if (initRc != Z_OK) {
    error = "zlib initialization failed";
    return {};
  }
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  std::string out;
  char buffer[16384];
  int rc = Z_OK;
  do {
    stream.next_out = reinterpret_cast<Bytef*>(buffer);
    stream.avail_out = sizeof(buffer);
    rc = compress ? deflate(&stream, Z_FINISH) : inflate(&stream, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) break;
    const size_t produced = sizeof(buffer) - stream.avail_out;
    out.append(buffer, produced);
    if (!compress && rc == Z_BUF_ERROR && stream.avail_in == 0) break;
  } while (rc != Z_STREAM_END);
  if (compress) deflateEnd(&stream);
  else inflateEnd(&stream);
  if (rc != Z_STREAM_END && !(rc == Z_BUF_ERROR && !compress && stream.avail_in == 0)) {
    error = "zlib " + op + " failed (code " + std::to_string(rc) + ")";
    return {};
  }
  return out;
#else
  (void)op;
  (void)input;
  error = "zlib is not available in this build";
  return {};
#endif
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

bool scanForNodeAddon(const fs::path& dir, int depth) {
  if (depth < 0) return false;
  std::error_code ec;
  fs::directory_iterator it(dir, ec);
  if (ec) return false;
  for (const auto& item : it) {
    const fs::path path = item.path();
    const std::string name = path.filename().string();
    if (name == ".git" || name == ".bin") continue;
    std::error_code fec;
    if (item.is_regular_file(fec) && path.extension() == ".node") return true;
    if (item.is_directory(fec) && scanForNodeAddon(path, depth - 1)) return true;
  }
  return false;
}

bool entriesWantNode(const std::vector<fs::path>& entryFiles) {
  for (const auto& file : entryFiles) {
    fs::path start = fs::is_directory(file) ? file : file.parent_path();
    for (int i = 0; i < 4 && !start.empty(); ++i) {
      const fs::path manifestPath = start / "package.json";
      std::error_code ec;
      if (fs::is_regular_file(manifestPath, ec)) {
        std::string parseError;
        Json manifest = Json::parse(readFileBytes(manifestPath), &parseError);
        if (parseError.empty() && manifest.isObject()) {
          if (const Json* pi = manifest.find("pi"); pi && pi->isObject()) {
            const std::string runtime = pi->stringOr("runtime");
            if (runtime == "node" || runtime == "Node" || runtime == "NODE") return true;
          }
        }
        if (scanForNodeAddon(start, 4)) return true;
        break;
      }
      if (start == start.parent_path()) break;
      start = start.parent_path();
    }
  }
  return false;
}

}  // namespace

struct WorkerHandle {
  int id = 0;
  int threadId = 0;
  std::mutex mutex;
  std::vector<Json> toWorker;
  std::vector<Json> toParent;
  bool terminated = false;
  bool exited = false;
  int exitCode = 0;
  std::string error;
  std::unique_ptr<JsLoop> loop;
  std::shared_ptr<JsModuleSystem> modules;
};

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

struct PiExtHost::Core : std::enable_shared_from_this<PiExtHost::Core> {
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
  JsLoop* loop = nullptr;
  NodeBackend* node = nullptr;
  JsRuntime* runtime = nullptr;
  std::unique_ptr<JsModuleSystem> modules;
  std::mutex mutex;
  std::vector<ToolRecord> toolRecords;
  std::vector<CommandRecord> commandRecords;
  std::vector<ExtInfo> extensions;
  std::set<std::string> reservedToolNames;

  std::mutex uiMutex;
  PiExtHost::UiHandler uiHandler;

  std::mutex updateMutex;
  std::map<std::string, ToolUpdateCallback> updateCallbacks;

  mutable std::mutex hostMutex;
  PiExtHost::HostBridge hostBridge;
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
  std::vector<Json> registeredVirtualModels;
  std::vector<Json> registeredMcpServers;
  std::mutex flagsMutex;

  std::mutex logMutex;
  void logLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(logMutex);
    std::cerr << "pi-cpp: extension: " << line << "\n";
  }

  struct NetServerState {
    int fd = -1;
    int port = 0;
    std::string host;
#ifdef PI_CPP_HAS_OPENSSL_SSL
    SSL_CTX* sslCtx = nullptr;
#endif
  };
  struct NetSocketState {
    int fd = -1;
    std::string writeBuf;
    std::string peerAddress;
    int peerPort = 0;
    bool eof = false;
    bool endPending = false;
    bool writeShutdown = false;
    bool closed = false;
    bool handshakeDone = true;
    std::string error;
#ifdef PI_CPP_HAS_OPENSSL_SSL
    SSL* ssl = nullptr;
#endif
  };
  std::map<int, std::shared_ptr<WorkerHandle>> workers;
  std::mutex workerMutex;
  int nextWorkerId = 1;
  int nextWorkerThreadId = 1;
  std::map<int, std::shared_ptr<CodemodeJob>> codemodeJobs;
  std::mutex codemodeMutex;
  int nextCodemodeId = 1;
  void stopWorker(const std::shared_ptr<WorkerHandle>& handle);
  void closeAllWorkers();
  Json startCodemodeJob(const Json& params);
  Json pollCodemodeJob(int id);
  void disposeCodemodeJob(int id);
  void closeAllCodemodeJobs();
  Json dispatchHostBridgeOnMainLoop(const std::string& op, const Json& params);
  std::map<int, NetServerState> netServers;
  std::map<int, NetSocketState> netSockets;
  int nextNetId = 1;
  struct ChildProcessState {
    int id = 0;
#ifndef _WIN32
    pid_t pid = -1;
#endif
    int stdinFd = -1;
    int stdoutFd = -1;
    int stderrFd = -1;
    bool stdinClosed = false;
    bool exited = false;
    bool reaped = false;
    int exitCode = 0;
    int termSignal = 0;
  };
  std::map<int, ChildProcessState> childProcesses;
  int nextChildId = 1;
  std::mutex childMutex;
  ~Core();
  void flushNetSocket(NetSocketState& st);
  void readNetSocket(NetSocketState& st, std::string& data);
  void closeNetSocket(int id);
  void closeNetServer(int id);
  void closeAllNet();
  void closeAllChildren();
  std::optional<Json> dispatchSync(const std::string& op, const std::vector<Json>& args);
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
  std::optional<Json> handleFsOp(const std::string& op, const Json& params);
  std::optional<Json> handleNodeOp(const std::string& op, const Json& params);
  Json snapshotCopy() const;
  Json dispatchHookOnLoop(const std::string& eventName, const Json& event,
                          bool strict = false);
  Json callBridge(const std::string& op, const Json& params);
};

namespace {

class ExtTool : public Tool {
 public:
  ExtTool(std::shared_ptr<PiExtHost::Core> core, PiExtHost::Core::ToolRecord record)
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
  std::shared_ptr<PiExtHost::Core> core_;
  PiExtHost::Core::ToolRecord record_;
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
  if (!rt) return JS_ThrowInternalError(ctx, "piHost runtime unavailable");
  int64_t pointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &pointer, func_data[0]) < 0) {
    return JS_ThrowTypeError(ctx, "piHost.call expects (kind, op, ...args)");
  }
  auto* core = reinterpret_cast<PiExtHost::Core*>(static_cast<intptr_t>(pointer));
  if (!core) return JS_ThrowInternalError(ctx, "piHost core unavailable");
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

void installPiHost(JsRuntime& rt, std::shared_ptr<PiExtHost::Core> core) {
  JSContext* ctx = rt.context();
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue host = JS_NewObject(ctx);
  JSValue pointer = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(core.get())));
  JSValue data[1] = {pointer};
  JSValue fn = JS_NewCFunctionData(ctx, &hostCallFunction, 2, 0, 1, data);
  JS_FreeValue(ctx, pointer);
  if (JS_IsException(fn)) {
    JS_FreeValue(ctx, host);
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  if (JS_SetPropertyStr(ctx, host, "call", fn) < 0 ||
      JS_SetPropertyStr(ctx, global, "piHost", host) < 0) {
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  JS_FreeValue(ctx, global);
}

}  // namespace

// ---------------------------------------------------------------------------
// Core operations
// ---------------------------------------------------------------------------

Json PiExtHost::Core::snapshotCopy() const {
  std::lock_guard<std::mutex> lock(hostMutex);
  return snapshot;
}

Json PiExtHost::Core::callBridge(const std::string& op, const Json& params) {
  PiExtHost::HostBridge bridge;
  {
    std::lock_guard<std::mutex> lock(hostMutex);
    bridge = hostBridge;
  }
  if (!bridge) return Json();
  return bridge(op, params);
}

Json PiExtHost::Core::dispatchHookOnLoop(const std::string& eventName, const Json& event,
                                          bool strict) {
  if (node) {
    return strict ? node->dispatchHookStrict(eventName, event)
                  : node->dispatchHook(eventName, event);
  }
  if (!loop) return Json();
  return loop->callSync([&](JsRuntime& rt) -> Json {
    JsValue value = callGlobal(rt, "__pi_dispatch_hook", {Json(eventName), event});
    if (JS_IsPromise(value.raw())) {
      JsValue awaited = awaitJsValue(rt, std::move(value), 30000);
      return rt.toJson(awaited);
    }
    return rt.toJson(value);
  });
}

Json PiExtHost::Core::invokeUi(const std::string& method, const Json& params) {
  PiExtHost::UiHandler handler;
  {
    std::lock_guard<std::mutex> lock(uiMutex);
    handler = uiHandler;
  }
  if (!handler) return Json::object();
  return handler(method, params);
}

std::optional<Json> PiExtHost::Core::handleFsOp(const std::string& op, const Json& params) {
  try {
    if (op == "node.fs.readFileSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      const std::string bytes = readFileBytes(path);
      const std::string encoding = jsonString(params, "encoding");
      if (!encoding.empty()) return Json(bytes);
      return Json(base64Encode(bytes));
    }
    if (op == "node.fs.readSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      const std::string encoding = jsonString(params, "encoding");
      const int64_t position = std::max<int64_t>(0, jsonInt(params, "position", 0));
      const int64_t length = std::max<int64_t>(0, jsonInt(params, "length", 4096));
      std::ifstream in(path, std::ios::binary);
      if (!in) throw std::runtime_error("ENOENT: no such file or directory, open '" + path.string() + "'");
      in.seekg(static_cast<std::streamoff>(position));
      std::string bytes(static_cast<size_t>(length), '\0');
      in.read(bytes.data(), static_cast<std::streamsize>(length));
      bytes.resize(static_cast<size_t>(std::max<std::streamsize>(0, in.gcount())));
      if (!encoding.empty() && encoding != "buffer") return Json(bytes);
      return Json(base64Encode(bytes));
    }
    if (op == "node.fs.writeFileSync" || op == "node.fs.appendFileSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      const std::string data = jsonString(params, "data");
      const std::string bytes = jsonBool(params, "binary") ? base64Decode(data) : data;
      writeFileBytes(path, bytes, op == "node.fs.appendFileSync");
      return std::nullopt;
    }
    if (op == "node.fs.exists") {
      std::error_code ec;
      return Json(fs::exists(resolveFsPath(jsonString(params, "path")), ec));
    }
    if (op == "node.fs.readdirSync") {
      const fs::path dir = resolveFsPath(jsonString(params, "path"));
      Json items = Json::array();
      std::error_code ec;
      if (!fs::exists(dir, ec)) throw std::runtime_error("ENOENT: no such file or directory, scandir '" + dir.string() + "'");
      std::vector<fs::directory_entry> entries;
      for (const auto& entry : fs::directory_iterator(dir, ec)) entries.push_back(entry);
      if (ec) throw std::runtime_error("EIO: cannot read directory '" + dir.string() + "'");
      std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return a.path().filename().string() < b.path().filename().string();
      });
      for (const auto& entry : entries) {
        Json item = Json::object();
        const std::string name = entry.path().filename().string();
        std::error_code sec;
        const bool isDir = entry.is_directory(sec);
        std::error_code fsec;
        const bool isFile = entry.is_regular_file(fsec);
        std::error_code lsec;
        const bool isSymlink = entry.is_symlink(lsec);
        item.set("name", name);
        item.set("isFile", isFile);
        item.set("isDirectory", isDir);
        item.set("isSymbolicLink", isSymlink);
        items.push(item);
      }
      return items;
    }
    if (op == "node.fs.mkdirSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      std::error_code ec;
      if (jsonBool(params, "recursive")) fs::create_directories(path, ec);
      else fs::create_directory(path, ec);
      if (ec) throw std::runtime_error("EIO: cannot create directory '" + path.string() + "': " + ec.message());
      return std::nullopt;
    }
    if (op == "node.fs.rmSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      std::error_code ec;
      const bool recursive = jsonBool(params, "recursive");
      const bool force = jsonBool(params, "force");
      if (!fs::exists(path, ec)) {
        if (force) return std::nullopt;
        throw std::runtime_error("ENOENT: no such file or directory, rm '" + path.string() + "'");
      }
      if (recursive) fs::remove_all(path, ec);
      else fs::remove(path, ec);
      if (ec) throw std::runtime_error("EIO: cannot remove '" + path.string() + "': " + ec.message());
      return std::nullopt;
    }
    if (op == "node.fs.unlinkSync") {
      std::error_code ec;
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      fs::remove(path, ec);
      if (ec) throw std::runtime_error("EIO: cannot unlink '" + path.string() + "'");
      return std::nullopt;
    }
    if (op == "node.fs.statSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      std::error_code ec;
      const fs::file_status st = fs::symlink_status(path, ec);
      if (ec || !fs::exists(st)) throw std::runtime_error("ENOENT: no such file or directory, stat '" + path.string() + "'");
      const fs::file_status target = fs::status(path, ec);
      Json out = Json::object();
      out.set("isFile", fs::is_regular_file(target));
      out.set("isDirectory", fs::is_directory(target));
      out.set("isSymbolicLink", fs::is_symlink(st));
      out.set("size", fs::is_regular_file(target) ? static_cast<int64_t>(fs::file_size(path, ec)) : 0);
      out.set("mtimeMs", static_cast<int64_t>(0));
      out.set("birthtimeMs", static_cast<int64_t>(0));
#ifndef _WIN32
      struct stat sb;
      if (::stat(path.c_str(), &sb) == 0) {
        auto toMs = [](const struct timespec& ts) {
          return static_cast<int64_t>(ts.tv_sec) * 1000 + static_cast<int64_t>(ts.tv_nsec / 1000000);
        };
#if defined(__APPLE__)
        const struct timespec mt = sb.st_mtimespec;
        const struct timespec at = sb.st_atimespec;
        const struct timespec ct = sb.st_ctimespec;
        const struct timespec bt = sb.st_birthtimespec;
#else
        const struct timespec mt = sb.st_mtim;
        const struct timespec at = sb.st_atim;
        const struct timespec ct = sb.st_ctim;
        const struct timespec bt = sb.st_mtim;
#endif
        out.set("mtimeMs", toMs(mt));
        out.set("atimeMs", toMs(at));
        out.set("ctimeMs", toMs(ct));
        out.set("birthtimeMs", toMs(bt));
        out.set("mode", static_cast<int64_t>(sb.st_mode));
        out.set("uid", static_cast<int64_t>(sb.st_uid));
        out.set("gid", static_cast<int64_t>(sb.st_gid));
        out.set("nlink", static_cast<int64_t>(sb.st_nlink));
        out.set("ino", static_cast<int64_t>(sb.st_ino));
        out.set("dev", static_cast<int64_t>(sb.st_dev));
        out.set("rdev", static_cast<int64_t>(sb.st_rdev));
        out.set("blksize", static_cast<int64_t>(sb.st_blksize));
        out.set("blocks", static_cast<int64_t>(sb.st_blocks));
      }
#endif
      return out;
    }
    if (op == "node.fs.realpathSync") {
      std::error_code ec;
      const fs::path resolved = fs::canonical(resolveFsPath(jsonString(params, "path")), ec);
      if (ec) throw std::runtime_error("ENOENT: no such file or directory, realpath");
      return Json(resolved.generic_string());
    }
    if (op == "node.fs.copyFileSync") {
      const fs::path src = resolveFsPath(jsonString(params, "src"));
      const fs::path dest = resolveFsPath(jsonString(params, "dest"));
      std::error_code ec;
      fs::copy_file(src, dest, fs::copy_options::overwrite_existing, ec);
      if (ec) throw std::runtime_error("EIO: copyFile failed: " + ec.message());
      return std::nullopt;
    }
    if (op == "node.fs.renameSync") {
      const fs::path src = resolveFsPath(jsonString(params, "src"));
      const fs::path dest = resolveFsPath(jsonString(params, "dest"));
      std::error_code ec;
      fs::rename(src, dest, ec);
      if (ec) throw std::runtime_error("EIO: rename failed: " + ec.message());
      return std::nullopt;
    }
    if (op == "node.fs.mkdtempSync") {
      fs::path prefix = jsonString(params, "prefix");
      if (!prefix.is_absolute()) prefix = resolveFsPath(prefix.string());
      std::string base = prefix.string();
      unsigned int counter = static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count()) & 0xFFFFFFu;
      for (int i = 0; i < 100; ++i) {
        std::string candidate = base + std::to_string(counter + static_cast<unsigned int>(i));
        std::error_code ec;
        if (fs::create_directory(candidate, ec)) return Json(candidate);
      }
      throw std::runtime_error("EIO: failed to create temp directory");
    }
    if (op == "node.fs.truncateSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      std::error_code ec;
      fs::resize_file(path, static_cast<uintmax_t>(std::max<int64_t>(0, jsonInt(params, "len"))), ec);
      if (ec) throw std::runtime_error("EIO: truncate failed");
      return std::nullopt;
    }
    if (op == "node.fs.linkSync") {
      const fs::path existing = resolveFsPath(jsonString(params, "existingPath"));
      const fs::path newPath = resolveFsPath(jsonString(params, "newPath"));
      std::error_code ec;
      fs::create_hard_link(existing, newPath, ec);
      if (ec) throw std::runtime_error("EIO: link failed: " + ec.message());
      return std::nullopt;
    }
    if (op == "node.fs.symlinkSync") {
      const fs::path target = jsonString(params, "target");
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      std::error_code ec;
      if (jsonString(params, "type") == "dir") fs::create_directory_symlink(target, path, ec);
      else fs::create_symlink(target, path, ec);
      if (ec) throw std::runtime_error("EIO: symlink failed: " + ec.message());
      return std::nullopt;
    }
    if (op == "node.fs.readlinkSync") {
      std::error_code ec;
      const fs::path target = fs::read_symlink(resolveFsPath(jsonString(params, "path")), ec);
      if (ec) throw std::runtime_error("EINVAL: not a symbolic link");
      return Json(target.generic_string());
    }
    if (op == "node.fs.utimesSync") {
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      const auto secondsOf = [&](const char* key) {
        const Json* v = params.find(key);
        if (v && v->isInt()) return static_cast<double>(v->asInt());
        if (v && v->isDouble()) return v->asDouble();
        return std::chrono::duration<double>(
                   std::chrono::system_clock::now().time_since_epoch()).count();
      };
      const double atime = secondsOf("atime");
      const double mtime = secondsOf("mtime");
#ifdef _WIN32
      (void)path; (void)atime; (void)mtime;
#else
      struct timeval times[2];
      const auto toTv = [](double seconds) {
        struct timeval tv;
        tv.tv_sec = static_cast<time_t>(seconds);
        tv.tv_usec = static_cast<suseconds_t>((seconds - static_cast<double>(tv.tv_sec)) * 1e6);
        return tv;
      };
      times[0] = toTv(atime);
      times[1] = toTv(mtime);
      if (utimes(path.c_str(), times) != 0) {
        throw std::runtime_error("ENOENT: utimes failed: " + path.string());
      }
#endif
      return std::nullopt;
    }
    if (op == "node.fs.chmodSync") {
      std::error_code ec;
      const fs::path path = resolveFsPath(jsonString(params, "path"));
      fs::permissions(path, static_cast<fs::perms>(jsonInt(params, "mode")), ec);
      if (ec) throw std::runtime_error("EIO: chmod failed");
      return std::nullopt;
    }
  } catch (const std::exception& error) {
    throw std::runtime_error(error.what());
  }
  throw std::runtime_error("Unknown fs op: " + op);
}

namespace {
struct WorkerHostContext {
  PiExtHost::Core* core = nullptr;
  std::shared_ptr<WorkerHandle> handle;
};

JSValue workerHostCallFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                               JSValueConst* func_data) {
  auto* rt = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!rt) return JS_ThrowInternalError(ctx, "piHost runtime unavailable");
  int64_t pointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &pointer, func_data[0]) < 0) {
    return JS_ThrowTypeError(ctx, "piHost.call expects (kind, op, ...args)");
  }
  auto* wctx = reinterpret_cast<WorkerHostContext*>(static_cast<intptr_t>(pointer));
  if (!wctx || !wctx->core) return JS_ThrowInternalError(ctx, "piHost worker context unavailable");
  const std::string op = jsStringifyUtf8(ctx, argv[1]);
  try {
    std::vector<Json> args;
    args.reserve(static_cast<size_t>(std::max(0, argc - 2)));
    for (int i = 2; i < argc; ++i) {
      JsValue borrowed = JsValue::borrow(ctx, argv[i]);
      args.push_back(rt->toJson(borrowed));
    }
    const Json params = args.empty() ? Json::object() : args[0];
    if (op == "node.worker.postToParent") {
      auto& handle = wctx->handle;
      std::lock_guard<std::mutex> lock(handle->mutex);
      handle->toParent.push_back(params.find("value") ? *params.find("value") : Json());
      return JS_UNDEFINED;
    }
    if (op == "node.worker.pollParent") {
      auto& handle = wctx->handle;
      Json out = Json::object();
      std::lock_guard<std::mutex> lock(handle->mutex);
      if (handle->terminated) {
        out.set("missing", true);
      } else if (!handle->toWorker.empty()) {
        out.set("has", true);
        out.set("value", handle->toWorker.front());
        handle->toWorker.erase(handle->toWorker.begin());
      } else {
        out.set("has", false);
      }
      return rt->fromJson(out).release();
    }
    const bool allowed = op.rfind("node.fs.", 0) == 0 || op == "node.process.info" ||
                         op.rfind("node.process.", 0) == 0 ||
                         op == "node.child_process.execSync" ||
                         op.rfind("node.crypto.", 0) == 0 || op == "node.fetch" ||
                         op == "node.fetchStart" || op == "node.fetchPoll" ||
                         op == "node.fetchAbort" || op == "node.fetchDispose" ||
                         op.rfind("node.base64.", 0) == 0 || op == "node.dns.lookup" ||
                         op == "node.os.info";
    if (!allowed) {
      return JS_ThrowInternalError(ctx, "operation is not available in QuickJS worker: %s", op.c_str());
    }
    std::optional<Json> result = wctx->core->dispatchSync(op, args);
    if (!result.has_value()) return JS_UNDEFINED;
    return rt->fromJson(*result).release();
  } catch (const std::exception& error) {
    throwHostError(ctx, error.what());
    return JS_EXCEPTION;
  }
}

void installWorkerPiHost(JsRuntime& rt, PiExtHost::Core* core,
                         const std::shared_ptr<WorkerHandle>& handle, WorkerHostContext** outCtx) {
  JSContext* ctx = rt.context();
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue host = JS_NewObject(ctx);
  auto* wctx = new WorkerHostContext();
  wctx->core = core;
  wctx->handle = handle;
  *outCtx = wctx;
  JSValue pointer = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(wctx)));
  JSValue data[1] = {pointer};
  JSValue fn = JS_NewCFunctionData(ctx, &workerHostCallFunction, 2, 0, 1, data);
  JS_FreeValue(ctx, pointer);
  if (JS_IsException(fn)) {
    JS_FreeValue(ctx, host);
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  if (JS_SetPropertyStr(ctx, host, "call", fn) < 0 ||
      JS_SetPropertyStr(ctx, global, "piHost", host) < 0) {
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  JS_FreeValue(ctx, global);
}

struct CodemodeWorkerContext {
  PiExtHost::Core* core = nullptr;
  std::shared_ptr<CodemodeJob> job;
};

JSValue codemodeHostCallFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                                 JSValueConst* func_data) {
  auto* rt = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!rt) return JS_ThrowInternalError(ctx, "piHost runtime unavailable");
  int64_t pointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &pointer, func_data[0]) < 0) {
    return JS_ThrowTypeError(ctx, "piHost.call expects (kind, op, ...args)");
  }
  auto* wctx = reinterpret_cast<CodemodeWorkerContext*>(static_cast<intptr_t>(pointer));
  if (!wctx || !wctx->core) return JS_ThrowInternalError(ctx, "piHost codemode context unavailable");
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
      JS_SetPropertyStr(ctx, global, "piHost", host) < 0) {
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  JS_FreeValue(ctx, global);
}
}  // namespace

void PiExtHost::Core::stopWorker(const std::shared_ptr<WorkerHandle>& handle) {
  if (!handle) return;
  {
    std::lock_guard<std::mutex> lock(handle->mutex);
    if (handle->terminated && !handle->loop) return;
    handle->terminated = true;
  }
  if (handle->loop) {
    try {
      handle->loop->runSync([handle](JsRuntime&) { handle->modules.reset(); });
    } catch (...) {
    }
    handle->loop->stop();
  }
  handle->loop.reset();
  handle->modules.reset();
}

void PiExtHost::Core::closeAllWorkers() {
  std::vector<std::shared_ptr<WorkerHandle>> list;
  {
    std::lock_guard<std::mutex> lock(workerMutex);
    for (auto& kv : workers) list.push_back(kv.second);
    workers.clear();
  }
  for (auto& handle : list) stopWorker(handle);
}

Json PiExtHost::Core::dispatchHostBridgeOnMainLoop(const std::string& op, const Json& params) {
  if (loop && !loop->isLoopThread()) {
    return loop->callSync([&](JsRuntime&) { return callBridge(op, params); });
  }
  return callBridge(op, params);
}

Json PiExtHost::Core::startCodemodeJob(const Json& params) {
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
        rt.eval(piExtCodemodeWorkerSource(), "<pi-codemode-worker>");
        JsValue value = callGlobal(rt, "__pi_run_codemode_job", {params});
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

Json PiExtHost::Core::pollCodemodeJob(int id) {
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

void PiExtHost::Core::disposeCodemodeJob(int id) {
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
  std::unique_ptr<JsLoop> loop = std::move(job->loop);
  auto* wctx = static_cast<CodemodeWorkerContext*>(job->hostCtx);
  job->hostCtx = nullptr;
  if (loop) {
    std::thread([loop = std::move(loop), wctx]() mutable {
      loop->requestInterrupt();
      loop->stop();
      loop.reset();
      delete wctx;
    }).detach();
  } else {
    delete wctx;
  }
}

void PiExtHost::Core::closeAllCodemodeJobs() {
  std::map<int, std::shared_ptr<CodemodeJob>> list;
  {
    std::lock_guard<std::mutex> lock(codemodeMutex);
    list.swap(codemodeJobs);
  }
  for (auto& kv : list) {
    auto job = kv.second;
    if (job->loop) job->loop->requestInterrupt();
    std::unique_ptr<JsLoop> loop = std::move(job->loop);
    auto* wctx = static_cast<CodemodeWorkerContext*>(job->hostCtx);
    job->hostCtx = nullptr;
    if (loop) {
      std::thread([loop = std::move(loop), wctx]() mutable {
        loop->requestInterrupt();
        loop->stop();
        loop.reset();
        delete wctx;
      }).detach();
    } else {
      delete wctx;
    }
  }
}

void PiExtHost::Core::closeAllChildren() {
  std::lock_guard<std::mutex> lock(childMutex);
  for (auto& kv : childProcesses) {
    auto& st = kv.second;
#ifndef _WIN32
    if (st.stdinFd >= 0) { ::close(st.stdinFd); st.stdinFd = -1; }
    if (st.stdoutFd >= 0) { ::close(st.stdoutFd); st.stdoutFd = -1; }
    if (st.stderrFd >= 0) { ::close(st.stderrFd); st.stderrFd = -1; }
    if (!st.reaped && st.pid > 0) {
      ::kill(st.pid, SIGTERM);
      int status = 0;
      if (::waitpid(st.pid, &status, WNOHANG) == 0) {
        ::kill(st.pid, SIGKILL);
        ::waitpid(st.pid, &status, 0);
      }
      st.reaped = true;
    }
#endif
  }
  childProcesses.clear();
}

PiExtHost::Core::~Core() {
  closeAllCodemodeJobs();
  closeAllWorkers();
  closeAllNet();
  closeAllChildren();
}

void PiExtHost::Core::closeNetSocket(int id) {
  auto it = netSockets.find(id);
  if (it == netSockets.end()) return;
  auto& st = it->second;
#ifdef PI_CPP_HAS_OPENSSL_SSL
  if (st.ssl) {
    SSL_free(st.ssl);
    st.ssl = nullptr;
  }
#endif
  if (st.fd >= 0) {
#ifndef _WIN32
    ::close(st.fd);
#endif
    st.fd = -1;
  }
  st.closed = true;
  netSockets.erase(it);
}

void PiExtHost::Core::closeNetServer(int id) {
  auto it = netServers.find(id);
  if (it == netServers.end()) return;
  auto& st = it->second;
#ifdef PI_CPP_HAS_OPENSSL_SSL
  if (st.sslCtx) {
    SSL_CTX_free(st.sslCtx);
    st.sslCtx = nullptr;
  }
#endif
  if (st.fd >= 0) {
#ifndef _WIN32
    ::close(st.fd);
#endif
    st.fd = -1;
  }
  netServers.erase(it);
}

void PiExtHost::Core::closeAllNet() {
  std::vector<int> sockets;
  for (const auto& kv : netSockets) sockets.push_back(kv.first);
  for (int id : sockets) closeNetSocket(id);
  std::vector<int> servers;
  for (const auto& kv : netServers) servers.push_back(kv.first);
  for (int id : servers) closeNetServer(id);
}

void PiExtHost::Core::flushNetSocket(NetSocketState& st) {
  if (st.fd < 0 || st.closed) return;
  if (!st.handshakeDone) return;
  while (!st.writeBuf.empty() && !st.closed) {
    const char* data = st.writeBuf.data();
    const size_t len = st.writeBuf.size();
    long n = -1;
#ifdef PI_CPP_HAS_OPENSSL_SSL
    if (st.ssl) {
      const int r = SSL_write(st.ssl, data, static_cast<int>(std::min<size_t>(len, 1u << 20)));
      if (r > 0) n = r;
      else {
        const int err = SSL_get_error(st.ssl, r);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return;
        if (err == SSL_ERROR_ZERO_RETURN) { st.closed = true; return; }
        st.error = "SSL_write failed";
        st.closed = true;
        return;
      }
    } else
#endif
    {
#ifndef _WIN32
      const ssize_t r = ::send(st.fd, data, len, MSG_NOSIGNAL);
      if (r > 0) n = r;
      else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
      else if (r < 0 && errno == EINTR) continue;
      else {
        if (r < 0) st.error = std::string("send: ") + std::strerror(errno);
        st.closed = true;
        return;
      }
#else
      return;
#endif
    }
    st.writeBuf.erase(0, static_cast<size_t>(n));
  }
  if (st.endPending && st.writeBuf.empty() && !st.writeShutdown && !st.closed) {
#ifdef PI_CPP_HAS_OPENSSL_SSL
    if (st.ssl) {
      const int r = SSL_shutdown(st.ssl);
      if (r >= 0) st.writeShutdown = true;
      else {
        const int err = SSL_get_error(st.ssl, r);
        if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) st.writeShutdown = true;
      }
    } else
#endif
    {
#ifndef _WIN32
      ::shutdown(st.fd, SHUT_WR);
#endif
      st.writeShutdown = true;
    }
  }
}

void PiExtHost::Core::readNetSocket(NetSocketState& st, std::string& data) {
  if (st.fd < 0 || st.closed) return;
  if (!st.handshakeDone) {
#ifdef PI_CPP_HAS_OPENSSL_SSL
    if (st.ssl) {
      const int r = SSL_accept(st.ssl);
      if (r == 1) {
        st.handshakeDone = true;
      } else {
        const int err = SSL_get_error(st.ssl, r);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return;
        const unsigned long ossl = ERR_get_error();
        st.error = ossl ? ERR_error_string(ossl, nullptr) : "TLS handshake failed";
        st.eof = true;
        st.closed = true;
        return;
      }
    } else
#endif
    {
      st.handshakeDone = true;
    }
  }
  for (;;) {
    char buffer[65536];
    long n = -1;
#ifdef PI_CPP_HAS_OPENSSL_SSL
    if (st.ssl) {
      const int r = SSL_read(st.ssl, buffer, sizeof(buffer));
      if (r > 0) n = r;
      else {
        const int err = SSL_get_error(st.ssl, r);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) break;
        if (err == SSL_ERROR_ZERO_RETURN) { st.eof = true; break; }
        if (err == SSL_ERROR_SYSCALL && r == 0) { st.eof = true; break; }
        const unsigned long ossl = ERR_get_error();
        st.error = ossl ? ERR_error_string(ossl, nullptr) : "SSL_read failed";
        break;
      }
    } else
#endif
    {
#ifndef _WIN32
      const ssize_t r = ::recv(st.fd, buffer, sizeof(buffer), 0);
      if (r > 0) n = r;
      else if (r == 0) { st.eof = true; break; }
      else {
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        st.error = std::string("recv: ") + std::strerror(errno);
        break;
      }
#else
      break;
#endif
    }
    if (n > 0) data.append(buffer, static_cast<size_t>(n));
  }
}

std::optional<Json> PiExtHost::Core::handleNodeOp(const std::string& op, const Json& params) {
  if (op.rfind("node.worker.", 0) == 0) {
    if (op == "node.worker.create") {
      const std::string filename = jsonString(params, "filename");
      const Json workerData = params.find("workerData") ? *params.find("workerData") : Json();
      auto handle = std::make_shared<WorkerHandle>();
      {
        std::lock_guard<std::mutex> lock(workerMutex);
        handle->id = nextWorkerId++;
        handle->threadId = nextWorkerThreadId++;
        workers[handle->id] = handle;
      }
      try {
        handle->loop = std::make_unique<JsLoop>();
        JsLoop* loop = handle->loop.get();
        auto coreShared = shared_from_this();
        loop->setErrorHandler([handle](const std::string& message) {
          std::lock_guard<std::mutex> lock(handle->mutex);
          handle->error = message;
          handle->exited = true;
          handle->exitCode = 1;
        });
        std::string absFile = filename;
        {
          std::error_code ec;
          fs::path p(filename);
          if (p.is_relative()) p = fs::path(processCwd) / p;
          p = fs::weakly_canonical(p, ec);
          if (!ec) absFile = p.generic_string();
        }
        const std::string cacheDir = this->cacheDir;
        WorkerHostContext* hostCtx = nullptr;
        loop->callSync([&](JsRuntime& rt) {
          handle->modules = std::make_shared<JsModuleSystem>(rt, processCwd, cacheDir);
          registerPiExtVirtualModules(handle->modules->virtualModules());
          installWorkerPiHost(rt, coreShared.get(), handle, &hostCtx);
          rt.eval(piExtBootstrapSource(), "<pi-worker-bootstrap>");
          JSContext* ctx = rt.context();
          JSValue global = JS_GetGlobalObject(ctx);
          Json ctxJson = Json::object();
          ctxJson.set("isMainThread", false);
          ctxJson.set("threadId", static_cast<int64_t>(handle->threadId));
          ctxJson.set("workerData", workerData);
          JsValue ctxVal = rt.fromJson(ctxJson);
          JS_SetPropertyStr(ctx, global, "__pi_worker_context", ctxVal.release());
          JS_FreeValue(ctx, global);
          try {
            handle->modules->importModule(absFile);
          } catch (const JsError& error) {
            std::lock_guard<std::mutex> lock(handle->mutex);
            handle->error = std::string(error.what());
            handle->exited = true;
            handle->exitCode = 1;
          } catch (const std::exception& error) {
            std::lock_guard<std::mutex> lock(handle->mutex);
            handle->error = error.what();
            handle->exited = true;
            handle->exitCode = 1;
          }
        });
        (void)hostCtx;
      } catch (const std::exception& error) {
        std::lock_guard<std::mutex> lock(handle->mutex);
        handle->error = error.what();
        handle->exited = true;
        handle->exitCode = 1;
      }
      Json out = Json::object();
      out.set("error", "");
      out.set("id", static_cast<int64_t>(handle->id));
      out.set("threadId", static_cast<int64_t>(handle->threadId));
      return out;
    }
    const int id = static_cast<int>(jsonInt(params, "id", 0));
    std::shared_ptr<WorkerHandle> handle;
    {
      std::lock_guard<std::mutex> lock(workerMutex);
      auto it = workers.find(id);
      if (it != workers.end()) handle = it->second;
    }
    if (!handle) {
      Json out = Json::object();
      out.set("missing", true);
      out.set("error", "worker not found");
      return out;
    }
    if (op == "node.worker.postToWorker") {
      std::lock_guard<std::mutex> lock(handle->mutex);
      if (!handle->terminated) {
        handle->toWorker.push_back(params.find("value") ? *params.find("value") : Json());
      }
      Json out = Json::object();
      out.set("error", "");
      return out;
    }
    if (op == "node.worker.poll") {
      Json out = Json::object();
      out.set("missing", false);
      Json messages = Json::array();
      std::lock_guard<std::mutex> lock(handle->mutex);
      messages = Json::array();
      for (auto& msg : handle->toParent) messages.push(std::move(msg));
      handle->toParent.clear();
      out.set("messages", std::move(messages));
      out.set("error", handle->error);
      out.set("exited", handle->exited);
      out.set("exitCode", static_cast<int64_t>(handle->exitCode));
      return out;
    }
    if (op == "node.worker.terminate") {
      {
        std::lock_guard<std::mutex> lock(workerMutex);
        workers.erase(id);
      }
      stopWorker(handle);
      Json out = Json::object();
      out.set("error", "");
      return out;
    }
    return std::nullopt;
  }
  if (op.rfind("node.net.", 0) == 0) {
#ifdef _WIN32
    Json out = Json::object();
    out.set("error", "TCP sockets are not supported in pi-cpp QuickJS extensions on Windows yet");
    return out;
#else
    if (op == "node.net.listen") {
      const std::string host = jsonString(params, "host", "127.0.0.1");
      const int64_t requestedPort = jsonInt(params, "port", 0);
      const int64_t backlog = jsonInt(params, "backlog", 128);
      Json out = Json::object();
      out.set("error", "");
      out.set("id", static_cast<int64_t>(0));
      struct addrinfo hints {};
      hints.ai_family = AF_UNSPEC;
      hints.ai_socktype = SOCK_STREAM;
      hints.ai_flags = AI_PASSIVE;
      struct addrinfo* result = nullptr;
      const std::string portText = std::to_string(requestedPort);
      const int rc = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), portText.c_str(),
                                   &hints, &result);
      if (rc != 0 || !result) {
        out.set("error", std::string("listen: ") + (rc != 0 ? ::gai_strerror(rc) : "no address"));
        return out;
      }
      int fd = -1;
      int boundPort = 0;
      for (struct addrinfo* item = result; item; item = item->ai_next) {
        fd = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd < 0) continue;
        int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (::bind(fd, item->ai_addr, item->ai_addrlen) == 0 && ::listen(fd, static_cast<int>(backlog)) == 0) {
          struct sockaddr_storage addr {};
          socklen_t alen = sizeof(addr);
          if (::getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr), &alen) == 0) {
            if (addr.ss_family == AF_INET)
              boundPort = ntohs(reinterpret_cast<struct sockaddr_in*>(&addr)->sin_port);
            else if (addr.ss_family == AF_INET6)
              boundPort = ntohs(reinterpret_cast<struct sockaddr_in6*>(&addr)->sin6_port);
          }
          break;
        }
        ::close(fd);
        fd = -1;
      }
      ::freeaddrinfo(result);
      if (fd < 0) {
        out.set("error", std::string("listen: ") + std::strerror(errno));
        return out;
      }
      int flags = ::fcntl(fd, F_GETFL, 0);
      if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
      NetServerState server;
      server.fd = fd;
      server.port = boundPort;
      server.host = host;
#ifdef PI_CPP_HAS_OPENSSL_SSL
      if (const Json* tls = params.find("tls"); tls && tls->isObject()) {
        const std::string cert = jsonString(*tls, "cert");
        const std::string key = jsonString(*tls, "key");
        if (!cert.empty() && !key.empty()) {
          SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
          bool ok = ctx != nullptr;
          if (ok) {
            BIO* certBio = BIO_new_mem_buf(cert.data(), static_cast<int>(cert.size()));
            X509* x509 = certBio ? PEM_read_bio_X509(certBio, nullptr, nullptr, nullptr) : nullptr;
            if (certBio) BIO_free(certBio);
            BIO* keyBio = BIO_new_mem_buf(key.data(), static_cast<int>(key.size()));
            EVP_PKEY* pkey = keyBio ? PEM_read_bio_PrivateKey(keyBio, nullptr, nullptr, nullptr) : nullptr;
            if (keyBio) BIO_free(keyBio);
            if (!x509 || !pkey) ok = false;
            if (ok && SSL_CTX_use_certificate(ctx, x509) != 1) ok = false;
            if (ok && SSL_CTX_use_PrivateKey(ctx, pkey) != 1) ok = false;
            if (ok && SSL_CTX_check_private_key(ctx) != 1) ok = false;
            if (x509) X509_free(x509);
            if (pkey) EVP_PKEY_free(pkey);
          }
          if (!ok) {
            if (ctx) SSL_CTX_free(ctx);
            ::close(fd);
            unsigned long ossl = ERR_get_error();
            out.set("error", std::string("TLS config failed: ") +
                                  (ossl ? ERR_error_string(ossl, nullptr) : "invalid cert/key"));
            return out;
          }
          server.sslCtx = ctx;
        }
      }
#else
      if (const Json* tls = params.find("tls"); tls && tls->isObject()) {
        ::close(fd);
        out.set("error", "TLS server is not available in this build (OpenSSL SSL not found)");
        return out;
      }
#endif
      const int id = nextNetId++;
      netServers[id] = server;
      out.set("id", static_cast<int64_t>(id));
      out.set("port", static_cast<int64_t>(boundPort));
      out.set("address", host);
      return out;
    }
    if (op == "node.net.accept") {
      const int id = static_cast<int>(jsonInt(params, "id", 0));
      Json out = Json::object();
      out.set("error", "");
      Json connections = Json::array();
      auto sit = netServers.find(id);
      if (sit == netServers.end()) {
        out.set("error", "server is closed");
        out.set("connections", std::move(connections));
        return out;
      }
      auto& server = sit->second;
#ifdef PI_CPP_HAS_OPENSSL_SSL
      const bool tlsEnabled = server.sslCtx != nullptr;
#else
      const bool tlsEnabled = false;
#endif
      for (int i = 0; i < 16; ++i) {
        struct sockaddr_storage addr {};
        socklen_t alen = sizeof(addr);
        const int cfd = ::accept(server.fd, reinterpret_cast<struct sockaddr*>(&addr), &alen);
        if (cfd < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK) break;
          if (errno == EINTR) continue;
          out.set("error", std::string("accept: ") + std::strerror(errno));
          break;
        }
        int flags = ::fcntl(cfd, F_GETFL, 0);
        if (flags >= 0) ::fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
        int yes = 1;
        ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
        NetSocketState socket;
        socket.fd = cfd;
        socket.handshakeDone = true;
        char hostBuf[NI_MAXHOST] = {0};
        if (::getnameinfo(reinterpret_cast<struct sockaddr*>(&addr), alen, hostBuf,
                          sizeof(hostBuf), nullptr, 0, NI_NUMERICHOST) == 0) {
          socket.peerAddress = hostBuf;
        }
        if (addr.ss_family == AF_INET)
          socket.peerPort = ntohs(reinterpret_cast<struct sockaddr_in*>(&addr)->sin_port);
        else if (addr.ss_family == AF_INET6)
          socket.peerPort = ntohs(reinterpret_cast<struct sockaddr_in6*>(&addr)->sin6_port);
#ifdef PI_CPP_HAS_OPENSSL_SSL
        if (server.sslCtx) {
          socket.ssl = SSL_new(server.sslCtx);
          if (socket.ssl) {
            SSL_set_fd(socket.ssl, cfd);
            SSL_set_accept_state(socket.ssl);
            socket.handshakeDone = false;
            const int hs = SSL_accept(socket.ssl);
            if (hs == 1) {
              socket.handshakeDone = true;
            } else {
              const int hsErr = SSL_get_error(socket.ssl, hs);
              if (hsErr != SSL_ERROR_WANT_READ && hsErr != SSL_ERROR_WANT_WRITE) {
                const unsigned long ossl = ERR_get_error();
                socket.error = ossl ? ERR_error_string(ossl, nullptr) : "TLS handshake failed";
                socket.eof = true;
                socket.closed = true;
              }
            }
          } else {
            socket.error = "SSL_new failed";
            socket.closed = true;
          }
        }
#endif
        const int sid = nextNetId++;
        netSockets[sid] = socket;
        Json conn = Json::object();
        conn.set("id", static_cast<int64_t>(sid));
        conn.set("remoteAddress", socket.peerAddress);
        conn.set("remotePort", static_cast<int64_t>(socket.peerPort));
        conn.set("tls", tlsEnabled);
        connections.push(std::move(conn));
      }
      out.set("connections", std::move(connections));
      return out;
    }
    if (op == "node.net.poll") {
      const int id = static_cast<int>(jsonInt(params, "id", 0));
      Json out = Json::object();
      out.set("id", static_cast<int64_t>(id));
      out.set("error", "");
      out.set("dataBase64", "");
      out.set("eof", false);
      out.set("closed", true);
      out.set("writeClosed", false);
      auto it = netSockets.find(id);
      if (it == netSockets.end()) return out;
      auto& st = it->second;
      std::string data;
      readNetSocket(st, data);
      flushNetSocket(st);
      out.set("dataBase64", base64Encode(data));
      out.set("eof", st.eof);
      out.set("error", st.error);
      out.set("writeClosed", st.writeShutdown);
      out.set("closed", st.closed || (st.eof && st.writeShutdown && st.writeBuf.empty()));
      if (st.closed) {
        out.set("closed", true);
        out.set("dataBase64", base64Encode(data));
        // Erase socket after reporting terminal state.
#ifdef PI_CPP_HAS_OPENSSL_SSL
        if (st.ssl) SSL_free(st.ssl);
#endif
        if (st.fd >= 0) ::close(st.fd);
        netSockets.erase(it);
      }
      return out;
    }
    if (op == "node.net.write") {
      const int id = static_cast<int>(jsonInt(params, "id", 0));
      const std::string bytes = base64Decode(jsonString(params, "dataBase64"));
      Json out = Json::object();
      out.set("error", "");
      auto it = netSockets.find(id);
      if (it == netSockets.end()) {
        out.set("error", "socket is closed");
        return out;
      }
      it->second.writeBuf.append(bytes);
      flushNetSocket(it->second);
      out.set("error", it->second.error);
      return out;
    }
    if (op == "node.net.end") {
      const int id = static_cast<int>(jsonInt(params, "id", 0));
      const std::string bytes = base64Decode(jsonString(params, "dataBase64"));
      Json out = Json::object();
      out.set("error", "");
      auto it = netSockets.find(id);
      if (it == netSockets.end()) {
        out.set("error", "socket is closed");
        return out;
      }
      if (!bytes.empty()) it->second.writeBuf.append(bytes);
      it->second.endPending = true;
      flushNetSocket(it->second);
      out.set("error", it->second.error);
      return out;
    }
    if (op == "node.net.destroy" || op == "node.net.close") {
      const int id = static_cast<int>(jsonInt(params, "id", 0));
      closeNetSocket(id);
      Json out = Json::object();
      out.set("error", "");
      return out;
    }
    if (op == "node.net.closeServer") {
      const int id = static_cast<int>(jsonInt(params, "id", 0));
      closeNetServer(id);
      Json out = Json::object();
      out.set("error", "");
      return out;
    }
    if (op == "node.net.connect") {
      const std::string host = jsonString(params, "host", "127.0.0.1");
      const int64_t port = jsonInt(params, "port", 0);
      const int64_t timeoutMs = jsonInt(params, "timeoutMs", 5000);
      Json out = Json::object();
      out.set("error", "");
      out.set("id", static_cast<int64_t>(0));
      struct addrinfo hints {};
      hints.ai_family = AF_UNSPEC;
      hints.ai_socktype = SOCK_STREAM;
      struct addrinfo* result = nullptr;
      const std::string portText = std::to_string(port);
      const int rc = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &result);
      if (rc != 0 || !result) {
        out.set("error", std::string("connect: ") + (rc != 0 ? ::gai_strerror(rc) : "no address"));
        return out;
      }
      int fd = -1;
      std::string error = "connect failed";
      for (struct addrinfo* item = result; item; item = item->ai_next) {
        int s = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (s < 0) { error = std::strerror(errno); continue; }
        int flags = ::fcntl(s, F_GETFL, 0);
        if (flags >= 0) ::fcntl(s, F_SETFL, flags | O_NONBLOCK);
        const int cr = ::connect(s, item->ai_addr, item->ai_addrlen);
        if (cr != 0 && errno != EINPROGRESS) {
          error = std::strerror(errno);
          ::close(s);
          continue;
        }
        bool connected = cr == 0;
        if (!connected) {
          struct pollfd pfd {s, POLLOUT, 0};
          const int pr = ::poll(&pfd, 1, static_cast<int>(std::max<int64_t>(1, timeoutMs)));
          if (pr > 0) {
            int soErr = 0;
            socklen_t slen = sizeof(soErr);
            ::getsockopt(s, SOL_SOCKET, SO_ERROR, &soErr, &slen);
            if (soErr == 0) connected = true;
            else error = std::strerror(soErr);
          } else if (pr == 0) {
            error = "connect ETIMEDOUT";
          } else {
            error = std::strerror(errno);
          }
        }
        if (connected) { fd = s; break; }
        ::close(s);
      }
      ::freeaddrinfo(result);
      if (fd < 0) {
        out.set("error", error);
        return out;
      }
      int yes = 1;
      ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
      NetSocketState socket;
      socket.fd = fd;
      const int id = nextNetId++;
      netSockets[id] = socket;
      out.set("id", static_cast<int64_t>(id));
      return out;
    }
    return std::nullopt;
#endif
  }
  if (op == "node.process.info") {
    Json env = Json::object();
#ifdef _WIN32
    if (LPCH envBlock = GetEnvironmentStringsA()) {
      for (const char* entry = envBlock; *entry; entry += std::strlen(entry) + 1) {
        const char* eq = std::strchr(entry, '=');
        if (!eq || eq == entry) continue;
        env.set(std::string(entry, static_cast<size_t>(eq - entry)), eq + 1);
      }
      FreeEnvironmentStringsA(envBlock);
    }
#else
    if (char** envp = ::environ) {
      for (char** entry = envp; *entry; ++entry) {
        const char* eq = std::strchr(*entry, '=');
        if (!eq) continue;
        env.set(std::string(*entry, static_cast<size_t>(eq - *entry)), eq + 1);
      }
    }
#endif
    Json out = Json::object();
    out.set("cwd", processCwd);
    out.set("env", std::move(env));
    Json argv = Json::array();
    argv.push("pi-cpp");
    out.set("argv", std::move(argv));
    out.set("argv0", "pi-cpp");
    out.set("execPath", "pi-cpp");
    out.set("platform",
#if defined(_WIN32)
            "win32"
#elif defined(__APPLE__)
            "darwin"
#else
            "linux"
#endif
    );
    out.set("arch",
#if defined(__aarch64__) || defined(_M_ARM64)
            "arm64"
#else
            "x64"
#endif
    );
    out.set("version", "v20.0.0-pi-cpp");
    Json versions = Json::object();
    versions.set("node", "20.0.0-pi-cpp");
    versions.set("pi-cpp", "1.0.0");
    out.set("versions", std::move(versions));
    out.set("pid", static_cast<int64_t>(
#ifdef _WIN32
                       _getpid()
#else
                       getpid()
#endif
                       ));
    out.set("ppid", static_cast<int64_t>(
#ifdef _WIN32
                       0
#else
                       getppid()
#endif
                       ));
    return out;
  }
  if (op == "node.process.chdir") {
    const std::string target = jsonString(params, "path");
    const fs::path resolved = resolveFsPath(target);
    std::error_code ec;
    if (!fs::is_directory(resolved, ec)) throw std::runtime_error("ENOENT: no such directory, chdir '" + target + "'");
    processCwd = resolved.lexically_normal().generic_string();
    return Json(processCwd);
  }
  if (op == "node.stdout.write") {
    std::cout << jsonString(params, "text");
    return std::nullopt;
  }
  if (op == "node.stderr.write") {
    std::cerr << jsonString(params, "text");
    return std::nullopt;
  }
  if (op == "node.os.info") {
    Json out = Json::object();
    std::string home = getEnvOr("HOME");
    if (home.empty()) home = getEnvOr("USERPROFILE", "/tmp");
    out.set("homedir", home);
    out.set("tmpdir", getEnvOr("TMPDIR", "/tmp"));
    out.set("platform",
#if defined(_WIN32)
            "win32"
#elif defined(__APPLE__)
            "darwin"
#else
            "linux"
#endif
    );
    out.set("type", "Linux");
    out.set("release", "0");
    out.set("arch",
#if defined(__aarch64__) || defined(_M_ARM64)
            "arm64"
#else
            "x64"
#endif
    );
    Json cpus = Json::array();
    const unsigned int count = std::thread::hardware_concurrency();
    for (unsigned int i = 0; i < (count ? count : 1); ++i) {
      Json cpu = Json::object();
      cpu.set("model", "cpu");
      cpu.set("speed", static_cast<int64_t>(0));
      cpus.push(std::move(cpu));
    }
    out.set("cpus", std::move(cpus));
    int64_t totalmem = 0;
    int64_t freemem = 0;
#ifdef _WIN32
#elif defined(__APPLE__)
    int mib[2] = {CTL_HW, HW_MEMSIZE};
    uint64_t memsize = 0;
    size_t memsizeLen = sizeof(memsize);
    if (sysctl(mib, 2, &memsize, &memsizeLen, nullptr, 0) == 0 && memsize > 0) {
      totalmem = static_cast<int64_t>(memsize);
    } else {
      const long pages = sysconf(_SC_PHYS_PAGES);
      const long pageSize = sysconf(_SC_PAGESIZE);
      if (pages > 0 && pageSize > 0) totalmem = static_cast<int64_t>(pages) * pageSize;
    }
    vm_size_t pageSize = 0;
    if (host_page_size(mach_host_self(), &pageSize) == KERN_SUCCESS) {
      vm_statistics64_data_t vmstat{};
      mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
      if (host_statistics64(mach_host_self(), HOST_VM_INFO64,
                            reinterpret_cast<host_info64_t>(&vmstat), &count) == KERN_SUCCESS) {
        freemem = static_cast<int64_t>(vmstat.free_count + vmstat.inactive_count) *
                  static_cast<int64_t>(pageSize);
      }
    }
#else
    const long pages = sysconf(_SC_PHYS_PAGES);
    const long avail = sysconf(_SC_AVPHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (pages > 0 && pageSize > 0) totalmem = static_cast<int64_t>(pages) * pageSize;
    if (avail > 0 && pageSize > 0) freemem = static_cast<int64_t>(avail) * pageSize;
#endif
    out.set("totalmem", totalmem);
    out.set("freemem", freemem);
    char host[256] = {0};
#ifdef _WIN32
    std::strcpy(host, "localhost");
#else
    if (gethostname(host, sizeof(host) - 1) != 0) std::strcpy(host, "localhost");
#endif
    out.set("hostname", std::string(host));
    Json user = Json::object();
    user.set("username", getEnvOr("USER", "user"));
    user.set("homedir", out.stringOr("homedir", "/tmp"));
    out.set("userInfo", std::move(user));
    return out;
  }
  if (op == "node.base64.encode" || op == "node.base64.decode") {
    return std::nullopt;
  }
  if (op == "node.crypto.randomBytes") {
    const int size = static_cast<int>(jsonInt(params, "size", 0));
    std::string bytes;
    bytes.resize(static_cast<size_t>(std::max(0, size)));
    bool ok = false;
#ifdef _WIN32
#else
    std::ifstream urandom("/dev/urandom", std::ios::binary);
    if (urandom) {
      urandom.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      ok = urandom.gcount() == static_cast<std::streamsize>(bytes.size());
    }
#endif
    if (!ok) {
      for (int i = 0; i < size; ++i) bytes[static_cast<size_t>(i)] = static_cast<char>(std::rand() & 0xFF);
    }
    Json arr = Json::array();
    for (unsigned char c : bytes) arr.push(static_cast<int64_t>(c));
    return arr;
  }
  if (op == "node.zlib.sync") {
    const std::string zop = jsonString(params, "op");
    const std::string input = base64Decode(jsonString(params, "dataBase64"));
    std::string error;
    const std::string output = zlibTransform(zop, input, error);
    if (!error.empty()) throw std::runtime_error(error);
    Json out = Json::object();
    out.set("dataBase64", base64Encode(output));
    return out;
  }
  if (op == "node.crypto.hash") {
    std::string algorithm = jsonString(params, "algorithm", "sha256");
    std::transform(algorithm.begin(), algorithm.end(), algorithm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string data;
    if (const Json* b64 = params.find("dataBase64"); b64 && b64->isString()) {
      data = base64Decode(b64->asString());
    } else {
      data = jsonString(params, "data");
    }
    const std::string encoding = jsonString(params, "encoding", "hex");
    std::string digest;
#ifdef PI_CPP_HAS_OPENSSL
    const EVP_MD* md = EVP_get_digestbyname(algorithm.c_str());
    if (!md) throw std::runtime_error("Unsupported hash algorithm: " + algorithm);
    unsigned int len = 0;
    digest.resize(static_cast<size_t>(EVP_MD_size(md)));
    if (EVP_Digest(data.data(), data.size(),
                   reinterpret_cast<unsigned char*>(digest.data()), &len, md, nullptr) != 1) {
      throw std::runtime_error("OpenSSL digest failed");
    }
    digest.resize(len);
#else
    if (algorithm != "sha256" && algorithm != "sha-256") {
      throw std::runtime_error("Unsupported hash algorithm: " + algorithm);
    }
    const std::string hex = pi::ai::sha256Hex(data);
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
      digest.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    }
#endif
    if (encoding == "base64") return Json(base64Encode(digest));
    if (encoding == "base64url") {
      std::string encoded = base64Encode(digest);
      std::replace(encoded.begin(), encoded.end(), '+', '-');
      std::replace(encoded.begin(), encoded.end(), '/', '_');
      while (!encoded.empty() && encoded.back() == '=') encoded.pop_back();
      return Json(encoded);
    }
    return Json(hexEncode(digest));
  }
  if (op == "node.crypto.hmac") {
#ifdef PI_CPP_HAS_OPENSSL
    std::string algorithm = jsonString(params, "algorithm", "sha256");
    std::transform(algorithm.begin(), algorithm.end(), algorithm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const EVP_MD* md = EVP_get_digestbyname(algorithm.c_str());
    if (!md) throw std::runtime_error("Unsupported hmac algorithm: " + algorithm);
    const std::string key = base64Decode(jsonString(params, "keyBase64"));
    const std::string data = base64Decode(jsonString(params, "dataBase64"));
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    if (!HMAC(md, key.data(), static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, &len)) {
      throw std::runtime_error("OpenSSL HMAC failed");
    }
    const std::string digest(reinterpret_cast<const char*>(out), len);
    const std::string encoding = jsonString(params, "encoding", "hex");
    if (encoding == "base64") return Json(base64Encode(digest));
    return Json(hexEncode(digest));
#else
    throw std::runtime_error("crypto.createHmac is not available in this build");
#endif
  }
  if (op == "node.crypto.pbkdf2") {
#ifdef PI_CPP_HAS_OPENSSL
    std::string algorithm = jsonString(params, "digest", "sha256");
    std::transform(algorithm.begin(), algorithm.end(), algorithm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const EVP_MD* md = EVP_get_digestbyname(algorithm.c_str());
    if (!md) throw std::runtime_error("Unsupported pbkdf2 digest: " + algorithm);
    const std::string password = base64Decode(jsonString(params, "passwordBase64"));
    const std::string salt = base64Decode(jsonString(params, "saltBase64"));
    const int iterations = static_cast<int>(std::max<int64_t>(1, jsonInt(params, "iterations", 1)));
    const int keylen = static_cast<int>(std::max<int64_t>(1, jsonInt(params, "keylen", 32)));
    std::string out(static_cast<size_t>(keylen), '\0');
    if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                          reinterpret_cast<const unsigned char*>(salt.data()),
                          static_cast<int>(salt.size()), iterations, md, keylen,
                          reinterpret_cast<unsigned char*>(out.data())) != 1) {
      throw std::runtime_error("PBKDF2 failed");
    }
    const std::string encoding = jsonString(params, "encoding", "hex");
    if (encoding == "base64") return Json(base64Encode(out));
    return Json(hexEncode(out));
#else
    throw std::runtime_error("crypto.pbkdf2Sync is not available in this build");
#endif
  }
  if (op == "node.crypto.sign" || op == "node.crypto.verify") {
#ifdef PI_CPP_HAS_OPENSSL
    const bool verify = op == "node.crypto.verify";
    std::string algorithm = jsonString(params, "algorithm", "sha256");
    std::transform(algorithm.begin(), algorithm.end(), algorithm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (algorithm.rfind("rsa-", 0) == 0) algorithm = algorithm.substr(4);
    else if (algorithm.rfind("ecdsa-", 0) == 0) algorithm = algorithm.substr(6);
    else if (algorithm.rfind("dsa-", 0) == 0) algorithm = algorithm.substr(4);
    const EVP_MD* md = EVP_get_digestbyname(algorithm.c_str());
    if (!md) throw std::runtime_error("Unsupported signature digest: " + algorithm);
    const std::string pem = base64Decode(jsonString(params, "keyBase64"));
    const std::string data = base64Decode(jsonString(params, "dataBase64"));
    if (pem.empty()) throw std::runtime_error("Key is required");
    BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    if (!bio) throw std::runtime_error("OpenSSL BIO allocation failed");
    EVP_PKEY* pkey = verify
        ? PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr)
        : PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    if (!pkey) {
      if (verify) {
        // A private key file also contains the public key; try that as a fallback.
        BIO* bio2 = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
        if (bio2) {
          pkey = PEM_read_bio_PrivateKey(bio2, nullptr, nullptr, nullptr);
          BIO_free(bio2);
        }
      }
      if (!pkey) {
        ERR_clear_error();
        throw std::runtime_error("Failed to parse PEM key");
      }
    }
    EVP_MD_CTX* mdctx = EVP_MD_CTX_new();
    bool ok = false;
    std::string signature;
    if (mdctx) {
      if (verify) {
        const std::string sig = base64Decode(jsonString(params, "signatureBase64"));
        const unsigned char* sigp = reinterpret_cast<const unsigned char*>(sig.data());
        if (EVP_DigestVerifyInit(mdctx, nullptr, md, nullptr, pkey) == 1 &&
            EVP_DigestVerifyUpdate(mdctx, data.data(), data.size()) == 1 &&
            EVP_DigestVerifyFinal(mdctx, sigp, sig.size()) == 1) {
          ok = true;
        }
      } else {
        if (EVP_DigestSignInit(mdctx, nullptr, md, nullptr, pkey) == 1 &&
            EVP_DigestSignUpdate(mdctx, data.data(), data.size()) == 1) {
          size_t len = 0;
          if (EVP_DigestSignFinal(mdctx, nullptr, &len) == 1) {
            signature.resize(len);
            if (EVP_DigestSignFinal(
                    mdctx, reinterpret_cast<unsigned char*>(signature.data()), &len) == 1) {
              signature.resize(len);
              ok = true;
            }
          }
        }
      }
      EVP_MD_CTX_free(mdctx);
    }
    EVP_PKEY_free(pkey);
    if (!ok) {
      ERR_clear_error();
      if (verify) return Json(false);
      throw std::runtime_error("OpenSSL signature operation failed");
    }
    if (verify) return Json(true);
    Json out = Json::object();
    out.set("dataBase64", base64Encode(signature));
    return out;
#else
    throw std::runtime_error("crypto " + op + " is not available in this build");
#endif
  }
  if (op == "node.crypto.cipher") {
#ifdef PI_CPP_HAS_OPENSSL
    const bool decrypt = jsonBool(params, "decrypt", false);
    std::string algorithm = jsonString(params, "algorithm", "");
    std::transform(algorithm.begin(), algorithm.end(), algorithm.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const EVP_CIPHER* cipher = EVP_get_cipherbyname(algorithm.c_str());
    if (!cipher) throw std::runtime_error("Unsupported cipher: " + algorithm);
    const std::string key = base64Decode(jsonString(params, "keyBase64"));
    const std::string iv = base64Decode(jsonString(params, "ivBase64"));
    const std::string data = base64Decode(jsonString(params, "dataBase64"));
    const std::string aad = base64Decode(jsonString(params, "aadBase64"));
    const bool autoPadding = jsonBool(params, "autoPadding", true);
    const bool isGcm = algorithm.find("gcm") != std::string::npos ||
                       algorithm.find("ccm") != std::string::npos;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) throw std::runtime_error("OpenSSL cipher context allocation failed");
    bool ok = false;
    std::string output;
    std::string authTag;
    if (!iv.empty() && isGcm) {
      ok = EVP_CipherInit_ex(ctx, cipher, nullptr, nullptr, nullptr, decrypt ? 0 : 1) == 1 &&
           EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) == 1;
    } else {
      ok = EVP_CipherInit_ex(ctx, cipher, nullptr, nullptr, nullptr, decrypt ? 0 : 1) == 1;
    }
    if (ok) {
      ok = EVP_CipherInit_ex(ctx, cipher, nullptr,
                             reinterpret_cast<const unsigned char*>(key.data()),
                             iv.empty() ? nullptr : reinterpret_cast<const unsigned char*>(iv.data()),
                             decrypt ? 0 : 1) == 1;
    }
    if (ok) {
      EVP_CIPHER_CTX_set_padding(ctx, autoPadding ? 1 : 0);
      if (!aad.empty()) {
        int aadLen = 0;
        ok = EVP_CipherUpdate(ctx, nullptr, &aadLen,
                              reinterpret_cast<const unsigned char*>(aad.data()),
                              static_cast<int>(aad.size())) == 1;
      }
    }
    if (ok && decrypt && isGcm) {
      const std::string tag = base64Decode(jsonString(params, "authTagBase64"));
      ok = !tag.empty() && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG,
                                               static_cast<int>(tag.size()),
                                               const_cast<char*>(tag.data())) == 1;
    }
    if (ok) {
      output.resize(data.size() + EVP_CIPHER_block_size(cipher) + 32);
      int outLen = 0;
      int finalLen = 0;
      unsigned char* outPtr = reinterpret_cast<unsigned char*>(output.data());
      ok = EVP_CipherUpdate(ctx, outPtr, &outLen,
                            reinterpret_cast<const unsigned char*>(data.data()),
                            static_cast<int>(data.size())) == 1;
      if (ok) {
        ok = EVP_CipherFinal_ex(ctx, outPtr + outLen, &finalLen) == 1;
      }
      if (ok) output.resize(static_cast<size_t>(outLen + finalLen));
    }
    if (ok && !decrypt && isGcm) {
      unsigned char tag[16];
      ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag) == 1;
      if (ok) authTag.assign(reinterpret_cast<const char*>(tag), 16);
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) {
      ERR_clear_error();
      throw std::runtime_error(decrypt ? "Cipher decryption failed" : "Cipher encryption failed");
    }
    Json out = Json::object();
    out.set("dataBase64", base64Encode(output));
    if (!authTag.empty()) out.set("authTagBase64", base64Encode(authTag));
    return out;
#else
    throw std::runtime_error("crypto cipher is not available in this build");
#endif
  }
  if (op == "node.dns.lookup") {
    const std::string host = jsonString(params, "hostname");
    const int64_t family = jsonInt(params, "family", 0);
    Json out = Json::object();
    out.set("error", "");
    out.set("address", "");
    out.set("family", static_cast<int64_t>(0));
#ifdef _WIN32
    out.set("error", "dns.lookup is not supported in pi-cpp QuickJS extensions on Windows yet");
    return out;
#else
    struct addrinfo hints {};
    hints.ai_socktype = SOCK_STREAM;
    if (family == 4) hints.ai_family = AF_INET;
    else if (family == 6) hints.ai_family = AF_INET6;
    else hints.ai_family = AF_UNSPEC;
    struct addrinfo* result = nullptr;
    const int rc = ::getaddrinfo(host.c_str(), nullptr, &hints, &result);
    if (rc != 0 || !result) {
      out.set("error", std::string("getaddrinfo failed: ") + (rc != 0 ? ::gai_strerror(rc) : "no result"));
      if (result) ::freeaddrinfo(result);
      return out;
    }
    char buffer[NI_MAXHOST] = {0};
    int resolvedFamily = 0;
    for (struct addrinfo* item = result; item; item = item->ai_next) {
      if (::getnameinfo(item->ai_addr, item->ai_addrlen, buffer, sizeof(buffer), nullptr, 0,
                        NI_NUMERICHOST) == 0) {
        resolvedFamily = item->ai_family == AF_INET6 ? 6 : 4;
        break;
      }
    }
    ::freeaddrinfo(result);
    out.set("address", std::string(buffer));
    out.set("family", static_cast<int64_t>(resolvedFamily));
    if (buffer[0] == '\0') out.set("error", "getaddrinfo returned no address");
    return out;
#endif
  }
  if (op == "node.fetchStart") {
    pi::ai::PreparedRequest request;
    request.url = jsonString(params, "url");
    request.body = base64Decode(jsonString(params, "bodyBase64"));
    if (const Json* headers = params.find("headers"); headers && headers->isArray()) {
      for (const auto& item : headers->asArray()) {
        if (item.isObject()) {
          request.headers.emplace_back(jsonString(item, "name"), jsonString(item, "value"));
        }
      }
    }
    const std::string method = jsonString(params, "method", "GET");
    pi::ai::HttpOptions options;
    const int64_t timeoutMs = jsonInt(params, "timeoutMs", 30000);
    options.timeoutMs = timeoutMs > 0 ? static_cast<long>(timeoutMs) : 30000L;
    options.connectTimeoutMs = std::min<long>(options.timeoutMs, 30000L);
    auto handle = std::make_shared<FetchStreamHandle>();
    int64_t streamId = 0;
    {
      std::lock_guard<std::mutex> lock(gFetchStreamsMutex);
      streamId = gNextFetchStreamId++;
      gFetchStreams[streamId] = handle;
    }
    options.isCancelled = [handle]() { return handle->aborted.load(); };
    std::thread worker([handle, request, method, options]() mutable {
      try {
        pi::ai::HttpClient client;
        auto result = client.requestStream(
            method, request,
            [handle](const char* data, size_t size) {
              if (handle->aborted.load()) return false;
              std::string encoded = base64Encode(std::string(data, size));
              std::lock_guard<std::mutex> lock(handle->mutex);
              handle->chunks.push_back(std::move(encoded));
              return true;
            },
            [handle](long status,
                     const std::vector<std::pair<std::string, std::string>>& headers) {
              std::lock_guard<std::mutex> lock(handle->mutex);
              handle->status = status;
              handle->headers = headers;
              handle->headersReady = true;
            },
            options);
        std::lock_guard<std::mutex> lock(handle->mutex);
        if (handle->aborted.load() || result.error == "aborted") {
          handle->error = "aborted";
        } else if (!result.error.empty()) {
          handle->error = result.error;
        }
        if (!handle->headersReady && result.status > 0) {
          handle->status = result.status;
          handle->headers = result.headers;
          handle->headersReady = true;
        }
        handle->done = true;
      } catch (const std::exception& error) {
        std::lock_guard<std::mutex> lock(handle->mutex);
        handle->error = error.what();
        handle->done = true;
      }
    });
    worker.detach();
    Json out = Json::object();
    out.set("streamId", streamId);
    return out;
  }
  if (op == "node.fetchPoll") {
    const int64_t streamId = jsonInt(params, "streamId", 0);
    std::shared_ptr<FetchStreamHandle> handle;
    {
      std::lock_guard<std::mutex> lock(gFetchStreamsMutex);
      auto it = gFetchStreams.find(streamId);
      if (it != gFetchStreams.end()) handle = it->second;
    }
    Json out = Json::object();
    if (!handle) {
      out.set("ready", true);
      out.set("done", true);
      out.set("error", "fetch stream disposed");
      return out;
    }
    std::lock_guard<std::mutex> lock(handle->mutex);
    out.set("ready", handle->headersReady || handle->done);
    out.set("status", static_cast<int64_t>(handle->status));
    out.set("done", handle->done);
    out.set("error", handle->error);
    out.set("aborted", handle->aborted.load());
    Json headers = Json::array();
    for (const auto& h : handle->headers) {
      Json item = Json::object();
      item.set("name", h.first);
      item.set("value", h.second);
      headers.push(std::move(item));
    }
    out.set("headers", std::move(headers));
    Json chunks = Json::array();
    for (const auto& chunk : handle->chunks) chunks.push(chunk);
    handle->chunks.clear();
    out.set("chunks", std::move(chunks));
    return out;
  }
  if (op == "node.fetchAbort" || op == "node.fetchDispose") {
    const int64_t streamId = jsonInt(params, "streamId", 0);
    std::shared_ptr<FetchStreamHandle> handle;
    {
      std::lock_guard<std::mutex> lock(gFetchStreamsMutex);
      auto it = gFetchStreams.find(streamId);
      if (it != gFetchStreams.end()) {
        handle = it->second;
        if (op == "node.fetchDispose") gFetchStreams.erase(it);
      }
    }
    if (handle) handle->aborted.store(true);
    return Json::object();
  }
  if (op == "node.fetch") {
    pi::ai::PreparedRequest request;
    request.url = jsonString(params, "url");
    request.body = base64Decode(jsonString(params, "bodyBase64"));
    if (const Json* headers = params.find("headers"); headers && headers->isArray()) {
      for (const auto& item : headers->asArray()) {
        if (item.isObject()) {
          request.headers.emplace_back(jsonString(item, "name"), jsonString(item, "value"));
        }
      }
    }
    pi::ai::HttpOptions options;
    const int64_t timeoutMs = jsonInt(params, "timeoutMs", 30000);
    options.timeoutMs = timeoutMs > 0 ? static_cast<long>(timeoutMs) : 30000L;
    options.connectTimeoutMs = std::min<long>(options.timeoutMs, 30000L);
    pi::ai::HttpClient client;
    const std::string method = jsonString(params, "method", "GET");
    pi::ai::HttpResult result = client.request(method, request, options);
    Json out = Json::object();
    out.set("ok", result.error.empty() && result.status >= 200 && result.status < 300);
    out.set("status", static_cast<int64_t>(result.status));
    out.set("error", result.error);
    out.set("bodyBase64", base64Encode(result.body));
    Json headers = Json::array();
    for (const auto& h : result.headers) {
      Json item = Json::object();
      item.set("name", h.first);
      item.set("value", h.second);
      headers.push(std::move(item));
    }
    out.set("headers", std::move(headers));
    return out;
  }
  if (op == "node.child_process.spawn" || op == "node.child_process.poll" ||
      op == "node.child_process.write" || op == "node.child_process.closeStdin" ||
      op == "node.child_process.kill" || op == "node.child_process.dispose") {
#ifdef _WIN32
    throw std::runtime_error("ERR_PI_UNSUPPORTED: child_process.spawn is not supported on Windows");
#else
    std::lock_guard<std::mutex> lock(childMutex);
    if (op == "node.child_process.spawn") {
      const std::string file = jsonString(params, "file");
      if (file.empty()) throw std::runtime_error("ERR_INVALID_ARG_VALUE: spawn requires a command");
      std::vector<std::string> argStrings;
      if (const Json* argsVal = params.find("args"); argsVal && argsVal->isArray()) {
        for (const auto& item : argsVal->asArray()) argStrings.push_back(item.isString() ? item.asString() : item.dump());
      }
      std::vector<char*> argv;
      argv.reserve(argStrings.size() + 2);
      std::string shellCommand;
      const bool useShell = jsonBool(params, "shell") && jsonString(params, "command").empty() == false;
      if (useShell) shellCommand = jsonString(params, "command");
      else argStrings.insert(argStrings.begin(), file);
      for (auto& item : argStrings) argv.push_back(const_cast<char*>(item.c_str()));
      argv.push_back(nullptr);
      const std::string cwd = jsonString(params, "cwd", processCwd);
      int inPipe[2] = {-1, -1};
      int outPipe[2] = {-1, -1};
      int errPipe[2] = {-1, -1};
      if (pipe(inPipe) != 0 || pipe(outPipe) != 0 || pipe(errPipe) != 0) {
        if (inPipe[0] >= 0) { ::close(inPipe[0]); ::close(inPipe[1]); }
        if (outPipe[0] >= 0) { ::close(outPipe[0]); ::close(outPipe[1]); }
        if (errPipe[0] >= 0) { ::close(errPipe[0]); ::close(errPipe[1]); }
        throw std::runtime_error("EMFILE: failed to create child process pipes");
      }
      const pid_t pid = fork();
      if (pid < 0) {
        ::close(inPipe[0]); ::close(inPipe[1]);
        ::close(outPipe[0]); ::close(outPipe[1]);
        ::close(errPipe[0]); ::close(errPipe[1]);
        throw std::runtime_error("EAGAIN: failed to fork child process");
      }
      if (pid == 0) {
        dup2(inPipe[0], STDIN_FILENO);
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(errPipe[1], STDERR_FILENO);
        ::close(inPipe[0]); ::close(inPipe[1]);
        ::close(outPipe[0]); ::close(outPipe[1]);
        ::close(errPipe[0]); ::close(errPipe[1]);
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) _exit(127);
        if (const Json* envVal = params.find("env"); envVal && envVal->isObject()) {
          std::vector<std::string> envKeys;
          for (char** entry = ::environ; entry && *entry; ++entry) {
            const char* eq = std::strchr(*entry, '=');
            if (eq && eq != *entry) envKeys.emplace_back(*entry, static_cast<size_t>(eq - *entry));
          }
          for (const auto& key : envKeys) unsetenv(key.c_str());
          for (const auto& kv : envVal->asObject()) {
            if (!kv.second.isString()) continue;
            setenv(kv.first.c_str(), kv.second.asString().c_str(), 1);
          }
        }
        if (useShell) {
          execl("/bin/sh", "sh", "-c", shellCommand.c_str(), static_cast<char*>(nullptr));
        } else {
          execvp(file.c_str(), argv.data());
        }
        _exit(127);
      }
      ::close(inPipe[0]);
      ::close(outPipe[1]);
      ::close(errPipe[1]);
      const int flagsIn = fcntl(inPipe[1], F_GETFL, 0);
      if (flagsIn >= 0) fcntl(inPipe[1], F_SETFL, flagsIn | O_NONBLOCK);
      const int flagsOut = fcntl(outPipe[0], F_GETFL, 0);
      if (flagsOut >= 0) fcntl(outPipe[0], F_SETFL, flagsOut | O_NONBLOCK);
      const int flagsErr = fcntl(errPipe[0], F_GETFL, 0);
      if (flagsErr >= 0) fcntl(errPipe[0], F_SETFL, flagsErr | O_NONBLOCK);
      for (int fd : {inPipe[1], outPipe[0], errPipe[0]}) fcntl(fd, F_SETFD, FD_CLOEXEC);
      ChildProcessState state;
      state.id = nextChildId++;
      state.pid = pid;
      state.stdinFd = inPipe[1];
      state.stdoutFd = outPipe[0];
      state.stderrFd = errPipe[0];
      childProcesses[state.id] = state;
      Json out = Json::object();
      out.set("id", static_cast<int64_t>(state.id));
      out.set("pid", static_cast<int64_t>(pid));
      return out;
    }
    const int id = static_cast<int>(jsonInt(params, "id"));
    auto it = childProcesses.find(id);
    if (it == childProcesses.end()) {
      if (op == "node.child_process.poll") {
        Json out = Json::object();
        out.set("stdoutBase64", "");
        out.set("stderrBase64", "");
        out.set("stdoutOpen", false);
        out.set("stderrOpen", false);
        out.set("exited", true);
        out.set("code", Json());
        out.set("signal", Json());
        out.set("missing", true);
        return out;
      }
      return std::nullopt;
    }
    auto& st = it->second;
    auto drainFd = [](int& fd) {
      std::string data;
      if (fd < 0) return data;
      char buffer[8192];
      for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n > 0) {
          data.append(buffer, static_cast<size_t>(n));
          if (data.size() > 1024 * 1024) break;
        } else if (n == 0) {
          ::close(fd);
          fd = -1;
          break;
        } else {
          if (errno == EINTR) continue;
          if (errno == EAGAIN || errno == EWOULDBLOCK) break;
          ::close(fd);
          fd = -1;
          break;
        }
      }
      return data;
    };
    if (op == "node.child_process.poll") {
      std::string outData = drainFd(st.stdoutFd);
      std::string errData = drainFd(st.stderrFd);
      if (!st.reaped && st.pid > 0) {
        int status = 0;
        const pid_t got = ::waitpid(st.pid, &status, WNOHANG);
        if (got == st.pid) {
          st.reaped = true;
          st.exited = true;
          if (WIFEXITED(status)) st.exitCode = WEXITSTATUS(status);
          else if (WIFSIGNALED(status)) {
            st.exitCode = -1;
            st.termSignal = WTERMSIG(status);
          }
        }
      }
      Json out = Json::object();
      out.set("stdoutBase64", base64Encode(outData));
      out.set("stderrBase64", base64Encode(errData));
      out.set("stdoutOpen", st.stdoutFd >= 0);
      out.set("stderrOpen", st.stderrFd >= 0);
      out.set("exited", st.exited);
      if (st.exited) {
        if (st.exitCode >= 0) out.set("code", static_cast<int64_t>(st.exitCode));
        else out.set("code", Json());
        if (st.termSignal > 0) out.set("signal", static_cast<int64_t>(st.termSignal));
        else out.set("signal", Json());
      } else {
        out.set("code", Json());
        out.set("signal", Json());
      }
      return out;
    }
    if (op == "node.child_process.write") {
      if (st.stdinFd < 0) {
        Json out = Json::object();
        out.set("written", static_cast<int64_t>(0));
        out.set("closed", true);
        return out;
      }
      const std::string data = base64Decode(jsonString(params, "dataBase64"));
      size_t written = 0;
      while (written < data.size()) {
        const ssize_t n = ::write(st.stdinFd, data.data() + written, data.size() - written);
        if (n > 0) { written += static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        break;
      }
      Json out = Json::object();
      out.set("written", static_cast<int64_t>(written));
      out.set("closed", false);
      return out;
    }
    if (op == "node.child_process.closeStdin") {
      if (st.stdinFd >= 0) {
        ::close(st.stdinFd);
        st.stdinFd = -1;
      }
      st.stdinClosed = true;
      return std::nullopt;
    }
    if (op == "node.child_process.kill") {
      int sig = SIGTERM;
      const std::string sigName = jsonString(params, "signal", "SIGTERM");
      if (sigName == "SIGKILL" || sigName == "9") sig = SIGKILL;
      else if (sigName == "SIGINT" || sigName == "2") sig = SIGINT;
      else if (sigName == "SIGHUP" || sigName == "1") sig = SIGHUP;
      else if (sigName == "SIGTERM" || sigName == "15") sig = SIGTERM;
      bool ok = false;
      if (st.pid > 0) ok = ::kill(st.pid, sig) == 0;
      Json out = Json::object();
      out.set("ok", ok);
      return out;
    }
    // dispose
    if (st.stdinFd >= 0) { ::close(st.stdinFd); st.stdinFd = -1; }
    if (st.stdoutFd >= 0) { ::close(st.stdoutFd); st.stdoutFd = -1; }
    if (st.stderrFd >= 0) { ::close(st.stderrFd); st.stderrFd = -1; }
    childProcesses.erase(it);
    return std::nullopt;
#endif
  }
  if (op == "node.child_process.execSync") {
    const std::string command = jsonString(params, "command");
    const std::string directFile = jsonString(params, "file");
    std::vector<std::string> directArgs;
    std::vector<char*> directArgv;
    if (const Json* argsVal = params.find("args"); argsVal && argsVal->isArray()) {
      for (const auto& item : argsVal->asArray()) directArgs.push_back(item.isString() ? item.asString() : item.dump());
    }
    if (!directFile.empty()) {
      directArgs.insert(directArgs.begin(), directFile);
      for (auto& item : directArgs) directArgv.push_back(const_cast<char*>(item.c_str()));
      directArgv.push_back(nullptr);
    }
    const std::string cwd = jsonString(params, "cwd", processCwd);
    const std::string input = jsonString(params, "input");
    const int64_t timeoutMs = jsonInt(params, "timeout", 0);
    Json out = Json::object();
    out.set("stdout", "");
    out.set("stderr", "");
    out.set("status", static_cast<int64_t>(0));
#ifdef _WIN32
    std::string full = command;
    if (!cwd.empty()) full = "cd " + quoteShell(cwd) + " && " + full;
    full += " 2>&1";
    FILE* pipe = PI_POPEN(full.c_str(), "r");
    if (!pipe) throw std::runtime_error("Failed to spawn shell command");
    std::string output;
    char buffer[4096];
    while (true) {
      const size_t n = std::fread(buffer, 1, sizeof(buffer), pipe);
      if (n > 0) output.append(buffer, n);
      if (n < sizeof(buffer)) break;
    }
    const int close_status = PI_PCLOSE(pipe);
    out.set("stdout", output);
    out.set("status", static_cast<int64_t>(close_status));
    return out;
#else
    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    int inPipe[2] = {-1, -1};
    if (pipe(outPipe) != 0 || pipe(errPipe) != 0 || pipe(inPipe) != 0) {
      if (outPipe[0] >= 0) { close(outPipe[0]); close(outPipe[1]); }
      if (errPipe[0] >= 0) { close(errPipe[0]); close(errPipe[1]); }
      if (inPipe[0] >= 0) { close(inPipe[0]); close(inPipe[1]); }
      throw std::runtime_error("Failed to create pipes for child process");
    }
    const pid_t pid = fork();
    if (pid < 0) {
      close(outPipe[0]); close(outPipe[1]);
      close(errPipe[0]); close(errPipe[1]);
      close(inPipe[0]); close(inPipe[1]);
      throw std::runtime_error("Failed to fork shell command");
    }
    if (pid == 0) {
      dup2(inPipe[0], STDIN_FILENO);
      dup2(outPipe[1], STDOUT_FILENO);
      dup2(errPipe[1], STDERR_FILENO);
      close(outPipe[0]); close(outPipe[1]);
      close(errPipe[0]); close(errPipe[1]);
      close(inPipe[0]); close(inPipe[1]);
      if (!cwd.empty()) {
        if (chdir(cwd.c_str()) != 0) _exit(127);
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
    close(outPipe[1]);
    close(errPipe[1]);
    close(inPipe[0]);
    std::string stdoutData;
    std::string stderrData;
    size_t inputOffset = 0;
    bool timedOut = false;
    const auto deadline = timeoutMs > 0
                              ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs)
                              : std::chrono::steady_clock::time_point::max();
    int openFds = 3;
    while (openFds > 0) {
      struct pollfd fds[3];
      int count = 0;
      int outIdx = -1, errIdx = -1, inIdx = -1;
      if (outPipe[0] >= 0) {
        fds[count] = {outPipe[0], POLLIN, 0};
        outIdx = count++;
      }
      if (errPipe[0] >= 0) {
        fds[count] = {errPipe[0], POLLIN, 0};
        errIdx = count++;
      }
      if (inPipe[1] >= 0) {
        fds[count] = {inPipe[1], POLLOUT, 0};
        inIdx = count++;
      }
      int waitMs = -1;
      if (deadline != std::chrono::steady_clock::time_point::max()) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) {
          timedOut = true;
          break;
        }
        waitMs = static_cast<int>(std::min<int64_t>(remaining, 1000));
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
        if (n > 0) stdoutData.append(buffer, static_cast<size_t>(n));
        else if (n == 0) {
          close(outPipe[0]);
          outPipe[0] = -1;
          --openFds;
        }
      }
      if (errIdx >= 0 && (fds[errIdx].revents & (POLLIN | POLLHUP | POLLERR))) {
        char buffer[8192];
        const ssize_t n = read(errPipe[0], buffer, sizeof(buffer));
        if (n > 0) stderrData.append(buffer, static_cast<size_t>(n));
        else if (n == 0) {
          close(errPipe[0]);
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
          close(inPipe[1]);
          inPipe[1] = -1;
          --openFds;
        }
      }
    }
    if (timedOut) {
      kill(pid, SIGKILL);
    }
    if (outPipe[0] >= 0) close(outPipe[0]);
    if (errPipe[0] >= 0) close(errPipe[0]);
    if (inPipe[1] >= 0) close(inPipe[1]);
    int status = 0;
    waitpid(pid, &status, 0);
    int exitCode = 0;
    if (WIFEXITED(status)) exitCode = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) exitCode = 128 + WTERMSIG(status);
    out.set("stdout", stdoutData);
    out.set("stderr", stderrData);
    out.set("status", static_cast<int64_t>(timedOut ? 124 : exitCode));
    return out;
#endif
  }
  return std::nullopt;
}

std::optional<Json> PiExtHost::Core::dispatchSync(const std::string& op,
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
        logLine("duplicate extension tool '" + record.name + "'; skipped");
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
        logLine("duplicate extension command '" + record.name + "'; skipped");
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
  if (op == "commands.list") {
    Json out = Json::array();
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& record : commandRecords) {
      Json item = Json::object();
      item.set("name", record.name);
      if (!record.description.empty()) item.set("description", record.description);
      if (!record.argumentHint.empty()) item.set("argumentHint", record.argumentHint);
      item.set("source", "extension");
      Json info = Json::object();
      info.set("path", record.path);
      info.set("source", "local");
      info.set("scope", record.scope);
      info.set("origin", "top-level");
      item.set("sourceInfo", std::move(info));
      out.push(std::move(item));
    }
    return out;
  }
  if (op == "tools.listActive") {
    const Json snapshot = snapshotCopy();
    if (const Json* active = snapshot.find("activeToolNames"); active && active->isArray()) {
      return *active;
    }
    Json out = Json::array();
    if (const Json* tools = snapshot.find("tools"); tools && tools->isArray()) {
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
  // Built-in model catalog for the pi-ai `providers/all` shim.
  if (op == "models.catalog") return builtinCatalogSnapshot();
  // Real image scaling for the pi-images / pi-durable image shims.
  if (op == "images.fit") {
    const std::string data = jsonString(params, "data");
    std::string bytes;
    if (data.empty() || !pi::ai::imageBase64Decode(data, &bytes)) {
      throw std::runtime_error("images.fit: 'data' must be base64 image bytes");
    }
    std::string mimeType = jsonString(params, "mimeType");
    if (mimeType.empty()) mimeType = pi::ai::detectImageMimeType(bytes);
    const pi::ai::ImageSize declared = pi::ai::probeImageSize(bytes, mimeType);
    Json out = Json::object();
    if (jsonBool(params, "probe")) {
      out.set("ok", !mimeType.empty() && declared.valid());
      out.set("mimeType", mimeType);
      out.set("width", declared.width);
      out.set("height", declared.height);
      if (mimeType.empty()) out.set("message", "Unsupported image type");
      return out;
    }
    pi::ai::ImageResizeOptions options;
    options.maxWidth = static_cast<int>(jsonInt(params, "maxWidth", options.maxWidth));
    options.maxHeight = static_cast<int>(jsonInt(params, "maxHeight", options.maxHeight));
    const int64_t maxBytes = jsonInt(params, "maxBytes", options.maxBytes);
    if (maxBytes > 0) options.maxBytes = maxBytes;
    const int64_t jpegQuality = jsonInt(params, "jpegQuality", 0);
    if (jpegQuality > 0) options.jpegQuality = static_cast<int>(jpegQuality);
    const std::string format = jsonString(params, "format");
    const pi::ai::ProcessedImage result =
        format.empty() ? pi::ai::processImage(bytes, mimeType, options)
                       : pi::ai::processImageAs(bytes, mimeType, options, format,
                                                static_cast<int>(jpegQuality));
    out.set("ok", result.ok);
    if (result.ok) {
      out.set("data", result.data);
      out.set("mimeType", result.mimeType);
      out.set("width", result.width);
      out.set("height", result.height);
      out.set("originalWidth", result.originalWidth);
      out.set("originalHeight", result.originalHeight);
      out.set("resized", result.wasResized);
      Json hints = Json::array();
      for (const auto& hint : result.hints) hints.push(hint);
      out.set("hints", std::move(hints));
    } else {
      out.set("message", result.message);
    }
    return out;
  }
  if (op == "host.getAgentDir") return Json(agentDir);
  if (op == "host.getSystemPrompt") {
    const Json snapshot = snapshotCopy();
    if (const Json* prompt = snapshot.find("systemPrompt"); prompt && prompt->isString()) {
      return *prompt;
    }
    return callBridge("host.getSystemPrompt", params);
  }
  if (op == "host.getContextUsage") {
    const Json snapshot = snapshotCopy();
    if (const Json* usage = snapshot.find("contextUsage"); usage) return *usage;
    return Json();
  }
  if (op == "session.info" || op == "session.entries" || op == "session.branch" ||
      op == "session.tree" || op == "session.getName") {
    const Json snapshot = snapshotCopy();
    const Json* session = snapshot.find("session");
    if (!session || !session->isObject()) {
      if (op == "session.getName") return Json("");
      return op == "session.info" ? Json::object() : Json::array();
    }
    if (op == "session.getName") return Json(session->stringOr("name"));
    if (op == "session.info") return *session;
    if (op == "session.entries") {
      if (const Json* entries = session->find("entries")) return *entries;
      return Json::array();
    }
    if (op == "session.branch") {
      if (const Json* branch = session->find("branch")) return *branch;
      return Json::array();
    }
    if (const Json* tree = session->find("tree")) return *tree;
    return Json::array();
  }
  if (op == "tools.listAll") {
    const Json snapshot = snapshotCopy();
    if (const Json* tools = snapshot.find("allTools"); tools && tools->isArray()) return *tools;
    if (const Json* tools = snapshot.find("tools")) return *tools;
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
    const Json snapshot = snapshotCopy();
    if (const Json* values = snapshot.find("flagValues"); values && values->isObject()) {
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
  if (op == "model.registerVirtual") {
    {
      std::lock_guard<std::mutex> lock(flagsMutex);
      registeredVirtualModels.push_back(params);
    }
    return callBridge("model.registerVirtual", params);
  }
  if (op == "model.unregisterVirtual") {
    const std::string provider = jsonString(params, "provider");
    const std::string id = jsonString(params, "id");
    {
      std::lock_guard<std::mutex> lock(flagsMutex);
      registeredVirtualModels.erase(
          std::remove_if(registeredVirtualModels.begin(), registeredVirtualModels.end(),
                         [&](const Json& item) {
                           return item.stringOr("provider") == provider &&
                                  item.stringOr("id") == id;
                         }),
          registeredVirtualModels.end());
    }
    return callBridge("model.unregisterVirtual", params);
  }
  if (op == "model.listVirtual") {
    std::lock_guard<std::mutex> lock(flagsMutex);
    return Json(registeredVirtualModels);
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
  if (op == "session.appendEntry" || op == "session.appendUsage" || op == "session.setName" || op == "session.new" ||
      op == "session.fork" || op == "session.navigateTree" || op == "session.switch" ||
      op == "host.reload" || op == "host.shutdown" || op == "host.sendMessage" ||
      op == "host.sendUserMessage" || op == "host.abort" || op == "host.compact" ||
      op == "model.set" || op == "thinking.set" || op == "tools.execute" ||
      op == "models.classify" || op == "models.generateImages" ||
      op == "settings.get" || op == "resources.refresh" ||
      op == "mcp.manager" || op == "mcp.reconnect" || op == "mcp.resources.list" ||
      op == "mcp.resources.read" || op == "mcp.update" || op == "sdk.streamSimple" ||
      op == "sdk.streamStart" || op == "sdk.streamPoll" || op == "sdk.streamAbort" ||
      op == "sdk.streamContinue" || op == "sdk.streamDispose") {
    if (op == "settings.get") {
      const Json snapshot = snapshotCopy();
      if (const Json* settings = snapshot.find("settings")) return *settings;
      return Json::object();
    }
    return callBridge(op, params);
  }
  if (op == "ts.strip") {
    const std::string source = jsonString(params, "source");
    std::string diagnostics;
    std::optional<std::string> stripped = pi::ts_strip::strip(source, diagnostics);
    Json out = Json::object();
    if (!stripped) {
      out.set("ok", false);
      out.set("error", diagnostics.empty() ? "TypeScript strip failed" : diagnostics);
    } else {
      out.set("ok", true);
      out.set("code", *stripped);
    }
    return out;
  }
  if (op == "log.error") {
    logLine(jsonString(params, "message"));
    return std::nullopt;
  }
  if (op == "renderer.register" || op == "ui.custom.present" || op == "ui.custom.close" ||
      op == "ui.overlay" || op == "ui.terminalInput" || op == "ui.setWorkingMessage" ||
      op == "ui.setWorkingVisible" || op == "ui.setWorkingIndicator" ||
      op == "ui.setHiddenThinkingLabel" || op == "ui.setFooter" || op == "ui.setHeader" ||
      op == "ui.setEditorComponent" || op == "ui.addAutocompleteProvider" ||
      op == "ui.pasteToEditor" || op == "ui.getEditorText" || op == "ui.setToolsExpanded" ||
      op == "ui.editorRender" || op == "ui.editorEvent") {
    if (op == "renderer.register") return std::nullopt;
    std::string method;
    if (op == "ui.custom.present") method = "ui/custom";
    else if (op == "ui.custom.close") method = "ui/custom.close";
    else if (op == "ui.overlay") method = "ui/overlay";
    else method = "ui/" + op.substr(3);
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
  if (op == "sdk.resizeImage") {
    const std::string encoded = jsonString(params, "data");
    std::string bytes = base64Decode(encoded);
    if (bytes.empty()) return Json();
    pi::ai::ImageResizeOptions options;
    if (const Json* opt = params.find("options"); opt && opt->isObject()) {
      if (const Json* value = opt->find("maxWidth"); value && value->isNumber())
        options.maxWidth = static_cast<int>(value->asInt());
      if (const Json* value = opt->find("maxHeight"); value && value->isNumber())
        options.maxHeight = static_cast<int>(value->asInt());
      if (const Json* value = opt->find("maxBytes"); value && value->isNumber())
        options.maxBytes = value->asInt();
      if (const Json* value = opt->find("jpegQuality"); value && value->isNumber())
        options.jpegQuality = static_cast<int>(value->asInt());
    }
    pi::ai::ProcessedImage processed =
        pi::ai::processImage(bytes, jsonString(params, "mimeType"), options, true);
    if (!processed.ok) return Json();
    Json out = Json::object();
    out.set("data", processed.data);
    out.set("mimeType", processed.mimeType);
    out.set("originalWidth", processed.originalWidth);
    out.set("originalHeight", processed.originalHeight);
    out.set("width", processed.width);
    out.set("height", processed.height);
    out.set("wasResized", processed.wasResized);
    return out;
  }
  if (op == "sdk.convertToPng") {
    const std::string data = jsonString(params, "data");
    const std::string mimeType = jsonString(params, "mimeType");
    if (mimeType == "image/png") {
      Json out = Json::object();
      out.set("data", data);
      out.set("mimeType", "image/png");
      return out;
    }
    std::string bytes = base64Decode(data);
    if (bytes.empty()) return Json();
    std::string png;
    if (!pi::ai::convertImageToPng(bytes, mimeType, &png)) return Json();
    Json out = Json::object();
    out.set("data", base64Encode(png));
    out.set("mimeType", "image/png");
    return out;
  }
  if (op.rfind("node.", 0) == 0) {
    if (op == "node.base64.encode") {
      const Json& arr = args.empty() ? Json() : args[0];
      std::string bytes;
      if (arr.isArray()) {
        for (const auto& item : arr.asArray()) {
          if (item.isInt()) bytes.push_back(static_cast<char>(item.asInt() & 0xFF));
          else if (item.isDouble()) bytes.push_back(static_cast<char>(static_cast<int>(item.asDouble()) & 0xFF));
        }
      }
      return Json(base64Encode(bytes));
    }
    if (op == "node.base64.decode") {
      const std::string text = args.empty() ? std::string() : (args[0].isString() ? args[0].asString() : std::string());
      const std::string bytes = base64Decode(text);
      Json arr = Json::array();
      for (unsigned char c : bytes) arr.push(static_cast<int64_t>(c));
      return arr;
    }
    if (op.rfind("node.fs.", 0) == 0) return handleFsOp(op, params);
    return handleNodeOp(op, params);
  }
  return std::nullopt;
}

ToolResult PiExtHost::Core::executeTool(int handle, const std::string& toolCallId,
                                        const Json& args, CancelToken& cancel,
                                        const ToolUpdateCallback& onUpdate) {
  if (cancel.isCancelled()) throw std::runtime_error("Tool aborted");
  if (!loop && !node) throw std::runtime_error("Extension runtime is not running");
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
  if (node) {
    Json context = Json::object();
    context.set("cwd", processPath);
    Json out = node->callTool(handle, toolCallId, args, context, 30000);
    return toolResultFromJson(out);
  }
  ToolResult result = loop->callSync([&](JsRuntime& rt) -> ToolResult {
    if (cancel.isCancelled()) throw std::runtime_error("Tool aborted");
    Json context = Json::object();
    context.set("cwd", processPath);
    std::vector<Json> callArgs{Json(handle), Json(toolCallId), args, context};
    JsValue value = callGlobal(rt, "__pi_call_tool", callArgs);
    JsValue awaited = awaitJsValue(rt, std::move(value), 30000);
    return toolResultFromJson(rt.toJson(awaited));
  });
  return result;
}

Json PiExtHost::Core::executeCommand(int handle, const std::string& args,
                                     const std::string& rawInput, const Json& context) {
  if (node) return node->callCommand(handle, args, rawInput, context, 30000);
  if (!loop) throw std::runtime_error("Extension loop is not running");
  try {
    return loop->callSync([&](JsRuntime& rt) -> Json {
      std::vector<Json> callArgs{Json(handle), Json(args), Json(rawInput), context};
      JsValue value = callGlobal(rt, "__pi_call_command", callArgs);
      JsValue awaited = awaitJsValue(rt, std::move(value), 30000);
      return rt.toJson(awaited);
    });
  } catch (const JsError& e) {
    logLine(std::string("command failed: ") + e.what() + (e.stack().empty() ? "" : "\n" + e.stack()));
    throw;
  }
}

// ---------------------------------------------------------------------------
// PiExtHost
// ---------------------------------------------------------------------------

PiExtHost::PiExtHost(std::string cwd, std::string agentDir, bool enabled,
                     const std::set<std::string>& reservedToolNames,
                     const std::vector<std::string>& extraPaths,
                     const std::vector<std::string>& excludedPaths,
                     const std::vector<std::string>& excludePatterns,
                     bool projectTrusted,
                     const std::string& extensionRuntime,
                     const std::vector<std::string>& cliPaths)
    : cwd_(std::move(cwd)),
      agentDir_(std::move(agentDir)),
      enabled_(enabled),
      cliPaths_(cliPaths) {
  // Explicit CLI paths keep loading under --no-extensions, as in pi.
  if (!enabled_ && cliPaths_.empty()) return;
  auto makeCore = [&]() {
    auto core = std::make_shared<Core>();
    core->cwd = cwd_;
    core->processCwd = cwd_;
    core->agentDir = agentDir_;
    core->cacheDir = (fs::path(agentDir_) / "cache" / "pi-ext-js").generic_string();
    core->projectTrusted = projectTrusted;
    core->reservedToolNames = reservedToolNames;
    return core;
  };
  core_ = makeCore();
  std::vector<Entry> entries =
      discoverEntries(extraPaths, excludedPaths, excludePatterns, projectTrusted);
  if (entries.empty()) return;
  auto printLine = [](const std::string& line) {
    std::cerr << "pi-cpp: extension: " << line << "\n";
  };

  auto startNodeAttempt = [&](const std::shared_ptr<Core>& core,
                              std::unique_ptr<NodeBackend>& backend,
                              std::string& error, size_t& loaded) -> bool {
    auto node = std::make_unique<NodeBackend>();
    js::VirtualModules vm;
    registerPiExtVirtualModules(vm);
    Json virtualJson = Json::object();
    for (const auto& name : vm.names()) {
      if (const auto* module = vm.find(name); module && module->kind == js::VirtualModule::Kind::Source) {
        virtualJson.set(name, module->source);
      }
    }
    Json aliasJson = Json::object();
    for (const auto& kv : vm.aliases()) aliasJson.set(kv.first, kv.second);
    Json entriesJson = Json::array();
    int index = 0;
    for (const auto& entry : entries) {
      core->extensions.push_back({entry.path, entry.name, entry.scope, entry.project});
      Json item = Json::object();
      item.set("index", index++);
      item.set("path", entry.path);
      item.set("name", entry.name);
      item.set("scope", entry.scope);
      item.set("projectTrusted", projectTrusted);
      entriesJson.push(item);
    }
    Json config = Json::object();
    config.set("cwd", cwd_);
    config.set("projectTrusted", projectTrusted);
    config.set("entries", std::move(entriesJson));
    config.set("bootstrapSource", piExtBootstrapSource());
    config.set("virtualModules", std::move(virtualJson));
    config.set("aliases", std::move(aliasJson));
    core->node = node.get();
    std::string startError;
    if (!node->start(cwd_, core->cacheDir, config,
                     [core](const std::string& op, const std::vector<Json>& args) {
                       return core->dispatchSync(op, args);
                     },
                     &startError)) {
      core->node = nullptr;
      error = startError;
      return false;
    }
    loaded = node->loadedCount();
    backend = std::move(node);
    return true;
  };

  auto startQuickJs = [&](std::vector<std::string>& loadErrors) -> bool {
    loop_ = std::make_unique<JsLoop>();
    core_->loop = loop_.get();
    loop_->setErrorHandler([](const std::string& message) {
      std::cerr << "pi-cpp: extension runtime error: " << message << "\n";
    });
    try {
      loop_->callSync([this, &entries, &loadErrors](JsRuntime& runtime) {
        loadErrors = loadAll(runtime, entries);
      });
    } catch (const JsError& error) {
      std::string message = "extension load failed: " + std::string(error.what());
      if (!error.stack().empty() && error.stack() != error.what()) message += "\n" + error.stack();
      loadErrors.push_back(std::move(message));
    } catch (const std::exception& error) {
      loadErrors.push_back(std::string("extension load failed: ") + error.what());
    }
    return loadErrors.empty();
  };

  auto stopQuickJs = [&]() {
    if (!loop_) return;
    try {
      loop_->runSync([this](JsRuntime&) {
        if (core_) {
          core_->modules.reset();
          core_->runtime = nullptr;
          core_->loop = nullptr;
        }
      });
    } catch (...) {
    }
    loop_->stop();
    loop_.reset();
  };

  core_ = makeCore();
  const bool strictQuickJs = extensionRuntime == "quickjs";
  const bool strictNode = extensionRuntime == "node";
  const bool autoMode = !strictQuickJs && !strictNode;

  bool wantsNode = strictNode;
  if (autoMode) {
    std::vector<fs::path> paths;
    paths.reserve(entries.size());
    for (const auto& entry : entries) paths.emplace_back(entry.path);
    wantsNode = entriesWantNode(paths);
  }

  bool nodePreflightFailed = false;
  if (wantsNode) {
    auto nodeCore = makeCore();
    std::unique_ptr<NodeBackend> node;
    std::string nodeError;
    size_t nodeLoaded = 0;
    if (startNodeAttempt(nodeCore, node, nodeError, nodeLoaded)) {
      core_ = nodeCore;
      nodeBackend_ = std::move(node);
      loadedCount_ = nodeLoaded;
      buildSnapshots();
      return;
    }
    printLine("Cannot run extensions on Node: " + nodeError);
    if (strictNode) return;
    nodePreflightFailed = true;
    printLine("Using QuickJS instead.");
    core_ = makeCore();
  }

  std::vector<std::string> quickErrors;
  if (startQuickJs(quickErrors)) {
    buildSnapshots();
    return;
  }

  if (autoMode && !nodePreflightFailed) {
    auto nodeCore = makeCore();
    std::unique_ptr<NodeBackend> node;
    std::string nodeError;
    size_t nodeLoaded = 0;
    if (startNodeAttempt(nodeCore, node, nodeError, nodeLoaded)) {
      stopQuickJs();
      core_ = nodeCore;
      nodeBackend_ = std::move(node);
      loadedCount_ = nodeLoaded;
      buildSnapshots();
      printLine("QuickJS extension load failed; using system Node fallback.");
      return;
    }
    for (const auto& line : quickErrors) printLine(line);
    printLine("system Node fallback failed: " + nodeError);
  } else {
    for (const auto& line : quickErrors) printLine(line);
  }
  buildSnapshots();
}

PiExtHost::~PiExtHost() {
  if (nodeBackend_) {
    nodeBackend_->stop();
    nodeBackend_.reset();
    if (core_) core_->node = nullptr;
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

std::vector<PiExtHost::Entry> PiExtHost::discoverEntries(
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
      if (!rel.empty() && rel != ".." && rel.native().rfind("..", 0) != 0 && !rel.is_absolute()) {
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
          if (const Json* piField = manifest.find("pi"); piField && piField->isObject()) {
            if (const Json* extArray = piField->find("extensions");
                extArray && extArray->isArray()) {
              for (const auto& ext : extArray->asArray()) {
                if (ext.isString() && !ext.asString().empty() && ext.asString()[0] != '!' &&
                    ext.asString().find('*') == std::string::npos) {
                  addEntry(child / ext.asString(), scope, project);
                }
              }
              handled = true;
            }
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
          if (const Json* piField = manifest.find("pi"); piField && piField->isObject()) {
            if (const Json* extArray = piField->find("extensions");
                extArray && extArray->isArray()) {
              for (const auto& ext : extArray->asArray()) {
                if (ext.isString() && !ext.asString().empty() && ext.asString()[0] != '!' &&
                    ext.asString().find('*') == std::string::npos) {
                  addEntry(path / ext.asString(), scope, project);
                }
              }
              handled = true;
            }
            if (piField->find("native")) {
              std::cerr << "pi-cpp: extension: package '" << path.filename().string()
                        << "' declares pi.native which is not supported\n";
            }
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
        // pi package convention: package root with extensions/ directory.
        scanExtensionsContainer(path / "extensions", scope, project);
      }
    }
  };

  const fs::path projectDir = fs::path(cwd_) / ".pi" / "extensions";
  std::error_code projectEc;
  {
    const fs::path legacyDir = fs::path(cwd_) / ".pi-cpp" / "extensions";
    std::error_code legacyEc;
    if (fs::is_directory(legacyDir, legacyEc)) {
      std::cerr << "pi-cpp: extension: legacy .pi-cpp/extensions protocol has been removed; "
                   "migrate to .pi/extensions\n";
    }
  }
  if (enabled_) {
    if (fs::is_directory(projectDir, projectEc)) {
      if (projectTrusted) scanDirectory(projectDir, "project", true);
      else {
        std::cerr << "pi-cpp: extension: project .pi/extensions ignored because project is not trusted\n";
      }
    }
    scanDirectory(fs::path(agentDir_) / "extensions", "user", false);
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
  // `-e/--extension` resources are temporary scope and keep loading under
  // --no-extensions.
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

std::vector<std::string> PiExtHost::loadAll(JsRuntime& runtime, const std::vector<Entry>& entries) {
  std::vector<std::string> errors;
  core_->runtime = &runtime;
  core_->modules = std::make_unique<JsModuleSystem>(runtime, core_->processCwd, core_->cacheDir);
  registerPiExtVirtualModules(core_->modules->virtualModules());
  installPiHost(runtime, core_);
  runtime.eval(piExtBootstrapSource(), "<pi-host-bootstrap>");
  for (const auto& entry : entries) {
    const int extIndex = static_cast<int>(core_->extensions.size());
    core_->extensions.push_back({entry.path, entry.name, entry.scope, entry.project});
    try {
      JsValue namespaceValue = core_->modules->importModule(entry.path);
      JSContext* ctx = runtime.context();
      JSValue defRaw = JS_GetPropertyStr(ctx, namespaceValue.raw(), "default");
      if (JS_IsException(defRaw)) throw runtime.takePendingException();
      JsValue def(ctx, defRaw);
      if (!def.isFunction()) {
        core_->logLine("extension '" + entry.path + "' has no default export function; skipped");
        continue;
      }
      JsValue api = callGlobal(runtime, "__pi_create_api",
                               {Json(extIndex), Json(entry.path), Json(entry.name), Json(""),
                                Json(""), Json(core_->projectTrusted)});
      JSValue apiRaw = api.raw();
      JSValue result = JS_Call(ctx, def.raw(), JS_UNDEFINED, 1, &apiRaw);
      if (JS_IsException(result)) throw runtime.takePendingException();
      JsValue resultValue(ctx, result);
      awaitJsValue(runtime, std::move(resultValue), 30000);
      ++loadedCount_;
    } catch (const JsError& error) {
      std::string message = "failed to load extension '" + entry.path + "': " + error.what();
      if (!error.stack().empty() && error.stack() != error.what()) message += "\n" + error.stack();
      errors.push_back(std::move(message));
    } catch (const std::exception& error) {
      errors.push_back("failed to load extension '" + entry.path + "': " + error.what());
    }
  }
  return errors;
}

void PiExtHost::buildSnapshots() {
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

std::vector<pi::agent::ToolPtr> PiExtHost::tools() const { return tools_; }

pi::agent::BeforeToolCallHook PiExtHost::beforeToolCallHook() const {
  auto core = core_;
  if (!core) return pi::agent::BeforeToolCallHook();
  return [core](const BeforeToolCallContext& context, CancelToken& cancel) {
    BeforeToolCallResult out;
    if ((!core->loop || core->loop->isStopped()) &&
        (!core->node || !core->node->isRunning())) return out;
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

pi::agent::AfterToolCallHook PiExtHost::afterToolCallHook() const {
  auto core = core_;
  if (!core) return pi::agent::AfterToolCallHook();
  return [core](const AfterToolCallContext& context, CancelToken&) {
    AfterToolCallResult out;
    if ((!core->loop || core->loop->isStopped()) &&
        (!core->node || !core->node->isRunning())) return out;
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
      if (const Json* isError = result.find("isError"); isError && isError->isBool()) {
        out.isError = isError->asBool();
      }
      if (result.boolOr("terminate", false)) out.terminate = true;
    } catch (const std::exception& error) {
      core->logLine(std::string("tool_result hook failed: ") + error.what());
    }
    return out;
  };
}

void PiExtHost::setUiHandler(UiHandler handler) {
  if (!core_) return;
  std::lock_guard<std::mutex> lock(core_->uiMutex);
  core_->uiHandler = std::move(handler);
}

void PiExtHost::setHostBridge(HostBridge bridge) {
  if (!core_) return;
  std::lock_guard<std::mutex> lock(core_->hostMutex);
  core_->hostBridge = std::move(bridge);
}

void PiExtHost::updateHostSnapshot(const Json& patch) {
  if (!core_ || !patch.isObject()) return;
  std::lock_guard<std::mutex> lock(core_->hostMutex);
  if (!core_->snapshot.isObject()) core_->snapshot = Json::object();
  for (const auto& entry : patch.asObject()) {
    core_->snapshot.set(entry.first, entry.second);
  }
}

Json PiExtHost::hostSnapshot() const {
  if (!core_) return Json::object();
  return core_->snapshotCopy();
}

Json PiExtHost::runHook(const std::string& eventName, const Json& event) const {
  if (!core_) return Json();
  if ((!core_->loop || core_->loop->isStopped()) &&
      (!core_->node || !core_->node->isRunning())) return Json();
  try {
    return core_->dispatchHookOnLoop(eventName, event);
  } catch (const std::exception& error) {
    core_->logLine(eventName + " hook failed: " + error.what());
    return Json();
  }
}

Json PiExtHost::runUserBashHook(const Json& event) const {
  if (!core_) return Json();
  if ((!core_->loop || core_->loop->isStopped()) &&
      (!core_->node || !core_->node->isRunning())) {
    return Json();
  }
  return core_->dispatchHookOnLoop("user_bash", event, true);
}

void PiExtHost::emitEvent(const std::string& eventName, const Json& payload) {
  if (!core_) return;
  if (core_->node) {
    if (core_->node->isRunning()) core_->node->dispatchEvent(eventName, payload);
    return;
  }
  if (!loop_ || loop_->isStopped()) return;
  auto core = core_;
  loop_->post([core, eventName, payload](JsRuntime& runtime) {
    try {
      JsValue value = callGlobal(runtime, "__pi_dispatch_event", {Json(eventName), payload});
      awaitJsValue(runtime, std::move(value), 30000);
    } catch (const std::exception& error) {
      core->logLine("event '" + eventName + "' dispatch failed: " + error.what());
    }
  });
}

bool PiExtHost::hasCommand(const std::string& invocationName) const {
  for (const auto& info : commandInfos_) {
    if (info.name == invocationName) return true;
  }
  return false;
}

namespace {
Json callGlobalJsonSync(PiExtHost::Core* core, const char* globalName,
                        const std::vector<Json>& args, int timeoutMs = 30000,
                        bool strict = false) {
  if (!core) {
    if (strict) throw std::runtime_error("Extension host is not available");
    return Json();
  }
  if (core->node) {
    if (!core->node->isRunning()) {
      if (strict) throw std::runtime_error("Node extension runtime is not running");
      return Json();
    }
    Json list = Json::array();
    for (const auto& arg : args) list.push(arg);
    if (strict) return core->node->callGlobalStrict(globalName, list, timeoutMs);
    return core->node->callGlobal(globalName, list, timeoutMs);
  }
  if (!core->loop || core->loop->isStopped()) {
    if (strict) throw std::runtime_error("QuickJS extension runtime is not running");
    return Json();
  }
  return core->loop->callSync([&](JsRuntime& rt) -> Json {
    JsValue value = callGlobal(rt, globalName, args);
    if (JS_IsPromise(value.raw())) {
      JsValue awaited = awaitJsValue(rt, std::move(value), timeoutMs);
      return rt.toJson(awaited);
    }
    return rt.toJson(value);
  });
}
}  // namespace

Json PiExtHost::routeVirtualModel(const Json& request) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_route_virtual_model", {request});
  } catch (const std::exception& error) {
    core_->logLine(std::string("routeVirtualModel failed: ") + error.what());
    Json out = Json::object();
    out.set("error", error.what());
    return out;
  }
}

std::vector<Json> PiExtHost::registeredFlags() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredFlags;
}

std::vector<Json> PiExtHost::registeredShortcuts() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredShortcuts;
}

std::vector<std::string> PiExtHost::applyFlagValues(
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

Json PiExtHost::effectiveFlagValues() const {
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

std::optional<std::vector<std::string>> PiExtHost::takePendingActiveTools() {
  if (!core_) return std::nullopt;
  std::lock_guard<std::mutex> lock(core_->hostMutex);
  auto pending = std::move(core_->pendingActiveTools);
  core_->pendingActiveTools.reset();
  return pending;
}

Json PiExtHost::startCodemodeJob(const Json& params) const {
  if (!core_) throw std::runtime_error("Extension host is not available");
  return core_->startCodemodeJob(params);
}

Json PiExtHost::pollCodemodeJob(int jobId) const {
  if (!core_) throw std::runtime_error("Extension host is not available");
  return core_->pollCodemodeJob(jobId);
}

void PiExtHost::disposeCodemodeJob(int jobId) const {
  if (!core_) return;
  core_->disposeCodemodeJob(jobId);
}

Json PiExtHost::invokeShortcut(const std::string& shortcut, const Json& context) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_call_shortcut", {Json(shortcut), context});
  } catch (const std::exception& error) {
    core_->logLine(std::string("shortcut failed: ") + error.what());
    Json out = Json::object();
    out.set("error", error.what());
    return out;
  }
}

Json PiExtHost::executeUserBashOperations(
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
    PiExtHost::Core* core = nullptr;
    std::string id;
    ~Cleanup() {
      if (!core) return;
      std::lock_guard<std::mutex> lock(core->bashExecMutex);
      core->bashExecutions.erase(id);
    }
  } cleanup{core_.get(), execId};
  constexpr int kTimeoutMs = 24 * 60 * 60 * 1000;
  return callGlobalJsonSync(
      core_.get(), "__pi_run_user_bash_operations",
      {Json(handle), Json(command), Json(cwd), Json(execId)}, kTimeoutMs, true);
}

std::vector<Json> PiExtHost::registeredProviders() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredProviders;
}

std::vector<Json> PiExtHost::registeredVirtualModels() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredVirtualModels;
}

std::vector<Json> PiExtHost::registeredMcpServers() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredMcpServers;
}

Json PiExtHost::renderCustomMessage(const std::string& customType, const Json& message,
                                    const Json& options, int width) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_render_custom",
                              {Json("message"), Json(customType), message,
                               options.isObject() ? options : Json::object(), Json(width)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderMessage failed: ") + error.what());
    return Json::object();
  }
}

Json PiExtHost::renderCustomEntry(const std::string& customType, const Json& entry,
                                  const Json& options, int width) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_render_custom",
                              {Json("entry"), Json(customType), entry,
                               options.isObject() ? options : Json::object(), Json(width)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderEntry failed: ") + error.what());
    return Json::object();
  }
}

Json PiExtHost::renderTool(const std::string& toolName, const std::string& phase,
                           const Json& payload, const Json& options, const Json& context,
                           int width) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_render_tool",
                              {Json(toolName), Json(phase), payload,
                               options.isObject() ? options : Json::object(),
                               context.isObject() ? context : Json::object(), Json(width)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderTool failed: ") + error.what());
    return Json::object();
  }
}

std::string PiExtHost::transformMarkdown(const std::string& text, const Json& context) const {
  if (!core_) return text;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_transform_markdown",
                                  {Json(text), context.isObject() ? context : Json::object()});
    return out.isString() ? out.asString() : text;
  } catch (const std::exception& error) {
    core_->logLine(std::string("transformMarkdown failed: ") + error.what());
    return text;
  }
}

Json PiExtHost::autocompleteGet(const Json& lines, int cursorLine, int cursorCol,
                                bool force) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_autocomplete_get",
                              {lines, Json(cursorLine), Json(cursorCol), Json(force)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("autocompleteGet failed: ") + error.what());
    return Json();
  }
}

Json PiExtHost::autocompleteApply(const Json& lines, int cursorLine, int cursorCol,
                                  const Json& item, const std::string& prefix) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_autocomplete_apply",
                              {lines, Json(cursorLine), Json(cursorCol), item, Json(prefix)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("autocompleteApply failed: ") + error.what());
    return Json::object();
  }
}

Json PiExtHost::terminalInput(const std::string& data) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_terminal_input", {Json(data)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("terminalInput failed: ") + error.what());
    return Json();
  }
}

bool PiExtHost::customInput(int64_t customId, const std::string& data) const {
  if (!core_) return false;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_custom_input", {Json(customId), Json(data)});
    return out.isBool() ? out.asBool() : false;
  } catch (const std::exception& error) {
    core_->logLine(std::string("customInput failed: ") + error.what());
    return false;
  }
}

bool PiExtHost::customCancel(int64_t customId) const {
  if (!core_) return false;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_custom_cancel", {Json(customId)});
    return out.isBool() ? out.asBool() : false;
  } catch (const std::exception& error) {
    core_->logLine(std::string("customCancel failed: ") + error.what());
    return false;
  }
}

Json PiExtHost::renderEditor(int width, const Json& context) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_render_editor",
                              {Json(width), context.isObject() ? context : Json::object()});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderEditor failed: ") + error.what());
    return Json();
  }
}

bool PiExtHost::editorInput(const std::string& data) const {
  if (!core_) return false;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_editor_input", {Json(data)});
    return out.isBool() ? out.asBool() : false;
  } catch (const std::exception& error) {
    core_->logLine(std::string("editorInput failed: ") + error.what());
    return false;
  }
}

Json PiExtHost::executeCommand(const std::string& invocationName, const std::string& args,
                               const std::string& rawInput, const Json& context,
                               CancelToken*) {
  if (!core_ || (!loop_ && !nodeBackend_)) throw std::runtime_error("No extensions loaded");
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
  if (handle < 0) throw std::runtime_error("Unknown extension command: " + invocationName);
  return core_->executeCommand(handle, args, rawInput, context);
}

}  // namespace pi::runtime::detail
