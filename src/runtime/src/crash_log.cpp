#include "pi/runtime/crash_log.hpp"

#include "pi/runtime/runtime.hpp"

#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <algorithm>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <signal.h>
#else
#include <csignal>
#include <execinfo.h>
#endif

#include "pi/ai/json.hpp"

namespace pi::runtime {

namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxCrashRecords = 5;
constexpr long long kMaxAgeMs = 7LL * 24 * 60 * 60 * 1000;

// Mirrors config.cpp's defaultAgentDir() (kept local: that helper lives in an
// anonymous namespace and the crash path must work before config exists).
fs::path defaultAgentDirForCrashLog() {
  const char* override = std::getenv("PI_CPP_AGENT_DIR");
  if (override && *override) return fs::path(override);
#ifdef _WIN32
  const char* appData = std::getenv("APPDATA");
  if (appData && *appData) return fs::path(appData) / "pi-cpp";
  const char* home = std::getenv("USERPROFILE");
  if (!home || !*home) home = std::getenv("HOME");
  if (!home || !*home) return fs::path("pi-cpp");
  return fs::path(home) / ".config" / "pi-cpp";
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg) return fs::path(xdg) / "pi-cpp";
  const char* home = std::getenv("HOME");
  if (!home || !*home) return fs::path("pi-cpp");
  return fs::path(home) / ".config" / "pi-cpp";
#endif
}

std::string isoTimestampNow() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t t = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  std::ostringstream out;
  out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
  return out.str();
}

