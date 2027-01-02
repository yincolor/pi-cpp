#ifndef OPENSSL_SUPPRESS_DEPRECATED
#define OPENSSL_SUPPRESS_DEPRECATED 1
#endif
#include "plugin_host.hpp"
#include "plugin_codemode_worker.hpp"
#include "builtin_catalog.hpp"

#include "pi/ai/image.hpp"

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
#ifdef PI_CPP_HAS_OPENSSL
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/obj_mac.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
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
#include "plugin_virtual_modules.hpp"
#include "plugin_sqlite.hpp"
#include "ts_strip.hpp"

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

std::string formatIpAddress(const unsigned char* bytes, int len) {
  if (len == 4) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", bytes[0], bytes[1], bytes[2], bytes[3]);
    return buf;
  }
  if (len == 16) {
    std::string out;
    char buf[8];
    for (int i = 0; i < 8; ++i) {
      if (i) out += ':';
      std::snprintf(buf, sizeof(buf), "%02x",
                     (static_cast<unsigned int>(bytes[i * 2]) << 8) | bytes[i * 2 + 1]);
      out += buf;
    }
    return out;
  }
  return {};
}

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

#ifdef PI_CPP_HAS_OPENSSL
int opensslCurveNid(const std::string& name) {
  std::string lower = name;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (lower == "prime256v1" || lower == "secp256r1" || lower == "p-256" || lower == "p256") {
    return NID_X9_62_prime256v1;
  }
  if (lower == "secp384r1" || lower == "p-384" || lower == "p384") return NID_secp384r1;
  if (lower == "secp521r1" || lower == "p-521" || lower == "p521") return NID_secp521r1;
  if (lower == "secp256k1") return NID_secp256k1;
  const int sn = OBJ_sn2nid(lower.c_str());
  if (sn != NID_undef) return sn;
  return OBJ_txt2nid(lower.c_str());
}

std::string bioBase64(BIO* bio) {
  char* data = nullptr;
  const long len = BIO_get_mem_data(bio, &data);
  if (!data || len <= 0) return {};
  return base64Encode(std::string(data, static_cast<size_t>(len)));
}

bool exportPkey(EVP_PKEY* pkey, bool isPrivate, const std::string& requestedType,
                const std::string& requestedFormat, std::string& out) {
  std::string type = requestedType;
  std::string format = requestedFormat;
  std::transform(type.begin(), type.end(), type.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::transform(format.begin(), format.end(), format.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (format.empty()) format = "pem";
  if (isPrivate && type.empty()) type = "pkcs8";
  if (!isPrivate && type.empty()) type = "spki";
  if (format == "pem") {
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return false;
    bool ok = false;
    if (!isPrivate) {
      if (type == "spki") ok = PEM_write_bio_PUBKEY(bio, pkey) == 1;
      else if (type == "pkcs1") {
        RSA* rsa = EVP_PKEY_get1_RSA(pkey);
        if (rsa) { ok = PEM_write_bio_RSAPublicKey(bio, rsa) == 1; RSA_free(rsa); }
      }
    } else {
      if (type == "pkcs8") ok = PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1;
      else if (type == "pkcs1") {
        RSA* rsa = EVP_PKEY_get1_RSA(pkey);
        if (rsa) { ok = PEM_write_bio_RSAPrivateKey(bio, rsa, nullptr, nullptr, 0, nullptr, nullptr) == 1; RSA_free(rsa); }
      } else if (type == "sec1") {
        EC_KEY* ec = EVP_PKEY_get1_EC_KEY(pkey);
        if (ec) { ok = PEM_write_bio_ECPrivateKey(bio, ec, nullptr, nullptr, 0, nullptr, nullptr) == 1; EC_KEY_free(ec); }
      }
    }
    if (ok) out = bioBase64(bio);
    BIO_free(bio);
    return ok;
  }
  if (format == "der") {
    int len = 0;
    unsigned char* der = nullptr;
    if (!isPrivate) {
      if (type == "spki") len = i2d_PUBKEY(pkey, &der);
      else if (type == "pkcs1") {
        RSA* rsa = EVP_PKEY_get1_RSA(pkey);
        if (rsa) { len = i2d_RSAPublicKey(rsa, &der); RSA_free(rsa); }
      }
    } else {
      if (type == "pkcs8") len = i2d_PrivateKey(pkey, &der);
      else if (type == "pkcs1") {
        RSA* rsa = EVP_PKEY_get1_RSA(pkey);
        if (rsa) { len = i2d_RSAPrivateKey(rsa, &der); RSA_free(rsa); }
      } else if (type == "sec1") {
        EC_KEY* ec = EVP_PKEY_get1_EC_KEY(pkey);
        if (ec) { len = i2d_ECPrivateKey(ec, &der); EC_KEY_free(ec); }
      }
    }
    if (len > 0 && der) {
      out = base64Encode(std::string(reinterpret_cast<char*>(der), static_cast<size_t>(len)));
      OPENSSL_free(der);
      return true;
    }
    if (der) OPENSSL_free(der);
    return false;
  }
  return false;
}
#endif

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
  std::vector<Json> registeredVirtualModels;
  std::vector<Json> registeredMcpServers;
  std::mutex flagsMutex;

  std::mutex logMutex;
  void logLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(logMutex);
    std::cerr << "pi-cpp: plugin: " << line << "\n";
  }

  struct NetServerState {
    int fd = -1;
    int port = 0;
    std::string host;
#ifdef PI_CPP_HAS_OPENSSL_SSL
    SSL_CTX* sslCtx = nullptr;
    std::shared_ptr<std::string> alpnWire;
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
    bool tlsClient = false;
    std::string error;
    std::string alpnProtocol;
#ifdef PI_CPP_HAS_OPENSSL_SSL
    SSL* ssl = nullptr;
#endif
  };
  std::map<int, std::shared_ptr<WorkerHandle>> workers;
  std::mutex workerMutex;
  int nextWorkerId = 1;
  int nextWorkerThreadId = 1;
  struct WorkerPortState {
    int id = 0;
    int peer = 0;
    bool closed = false;
    std::vector<Json> inbox;
  };
  std::map<int, WorkerPortState> workerPorts;
  std::mutex workerPortMutex;
  int nextWorkerPortId = 1;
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
  std::optional<Json> handleFsOp(const std::string& op, const Json& params);
  std::optional<Json> handleNodeOp(const std::string& op, const Json& params);
  std::optional<Json> handlePluginOp(const std::string& op, const Json& params,
                                     const std::shared_ptr<AsyncOpState>& opState = nullptr);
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

std::optional<Json> PluginHost::Core::handleFsOp(const std::string& op, const Json& params) {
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
  PluginHost::Core* core = nullptr;
  std::shared_ptr<WorkerHandle> handle;
};

JSValue workerHostCallFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int,
                               JSValueConst* func_data) {
  auto* rt = static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
  if (!rt) return JS_ThrowInternalError(ctx, "pluginHost runtime unavailable");
  int64_t pointer = 0;
  if (argc < 2 || JS_ToInt64(ctx, &pointer, func_data[0]) < 0) {
    return JS_ThrowTypeError(ctx, "pluginHost.call expects (kind, op, ...args)");
  }
  auto* wctx = reinterpret_cast<WorkerHostContext*>(static_cast<intptr_t>(pointer));
  if (!wctx || !wctx->core) return JS_ThrowInternalError(ctx, "pluginHost worker context unavailable");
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
                         op == "node.os.info" || op.rfind("node.worker.port.", 0) == 0;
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

void installWorkerPiHost(JsRuntime& rt, PluginHost::Core* core,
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
      JS_SetPropertyStr(ctx, global, "pluginHost", host) < 0) {
    JS_FreeValue(ctx, global);
    throw rt.takePendingException();
  }
  JS_FreeValue(ctx, global);
}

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

