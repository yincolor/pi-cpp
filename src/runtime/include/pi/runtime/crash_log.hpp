// Crash record persistence and top-level fatal-error handlers.
//
// Upstream parity: packages/coding-agent/src/core/crash-log.ts keeps a bounded
// JSON list of crash records (`agentDir/crashes.json`, last 5, expire after 7
// days) so the next start can surface what happened and `/bug` bundles can
// include it. pi-cpp adds signal-level handling that upstream gets for free
// from the Node runtime.
#pragma once

#include <string>
#include <vector>

namespace pi::runtime {

struct CrashRecord {
  std::string timestamp;  // ISO 8601 UTC, second precision
  std::string version;
  // "uncaught_exception" (std::terminate on an active exception),
  // "fatal_error" (terminate without an exception), or "signal:<name>".
  std::string kind;
  std::string message;
  std::string stack;  // hex instruction pointers, best-effort
  std::string cwd;
  bool notified = false;
};

// `agentDir/crashes.json`, or the default pi agent dir when empty.
std::string crashLogPath(const std::string& agentDir = "");

std::vector<CrashRecord> readCrashLog(const std::string& path = "");

// Appends the record, trims to the newest 5 entries and creates the file on
// demand. Failures are silent (best effort).
void appendCrashRecord(const CrashRecord& record, const std::string& path = "");

// Returns the most recent record not yet marked notified (if any) and flips
// its notified flag to true in place.
bool takeUnnotifiedCrash(CrashRecord* out, const std::string& path = "");

void clearCrashLog(const std::string& path = "");

// Installs std::terminate and fatal-signal handlers (SIGSEGV/SIGBUS/SIGILL/
// SIGFPE/SIGABRT on POSIX, corresponding signal() on Windows) that append a
// CrashRecord before dying. Idempotent. The signal path is async-signal-safe:
// it only touches a pre-allocated buffer and write().
void installCrashHandlers();

}  // namespace pi::runtime