std::string jsonEscape(const std::string& value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (const char c : value) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

std::string encodeRecordJson(const CrashRecord& record) {
  std::ostringstream out;
  out << "{\n"
      << "  \"timestamp\": \"" << jsonEscape(record.timestamp) << "\",\n"
      << "  \"version\": \"" << jsonEscape(record.version) << "\",\n"
      << "  \"kind\": \"" << jsonEscape(record.kind) << "\",\n"
      << "  \"message\": \"" << jsonEscape(record.message) << "\",\n"
      << "  \"stack\": " << (record.stack.empty() ? "null" : "\"" + jsonEscape(record.stack) + "\"")
      << ",\n"
      << "  \"cwd\": \"" << jsonEscape(record.cwd) << "\",\n"
      << "  \"notified\": " << (record.notified ? "true" : "false") << "\n"
      << "}";
  return out.str();
}

long long nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

long long timestampToMs(const std::string& timestamp) {
  std::tm tm{};
  if (std::sscanf(timestamp.c_str(), "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                  &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) {
    return 0;
  }
  tm.tm_year -= 1900;
  tm.tm_mon -= 1;
#ifdef _WIN32
  return static_cast<long long>(_mkgmtime(&tm)) * 1000;
#else
  return static_cast<long long>(timegm(&tm)) * 1000;
#endif
}

// Drops records older than 7 days, keeps the newest kMaxCrashRecords and
// writes them back in chronological (oldest first) order so repeated
// append/trim cycles keep a stable ordering.
void writeCrashLog(const std::string& path, const std::vector<CrashRecord>& records) {
  const long long now = nowMs();
  std::vector<std::pair<long long, size_t>> ordered;
  ordered.reserve(records.size());
  for (size_t i = 0; i < records.size(); ++i) {
    long long ts = timestampToMs(records[i].timestamp);
    if (ts <= 0) ts = now;  // unparsable (e.g. signal records) count as newest
    if (now - ts > kMaxAgeMs) continue;
    ordered.emplace_back(ts, i);
  }
  std::stable_sort(ordered.begin(), ordered.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });
  if (ordered.size() > kMaxCrashRecords) {
    ordered.erase(ordered.begin(), ordered.end() - static_cast<long>(kMaxCrashRecords));
  }
  std::ofstream file(path, std::ios::trunc);
  if (!file) return;
  file << "[";
  for (size_t i = 0; i < ordered.size(); ++i) {
    file << (i == 0 ? "\n" : ",\n") << encodeRecordJson(records[ordered[i].second]);
  }
  file << (ordered.empty() ? "]\n" : "\n]\n");
}

std::vector<CrashRecord> parseCrashLog(const std::string& content) {
  std::vector<CrashRecord> records;
  std::string error;
  const pi::ai::Json parsed = pi::ai::Json::parse(content, &error);
  if (!error.empty() || !parsed.isArray()) return records;
  for (const auto& item : parsed.asArray()) {
    if (!item.isObject()) continue;
    CrashRecord record;
    record.timestamp = item.stringOr("timestamp");
    record.version = item.stringOr("version");
    record.kind = item.stringOr("kind");
    record.message = item.stringOr("message");
    if (const pi::ai::Json* stack = item.find("stack"); stack && stack->isString()) {
      record.stack = stack->asString();
    }
    record.cwd = item.stringOr("cwd");
    record.notified = item.boolOr("notified", false);
    if (!record.timestamp.empty() && !record.message.empty()) records.push_back(std::move(record));
  }
  return records;
}

// ---------------------------------------------------------------------------
// Fatal handler plumbing (installed by installCrashHandlers()).
// ---------------------------------------------------------------------------

// Pre-allocated, signal-safe state. The signal path may only touch these
// fields and call write().
struct SignalState {
  int fd = -1;
  std::atomic<bool> skipNextSignal{false};
  // Pre-rendered `"version":"...","cwd":"..."` JSON fragment (escaped).
  char meta[512] = {0};
};
SignalState g_signal;

std::atomic<bool> g_handlersInstalled{false};

#ifdef _WIN32
volatile sig_atomic_t g_inSignalHandler = 0;
#else
volatile std::sig_atomic_t g_inSignalHandler = 0;
#endif

void appendRecordDirect(const CrashRecord& record, const std::string& path) {
  auto records = readCrashLog(path);
  records.push_back(record);
  writeCrashLog(path, records);
}

std::string collectStackAddresses() {
  std::string out;
#ifdef _WIN32
  return out;
#else
  void* frames[64];
  const int count = backtrace(frames, 64);
  char buf[32];
  for (int i = 0; i < count; ++i) {
    std::snprintf(buf, sizeof(buf), "%p ", frames[i]);
    out += buf;
  }
#endif
  return out;
}

// Async-signal-safe helper hiding the POSIX/MSVC descriptor write differences.
void signalSafeWrite(int fd, const char* data, size_t size) {
  if (fd < 0) return;
#ifdef _WIN32
  (void)::_write(fd, data, static_cast<unsigned int>(size));
#else
  ssize_t ignored = ::write(fd, data, size);
  (void)ignored;
#endif
}

// Async-signal-safe: renders a minimal JSON record into a stack buffer and
// appends it to the pre-opened fd. Only backtrace (address capture) and
// write() are used.
void writeSignalRecord(const char* kind) {
  if (g_signal.fd < 0) return;
  if (g_inSignalHandler) {
    static const char kNested[] = "\n{\"nested\":true}";
    signalSafeWrite(g_signal.fd, kNested, sizeof(kNested) - 1);
    return;
  }
  g_inSignalHandler = 1;
  // Single-line record appended after the (now closed) JSON array; next
  // read-modify-write cycle recovers and re-normalizes the file.
  char buffer[4096];
  int used = std::snprintf(buffer, sizeof(buffer), "{\"timestamp\":%lld,\"kind\":\"%s\",\"stack\":\"",
                           static_cast<long long>(std::time(nullptr)), kind);
  if (used < 0) {
    g_inSignalHandler = 0;
    return;
  }
#ifndef _WIN32
  void* frames[32];
  const int count = backtrace(frames, 32);
  for (int i = 0; i < count && used < static_cast<int>(sizeof(buffer)) - 48; ++i) {
    used += std::snprintf(buffer + used, sizeof(buffer) - static_cast<size_t>(used), "%p ",
                          frames[i]);
  }
#endif
  if (used < static_cast<int>(sizeof(buffer)) - static_cast<int>(strlen(g_signal.meta)) - 8) {
    used += std::snprintf(buffer + used, sizeof(buffer) - static_cast<size_t>(used), "\",%s}\n",
                          g_signal.meta);
    signalSafeWrite(g_signal.fd, buffer, static_cast<size_t>(used));
  }
  g_inSignalHandler = 0;
}

#ifdef _WIN32
void signalHandler(int signalNumber) {
  const char* name = "signal";
  switch (signalNumber) {
    case SIGSEGV: name = "signal:SIGSEGV"; break;
    case SIGILL: name = "signal:SIGILL"; break;
    case SIGFPE: name = "signal:SIGFPE"; break;
    case SIGABRT: name = "signal:SIGABRT"; break;
    default: break;
  }
  if (signalNumber == SIGABRT && g_signal.skipNextSignal.load(std::memory_order_relaxed)) {
    g_signal.skipNextSignal.store(false, std::memory_order_relaxed);
    signal(signalNumber, SIG_DFL);
    raise(signalNumber);
    return;
  }
  writeSignalRecord(name);
  signal(signalNumber, SIG_DFL);
  raise(signalNumber);
}
#else
const char* signalName(int signalNumber) {
  switch (signalNumber) {
    case SIGSEGV: return "signal:SIGSEGV";
    case SIGBUS: return "signal:SIGBUS";
    case SIGILL: return "signal:SIGILL";
    case SIGFPE: return "signal:SIGFPE";
    case SIGABRT: return "signal:SIGABRT";
    default: return "signal";
  }
}

void signalHandler(int signalNumber, siginfo_t*, void*) {
  if (signalNumber == SIGABRT && g_signal.skipNextSignal.load(std::memory_order_relaxed)) {
    g_signal.skipNextSignal.store(false, std::memory_order_relaxed);
    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = SIG_DFL;
    sigaction(signalNumber, &action, nullptr);
    raise(signalNumber);
    return;
  }
  writeSignalRecord(signalName(signalNumber));
  struct sigaction action;
  std::memset(&action, 0, sizeof(action));
  action.sa_handler = SIG_DFL;
  sigaction(signalNumber, &action, nullptr);
  raise(signalNumber);
}
#endif

void terminateHandler() {
  // Extract the in-flight exception without rethrowing past this handler.
  std::string message = "std::terminate called";
  try {
    throw;
  } catch (const std::exception& error) {
    message = std::string("uncaught exception: ") + error.what();
  } catch (...) {
    message = "uncaught exception (non-standard)";
  }
  std::error_code ec;
  CrashRecord record;
  record.timestamp = isoTimestampNow();
  record.version = layerVersion();
  record.kind = "uncaught_exception";
  record.message = message;
  record.stack = collectStackAddresses();
  record.cwd = fs::current_path(ec).string();
  // terminate handlers run outside signal context: the safe read-modify-write
  // is fine here. abort() raises SIGABRT afterwards; skip that duplicate.
  appendRecordDirect(record, crashLogPath());
  g_signal.skipNextSignal.store(true, std::memory_order_relaxed);
  std::abort();
}

}  // namespace

