#pragma once

#include <string>

#include "pi/session/session.hpp"

namespace pi::runtime::detail {

int runSessionsCli(int argc, char** argv);
int runStatsCli(int argc, char** argv);
int runDoctorCli(int argc, char** argv);
int runCompletionCli(int argc, char** argv);
int runImportCli(int argc, char** argv);

struct ImportSessionResult {
  bool ok = false;
  // Invalid arguments (e.g. malformed session id) map to exit code 2 in the CLI.
  bool usageError = false;
  std::string id;
  std::string path;
  std::string cwd;
  std::string timestamp;
  int64_t entries = 0;
  std::string error;
};

// Import a pi/pi-cpp session JSONL into the session store, preserving its id,
// cwd, timestamp and entries. Shared by `pi-cpp import` and the TUI `/import`.
ImportSessionResult importSessionFile(const std::string& inputPath, const std::string& agentDir,
                                      const std::string& sessionDir,
                                      const std::string& sessionIdOverride);
int runShareCli(int argc, char** argv);
int runBugCli(int argc, char** argv);
int runUpdateCli(int argc, char** argv);
int runUsageCli(int argc, char** argv);

std::string generateSessionHtml(const pi::session::SessionStore& store);
std::string generateSessionMarkdown(const pi::session::SessionStore& store);

struct ShareSessionResult {
  bool ok = false;
  std::string path;
  std::string url;
  std::string error;
};

// Export a session snapshot to self-contained HTML (optionally uploading a
// private gist with `gh`). `outputPath` relative paths resolve against `cwd`.
ShareSessionResult shareSessionStore(const pi::session::SessionStore& store,
                                     const std::string& cwd, const std::string& outputPath,
                                     bool gist);

struct BugReportResult {
  bool ok = false;
  std::string content;
  std::string path;
  std::string error;
};

// Build a local, secret-redacted diagnostic bug report. When `outputPath` is
// non-empty the content is written there and `path` is returned.
BugReportResult buildBugReport(const std::string& hint, const std::string& cwdArg,
                               const std::string& agentDir, const std::string& outputPath,
                               bool jsonOutput);

// Build the `/bug` zip bundle: the redacted metadata report, an optional LLM
// summary and an optional session transcript. The archive is written to
// `outputPath`.
BugReportResult buildBugReportArchive(const std::string& hint, const std::string& cwdArg,
                                      const std::string& agentDir, const std::string& outputPath,
                                      const std::string& summary, const std::string& transcript);

}  // namespace pi::runtime::detail