void PluginHost::Core::stopWorker(const std::shared_ptr<WorkerHandle>& handle) {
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

void PluginHost::Core::closeAllWorkers() {
  std::vector<std::shared_ptr<WorkerHandle>> list;
  {
    std::lock_guard<std::mutex> lock(workerMutex);
    for (auto& kv : workers) list.push_back(kv.second);
    workers.clear();
  }
  for (auto& handle : list) stopWorker(handle);
}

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

void PluginHost::Core::closeAllChildren() {
  std::lock_guard<std::mutex> lock(childMutex);
  for (auto& kv : childProcesses) {
    auto& st = kv.second;
    (void)st;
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

PluginHost::Core::~Core() {
  closeAllCodemodeJobs();
  closeAllWorkers();
  closeAllNet();
  closeAllChildren();
}

void PluginHost::Core::closeNetSocket(int id) {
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

void PluginHost::Core::closeNetServer(int id) {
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

void PluginHost::Core::closeAllNet() {
  std::vector<int> sockets;
  for (const auto& kv : netSockets) sockets.push_back(kv.first);
  for (int id : sockets) closeNetSocket(id);
  std::vector<int> servers;
  for (const auto& kv : netServers) servers.push_back(kv.first);
  for (int id : servers) closeNetServer(id);
}

#ifdef PI_CPP_HAS_OPENSSL_SSL
static std::string alpnWireFromJson(const Json* value) {
  if (!value || value->isNull()) return {};
  std::vector<std::string> protocols;
  if (value->isString()) {
    protocols.push_back(value->asString());
  } else if (value->isArray()) {
    for (const auto& item : value->asArray()) {
      if (item.isString()) protocols.push_back(item.asString());
    }
  }
  std::string wire;
  for (const auto& protocol : protocols) {
    if (protocol.empty() || protocol.size() > 255) continue;
    wire.push_back(static_cast<char>(protocol.size()));
    wire.append(protocol);
  }
  return wire;
}

static const Json* alpnJsonFromTls(const Json& tls) {
  if (const Json* v = tls.find("alpnProtocols")) return v;
  if (const Json* v = tls.find("ALPNProtocols")) return v;
  return nullptr;
}

static int alpnSelectCallback(SSL*, const unsigned char** out, unsigned char* outlen,
                              const unsigned char* in, unsigned int inlen, void* arg) {
  const auto* wire = static_cast<const std::string*>(arg);
  if (!wire || wire->empty()) return SSL_TLSEXT_ERR_NOACK;
  unsigned char* selected = nullptr;
  unsigned char selectedLen = 0;
  if (SSL_select_next_proto(&selected, &selectedLen,
                            reinterpret_cast<const unsigned char*>(wire->data()),
                            static_cast<unsigned int>(wire->size()), in, inlen) ==
      OPENSSL_NPN_NEGOTIATED) {
    *out = selected;
    *outlen = selectedLen;
    return SSL_TLSEXT_ERR_OK;
  }
  return SSL_TLSEXT_ERR_NOACK;
}

static std::string selectedAlpn(SSL* ssl) {
  if (!ssl) return {};
  const unsigned char* data = nullptr;
  unsigned int len = 0;
  SSL_get0_alpn_selected(ssl, &data, &len);
  if (!data || len == 0) return {};
  return std::string(reinterpret_cast<const char*>(data), len);
}
#endif

void PluginHost::Core::flushNetSocket(NetSocketState& st) {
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

void PluginHost::Core::readNetSocket(NetSocketState& st, std::string& data) {
  if (st.fd < 0 || st.closed) return;
  if (!st.handshakeDone) {
#ifdef PI_CPP_HAS_OPENSSL_SSL
    if (st.ssl) {
      const int r = st.tlsClient ? SSL_connect(st.ssl) : SSL_accept(st.ssl);
      if (r == 1) {
        st.handshakeDone = true;
        st.alpnProtocol = selectedAlpn(st.ssl);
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

namespace {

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

}  // namespace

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

std::optional<Json> PluginHost::Core::handleNodeOp(const std::string& op, const Json& params) {
  if (op.rfind("node.worker.", 0) == 0) {
    if (op.rfind("node.worker.port.", 0) == 0) {
      std::lock_guard<std::mutex> lock(workerPortMutex);
      Json out = Json::object();
      out.set("error", "");
      if (op == "node.worker.port.createPair") {
        const int a = nextWorkerPortId++;
        const int b = nextWorkerPortId++;
        WorkerPortState pa;
        pa.id = a;
        pa.peer = b;
        WorkerPortState pb;
        pb.id = b;
        pb.peer = a;
        workerPorts[a] = pa;
        workerPorts[b] = pb;
        out.set("a", static_cast<int64_t>(a));
        out.set("b", static_cast<int64_t>(b));
        return out;
      }
      const int portId = static_cast<int>(jsonInt(params, "id", 0));
      auto it = workerPorts.find(portId);
      if (op == "node.worker.port.post") {
        if (it == workerPorts.end() || it->second.closed) {
          out.set("error", "port is closed");
          return out;
        }
        auto peerIt = workerPorts.find(it->second.peer);
        if (peerIt == workerPorts.end() || peerIt->second.closed) {
          out.set("error", "port peer is closed");
          return out;
        }
        peerIt->second.inbox.push_back(params.find("value") ? *params.find("value") : Json());
        return out;
      }
      if (op == "node.worker.port.poll") {
        if (it == workerPorts.end()) {
          out.set("missing", true);
          out.set("messages", Json::array());
          out.set("closed", true);
          return out;
        }
        Json messages = Json::array();
        for (auto& msg : it->second.inbox) messages.push(std::move(msg));
        it->second.inbox.clear();
        out.set("missing", false);
        out.set("messages", std::move(messages));
        out.set("closed", it->second.closed);
        return out;
      }
      if (op == "node.worker.port.close") {
        if (it != workerPorts.end()) it->second.closed = true;
        out.set("missing", it == workerPorts.end());
        return out;
      }
      return std::nullopt;
    }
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
        JsLoop* workerLoop = handle->loop.get();
        auto coreShared = shared_from_this();
        workerLoop->setErrorHandler([handle](const std::string& message) {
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
        const std::string workerCacheDir = this->cacheDir;
        WorkerHostContext* hostCtx = nullptr;
        workerLoop->callSync([&](JsRuntime& rt) {
          handle->modules = std::make_shared<JsModuleSystem>(rt, processCwd, workerCacheDir);
          registerPluginVirtualModules(handle->modules->virtualModules());
          installWorkerPiHost(rt, coreShared.get(), handle, &hostCtx);
          rt.eval(pluginHostBootstrapSource(), "<pi-worker-bootstrap>");
          JSContext* ctx = rt.context();
          JSValue global = JS_GetGlobalObject(ctx);
          Json ctxJson = Json::object();
          ctxJson.set("isMainThread", false);
          ctxJson.set("threadId", static_cast<int64_t>(handle->threadId));
          ctxJson.set("workerData", workerData);
          JsValue ctxVal = rt.fromJson(ctxJson);
          JS_SetPropertyStr(ctx, global, "__pi_cpp_worker_context", ctxVal.release());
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
          const std::string alpnWire = alpnWireFromJson(alpnJsonFromTls(*tls));
          if (!alpnWire.empty()) {
            server.alpnWire = std::make_shared<std::string>(alpnWire);
            SSL_CTX_set_alpn_select_cb(ctx, alpnSelectCallback, server.alpnWire.get());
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
              socket.alpnProtocol = selectedAlpn(socket.ssl);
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
      out.set("handshakeDone", st.handshakeDone);
      out.set("alpnProtocol", st.alpnProtocol);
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
      if (const Json* tls = params.find("tls"); tls && tls->isObject()) {
#ifdef PI_CPP_HAS_OPENSSL_SSL
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) {
          ::close(fd);
          out.set("error", "TLS client context allocation failed");
          return out;
        }
        const bool rejectUnauthorized = jsonBool(*tls, "rejectUnauthorized", true);
        SSL_CTX_set_verify(ctx, rejectUnauthorized ? SSL_VERIFY_PEER : SSL_VERIFY_NONE, nullptr);
        const std::string ca = jsonString(*tls, "ca");
        if (!ca.empty()) {
          X509_STORE* store = SSL_CTX_get_cert_store(ctx);
          BIO* caBio = BIO_new_mem_buf(ca.data(), static_cast<int>(ca.size()));
          if (caBio && store) {
            X509* cert = nullptr;
            while ((cert = PEM_read_bio_X509(caBio, nullptr, nullptr, nullptr)) != nullptr) {
              X509_STORE_add_cert(store, cert);
              X509_free(cert);
            }
            ERR_clear_error();
          }
          if (caBio) BIO_free(caBio);
        } else if (rejectUnauthorized) {
          SSL_CTX_set_default_verify_paths(ctx);
        }
        const std::string clientCert = jsonString(*tls, "cert");
        const std::string clientKey = jsonString(*tls, "key");
        bool tlsConfigOk = true;
        if (!clientCert.empty()) {
          BIO* bio = BIO_new_mem_buf(clientCert.data(), static_cast<int>(clientCert.size()));
          X509* cert = bio ? PEM_read_bio_X509(bio, nullptr, nullptr, nullptr) : nullptr;
          if (bio) BIO_free(bio);
          if (!cert || SSL_CTX_use_certificate(ctx, cert) != 1) tlsConfigOk = false;
          if (cert) X509_free(cert);
        }
        if (!clientKey.empty()) {
          BIO* bio = BIO_new_mem_buf(clientKey.data(), static_cast<int>(clientKey.size()));
          EVP_PKEY* key = bio ? PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr) : nullptr;
          if (bio) BIO_free(bio);
          if (!key || SSL_CTX_use_PrivateKey(ctx, key) != 1) tlsConfigOk = false;
          if (key) EVP_PKEY_free(key);
        }
        if (tlsConfigOk) {
          SSL* ssl = SSL_new(ctx);
          if (!ssl) {
            tlsConfigOk = false;
          } else {
            SSL_set_fd(ssl, fd);
            const std::string servername = jsonString(*tls, "servername", host);
            if (!servername.empty()) SSL_set_tlsext_host_name(ssl, servername.c_str());
            if (rejectUnauthorized) {
              X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
              if (param) {
                unsigned char ipBytes[16] = {0};
                if (inet_pton(AF_INET, host.c_str(), ipBytes) == 1 || inet_pton(AF_INET6, host.c_str(), ipBytes) == 1) {
                  X509_VERIFY_PARAM_set1_ip_asc(param, host.c_str());
                } else {
                  X509_VERIFY_PARAM_set1_host(param, servername.c_str(), servername.size());
                }
              }
            }
            const std::string alpnWire = alpnWireFromJson(alpnJsonFromTls(*tls));
            if (!alpnWire.empty()) {
              SSL_set_alpn_protos(ssl, reinterpret_cast<const unsigned char*>(alpnWire.data()),
                                   static_cast<unsigned int>(alpnWire.size()));
            }
            SSL_set_connect_state(ssl);
            const int hs = SSL_connect(ssl);
            if (hs == 1) {
              socket.handshakeDone = true;
              socket.alpnProtocol = selectedAlpn(ssl);
            } else {
              const int hsErr = SSL_get_error(ssl, hs);
              if (hsErr == SSL_ERROR_WANT_READ || hsErr == SSL_ERROR_WANT_WRITE) {
                socket.handshakeDone = false;
              } else {
                const unsigned long ossl = ERR_get_error();
                socket.error = ossl ? ERR_error_string(ossl, nullptr) : "TLS handshake failed";
                socket.closed = true;
                socket.eof = true;
              }
            }
            socket.ssl = ssl;
            socket.tlsClient = true;
            if (socket.closed) {
              SSL_free(ssl);
              socket.ssl = nullptr;
            }
          }
        }
        SSL_CTX_free(ctx);
        if (!tlsConfigOk) {
          ERR_clear_error();
          ::close(fd);
          out.set("error", "TLS client configuration failed");
          return out;
        }
        if (socket.closed) {
          ::close(fd);
          out.set("error", socket.error.empty() ? "TLS handshake failed" : socket.error);
          return out;
        }
#else
        ::close(fd);
        out.set("error", "TLS client is not available in this build (OpenSSL SSL not found)");
        return out;
#endif
      }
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
  if (op == "node.crypto.scrypt") {
#ifdef PI_CPP_HAS_OPENSSL
    const std::string password = base64Decode(jsonString(params, "passwordBase64"));
    const std::string salt = base64Decode(jsonString(params, "saltBase64"));
    const int keylen = static_cast<int>(std::max<int64_t>(1, jsonInt(params, "keylen", 32)));
    const uint64_t N = static_cast<uint64_t>(std::max<int64_t>(2, jsonInt(params, "N", 16384)));
    const uint64_t r = static_cast<uint64_t>(std::max<int64_t>(1, jsonInt(params, "r", 8)));
    const uint64_t pval = static_cast<uint64_t>(std::max<int64_t>(1, jsonInt(params, "p", 1)));
    const int64_t maxmemIn = jsonInt(params, "maxmem", 32 * 1024 * 1024);
    const uint64_t maxmem = static_cast<uint64_t>(std::max<int64_t>(1024, maxmemIn));
    std::string out(static_cast<size_t>(keylen), '\0');
    if (EVP_PBE_scrypt(password.data(), password.size(),
                       reinterpret_cast<const unsigned char*>(salt.data()), salt.size(),
                       N, r, pval, static_cast<size_t>(maxmem),
                       reinterpret_cast<unsigned char*>(out.data()), static_cast<size_t>(keylen)) != 1) {
      ERR_clear_error();
      throw std::runtime_error("scrypt failed");
    }
    Json result = Json::object();
    result.set("dataBase64", base64Encode(out));
    return result;
#else
    throw std::runtime_error("crypto.scryptSync is not available in this build");
#endif
  }
  if (op == "node.crypto.generateKeyPair") {
#ifdef PI_CPP_HAS_OPENSSL
    std::string type = jsonString(params, "type", "rsa");
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    EVP_PKEY_CTX* ctx = nullptr;
    if (type == "rsa") {
      ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
      if (!ctx || EVP_PKEY_keygen_init(ctx) != 1) {
        if (ctx) EVP_PKEY_CTX_free(ctx);
        ERR_clear_error();
        throw std::runtime_error("RSA key generation initialization failed");
      }
      const int bits = static_cast<int>(std::max<int64_t>(512, jsonInt(params, "modulusLength", 2048)));
      if (EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, bits) != 1) {
        EVP_PKEY_CTX_free(ctx);
        ERR_clear_error();
        throw std::runtime_error("Invalid RSA modulus length");
      }
      const int64_t exponent = jsonInt(params, "publicExponent", 65537);
      if (exponent != 65537) {
        BIGNUM* e = BN_new();
        if (e && BN_set_word(e, static_cast<BN_ULONG>(exponent)) == 1 &&
            EVP_PKEY_CTX_set1_rsa_keygen_pubexp(ctx, e) == 1) {
          BN_free(e);
        } else {
          if (e) BN_free(e);
          EVP_PKEY_CTX_free(ctx);
          ERR_clear_error();
          throw std::runtime_error("Invalid RSA public exponent");
        }
      }
    } else if (type == "ec") {
      const std::string curve = jsonString(params, "namedCurve", "prime256v1");
      const int nid = opensslCurveNid(curve);
      if (nid == NID_undef) {
        ERR_clear_error();
        throw std::runtime_error("Unsupported EC curve: " + curve);
      }
      ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
      if (!ctx || EVP_PKEY_keygen_init(ctx) != 1 ||
          EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, nid) != 1 ||
          EVP_PKEY_CTX_set_ec_param_enc(ctx, OPENSSL_EC_NAMED_CURVE) != 1) {
        if (ctx) EVP_PKEY_CTX_free(ctx);
        ERR_clear_error();
        throw std::runtime_error("EC key generation initialization failed");
      }
    } else {
      int nid = NID_undef;
      if (type == "ed25519") nid = EVP_PKEY_ED25519;
      else if (type == "ed448") nid = EVP_PKEY_ED448;
      else if (type == "x25519") nid = EVP_PKEY_X25519;
      else if (type == "x448") nid = EVP_PKEY_X448;
      if (nid == NID_undef) throw std::runtime_error("Unsupported key type: " + type);
      ctx = EVP_PKEY_CTX_new_id(nid, nullptr);
      if (!ctx || EVP_PKEY_keygen_init(ctx) != 1) {
        if (ctx) EVP_PKEY_CTX_free(ctx);
        ERR_clear_error();
        throw std::runtime_error("Key generation initialization failed");
      }
    }
    EVP_PKEY* pkey = nullptr;
    const int rc = EVP_PKEY_keygen(ctx, &pkey);
    EVP_PKEY_CTX_free(ctx);
    if (rc != 1 || !pkey) {
      ERR_clear_error();
      throw std::runtime_error("Key generation failed");
    }
    std::string publicType = jsonString(params, "publicKeyType", "spki");
    std::string publicFormat = jsonString(params, "publicKeyFormat", "pem");
    std::string privateType = jsonString(params, "privateKeyType", "pkcs8");
    std::string privateFormat = jsonString(params, "privateKeyFormat", "pem");
    std::string publicB64, privateB64;
    const bool pubOk = exportPkey(pkey, false, publicType, publicFormat, publicB64);
    const bool privOk = exportPkey(pkey, true, privateType, privateFormat, privateB64);
    EVP_PKEY_free(pkey);
    if (!pubOk || !privOk) {
      ERR_clear_error();
      throw std::runtime_error("Key export failed (unsupported key encoding)");
    }
    Json result = Json::object();
    result.set("publicKeyBase64", publicB64);
    result.set("privateKeyBase64", privateB64);
    result.set("publicKeyFormat", publicFormat);
    result.set("privateKeyFormat", privateFormat);
    return result;
#else
    throw std::runtime_error("crypto.generateKeyPair is not available in this build");
#endif
  }
  if (op == "node.crypto.diffieHellman") {
#ifdef PI_CPP_HAS_OPENSSL
    const std::string privBytes = base64Decode(jsonString(params, "privateKeyBase64"));
    const std::string pubBytes = base64Decode(jsonString(params, "publicKeyBase64"));
    if (privBytes.empty() || pubBytes.empty()) {
      throw std::runtime_error("privateKey and publicKey are required");
    }
    auto parseKey = [](const std::string& bytes, bool isPrivate) -> EVP_PKEY* {
      BIO* bio = BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size()));
      if (!bio) return nullptr;
      EVP_PKEY* key = nullptr;
      if (bytes.find("-----BEGIN") != std::string::npos) {
        key = isPrivate ? PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr)
                        : PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
      } else {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(bytes.data());
        key = isPrivate ? d2i_AutoPrivateKey(nullptr, &p, static_cast<long>(bytes.size()))
                        : d2i_PUBKEY(nullptr, &p, static_cast<long>(bytes.size()));
      }
      BIO_free(bio);
      return key;
    };
    EVP_PKEY* priv = parseKey(privBytes, true);
    EVP_PKEY* pub = parseKey(pubBytes, false);
    EVP_PKEY_CTX* dctx = nullptr;
    std::string secret;
    bool ok = priv && pub;
    if (ok) {
      dctx = EVP_PKEY_CTX_new(priv, nullptr);
      ok = dctx && EVP_PKEY_derive_init(dctx) == 1 &&
           EVP_PKEY_derive_set_peer(dctx, pub) == 1;
      if (ok) {
        size_t len = 0;
        ok = EVP_PKEY_derive(dctx, nullptr, &len) == 1 && len > 0;
        if (ok) {
          secret.resize(len);
          ok = EVP_PKEY_derive(dctx, reinterpret_cast<unsigned char*>(secret.data()), &len) == 1;
          if (ok) secret.resize(len);
        }
      }
    }
    if (dctx) EVP_PKEY_CTX_free(dctx);
    if (priv) EVP_PKEY_free(priv);
    if (pub) EVP_PKEY_free(pub);
    if (!ok) {
      ERR_clear_error();
      throw std::runtime_error("Failed to compute Diffie-Hellman shared secret");
    }
    Json result = Json::object();
    result.set("dataBase64", base64Encode(secret));
    return result;
#else
    throw std::runtime_error("crypto.diffieHellman is not available in this build");
#endif
  }
  if (op == "node.crypto.ecdhGenerate" || op == "node.crypto.ecdhPublic" || op == "node.crypto.ecdhCompute") {
#ifdef PI_CPP_HAS_OPENSSL
    const std::string curve = jsonString(params, "curve", "prime256v1");
    const int nid = opensslCurveNid(curve);
    if (nid == NID_undef) {
      ERR_clear_error();
      throw std::runtime_error("Unsupported ECDH curve: " + curve);
    }
    EC_KEY* key = EC_KEY_new_by_curve_name(nid);
    if (!key) {
      ERR_clear_error();
      throw std::runtime_error("ECDH curve allocation failed");
    }
    auto fail = [&](const char* message) -> std::string {
      EC_KEY_free(key);
      ERR_clear_error();
      throw std::runtime_error(message);
    };
    const EC_GROUP* group = EC_KEY_get0_group(key);
    if (!group) return Json(fail("ECDH group missing"));
    const size_t fieldSize = static_cast<size_t>((EC_GROUP_get_degree(group) + 7) / 8);
    auto parseHex = [](const std::string& hex) -> std::string {
      std::string out;
      if (hex.size() % 2 != 0) out.push_back('\0');
      for (size_t i = 0; i + 1 < hex.size() || (i < hex.size() && hex.size() % 2 == 1);) {
        if (hex.size() % 2 == 1) {
          if (i == 0) { out.push_back(static_cast<char>(std::stoi(hex.substr(0, 1), nullptr, 16))); i = 1; continue; }
        }
        if (i + 1 >= hex.size()) break;
        out.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
        i += 2;
      }
      if (hex.size() % 2 == 1 && !out.empty()) {
        // handled above
      }
      return out;
    };
    auto privateHex = [&](const EC_KEY* ec) -> std::string {
      const BIGNUM* priv = EC_KEY_get0_private_key(ec);
      if (!priv) return {};
      std::string bytes(fieldSize, '\0');
      BN_bn2binpad(priv, reinterpret_cast<unsigned char*>(bytes.data()), static_cast<int>(bytes.size()));
      return hexEncode(bytes);
    };
    auto publicHex = [&](const EC_KEY* ec) -> std::string {
      const EC_POINT* pub = EC_KEY_get0_public_key(ec);
      if (!pub) return {};
      const size_t len = EC_POINT_point2oct(group, pub, POINT_CONVERSION_UNCOMPRESSED, nullptr, 0, nullptr);
      if (len == 0) return {};
      std::string bytes(len, '\0');
      EC_POINT_point2oct(group, pub, POINT_CONVERSION_UNCOMPRESSED,
                         reinterpret_cast<unsigned char*>(bytes.data()), len, nullptr);
      return hexEncode(bytes);
    };
    if (op == "node.crypto.ecdhGenerate") {
      if (EC_KEY_generate_key(key) != 1) return Json(fail("ECDH key generation failed"));
      Json result = Json::object();
      result.set("privateKeyHex", privateHex(key));
      result.set("publicKeyHex", publicHex(key));
      EC_KEY_free(key);
      return result;
    }
    const std::string privHex = jsonString(params, "privateKeyHex", "");
    const std::string privBytes = parseHex(privHex);
    BIGNUM* priv = BN_bin2bn(reinterpret_cast<const unsigned char*>(privBytes.data()),
                             static_cast<int>(privBytes.size()), nullptr);
    if (!priv || EC_KEY_set_private_key(key, priv) != 1) {
      if (priv) BN_free(priv);
      return Json(fail("Invalid ECDH private key"));
    }
    if (op == "node.crypto.ecdhPublic") {
      EC_POINT* pub = EC_POINT_new(group);
      if (!pub || EC_POINT_mul(group, pub, priv, nullptr, nullptr, nullptr) != 1 ||
          EC_KEY_set_public_key(key, pub) != 1) {
        if (pub) EC_POINT_free(pub);
        BN_free(priv);
        return Json(fail("ECDH public key derivation failed"));
      }
      EC_POINT_free(pub);
      Json result = Json::object();
      result.set("publicKeyHex", publicHex(key));
      BN_free(priv);
      EC_KEY_free(key);
      return result;
    }
    const std::string peerHex = jsonString(params, "publicKeyHex", "");
    const std::string peerBytes = parseHex(peerHex);
    EC_POINT* peer = EC_POINT_new(group);
    if (!peer || EC_POINT_oct2point(group, peer,
                                    reinterpret_cast<const unsigned char*>(peerBytes.data()),
                                    peerBytes.size(), nullptr) != 1) {
      if (peer) EC_POINT_free(peer);
      BN_free(priv);
      return Json(fail("Invalid ECDH peer public key"));
    }
    std::string secret(fieldSize, '\0');
    const int secretLen = ECDH_compute_key(secret.data(), secret.size(), peer, key, nullptr);
    EC_POINT_free(peer);
    BN_free(priv);
    EC_KEY_free(key);
    if (secretLen <= 0) {
      ERR_clear_error();
      throw std::runtime_error("ECDH shared secret computation failed");
    }
    secret.resize(static_cast<size_t>(secretLen));
    Json result = Json::object();
    result.set("dataBase64", base64Encode(secret));
    return result;
#else
    throw std::runtime_error("crypto ECDH is not available in this build");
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
    const std::string keyBytes = base64Decode(jsonString(params, "keyBase64"));
    const std::string data = base64Decode(jsonString(params, "dataBase64"));
    if (keyBytes.empty()) throw std::runtime_error("Key is required");
    EVP_PKEY* pkey = nullptr;
    if (keyBytes.find("-----BEGIN") != std::string::npos) {
      BIO* bio = BIO_new_mem_buf(keyBytes.data(), static_cast<int>(keyBytes.size()));
      if (!bio) throw std::runtime_error("OpenSSL BIO allocation failed");
      pkey = verify
          ? PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr)
          : PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
      BIO_free(bio);
      if (!pkey && verify) {
        // A private key file also contains the public key; try that as a fallback.
        BIO* bio2 = BIO_new_mem_buf(keyBytes.data(), static_cast<int>(keyBytes.size()));
        if (bio2) {
          pkey = PEM_read_bio_PrivateKey(bio2, nullptr, nullptr, nullptr);
          BIO_free(bio2);
        }
      }
    } else {
      const unsigned char* p = reinterpret_cast<const unsigned char*>(keyBytes.data());
      pkey = verify ? d2i_PUBKEY(nullptr, &p, static_cast<long>(keyBytes.size()))
                    : d2i_AutoPrivateKey(nullptr, &p, static_cast<long>(keyBytes.size()));
      if (!pkey && verify) {
        p = reinterpret_cast<const unsigned char*>(keyBytes.data());
        pkey = d2i_AutoPrivateKey(nullptr, &p, static_cast<long>(keyBytes.size()));
      }
    }
    if (!pkey) {
      ERR_clear_error();
      throw std::runtime_error("Failed to parse key material");
    }
    const std::string padding = jsonString(params, "padding", "");
    EVP_MD_CTX* mdctx = EVP_MD_CTX_new();
    bool ok = false;
    std::string signature;
    if (mdctx) {
      if (verify) {
        const std::string sig = base64Decode(jsonString(params, "signatureBase64"));
        const unsigned char* sigp = reinterpret_cast<const unsigned char*>(sig.data());
        EVP_PKEY_CTX* pctx = nullptr;
        if (EVP_DigestVerifyInit(mdctx, &pctx, md, nullptr, pkey) == 1 &&
            (padding != "pss" ||
             (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) == 1 &&
              EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1)) &&
            EVP_DigestVerifyUpdate(mdctx, data.data(), data.size()) == 1 &&
            EVP_DigestVerifyFinal(mdctx, sigp, sig.size()) == 1) {
          ok = true;
        }
      } else {
        EVP_PKEY_CTX* pctx = nullptr;
        if (EVP_DigestSignInit(mdctx, &pctx, md, nullptr, pkey) == 1 &&
            (padding != "pss" ||
             (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) == 1 &&
              EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1)) &&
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
  if (op == "node.crypto.x509") {
#ifdef PI_CPP_HAS_OPENSSL
    auto parseCert = [](const std::string& bytes) -> X509* {
      BIO* bio = BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size()));
      if (bio) {
        X509* cert = nullptr;
        if (bytes.find("-----BEGIN") != std::string::npos) {
          cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        } else {
          const unsigned char* p = reinterpret_cast<const unsigned char*>(bytes.data());
          cert = d2i_X509(nullptr, &p, static_cast<long>(bytes.size()));
        }
        BIO_free(bio);
        return cert;
      }
      return nullptr;
    };
    auto parsePublicOrCert = [&](const std::string& bytes) -> EVP_PKEY* {
      EVP_PKEY* key = nullptr;
      if (bytes.find("-----BEGIN") != std::string::npos) {
        BIO* bio = BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size()));
        if (!bio) return nullptr;
        key = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
        BIO_free(bio);
        if (!key && bytes.find("BEGIN CERTIFICATE") != std::string::npos) {
          X509* cert = parseCert(bytes);
          if (cert) {
            key = X509_get_pubkey(cert);
            X509_free(cert);
          }
        }
      } else {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(bytes.data());
        key = d2i_PUBKEY(nullptr, &p, static_cast<long>(bytes.size()));
        if (!key) {
          p = reinterpret_cast<const unsigned char*>(bytes.data());
          X509* cert = d2i_X509(nullptr, &p, static_cast<long>(bytes.size()));
          if (cert) {
            key = X509_get_pubkey(cert);
            X509_free(cert);
          }
        }
      }
      return key;
    };
    auto parsePrivate = [](const std::string& bytes) -> EVP_PKEY* {
      EVP_PKEY* key = nullptr;
      if (bytes.find("-----BEGIN") != std::string::npos) {
        BIO* bio = BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size()));
        if (!bio) return nullptr;
        key = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
        BIO_free(bio);
      } else {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(bytes.data());
        key = d2i_AutoPrivateKey(nullptr, &p, static_cast<long>(bytes.size()));
      }
      return key;
    };
    auto nameText = [](X509_NAME* name) -> std::string {
      if (!name) return "";
      BIO* bio = BIO_new(BIO_s_mem());
      if (!bio) return "";
      X509_NAME_print_ex(bio, name, 0, XN_FLAG_RFC2253);
      char* data = nullptr;
      long len = BIO_get_mem_data(bio, &data);
      std::string out(data ? data : "", len > 0 ? static_cast<size_t>(len) : 0);
      BIO_free(bio);
      return out;
    };
    auto timeText = [](const ASN1_TIME* t) -> std::string {
      if (!t) return "";
      BIO* bio = BIO_new(BIO_s_mem());
      if (!bio) return "";
      ASN1_TIME_print(bio, t);
      char* data = nullptr;
      long len = BIO_get_mem_data(bio, &data);
      std::string out(data ? data : "", len > 0 ? static_cast<size_t>(len) : 0);
      BIO_free(bio);
      return out;
    };
    auto digestText = [](X509* cert, const EVP_MD* md) -> std::string {
      unsigned char digest[EVP_MAX_MD_SIZE];
      unsigned int len = 0;
      if (!cert || X509_digest(cert, md, digest, &len) != 1) return "";
      static const char* hex = "0123456789ABCDEF";
      std::string out;
      for (unsigned int i = 0; i < len; ++i) {
        if (i) out += ":";
        out += hex[(digest[i] >> 4) & 0xf];
        out += hex[digest[i] & 0xf];
      }
      return out;
    };
    const std::string certBytes = base64Decode(jsonString(params, "certBase64"));
    X509* cert = parseCert(certBytes);
    if (!cert) {
      ERR_clear_error();
      throw std::runtime_error("Failed to parse X509 certificate");
    }
    const std::string action = jsonString(params, "action", "info");
    bool actionResult = false;
    if (action == "checkHost") {
      const std::string value = jsonString(params, "value");
      actionResult = X509_check_host(cert, value.c_str(), value.size(), 0, nullptr) == 1;
      X509_free(cert);
      return Json(actionResult);
    }
    if (action == "checkEmail") {
      const std::string value = jsonString(params, "value");
      actionResult = X509_check_email(cert, value.c_str(), value.size(), 0) == 1;
      X509_free(cert);
      return Json(actionResult);
    }
    if (action == "checkIP") {
      const std::string value = jsonString(params, "value");
      actionResult = X509_check_ip_asc(cert, value.c_str(), 0) == 1;
      X509_free(cert);
      return Json(actionResult);
    }
    if (action == "checkIssued") {
      X509* issuer = parseCert(base64Decode(jsonString(params, "issuerBase64")));
      actionResult = issuer && X509_check_issued(issuer, cert) == X509_V_OK &&
                     X509_verify(cert, X509_get0_pubkey(issuer)) == 1;
      if (issuer) X509_free(issuer);
      X509_free(cert);
      if (!actionResult) ERR_clear_error();
      return Json(actionResult);
    }
    if (action == "checkPrivateKey") {
      EVP_PKEY* key = parsePrivate(base64Decode(jsonString(params, "keyBase64")));
      actionResult = key && X509_check_private_key(cert, key) == 1;
      if (key) EVP_PKEY_free(key);
      X509_free(cert);
      if (!actionResult) ERR_clear_error();
      return Json(actionResult);
    }
    if (action == "verify") {
      EVP_PKEY* key = parsePublicOrCert(base64Decode(jsonString(params, "keyBase64")));
      actionResult = key && X509_verify(cert, key) == 1;
      if (key) EVP_PKEY_free(key);
      X509_free(cert);
      if (!actionResult) ERR_clear_error();
      return Json(actionResult);
    }
    Json result = Json::object();
    result.set("subject", nameText(X509_get_subject_name(cert)));
    result.set("issuer", nameText(X509_get_issuer_name(cert)));
    std::string san;
    GENERAL_NAMES* names = static_cast<GENERAL_NAMES*>(
        X509_get_ext_d2i(cert, NID_subject_alt_name, nullptr, nullptr));
    if (names) {
      for (int i = 0; i < sk_GENERAL_NAME_num(names); ++i) {
        const GENERAL_NAME* gen = sk_GENERAL_NAME_value(names, i);
        std::string entry;
        if (gen->type == GEN_DNS || gen->type == GEN_EMAIL || gen->type == GEN_URI) {
          const ASN1_IA5STRING* str = gen->d.ia5;
          if (str && str->data) entry = std::string(reinterpret_cast<const char*>(str->data),
                                                    static_cast<size_t>(str->length));
          if (gen->type == GEN_DNS) entry = "DNS:" + entry;
          else if (gen->type == GEN_EMAIL) entry = "email:" + entry;
          else entry = "URI:" + entry;
        } else if (gen->type == GEN_IPADD && gen->d.ip && gen->d.ip->data) {
          const std::string addr = formatIpAddress(gen->d.ip->data, gen->d.ip->length);
          if (!addr.empty()) entry = "IP Address:" + addr;
        }
        if (!entry.empty()) {
          if (!san.empty()) san += ", ";
          san += entry;
        }
      }
      GENERAL_NAMES_free(names);
    }
    result.set("subjectAltName", san);
    BIGNUM* serialBn = ASN1_INTEGER_to_BN(X509_get_serialNumber(cert), nullptr);
    if (serialBn) {
      char* hex = BN_bn2hex(serialBn);
      if (hex) {
        result.set("serialNumber", std::string(hex));
        OPENSSL_free(hex);
      }
      BN_free(serialBn);
    } else {
      result.set("serialNumber", "");
    }
    result.set("fingerprint", digestText(cert, EVP_sha1()));
    result.set("fingerprint256", digestText(cert, EVP_sha256()));
    Json usage = Json::array();
    static const char* const usageNames[] = {
        "digitalSignature", "nonRepudiation", "keyEncipherment", "dataEncipherment",
        "keyAgreement", "keyCertSign", "cRLSign", "encipherOnly", "decipherOnly"};
    ASN1_BIT_STRING* keyUsage = static_cast<ASN1_BIT_STRING*>(
        X509_get_ext_d2i(cert, NID_key_usage, nullptr, nullptr));
    if (keyUsage) {
      for (int i = 0; i < 9; ++i) {
        if (ASN1_BIT_STRING_get_bit(keyUsage, i)) usage.push(std::string(usageNames[i]));
      }
      ASN1_BIT_STRING_free(keyUsage);
    }
    result.set("keyUsage", std::move(usage));
    result.set("validFrom", timeText(X509_get0_notBefore(cert)));
    result.set("validTo", timeText(X509_get0_notAfter(cert)));
    result.set("ca", X509_check_ca(cert) > 0);
    X509_free(cert);
    return result;
#else
    throw std::runtime_error("crypto.X509Certificate is not available in this build");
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
      const std::string childCwd = jsonString(params, "cwd", processCwd);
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
        if (!childCwd.empty() && chdir(childCwd.c_str()) != 0) _exit(127);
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
    const std::string execCwd = jsonString(params, "cwd", processCwd);
    const std::string input = jsonString(params, "input");
    const int64_t timeoutMs = jsonInt(params, "timeout", 0);
    Json out = Json::object();
    out.set("stdout", "");
    out.set("stderr", "");
    out.set("status", static_cast<int64_t>(0));
#ifdef _WIN32
    std::string full = command;
    if (!execCwd.empty()) full = "cd " + quoteShell(execCwd) + " && " + full;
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
    const Json currentSnapshot = snapshotCopy();
    if (const Json* prompt = currentSnapshot.find("systemPrompt"); prompt && prompt->isString()) {
      return *prompt;
    }
    return callBridge("host.getSystemPrompt", params);
  }
  if (op == "host.getContextUsage") {
    const Json currentSnapshot = snapshotCopy();
    if (const Json* usage = currentSnapshot.find("contextUsage"); usage) return *usage;
    return Json();
  }
  if (op == "session.info" || op == "session.entries" || op == "session.branch" ||
      op == "session.tree" || op == "session.getName") {
    const Json currentSnapshot = snapshotCopy();
    const Json* session = currentSnapshot.find("session");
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
      const Json currentSnapshot = snapshotCopy();
      if (const Json* settings = currentSnapshot.find("settings")) return *settings;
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
  if (op.rfind("plugin.", 0) == 0) return handlePluginOp(op, params);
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
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_route_virtual_model", {request});
  } catch (const std::exception& error) {
    core_->logLine(std::string("routeVirtualModel failed: ") + error.what());
    Json out = Json::object();
    out.set("error", error.what());
    return out;
  }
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
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredVirtualModels;
}

std::vector<Json> PluginHost::registeredMcpServers() const {
  if (!core_) return {};
  std::lock_guard<std::mutex> lock(core_->flagsMutex);
  return core_->registeredMcpServers;
}

Json PluginHost::renderCustomMessage(const std::string& customType, const Json& message,
                                    const Json& options, int width) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_render_custom",
                              {Json("message"), Json(customType), message,
                               options.isObject() ? options : Json::object(), Json(width)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderMessage failed: ") + error.what());
    return Json::object();
  }
}

Json PluginHost::renderCustomEntry(const std::string& customType, const Json& entry,
                                  const Json& options, int width) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_render_custom",
                              {Json("entry"), Json(customType), entry,
                               options.isObject() ? options : Json::object(), Json(width)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderEntry failed: ") + error.what());
    return Json::object();
  }
}

Json PluginHost::renderTool(const std::string& toolName, const std::string& phase,
                           const Json& payload, const Json& options, const Json& context,
                           int width) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_render_tool",
                              {Json(toolName), Json(phase), payload,
                               options.isObject() ? options : Json::object(),
                               context.isObject() ? context : Json::object(), Json(width)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderTool failed: ") + error.what());
    return Json::object();
  }
}

std::string PluginHost::transformMarkdown(const std::string& text, const Json& context) const {
  if (!core_) return text;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_cpp_transform_markdown",
                                  {Json(text), context.isObject() ? context : Json::object()});
    return out.isString() ? out.asString() : text;
  } catch (const std::exception& error) {
    core_->logLine(std::string("transformMarkdown failed: ") + error.what());
    return text;
  }
}