std::string crashLogPath(const std::string& agentDir) {
  if (!agentDir.empty()) return (fs::path(agentDir) / "crashes.json").string();
  return (defaultAgentDirForCrashLog() / "crashes.json").string();
}

std::vector<CrashRecord> readCrashLog(const std::string& path) {
  const std::string resolved = path.empty() ? crashLogPath() : path;
  std::ifstream file(resolved);
  if (!file) return {};
  std::ostringstream buffer;
  buffer << file.rdbuf();
  const std::string content = buffer.str();
  auto records = parseCrashLog(content);
  if (!records.empty()) return records;
  // Recovery path: a fatal signal may have appended raw record lines after
  // the closing bracket of the array. Recover every embedded {...} object.
  for (size_t start = content.find('{'); start != std::string::npos;
       start = content.find('{', start + 1)) {
    const size_t end = content.find('}', start);
    if (end == std::string::npos) break;
    const std::string candidate = content.substr(start, end - start + 1);
    std::string error;
    const pi::ai::Json item = pi::ai::Json::parse(candidate, &error);
    if (!error.empty() || !item.isObject()) continue;
    CrashRecord record;
    record.version = item.stringOr("version");
    record.kind = item.stringOr("kind");
    record.message = item.stringOr("message");
    if (const pi::ai::Json* stack = item.find("stack"); stack && stack->isString()) {
      record.stack = stack->asString();
    }
    record.cwd = item.stringOr("cwd");
    record.notified = item.boolOr("notified", false);
    if (const pi::ai::Json* ts = item.find("timestamp")) {
      if (ts->isString()) {
        record.timestamp = ts->asString();
      } else if (ts->isNumber()) {
        // Signal-path records carry epoch seconds.
        const long long value = ts->isInt() ? ts->asInt()
                                            : static_cast<long long>(ts->asDouble());
        std::tm tm{};
        const std::time_t t = static_cast<std::time_t>(value);
#ifdef _WIN32
        gmtime_s(&tm, &t);
#else
        gmtime_r(&t, &tm);
#endif
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min,
                      tm.tm_sec);
        record.timestamp = buf;
      }
    }
    if (!record.kind.empty()) records.push_back(std::move(record));
  }
  return records;
}