Json PluginHost::autocompleteGet(const Json& lines, int cursorLine, int cursorCol,
                                bool force) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_autocomplete_get",
                              {lines, Json(cursorLine), Json(cursorCol), Json(force)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("autocompleteGet failed: ") + error.what());
    return Json();
  }
}

Json PluginHost::autocompleteApply(const Json& lines, int cursorLine, int cursorCol,
                                  const Json& item, const std::string& prefix) const {
  if (!core_) return Json::object();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_autocomplete_apply",
                              {lines, Json(cursorLine), Json(cursorCol), item, Json(prefix)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("autocompleteApply failed: ") + error.what());
    return Json::object();
  }
}

Json PluginHost::terminalInput(const std::string& data) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_terminal_input", {Json(data)});
  } catch (const std::exception& error) {
    core_->logLine(std::string("terminalInput failed: ") + error.what());
    return Json();
  }
}

bool PluginHost::customInput(int64_t customId, const std::string& data) const {
  if (!core_) return false;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_cpp_custom_input", {Json(customId), Json(data)});
    return out.isBool() ? out.asBool() : false;
  } catch (const std::exception& error) {
    core_->logLine(std::string("customInput failed: ") + error.what());
    return false;
  }
}

bool PluginHost::customCancel(int64_t customId) const {
  if (!core_) return false;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_cpp_custom_cancel", {Json(customId)});
    return out.isBool() ? out.asBool() : false;
  } catch (const std::exception& error) {
    core_->logLine(std::string("customCancel failed: ") + error.what());
    return false;
  }
}

Json PluginHost::renderEditor(int width, const Json& context) const {
  if (!core_) return Json();
  try {
    return callGlobalJsonSync(core_.get(), "__pi_cpp_render_editor",
                              {Json(width), context.isObject() ? context : Json::object()});
  } catch (const std::exception& error) {
    core_->logLine(std::string("renderEditor failed: ") + error.what());
    return Json();
  }
}

bool PluginHost::editorInput(const std::string& data) const {
  if (!core_) return false;
  try {
    Json out = callGlobalJsonSync(core_.get(), "__pi_cpp_editor_input", {Json(data)});
    return out.isBool() ? out.asBool() : false;
  } catch (const std::exception& error) {
    core_->logLine(std::string("editorInput failed: ") + error.what());
    return false;
  }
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