void appendCrashRecord(const CrashRecord& record, const std::string& path) {
  const std::string resolved = path.empty() ? crashLogPath() : path;
  appendRecordDirect(record, resolved);
}

bool takeUnnotifiedCrash(CrashRecord* out, const std::string& path) {
  const std::string resolved = path.empty() ? crashLogPath() : path;
  auto records = readCrashLog(resolved);
  for (auto it = records.rbegin(); it != records.rend(); ++it) {
    if (it->notified) continue;
    it->notified = true;
    if (out) {
      *out = *it;
      out->notified = true;  // the returned record reports as notified
    }
    writeCrashLog(resolved, records);
    return true;
  }
  return false;
}

void clearCrashLog(const std::string& path) {
  const std::string resolved = path.empty() ? crashLogPath() : path;
  std::error_code ec;
  fs::remove(resolved, ec);
}

void installCrashHandlers() {
  if (g_handlersInstalled.exchange(true)) return;

  // Pre-open the crash log for the signal path and pre-render metadata.
  std::error_code ec;
  const std::string path = crashLogPath();
  fs::create_directories(fs::path(path).parent_path(), ec);
#ifdef _WIN32
  g_signal.fd = ::_open(path.c_str(), _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY, 0644);
#else
  g_signal.fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
#endif
  const std::string meta = "\"version\":\"" + jsonEscape(layerVersion()) + "\",\"cwd\":\"" +
                           jsonEscape(fs::current_path(ec).string()) + "\"";
  std::snprintf(g_signal.meta, sizeof(g_signal.meta), "%s", meta.c_str());

#ifdef _WIN32
  signal(SIGSEGV, signalHandler);
  signal(SIGILL, signalHandler);
  signal(SIGFPE, signalHandler);
  signal(SIGABRT, signalHandler);
#else
  struct sigaction action;
  std::memset(&action, 0, sizeof(action));
  action.sa_sigaction = signalHandler;
  action.sa_flags = SA_SIGINFO | SA_RESETHAND;
  sigemptyset(&action.sa_mask);
  sigaction(SIGSEGV, &action, nullptr);
  sigaction(SIGBUS, &action, nullptr);
  sigaction(SIGILL, &action, nullptr);
  sigaction(SIGFPE, &action, nullptr);
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGABRT, &action, nullptr);
#endif

  std::set_terminate(terminateHandler);
}

}  // namespace pi::runtime
