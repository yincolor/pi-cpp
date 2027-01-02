#include "ecosystem_cli.hpp"
#include "model_refresh.hpp"
#include "zip_writer.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#include <io.h>
#include <sys/stat.h>
#endif

#include "config.hpp"
#include "packages.hpp"
#include "pi/runtime/auth.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/runtime/trust.hpp"
#include "pi/session/session.hpp"
#include "session_resolve.hpp"

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

std::string getEnv(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

fs::path homePath() {
  std::string home = getEnv("HOME");
  if (home.empty()) home = getEnv("USERPROFILE");
  return home.empty() ? fs::path() : fs::path(home);
}

fs::path defaultAgentDirPath() {
  std::string override = getEnv("PI_CPP_AGENT_DIR");
  if (!override.empty()) return fs::path(override);
#ifdef _WIN32
  std::string appData = getEnv("APPDATA");
  if (!appData.empty()) return fs::path(appData) / "pi-cpp";
#endif
  std::string xdg = getEnv("XDG_CONFIG_HOME");
  if (!xdg.empty()) return fs::path(xdg) / "pi-cpp";
  const fs::path home = homePath();
  if (!home.empty()) return home / ".config" / "pi-cpp";
  return fs::path("pi-cpp");
}

bool isTty(FILE* stream) {
#ifdef _WIN32
  return _isatty(_fileno(stream)) != 0;
#else
  return isatty(fileno(stream)) != 0;
#endif
}

std::string trimAscii(std::string value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool readTextFile(const fs::path& path, std::string* out, std::string* error = nullptr) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot read " + path.string();
    return false;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  *out = buffer.str();
  if (out->size() >= 3 && static_cast<unsigned char>((*out)[0]) == 0xEF &&
      static_cast<unsigned char>((*out)[1]) == 0xBB &&
      static_cast<unsigned char>((*out)[2]) == 0xBF) {
    out->erase(0, 3);
  }
  return true;
}

int64_t fileMtimeUnixMs(const fs::path& path) {
#ifdef _WIN32
  struct _stat64 st {};
  if (_wstat64(path.wstring().c_str(), &st) != 0) return 0;
  return static_cast<int64_t>(st.st_mtime) * 1000;
#else
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0) return 0;
  return static_cast<int64_t>(st.st_mtime) * 1000;
#endif
}

int64_t fileSizeBytes(const fs::path& path) {
  std::error_code ec;
  auto size = fs::file_size(path, ec);
  return ec ? 0 : static_cast<int64_t>(size);
}

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string isoFromMs(int64_t ms) {
  if (ms <= 0) return "";
  const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
  struct tm tm {};
#ifdef _WIN32
  gmtime_s(&tm, &seconds);
#else
  gmtime_r(&seconds, &tm);
#endif
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec,
                static_cast<int>(ms % 1000));
  return buffer;
}

std::string dateFromMs(int64_t ms) {
  if (ms <= 0) return "";
  const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
  struct tm tm {};
#ifdef _WIN32
  gmtime_s(&tm, &seconds);
#else
  gmtime_r(&seconds, &tm);
#endif
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                tm.tm_mday);
  return buffer;
}

// Parses durations like 30d, 12h, 15m, 45s, 2w. Returns false on invalid input.
bool parseDurationMs(const std::string& text, int64_t* out) {
  if (text.empty()) return false;
  size_t index = 0;
  while (index < text.size() && std::isdigit(static_cast<unsigned char>(text[index]))) ++index;
  if (index == 0 || index + 1 != text.size()) return false;
  const int64_t value = std::strtoll(text.substr(0, index).c_str(), nullptr, 10);
  if (value <= 0) return false;
  int64_t unitMs = 0;
  switch (text[index]) {
    case 's': unitMs = 1000; break;
    case 'm': unitMs = 60 * 1000; break;
    case 'h': unitMs = 60 * 60 * 1000; break;
    case 'd': unitMs = 24 * 60 * 60 * 1000; break;
    case 'w': unitMs = 7 * 24 * 60 * 60 * 1000; break;
    default: return false;
  }
  if (value > (INT64_MAX / unitMs)) return false;
  if (out) *out = value * unitMs;
  return true;
}

std::string formatBytes(int64_t bytes) {
  if (bytes < 1024) return std::to_string(bytes) + " B";
  const char* units[] = {"KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes) / 1024.0;
  int index = 0;
  while (value >= 1024.0 && index < 3) {
    value /= 1024.0;
    ++index;
  }
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[index]);
  return buffer;
}

std::string shortId(const std::string& id, size_t length = 8) {
  if (id.size() <= length) return id;
  return id.substr(0, length);
}

std::string truncateOneLine(const std::string& text, size_t maxChars) {
  std::string out;
  bool lastSpace = false;
  for (char c : text) {
    if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    if (c == ' ') {
      if (lastSpace) continue;
      lastSpace = true;
    } else {
      lastSpace = false;
    }
    out.push_back(c);
    if (out.size() >= maxChars) break;
  }
  out = trimAscii(out);
  if (out.size() >= maxChars) out = out.substr(0, maxChars - 3) + "...";
  return out;
}

double jsonNumber(const Json& object, const char* key, double fallback = 0.0) {
  if (!object.isObject()) return fallback;
  const Json* value = object.find(key);
  return value && value->isNumber() ? value->asDouble() : fallback;
}

int64_t jsonInt(const Json& object, const char* key, int64_t fallback = 0) {
  if (!object.isObject()) return fallback;
  const Json* value = object.find(key);
  return value && value->isNumber() ? static_cast<int64_t>(value->asDouble()) : fallback;
}

struct SessionStatsData {
  int prompts = 0;
  int assistantTurns = 0;
  int64_t input = 0;
  int64_t output = 0;
  int64_t cacheRead = 0;
  int64_t cacheWrite = 0;
  int64_t totalTokens = 0;
  double cost = 0.0;
  void addUsage(const Json& usage) {
    if (!usage.isObject()) return;
    input += jsonInt(usage, "input");
    output += jsonInt(usage, "output");
    cacheRead += jsonInt(usage, "cacheRead");
    cacheWrite += jsonInt(usage, "cacheWrite");
    totalTokens += jsonInt(usage, "totalTokens");
    const Json* costValue = usage.find("cost");
    if (costValue && costValue->isObject()) {
      cost += jsonNumber(*costValue, "total");
    } else if (costValue && costValue->isNumber()) {
      cost += costValue->asDouble();
    }
  }
};

struct SessionSummary {
  SessionFileInfo info;
  std::string id;
  std::string cwd;
  std::string name;
  std::string firstPrompt;
  std::string lastModel;
  std::string lastProvider;
  int messageCount = 0;
  int promptCount = 0;
  int assistantTurns = 0;
  double cost = 0.0;
  bool valid = false;
  std::string error;
  SessionStatsData stats;
  std::vector<std::pair<int64_t, SessionStatsData>> dailyUsage;
};

void extractMessageText(const Json& content, std::string* out) {
  if (content.isString()) {
    *out += content.asString();
    return;
  }
  if (!content.isArray()) return;
  for (const auto& block : content.asArray()) {
    if (!block.isObject()) continue;
    if (block.stringOr("type") == "text") *out += block.stringOr("text");
  }
}

bool loadSessionSummary(const SessionFileInfo& info, SessionSummary* out) {
  out->info = info;
  out->id = info.id;
  out->cwd = info.cwd;
  out->valid = false;
  std::vector<Json> records;
  std::string error;
  if (!pi::session::readJsonlFile(info.path, records, &error)) {
    out->error = error.empty() ? "invalid session file" : error;
    return false;
  }
  if (records.empty() || !records.front().isObject() ||
      records.front().stringOr("type") != "session") {
    out->error = "missing session header";
    return false;
  }
  pi::session::SessionHeader header;
  if (!pi::session::SessionHeader::fromJson(records.front(), header, &error)) {
    out->error = error;
    return false;
  }
  out->id = header.id;
  out->cwd = header.cwd;
  out->valid = true;
  for (size_t i = 1; i < records.size(); ++i) {
    const Json& entry = records[i];
    if (!entry.isObject()) continue;
    const std::string type = entry.stringOr("type");
    if (type == "session_info") {
      const std::string name = entry.stringOr("name");
      if (!name.empty()) out->name = name;
      continue;
    }
    if (type != "message") continue;
    const Json* message = entry.find("message");
    if (!message || !message->isObject()) continue;
    const std::string role = message->stringOr("role");
    if (role == "system") continue;
    ++out->messageCount;
    if (role == "user") {
      ++out->promptCount;
      if (out->firstPrompt.empty()) {
        std::string text;
        if (const Json* content = message->find("content")) extractMessageText(*content, &text);
        out->firstPrompt = truncateOneLine(trimAscii(text), 200);
      }
    } else if (role == "assistant") {
      ++out->assistantTurns;
      out->lastModel = message->stringOr("model");
      out->lastProvider = message->stringOr("provider");
      if (const Json* usage = message->find("usage"); usage && usage->isObject()) {
        SessionStatsData delta;
        delta.assistantTurns = 1;
        delta.addUsage(*usage);
        out->stats.input += delta.input;
        out->stats.output += delta.output;
        out->stats.cacheRead += delta.cacheRead;
        out->stats.cacheWrite += delta.cacheWrite;
        out->stats.totalTokens += delta.totalTokens;
        out->stats.cost += delta.cost;
        const int64_t timestamp = jsonInt(*message, "timestamp", 0);
        if (timestamp > 0) out->dailyUsage.emplace_back(timestamp, delta);
      }
      out->cost += [&]() {
        const Json* usage = message->find("usage");
        if (!usage || !usage->isObject()) return 0.0;
        const Json* cost = usage->find("cost");
        if (cost && cost->isObject()) return jsonNumber(*cost, "total");
        if (cost && cost->isNumber()) return cost->asDouble();
        return 0.0;
      }();
    }
  }
  out->stats.prompts = out->promptCount;
  out->stats.assistantTurns = out->assistantTurns;
  return true;
}

struct CommonCliArgs {
  std::string cwd;
  std::string agentDir;
  std::string sessionDir;
  bool json = false;
  bool all = false;
  bool yes = false;
  bool dryRun = false;
  bool help = false;
  int limit = -1;
  std::string since;
  std::string olderThan;
  std::string shell;
  std::optional<bool> approve;
  std::vector<std::string> positional;
};

bool consumeValue(int argc, char** argv, int* index, std::string* out, std::string* error) {
  if (*index + 1 >= argc) {
    if (error) *error = std::string("Missing value for ") + argv[*index];
    return false;
  }
  *out = argv[++(*index)];
  return true;
}

bool parseCommonArgs(int argc, char** argv, CommonCliArgs* args, std::string* error) {
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") args->help = true;
    else if (arg == "--json") args->json = true;
    else if (arg == "--all" || arg == "-a") args->all = true;
    else if (arg == "--yes" || arg == "-y") args->yes = true;
    else if (arg == "--dry-run") args->dryRun = true;
    else if (arg == "--approve" || arg == "-a") args->approve = true;
    else if (arg == "--no-approve" || arg == "-na") args->approve = false;
    else if (arg == "--agent-dir") {
      if (!consumeValue(argc, argv, &i, &args->agentDir, error)) return false;
    } else if (arg == "--session-dir") {
      if (!consumeValue(argc, argv, &i, &args->sessionDir, error)) return false;
    } else if (arg == "--cwd") {
      if (!consumeValue(argc, argv, &i, &args->cwd, error)) return false;
    } else if (arg == "--limit") {
      std::string value;
      if (!consumeValue(argc, argv, &i, &value, error)) return false;
      try {
        size_t used = 0;
        const int parsed = std::stoi(value, &used);
        if (used != value.size() || parsed < 0) throw std::runtime_error("bad");
        args->limit = parsed;
      } catch (...) {
        if (error) *error = "Invalid --limit value: " + value;
        return false;
      }
    } else if (arg == "--since") {
      if (!consumeValue(argc, argv, &i, &args->since, error)) return false;
    } else if (arg == "--older-than") {
      if (!consumeValue(argc, argv, &i, &args->olderThan, error)) return false;
    } else if (!arg.empty() && arg[0] == '-') {
      if (error) *error = "Unknown option: " + arg;
      return false;
    } else {
      args->positional.push_back(arg);
    }
  }
  return true;
}

struct SessionScope {
  std::string cwd;
  std::string agentDir;
  std::string piCppDir;
  std::string sessionConfigDir;
  std::string sessionDir;
};

bool resolveSessionScope(const CommonCliArgs& args, SessionScope* scope, std::string* error) {
  CliOptions options;
  options.mode = "rpc";
  options.noSession = true;
  options.noExtensions = true;
  options.noMcp = true;
  options.noSkills = true;
  options.noPromptTemplates = true;
  options.noContextFiles = true;
  options.agentDir = args.agentDir;
  options.sessionDir = args.sessionDir;
  options.cwd = args.cwd;
  RuntimeConfig config = loadConfig(options, error);
  if (error && !error->empty()) return false;
  scope->cwd = config.cwd;
  scope->agentDir = config.agentDir;
  scope->piCppDir = config.piCppDir;
  scope->sessionConfigDir = config.sessionConfigDir;
  scope->sessionDir = config.sessionDir;
  return true;
}

std::vector<SessionSummary> collectSessions(const CommonCliArgs& args, const SessionScope& scope,
                                            const std::string& sinceDuration) {
  std::vector<SessionSummary> result;
  int64_t sinceMs = 0;
  if (!sinceDuration.empty()) {
    int64_t duration = 0;
    if (parseDurationMs(sinceDuration, &duration)) sinceMs = nowMs() - duration;
  }
  auto infos = args.all ? listAllSessions(scope.cwd, scope.sessionDir, scope.sessionConfigDir)
                        : listSessions(scope.cwd, scope.sessionDir, scope.sessionConfigDir);
  for (const auto& info : infos) {
    if (sinceMs > 0 && fileMtimeUnixMs(info.path) < sinceMs) continue;
    SessionSummary summary;
    loadSessionSummary(info, &summary);
    result.push_back(std::move(summary));
  }
  std::stable_sort(result.begin(), result.end(),
                   [](const SessionSummary& a, const SessionSummary& b) {
                     return fileMtimeUnixMs(a.info.path) > fileMtimeUnixMs(b.info.path);
                   });
  if (args.limit >= 0 && static_cast<size_t>(args.limit) < result.size()) {
    result.resize(static_cast<size_t>(args.limit));
  }
  return result;
}

Json sessionToJson(const SessionSummary& session) {
  Json out = Json::object();
  const int64_t modified = fileMtimeUnixMs(session.info.path);
  out.set("id", session.id);
  out.set("path", session.info.path.string());
  out.set("cwd", session.cwd);
  out.set("name", session.name);
  out.set("modified", isoFromMs(modified));
  out.set("messageCount", session.messageCount);
  out.set("promptCount", session.promptCount);
  out.set("assistantTurns", session.assistantTurns);
  out.set("cost", session.cost);
  out.set("firstPrompt", session.firstPrompt);
  out.set("model", session.lastModel);
  out.set("provider", session.lastProvider);
  out.set("valid", session.valid);
  if (!session.error.empty()) out.set("error", session.error);
  return out;
}

bool confirmDeletion(const std::string& prompt, bool yes) {
  if (yes) return true;
  if (!isTty(stdin)) return false;
  std::cerr << prompt << " [y/N] ";
  std::cerr.flush();
  std::string line;
  if (!std::getline(std::cin, line)) return false;
  const std::string trimmed = trimAscii(line);
  return !trimmed.empty() && (trimmed[0] == 'y' || trimmed[0] == 'Y');
}

const char* kSessionsHelp = R"(Usage:
  pi-cpp sessions [list] [--all] [--limit <n>] [--json]
  pi-cpp sessions rm <id-prefix|path>... [--yes]
  pi-cpp sessions prune --older-than <duration> [--all] [--dry-run] [--yes]

Options:
  --agent-dir <dir>     Agent directory
  --session-dir <dir>   Session directory override
  --cwd <dir>           Working directory for project scope (default: current directory)
  --all                 Include sessions from all projects
  --json                Print JSON output
  --yes, -y             Skip interactive confirmation
)";

int listSessionsCommand(const CommonCliArgs& args) {
  SessionScope scope;
  std::string error;
  if (!resolveSessionScope(args, &scope, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  const auto sessions = collectSessions(args, scope, "");
  if (args.json) {
    Json array = Json::array();
    for (const auto& session : sessions) array.push(sessionToJson(session));
    std::cout << array.dump() << "\n";
    return 0;
  }
  if (sessions.empty()) {
    std::cout << "No sessions found.\n";
    return 0;
  }
  for (const auto& session : sessions) {
    const int64_t modified = fileMtimeUnixMs(session.info.path);
    const std::string label =
        !session.name.empty()
            ? session.name
            : (!session.firstPrompt.empty() ? session.firstPrompt : "(empty session)");
    char line[512];
    std::snprintf(line, sizeof(line), "%-8s  %-20s  %4d msgs  $%8.4f  %s\n",
                  shortId(session.id).c_str(), isoFromMs(modified).c_str(),
                  session.messageCount, session.cost, truncateOneLine(label, 80).c_str());
    std::cout << line;
  }
  return 0;
}

bool resolveDeleteTargets(const std::string& arg, const CommonCliArgs& args,
                          const SessionScope& scope, std::vector<fs::path>* targets,
                          std::string* error) {
  const fs::path candidate = [&]() {
    fs::path path(arg);
    if (path.is_relative()) {
      path = fs::path(args.cwd.empty() ? scope.cwd : args.cwd) / path;
    }
    return path;
  }();
  std::error_code ec;
  if (fs::is_regular_file(candidate, ec)) {
    targets->push_back(fs::absolute(candidate, ec).lexically_normal());
    return true;
  }
  struct Match {
    fs::path path;
    std::string id;
  };
  std::vector<Match> matches;
  auto collectMatches = [&](const std::vector<SessionFileInfo>& infos) {
    for (const auto& info : infos) {
      if (info.id == arg) {
        matches.clear();
        matches.push_back({info.path, info.id});
        return true;
      }
      if (info.id.rfind(arg, 0) == 0) matches.push_back({info.path, info.id});
    }
    return false;
  };
  if (!collectMatches(listSessions(scope.cwd, scope.sessionDir, scope.sessionConfigDir))) {
    if (matches.empty()) {
      collectMatches(listAllSessions(scope.cwd, scope.sessionDir, scope.sessionConfigDir));
    }
  }
  if (matches.empty()) {
    if (error) *error = "No session found matching '" + arg + "'";
    return false;
  }
  if (matches.size() > 1) {
    std::string message = "Session prefix '" + arg + "' is ambiguous. Matches:\n";
    for (const auto& match : matches) message += "  " + match.id + "\n";
    if (error) *error = message;
    return false;
  }
  targets->push_back(matches.front().path);
  return true;
}

int removeSessionsCommand(const CommonCliArgs& args) {
  if (args.positional.empty()) {
    std::cerr << "pi-cpp: sessions rm requires at least one session id or path\n";
    return 2;
  }
  SessionScope scope;
  std::string error;
  if (!resolveSessionScope(args, &scope, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  std::vector<fs::path> targets;
  for (const auto& arg : args.positional) {
    if (!resolveDeleteTargets(arg, args, scope, &targets, &error)) {
      std::cerr << "pi-cpp: " << error << "\n";
      return 1;
    }
  }
  if (!confirmDeletion("Delete " + std::to_string(targets.size()) + " session(s)?", args.yes)) {
    std::cerr << "pi-cpp: Refusing to delete sessions without --yes in a non-interactive shell\n";
    return 1;
  }
  std::error_code ec;
  for (const auto& target : targets) {
    fs::remove(target, ec);
    if (ec) {
      std::cerr << "pi-cpp: failed to remove " << target.string() << ": " << ec.message() << "\n";
      return 1;
    }
    std::cout << "Removed " << target.string() << "\n";
  }
  return 0;
}

int pruneSessionsCommand(const CommonCliArgs& args) {
  if (args.olderThan.empty()) {
    std::cerr << "pi-cpp: sessions prune requires --older-than <duration>\n";
    return 2;
  }
  int64_t duration = 0;
  if (!parseDurationMs(args.olderThan, &duration)) {
    std::cerr << "pi-cpp: invalid duration '" << args.olderThan
              << "' (use a number followed by s, m, h, d, or w)\n";
    return 2;
  }
  SessionScope scope;
  std::string error;
  if (!resolveSessionScope(args, &scope, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  const int64_t cutoff = nowMs() - duration;
  const auto infos = args.all ? listAllSessions(scope.cwd, scope.sessionDir, scope.sessionConfigDir)
                              : listSessions(scope.cwd, scope.sessionDir, scope.sessionConfigDir);
  std::vector<fs::path> targets;
  int64_t bytes = 0;
  for (const auto& info : infos) {
    if (fileMtimeUnixMs(info.path) >= cutoff) continue;
    targets.push_back(info.path);
    bytes += fileSizeBytes(info.path);
  }
  if (args.dryRun) {
    for (const auto& target : targets) std::cout << "Would remove " << target.string() << "\n";
    std::cout << "Would free " << formatBytes(bytes) << " (" << targets.size() << " session(s))\n";
    return 0;
  }
  if (targets.empty()) {
    std::cout << "No sessions older than " << args.olderThan << ".\n";
    return 0;
  }
  if (!confirmDeletion("Delete " + std::to_string(targets.size()) + " session(s) (" +
                           formatBytes(bytes) + ")?",
                       args.yes)) {
    std::cerr << "pi-cpp: Refusing to delete sessions without --yes in a non-interactive shell\n";
    return 1;
  }
  std::error_code ec;
  for (const auto& target : targets) {
    fs::remove(target, ec);
    if (ec) {
      std::cerr << "pi-cpp: failed to remove " << target.string() << ": " << ec.message() << "\n";
      return 1;
    }
  }
  std::cout << "Freed " << formatBytes(bytes) << " (" << targets.size() << " session(s))\n";
  return 0;
}

struct AggregateBucket {
  int assistantTurns = 0;
  int prompts = 0;
  int sessions = 0;
  SessionStatsData stats;
};

Json statsToJson(const SessionStatsData& stats) {
  Json out = Json::object();
  out.set("input", stats.input);
  out.set("output", stats.output);
  out.set("cacheRead", stats.cacheRead);
  out.set("cacheWrite", stats.cacheWrite);
  out.set("totalTokens", stats.totalTokens);
  out.set("cost", stats.cost);
  return out;
}

struct StatsReport {
  int sessions = 0;
  int prompts = 0;
  int assistantTurns = 0;
  SessionStatsData totals;
  std::vector<std::pair<std::string, AggregateBucket>> byModel;
  std::vector<std::pair<std::string, AggregateBucket>> byDay;
};

StatsReport computeStats(const std::vector<SessionSummary>& sessions) {
  StatsReport report;
  std::map<std::string, AggregateBucket> modelBuckets;
  std::map<std::string, AggregateBucket> dayBuckets;
  for (const auto& session : sessions) {
    if (!session.valid) continue;
    ++report.sessions;
    report.prompts += session.promptCount;
    report.assistantTurns += session.assistantTurns;
    report.totals.input += session.stats.input;
    report.totals.output += session.stats.output;
    report.totals.cacheRead += session.stats.cacheRead;
    report.totals.cacheWrite += session.stats.cacheWrite;
    report.totals.totalTokens += session.stats.totalTokens;
    report.totals.cost += session.stats.cost;

    // Re-read records for per-model attribution. Session-level totals already use
    // the same assistant usage, so this only builds the breakdowns.
    std::vector<Json> records;
    if (!pi::session::readJsonlFile(session.info.path, records, nullptr)) continue;
    for (const auto& entry : records) {
      if (!entry.isObject() || entry.stringOr("type") != "message") continue;
      const Json* message = entry.find("message");
      if (!message || !message->isObject() || message->stringOr("role") != "assistant") continue;
      const Json* usage = message->find("usage");
      if (!usage || !usage->isObject()) continue;
      SessionStatsData delta;
      delta.addUsage(*usage);
      const std::string provider = message->stringOr("provider");
      const std::string model = message->stringOr("model");
      const std::string key = provider.empty() ? model : (provider + "/" + model);
      auto& bucket = modelBuckets[key];
      ++bucket.assistantTurns;
      bucket.stats.input += delta.input;
      bucket.stats.output += delta.output;
      bucket.stats.cacheRead += delta.cacheRead;
      bucket.stats.cacheWrite += delta.cacheWrite;
      bucket.stats.totalTokens += delta.totalTokens;
      bucket.stats.cost += delta.cost;
      const int64_t timestamp = jsonInt(*message, "timestamp", 0);
      if (timestamp > 0) {
        const std::string date = dateFromMs(timestamp);
        auto& day = dayBuckets[date];
        day.assistantTurns += 1;
        day.stats.input += delta.input;
        day.stats.output += delta.output;
        day.stats.cacheRead += delta.cacheRead;
        day.stats.cacheWrite += delta.cacheWrite;
        day.stats.totalTokens += delta.totalTokens;
        day.stats.cost += delta.cost;
      }
    }
  }
  report.byModel.assign(modelBuckets.begin(), modelBuckets.end());
  std::sort(report.byModel.begin(), report.byModel.end(),
            [](const auto& a, const auto& b) {
              return a.second.stats.cost > b.second.stats.cost ||
                     (a.second.stats.cost == b.second.stats.cost && a.first < b.first);
            });
  // Last 14 days with activity, ascending by date.
  report.byDay.assign(dayBuckets.begin(), dayBuckets.end());
  if (report.byDay.size() > 14) {
    report.byDay.erase(report.byDay.begin(), report.byDay.end() - 14);
  }
  return report;
}

Json statsReportToJson(const StatsReport& report, bool allScope) {
  Json out = Json::object();
  out.set("scope", allScope ? "all" : "project");
  out.set("sessions", report.sessions);
  out.set("prompts", report.prompts);
  out.set("assistantTurns", report.assistantTurns);
  out.set("totals", statsToJson(report.totals));
  Json byModel = Json::array();
  for (const auto& item : report.byModel) {
    Json row = Json::object();
    const size_t slash = item.first.find('/');
    if (slash != std::string::npos) {
      row.set("provider", item.first.substr(0, slash));
      row.set("model", item.first.substr(slash + 1));
    } else {
      row.set("provider", "");
      row.set("model", item.first);
    }
    row.set("assistantTurns", item.second.assistantTurns);
    Json stats = statsToJson(item.second.stats);
    for (const auto& kv : stats.asObject()) row.set(kv.first, kv.second);
    byModel.push(std::move(row));
  }
  out.set("byModel", std::move(byModel));
  Json byDay = Json::array();
  for (const auto& item : report.byDay) {
    Json row = Json::object();
    row.set("date", item.first);
    row.set("assistantTurns", item.second.assistantTurns);
    Json stats = statsToJson(item.second.stats);
    for (const auto& kv : stats.asObject()) row.set(kv.first, kv.second);
    byDay.push(std::move(row));
  }
  out.set("byDay", std::move(byDay));
  return out;
}

const char* kStatsHelp = R"(Usage:
  pi-cpp stats [--all] [--since <duration>] [--json]

Options:
  --agent-dir <dir>   Agent directory
  --session-dir <dir> Session directory override
  --cwd <dir>         Working directory for project scope
  --all               Aggregate all projects
  --since <duration>  Only include sessions active within the window (e.g. 7d)
  --json              Print JSON output
)";

int printDoctorReport(const Json& report) {
  const Json* checks = report.find("checks");
  if (checks && checks->isArray()) {
    for (const auto& check : checks->asArray()) {
      if (!check.isObject()) continue;
      const std::string status = check.stringOr("status");
      const char* prefix = status == "ok" ? "[ok]   " : (status == "warning" ? "[warn] " : "[error]");
      std::cout << prefix << check.stringOr("id") << ": " << check.stringOr("message") << "\n";
    }
  }
  const int64_t problems = report.intOr("problems", 0);
  std::cout << (problems == 0 ? "No problems found.\n"
                              : std::to_string(problems) + " problem(s) found.\n");
  return 0;
}

}  // namespace

int runSessionsCli(int argc, char** argv) {
  CommonCliArgs args;
  std::string error;
  if (!parseCommonArgs(argc, argv, &args, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  if (args.help) {
    std::cout << kSessionsHelp;
    return 0;
  }
  if (args.positional.empty() || args.positional.front() == "list") {
    if (!args.positional.empty()) args.positional.erase(args.positional.begin());
    if (!args.positional.empty()) {
      std::cerr << "pi-cpp: unexpected argument: " << args.positional.front() << "\n";
      return 2;
    }
    return listSessionsCommand(args);
  }
  const std::string subcommand = args.positional.front();
  args.positional.erase(args.positional.begin());
  if (subcommand == "rm") return removeSessionsCommand(args);
  if (subcommand == "prune") return pruneSessionsCommand(args);
  std::cerr << "pi-cpp: unknown sessions subcommand: " << subcommand << "\n";
  return 2;
}

int runStatsCli(int argc, char** argv) {
  CommonCliArgs args;
  std::string error;
  if (!parseCommonArgs(argc, argv, &args, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  if (args.help) {
    std::cout << kStatsHelp;
    return 0;
  }
  if (!args.since.empty()) {
    int64_t parsed = 0;
    if (!parseDurationMs(args.since, &parsed)) {
      std::cerr << "pi-cpp: invalid --since duration: " << args.since << "\n";
      return 2;
    }
  }
  SessionScope scope;
  if (!resolveSessionScope(args, &scope, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  const auto sessions = collectSessions(args, scope, args.since);
  const StatsReport report = computeStats(sessions);
  if (args.json) {
    std::cout << statsReportToJson(report, args.all).dump() << "\n";
    return 0;
  }
  std::cout << "Scope: " << (args.all ? "all projects" : "current project") << "\n";
  std::cout << "Sessions: " << report.sessions << "\n";
  std::cout << "Prompts: " << report.prompts << "\n";
  std::cout << "Assistant turns: " << report.assistantTurns << "\n";
  std::cout << "Input tokens: " << report.totals.input << "\n";
  std::cout << "Output tokens: " << report.totals.output << "\n";
  std::cout << "Cache read tokens: " << report.totals.cacheRead << "\n";
  std::cout << "Cache write tokens: " << report.totals.cacheWrite << "\n";
  std::cout << "Total tokens: " << report.totals.totalTokens << "\n";
  char costLine[64];
  std::snprintf(costLine, sizeof(costLine), "Cost: $%.4f", report.totals.cost);
  std::cout << costLine << "\n";
  if (!report.byModel.empty()) {
    std::cout << "\nBy model:\n";
    for (const auto& item : report.byModel) {
      char line[256];
      std::snprintf(line, sizeof(line), "  %-40s  %4d turns  %8lld in  %8lld out  $%.4f\n",
                    item.first.c_str(), item.second.assistantTurns,
                    static_cast<long long>(item.second.stats.input),
                    static_cast<long long>(item.second.stats.output),
                    item.second.stats.cost);
      std::cout << line;
    }
  }
  if (!report.byDay.empty()) {
    std::cout << "\nBy day:\n";
    for (const auto& item : report.byDay) {
      char line[256];
      std::snprintf(line, sizeof(line), "  %s  %4d turns  %8lld tokens  $%.4f\n",
                    item.first.c_str(), item.second.assistantTurns,
                    static_cast<long long>(item.second.stats.totalTokens),
                    item.second.stats.cost);
      std::cout << line;
    }
  }
  return 0;
}

ImportSessionResult importSessionFile(const std::string& inputPath, const std::string& agentDir,
                                      const std::string& sessionDir,
                                      const std::string& sessionIdOverride) {
  ImportSessionResult result;
  fs::path source(inputPath);
  if (source.is_relative()) {
    std::error_code ec;
    source = fs::current_path(ec) / source;
  }
  std::error_code ec;
  if (!fs::is_regular_file(source, ec)) {
    result.error = "file not found: " + source.string();
    return result;
  }
  pi::session::SessionStore store;
  std::string error;
  if (!pi::session::SessionStore::loadFromFile(source, store, &error)) {
    result.error = "cannot load session: " + error;
    return result;
  }
  std::string targetId = sessionIdOverride.empty() ? store.header().id : sessionIdOverride;
  if (!validateSessionId(targetId, &error)) {
    result.usageError = true;
    result.error = "invalid session id: " + error;
    return result;
  }
  std::string cwd = store.header().cwd;
  if (cwd.empty()) {
    std::error_code cwdEc;
    cwd = fs::current_path(cwdEc).string();
  }
  fs::path targetDir;
  if (!sessionDir.empty()) {
    fs::path dir(sessionDir);
    if (dir.is_relative()) {
      std::error_code cwdEc;
      dir = fs::current_path(cwdEc) / dir;
    }
    targetDir = dir;
  } else if (!getEnv("PI_CPP_SESSION_DIR").empty()) {
    fs::path dir(getEnv("PI_CPP_SESSION_DIR"));
    if (dir.is_relative()) {
      std::error_code cwdEc;
      dir = fs::current_path(cwdEc) / dir;
    }
    targetDir = dir;
  } else {
    const fs::path configDir = agentDir.empty() ? defaultAgentDirPath() : fs::path(agentDir);
    targetDir = pi::session::defaultSessionDir(fs::path(cwd), configDir);
  }
  for (const auto& existing : listSessionsInDir(targetDir)) {
    if (existing.id == targetId) {
      result.error = "session '" + targetId + "' already exists at " + existing.path.string() +
                     "\nUse --session-id <new-id> to import under a different id.";
      return result;
    }
  }
  const std::string timestamp = store.header().timestamp.empty() ? pi::session::nowIso8601()
                                                                  : store.header().timestamp;
  const fs::path destination =
      targetDir / (sanitizeSessionTimestamp(timestamp) + "_" + targetId + ".jsonl");
  std::vector<Json> records;
  Json header = store.header().toJson();
  header.set("id", targetId);
  header.set("cwd", cwd);
  if (!store.header().timestamp.empty()) header.set("timestamp", store.header().timestamp);
  records.push_back(std::move(header));
  for (const auto& entry : store.entries()) records.push_back(entry.raw);
  if (!pi::session::writeJsonlFile(destination, records, &error)) {
    result.error = "cannot write session: " + error;
    return result;
  }
  result.ok = true;
  result.id = targetId;
  result.path = destination.string();
  result.cwd = cwd;
  result.timestamp = timestamp;
  result.entries = static_cast<int64_t>(store.entries().size());
  return result;
}

int runImportCli(int argc, char** argv) {
  std::string agentDir;
  std::string sessionDir;
  std::string sessionIdOverride;
  bool json = false;
  bool help = false;
  std::string input;
  auto requireValue = [&](int* index, const std::string& option, std::string* out) -> bool {
    if (*index + 1 >= argc) {
      std::cerr << "pi-cpp: missing value for " << option << "\n";
      return false;
    }
    *out = argv[++(*index)];
    return true;
  };
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") help = true;
    else if (arg == "--json") json = true;
    else if (arg == "--agent-dir") {
      if (!requireValue(&i, arg, &agentDir)) return 2;
    } else if (arg == "--session-dir") {
      if (!requireValue(&i, arg, &sessionDir)) return 2;
    } else if (arg == "--session-id") {
      if (!requireValue(&i, arg, &sessionIdOverride)) return 2;
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "pi-cpp: unknown import option: " << arg << "\n";
      return 2;
    } else if (input.empty()) {
      input = arg;
    } else {
      std::cerr << "pi-cpp: unexpected argument: " << arg << "\n";
      return 2;
    }
  }
  if (help) {
    std::cout << "Usage: pi-cpp import <session.jsonl> [--agent-dir <dir>] [--session-dir <dir>]\n"
              << "       [--session-id <new-id>] [--json]\n\n"
              << "Import a pi/pi-cpp session JSONL file into the session store, preserving its\n"
              << "id, cwd, timestamp, and entries. Use --session-id to resolve an id conflict.\n";
    return 0;
  }
  if (input.empty()) {
    std::cerr << "pi-cpp: import requires a session JSONL file\n";
    return 2;
  }
  const ImportSessionResult result = importSessionFile(input, agentDir, sessionDir, sessionIdOverride);
  if (!result.ok) {
    std::cerr << "pi-cpp: import: " << result.error << "\n";
    return result.usageError ? 2 : 1;
  }
  if (json) {
    Json out = Json::object();
    out.set("id", result.id);
    out.set("path", result.path);
    out.set("cwd", result.cwd);
    out.set("timestamp", result.timestamp);
    out.set("entries", result.entries);
    std::cout << out.dump() << "\n";
  } else {
    std::cout << "Imported " << result.id << " -> " << result.path << " (" << result.entries
              << " entries)\n";
  }
  return 0;
}

int runCompletionCli(int argc, char** argv) {
  std::string shell;
  bool help = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") help = true;
    else if (arg == "bash" || arg == "zsh" || arg == "fish" || arg == "powershell") shell = arg;
    else {
      std::cerr << "pi-cpp: unknown completion argument: " << arg << "\n";
      return 2;
    }
  }
  if (help || shell.empty()) {
    std::cout << "Usage: pi-cpp completion bash|zsh|fish|powershell\n\n"
              << "Install examples:\n"
              << "  bash:       echo 'eval \"$(pi-cpp completion bash)\"' >> ~/.bashrc\n"
              << "  zsh:        pi-cpp completion zsh > ~/.zsh/completions/_pi-cpp\n"
              << "  fish:       pi-cpp completion fish > ~/.config/fish/completions/pi-cpp.fish\n"
              << "  powershell: pi-cpp completion powershell | Out-String | Invoke-Expression\n";
    return help ? 0 : 2;
  }
  if (shell == "bash") {
    std::cout << R"BASH(_pi_cpp_completion() {
  local cur prev words cword
  cur="${COMP_WORDS[COMP_CWORD]}"
  prev="${COMP_WORDS[COMP_CWORD-1]}"
  local commands="auth mcp sessions stats doctor completion packages plugins import share bug usage update"
  local options="--help --version --print --mode --provider --model --thinking --api-key --agent-dir --session --session-id --session-dir --continue --resume --fork --name --no-session --no-plugins --no-mcp --no-skills --no-prompt-templates --no-context-files --export --list-models --tools --exclude-tools --no-tools --no-builtin-tools --models --system-prompt --append-system-prompt --approve --no-approve --skill --prompt-template --max-turns --max-cost --output-schema --theme --use-theme --no-themes --tui-mode"
  if [[ $COMP_CWORD -eq 1 ]]; then
    COMPREPLY=( $(compgen -W "$commands $options" -- "$cur") )
    return 0
  fi
  case "$prev" in
    --model)
      COMPREPLY=( $(compgen -W "$(pi-cpp --list-models 2>/dev/null | sed 's#.*/##')" -- "$cur") )
      return 0 ;;
    --provider)
      COMPREPLY=( $(compgen -W "$(pi-cpp --list-models 2>/dev/null | cut -d/ -f1 | sort -u)" -- "$cur") )
      return 0 ;;
    --agent-dir|--session-dir|--session|--fork|--skill|--prompt-template|--export)
      COMPREPLY=( $(compgen -f -- "$cur") )
      return 0 ;;
  esac
  if [[ "$cur" == -* ]]; then
    COMPREPLY=( $(compgen -W "$options" -- "$cur") )
  else
    COMPREPLY=( $(compgen -f -- "$cur") )
  fi
}
complete -F _pi_cpp_completion pi-cpp pi
)BASH";
    return 0;
  }
  if (shell == "zsh") {
    std::cout << R"ZSH(#compdef pi-cpp pi
_pi_cpp() {
  local -a commands options
  commands=(auth mcp sessions stats doctor completion packages plugins import share bug usage update)
  options=(--help --version --print --mode --provider --model --thinking --api-key --agent-dir --session --session-id --session-dir --continue --resume --fork --name --no-session --no-plugins --no-mcp --no-skills --no-prompt-templates --no-context-files --export --list-models --tools --exclude-tools --no-tools --no-builtin-tools --models --system-prompt --append-system-prompt --approve --no-approve --skill --prompt-template --theme --use-theme --no-themes --tui-mode)
  if (( CURRENT == 2 )); then
    _describe 'command' commands
    _describe 'option' options
  elif [[ ${words[CURRENT-1]} == --model ]]; then
    compadd -- ${${(f)"$(pi-cpp --list-models 2>/dev/null)"}#*/}
  elif [[ ${words[CURRENT-1]} == --provider ]]; then
    compadd -- ${(u)${${(f)"$(pi-cpp --list-models 2>/dev/null)"}%%/*}}
  elif [[ ${words[CURRENT]} == -* ]]; then
    _describe 'option' options
  else
    _files
  fi
}
_pi_cpp "$@"
)ZSH";
    return 0;
  }
  if (shell == "fish") {
    std::cout << R"FISH(complete -c pi-cpp -f
complete -c pi-cpp -n '__fish_use_subcommand' -a 'auth mcp sessions stats doctor completion packages plugins import share bug usage update'
complete -c pi-cpp -l help -s h
complete -c pi-cpp -l version
complete -c pi-cpp -l print -s p
complete -c pi-cpp -l mode -xa 'text json rpc'
complete -c pi-cpp -l thinking -xa 'off minimal low medium high xhigh max'
complete -c pi-cpp -l provider -a '(pi-cpp --list-models 2>/dev/null | string split -f1 / | sort -u)'
complete -c pi-cpp -l model -a '(pi-cpp --list-models 2>/dev/null | string replace -r "^.*/" "")'
complete -c pi-cpp -l agent-dir -r
complete -c pi-cpp -l session -r
complete -c pi-cpp -l continue -s c
complete -c pi-cpp -l resume -s r
complete -c pi-cpp -l no-session
complete -c pi-cpp -l no-plugins
complete -c pi-cpp -l no-mcp
complete -c pi-cpp -l export -r
complete -c pi-cpp -l list-models
complete -c pi-cpp -l theme -r
complete -c pi-cpp -l use-theme -r
complete -c pi-cpp -l no-themes
complete -c pi-cpp -l tui-mode -xa 'regular fullscreen'
)FISH";
    return 0;
  }
  std::cout << R"POWERSHELL(Register-ArgumentCompleter -Native -CommandName pi-cpp,pi -ScriptBlock {
  param($wordToComplete, $commandAst, $cursorPosition)
  $commands = 'auth','mcp','sessions','stats','doctor','completion','packages','plugins','import','share','bug','usage','update'
  $options = '--help','--version','--print','--mode','--provider','--model','--thinking','--agent-dir','--session','--session-id','--session-dir','--continue','--resume','--fork','--no-session','--no-plugins','--no-mcp','--export','--list-models','--tools','--exclude-tools','--no-tools','--theme','--use-theme','--no-themes','--tui-mode'
  $items = if ($wordToComplete.StartsWith('-')) { $options } else { $commands + $options }
  $items | Where-Object { $_ -like "$wordToComplete*" } | ForEach-Object {
    [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', $_)
  }
}
)POWERSHELL";
  return 0;
}

// ---------------------------------------------------------------------------
// Doctor
// ---------------------------------------------------------------------------

std::string generateSessionMarkdown(const pi::session::SessionStore& store) {
  std::ostringstream out;
  const auto& header = store.header();
  out << "# Session " << header.id << "\n\n";
  if (!header.cwd.empty()) out << "- **Working directory:** `" << header.cwd << "`\n";
  if (!header.timestamp.empty()) out << "- **Created:** " << header.timestamp << "\n";
  const std::string name = store.sessionName();
  if (!name.empty()) out << "- **Name:** " << name << "\n";
  if (header.parentSession && !header.parentSession->empty()) {
    out << "- **Parent session:** `" << *header.parentSession << "`\n";
  }
  out << "\n";
  const auto path = store.pathToLeaf();
  for (const auto* entry : path) {
    if (!entry) continue;
    if (entry->type == "compaction") {
      out << "> **Compaction checkpoint**\n>\n";
      std::istringstream summary(entry->stringField("summary"));
      std::string line;
      while (std::getline(summary, line)) out << "> " << line << "\n";
      out << "\n";
      continue;
    }
    if (entry->type != "message") continue;
    const Json* message = entry->message();
    if (!message || !message->isObject()) continue;
    const std::string role = message->stringOr("role");
    if (role == "system") continue;
    if (role == "user") {
      out << "## User\n\n";
      out << entry->text() << "\n\n";
    } else if (role == "assistant") {
      out << "## Assistant\n\n";
      std::string text;
      if (const Json* content = message->find("content"); content && content->isArray()) {
        for (const auto& block : content->asArray()) {
          if (!block.isObject()) continue;
          const std::string type = block.stringOr("type");
          if (type == "text") {
            text += block.stringOr("text");
          } else if (type == "thinking") {
            const std::string thinking = block.stringOr("thinking");
            if (!thinking.empty()) {
              out << "<details><summary>Thinking</summary>\n\n" << thinking << "\n\n</details>\n\n";
            }
          } else if (type == "toolCall") {
            const std::string toolName = block.stringOr("name");
            const Json* args = block.find("arguments");
            out << "**Tool call:** `" << toolName << "`\n\n```json\n"
                << (args ? args->dump() : std::string("{}")) << "\n```\n\n";
          }
        }
      }
      if (!text.empty()) out << text << "\n\n";
    } else if (role == "toolResult") {
      out << "### Tool result: " << message->stringOr("toolName") << "\n\n";
      std::string text = entry->text();
      if (text.size() > 4000) text = text.substr(0, 4000) + "\n...[truncated]";
      if (!text.empty()) out << "```\n" << text << "\n```\n\n";
    }
  }
  return out.str();
}

int runDoctorCli(int argc, char** argv) {
  CommonCliArgs args;
  std::string error;
  if (!parseCommonArgs(argc, argv, &args, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  if (args.help) {
    std::cout << "Usage: pi-cpp doctor [--json] [--agent-dir <dir>] [--cwd <dir>]\n";
    return 0;
  }
  const fs::path cwd = [&]() {
    std::error_code ec;
    if (!args.cwd.empty()) {
      fs::path path(args.cwd);
      if (path.is_relative()) path = fs::current_path(ec) / path;
      return fs::absolute(path, ec).lexically_normal();
    }
    return fs::current_path(ec);
  }();
  const fs::path piCppDir = defaultAgentDirPath();
  const fs::path agentDir = args.agentDir.empty() ? piCppDir : fs::path(args.agentDir);
  const fs::path sessionConfigDir = agentDir;

  Json checks = Json::array();
  int problems = 0;
  auto addCheck = [&](const std::string& id, const std::string& status,
                      const std::string& message, const Json* details = nullptr) {
    Json check = Json::object();
    check.set("id", id);
    check.set("status", status);
    check.set("message", message);
    if (details) check.set("details", *details);
    checks.push(check);
    if (status == "error") ++problems;
  };

  addCheck("version", "ok", std::string("pi-cpp runtime ") + "phase-4b");
#if defined(_WIN32)
  const std::string platform = "windows";
#elif defined(__APPLE__)
  const std::string platform = "macos";
#else
  const std::string platform = "linux";
#endif
  addCheck("platform", "ok", platform);
  std::string exePath = argv[0] ? std::string(argv[0]) : std::string("pi-cpp");
#ifndef _WIN32
  {
    std::error_code ec;
    fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (!ec) exePath = self.string();
  }
#endif
  addCheck("executable", "ok", exePath);

  // Other pi programs earlier on PATH.
  {
    std::vector<std::string> others;
    std::string pathEnv = getEnv("PATH");
#ifdef _WIN32
    const char delimiter = ';';
#else
    const char delimiter = ':';
#endif
    std::stringstream stream(pathEnv);
    std::string dir;
    while (std::getline(stream, dir, delimiter)) {
      if (dir.empty()) continue;
      for (const char* name : {"pi", "pi-cpp"}) {
        fs::path candidate = fs::path(dir) / name;
        std::error_code ec;
        if (!fs::is_regular_file(candidate, ec)) continue;
#ifndef _WIN32
        if (::access(candidate.c_str(), X_OK) != 0) continue;
#endif
        std::error_code canonEc;
        fs::path canonicalCandidate = fs::weakly_canonical(candidate, canonEc);
        fs::path canonicalSelf = fs::weakly_canonical(fs::path(exePath), canonEc);
        if (canonicalCandidate == canonicalSelf) continue;
        others.push_back(canonicalCandidate.string());
      }
    }
    if (!others.empty()) {
      Json details = Json::object();
      Json list = Json::array();
      for (const auto& entry : others) list.push(entry);
      details.set("programs", std::move(list));
      addCheck("path", "warning",
               "other pi program(s) earlier on PATH: " + others.front(), &details);
    } else {
      addCheck("path", "ok", "no conflicting pi programs found earlier on PATH");
    }
  }

  // JSON config / credential files parse errors.
  auto checkJsonFile = [&](const std::string& id, const fs::path& path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return;
    std::string text;
    std::string readError;
    if (!readTextFile(path, &text, &readError)) {
      addCheck(id, "error", readError + " (" + path.string() + ")");
      return;
    }
    if (trimAscii(text).empty()) return;
    std::string parseError;
    Json parsed = Json::parse(text, &parseError);
    if (!parseError.empty() || !parsed.isObject()) {
      addCheck(id, "error", path.string() + ": " +
                                (parseError.empty() ? "expected JSON object" : parseError));
      return;
    }
    Json details = Json::object();
    details.set("path", path.string());
    addCheck(id, "ok", "valid " + path.string(), &details);
  };
  checkJsonFile("settings.json", piCppDir / "settings.json");
  checkJsonFile("settings.json(project)", cwd / ".pi-cpp" / "settings.json");
  checkJsonFile("models.json", agentDir / "models.json");
  checkJsonFile("models-store.json", agentDir / "models-store.json");
  checkJsonFile("auth.json", sessionConfigDir / "auth.json");
  checkJsonFile("mcp.json", sessionConfigDir / "mcp.json");
  checkJsonFile("packages.json", sessionConfigDir / "packages.json");
  checkJsonFile("packages.json(project)", cwd / ".pi-cpp" / "packages.json");

  // Providers with credentials (auth.json + environment), without printing secrets.
  {
    Json details = Json::object();
    Json providers = Json::array();
    auto addProvider = [&](const std::string& provider, const std::string& source) {
      Json item = Json::object();
      item.set("provider", provider);
      item.set("source", source);
      providers.push(std::move(item));
    };
    const std::vector<fs::path> authPaths = [&]() {
      std::vector<fs::path> paths;
      paths.push_back(sessionConfigDir / "auth.json");
      if (agentDir != sessionConfigDir) paths.push_back(agentDir / "auth.json");
      return paths;
    }();
    std::set<std::string> seen;
    for (const auto& authPath : authPaths) {
      std::string text;
      if (!readTextFile(authPath, &text) || trimAscii(text).empty()) continue;
      std::string parseError;
      Json parsed = Json::parse(text, &parseError);
      if (!parseError.empty() || !parsed.isObject()) continue;
      for (const auto& kv : parsed.asObject()) {
        if (!kv.second.isObject()) continue;
        std::string credError;
        auto credential = pi::ai::Credential::fromJson(kv.second, &credError);
        if (!credential) {
          addCheck("auth.json[" + kv.first + "]", "error",
                   "invalid credential: " + credError);
          continue;
        }
        if (!seen.insert(kv.first).second) continue;
        addProvider(kv.first, credential->isOAuth() ? "oauth" : "auth.json");
      }
    }
    // Environment credentials for common providers.
    const std::pair<const char*, const char*> envProviders[] = {
        {"anthropic", "ANTHROPIC_API_KEY"}, {"openai", "OPENAI_API_KEY"},
        {"google", "GEMINI_API_KEY"}, {"google-vertex", "GOOGLE_CLOUD_API_KEY"},
        {"deepseek", "DEEPSEEK_API_KEY"}, {"groq", "GROQ_API_KEY"},
        {"cerebras", "CEREBRAS_API_KEY"}, {"xai", "XAI_API_KEY"},
        {"openrouter", "OPENROUTER_API_KEY"}, {"mistral", "MISTRAL_API_KEY"},
        {"zai", "ZAI_API_KEY"}, {"minimax", "MINIMAX_API_KEY"},
        {"moonshotai", "MOONSHOT_API_KEY"}, {"fireworks", "FIREWORKS_API_KEY"},
        {"openai-codex", "OPENAI_API_KEY"}, {"azure", "AZURE_OPENAI_API_KEY"},
        {"cloudflare-workers-ai", "CLOUDFLARE_API_KEY"},
        {"cloudflare-ai-gateway", "CLOUDFLARE_API_KEY"},
        {"github-copilot", "COPILOT_GITHUB_TOKEN"}};
    for (const auto& item : envProviders) {
      if (seen.count(item.first)) continue;
      if (!getEnv(item.second).empty()) {
        seen.insert(item.first);
        addProvider(item.first, item.second);
      }
    }
    if (!providers.asArray().empty()) details.set("providers", std::move(providers));
    addCheck("credentials", "ok",
             providers.asArray().empty()
                 ? "no stored credentials found"
                 : std::to_string(providers.asArray().size()) + " provider(s) with credentials",
             providers.asArray().empty() ? nullptr : &details);
  }

  // MCP stdio server commands that are missing from PATH / filesystem.
  {
    const std::vector<fs::path> mcpPaths = {sessionConfigDir / "mcp.json", agentDir / "mcp.json"};
    bool anyMcpFile = false;
    for (const auto& mcpPath : mcpPaths) {
      std::string text;
      if (!readTextFile(mcpPath, &text) || trimAscii(text).empty()) continue;
      anyMcpFile = true;
      std::string parseError;
      Json parsed = Json::parse(text, &parseError);
      if (!parseError.empty() || !parsed.isObject()) continue;
      const Json* servers = parsed.find("mcpServers");
      if (!servers || !servers->isObject()) continue;
      for (const auto& kv : servers->asObject()) {
        if (!kv.second.isObject()) continue;
        if (const Json* enabled = kv.second.find("enabled");
            enabled && enabled->isBool() && !enabled->asBool()) {
          continue;
        }
        const std::string command = kv.second.stringOr("command");
        if (command.empty()) continue;
        bool found = false;
        const fs::path commandPath(command);
        if (command.find('/') != std::string::npos || command.find('\\') != std::string::npos) {
          std::error_code ec;
          found = fs::exists(commandPath, ec);
        } else {
          std::stringstream pathStream(getEnv("PATH"));
          std::string directory;
          while (std::getline(pathStream, directory, ':')) {
            if (directory.empty()) continue;
            std::error_code ec;
            if (fs::is_regular_file(fs::path(directory) / command, ec)) {
              found = true;
              break;
            }
          }
        }
        if (!found) {
          addCheck("mcp[" + kv.first + "]", "error",
                   "command not found: " + command + " (" + mcpPath.string() + ")");
        }
      }
    }
    if (anyMcpFile) {
      bool hasError = false;
      for (const auto& check : checks.asArray()) {
        if (check.stringOr("id").rfind("mcp[", 0) == 0) hasError = true;
      }
      if (!hasError) addCheck("mcp", "ok", "all configured stdio MCP commands were found");
    }
  }

  // Native packages: validate manifests, conflicts, and project trust.
  bool doctorProjectTrusted = false;
  {
    std::string defaultTrust = "ask";
    const std::vector<fs::path> userSettingsCandidates = {piCppDir / "settings.json"};
    for (const auto& settingsPath : userSettingsCandidates) {
      std::string text;
      if (!readTextFile(settingsPath, &text) || trimAscii(text).empty()) continue;
      std::string parseError;
      Json parsed = Json::parse(text, &parseError);
      if (parseError.empty() && parsed.isObject()) {
        const std::string value = parsed.stringOr("defaultProjectTrust");
        if (value == "always" || value == "never" || value == "ask") defaultTrust = value;
      }
      break;
    }
    bool& projectTrusted = doctorProjectTrusted;
    if (args.approve.has_value()) {
      projectTrusted = *args.approve;
    } else {
      ProjectTrustStore trustStore(agentDir);
      std::string trustError;
      auto cached = trustStore.get(cwd, &trustError);
      if (cached.has_value() && !trustError.empty()) {
        addCheck("trust", "warning", trustError);
      }
      if (hasTrustRequiringProjectResources(cwd)) {
        if (cached.has_value()) projectTrusted = *cached;
        else projectTrusted = defaultTrust == "always";
      } else {
        projectTrusted = true;
      }
    }
    const PackageResolution packageResolution =
        resolvePackages(sessionConfigDir, cwd, projectTrusted);
    bool anyPackageCheck = false;
    for (const auto& diagnostic : packageResolution.diagnostics) {
      anyPackageCheck = true;
      if (diagnostic.find("not trusted") != std::string::npos ||
          diagnostic.find("conflicting package") != std::string::npos) {
        addCheck("packages", "warning", diagnostic);
      } else {
        addCheck("packages", "error", diagnostic);
      }
    }
    if (!anyPackageCheck) {
      addCheck("packages", "ok", "package configuration is valid");
    }
  }

  // Plugins: static discovery and manifest validation (plugin code is not run).
  {
    CliOptions pluginCli;
    pluginCli.mode = "rpc";
    pluginCli.noSession = true;
    pluginCli.noExtensions = true;
    pluginCli.noMcp = true;
    pluginCli.noSkills = true;
    pluginCli.noPromptTemplates = true;
    pluginCli.noContextFiles = true;
    pluginCli.agentDir = args.agentDir;
    pluginCli.cwd = cwd.string();
    pluginCli.projectTrustOverride = doctorProjectTrusted;
    std::string pluginConfigError;
    RuntimeConfig pluginConfig = loadConfig(pluginCli, &pluginConfigError);
    if (!pluginConfigError.empty()) {
      addCheck("plugins", "warning", "plugin configuration failed: " + pluginConfigError);
    } else {
      const std::string userDir = pluginConfig.sessionConfigDir.empty()
                                      ? pluginConfig.piCppDir
                                      : pluginConfig.sessionConfigDir;
      PluginDiscoveryResult discovery =
          discoverPluginEntries(cwd.string(), userDir, doctorProjectTrusted, pluginConfig);
      Json details = Json::object();
      Json list = Json::array();
      size_t invalid = 0;
      for (const auto& item : discovery.plugins) {
        Json entry = Json::object();
        entry.set("name", item.name);
        entry.set("source", item.source);
        entry.set("scope", item.scope);
        entry.set("valid", item.valid);
        entry.set("entryPoints", static_cast<int64_t>(item.entryPoints.size()));
        Json itemDiagnostics = Json::array();
        for (const auto& diagnostic : item.diagnostics) {
          itemDiagnostics.push(diagnostic);
          discovery.diagnostics.push_back("plugin '" + item.name + "': " + diagnostic);
        }
        if (!itemDiagnostics.asArray().empty()) {
          entry.set("diagnostics", std::move(itemDiagnostics));
        }
        if (!item.valid) ++invalid;
        list.push(std::move(entry));
      }
      details.set("plugins", std::move(list));
      if (!discovery.diagnostics.empty()) {
        Json diags = Json::array();
        for (const auto& diagnostic : discovery.diagnostics) diags.push(diagnostic);
        details.set("diagnostics", std::move(diags));
      }
      if (invalid > 0) {
        addCheck("plugins", "warning",
                 std::to_string(invalid) + " plugin(s) with manifest problems", &details);
      } else if (!discovery.diagnostics.empty()) {
        addCheck("plugins", "warning",
                 "plugin discovery diagnostics: " + discovery.diagnostics.front(), &details);
      } else if (discovery.plugins.empty()) {
        addCheck("plugins", "ok", "no plugins discovered", &details);
      } else {
        addCheck("plugins", "ok",
                 std::to_string(discovery.plugins.size()) + " plugin(s) discovered", &details);
      }
    }
  }

  // Terminal capability summary.
  {
    Json details = Json::object();
    details.set("stdinTty", isTty(stdin));
    details.set("stdoutTty", isTty(stdout));
    details.set("stderrTty", isTty(stderr));
    const std::string term = getEnv("TERM");
    details.set("term", term);
    details.set("color", term.empty() || term == "dumb" ? false : true);
#ifdef _WIN32
    details.set("platformTerminal", "windows-console");
#else
    details.set("platformTerminal", term.empty() ? "unknown" : term);
#endif
    addCheck("terminal", "ok", "terminal capabilities collected", &details);
  }

  Json report = Json::object();
  report.set("version", "phase-4b");
  report.set("platform", platform);
  report.set("executable", exePath);
  report.set("cwd", cwd.string());
  report.set("agentDir", agentDir.string());
  report.set("checks", std::move(checks));
  report.set("problems", problems);
  if (args.json) {
    std::cout << report.dump() << "\n";
  } else {
    printDoctorReport(report);
  }
  return problems > 0 ? 1 : 0;
}


namespace {

bool writeFileText(const fs::path& path, const std::string& content, std::string* error) {
  std::error_code ec;
  const fs::path parent = path.parent_path();
  if (!parent.empty()) {
    fs::create_directories(parent, ec);
    if (ec) {
      if (error) *error = "cannot create directory " + parent.string() + ": " + ec.message();
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write " + path.string();
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  if (!out) {
    if (error) *error = "failed writing " + path.string();
    return false;
  }
  return true;
}

std::string shellQuote(const std::string& value) {
  std::string out = "'";
  for (char c : value) {
    if (c == '\'') out += "'\\''";
    else out.push_back(c);
  }
  out += "'";
  return out;
}

int runShellCapture(const std::string& command, std::string* output) {
  if (output) output->clear();
#ifdef _WIN32
  FILE* pipe = _popen(command.c_str(), "r");
#else
  FILE* pipe = popen(command.c_str(), "r");
#endif
  if (!pipe) return -1;
  char buffer[4096];
  while (true) {
    const size_t count = std::fread(buffer, 1, sizeof(buffer), pipe);
    if (count> 0 && output) output->append(buffer, count);
    if (count < sizeof(buffer)) break;
  }
#ifdef _WIN32
  return _pclose(pipe);
#else
  return pclose(pipe);
#endif
}

void redactSecrets(Json& value) {
  if (value.isObject()) {
    for (auto& kv : value.asObject()) {
      std::string lower = kv.first;
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (lower.find("api_key") != std::string::npos ||
          lower.find("apikey") != std::string::npos ||
          lower.find("secret") != std::string::npos ||
          lower.find("token") != std::string::npos ||
          lower.find("password") != std::string::npos ||
          lower.find("authorization") != std::string::npos ||
          lower.find("cookie") != std::string::npos ||
          lower.find("credential") != std::string::npos) {
        kv.second = Json("<redacted>");
        continue;
      }
      redactSecrets(kv.second);
    }
  } else if (value.isArray()) {
    for (auto& item : value.asArray()) redactSecrets(item);
  }
}

std::string readSettingsCommand(const std::string& key) {
  const std::vector<fs::path> candidates = {
      defaultAgentDirPath() / "settings.json",
  };
  for (const auto& path : candidates) {
    std::string text;
    if (!readTextFile(path, &text) || trimAscii(text).empty()) continue;
    std::string parseError;
    Json parsed = Json::parse(text, &parseError);
    if (!parseError.empty() || !parsed.isObject()) continue;
    const Json* value = parsed.find(key.c_str());
    if (!value) continue;
    if (value->isString()) return trimAscii(value->asString());
    if (value->isArray()) {
      std::string command;
      for (const auto& part : value->asArray()) {
        if (!part.isString()) continue;
        if (!command.empty()) command.push_back(' ');
        command += shellQuote(part.asString());
      }
      if (!command.empty()) return command;
    }
  }
  return {};
}

const char* kBugHelp = R"(Usage:
  pi-cpp bug [message] [--output <file>] [--json] [--agent-dir <dir>] [--cwd <dir>]

Collects a local, secret-redacted diagnostic report (version, platform,
settings, credential provider names, environment variable names). Does not
upload anything; attach the generated report when filing an issue manually.
)";

const char* kShareHelp = R"(Usage:
  pi-cpp share [session <path|id>] [--output <file.html>] [--gist] [--json]
               [--agent-dir <dir>] [--session-dir <dir>] [--cwd <dir>]

Exports a session to a self-contained HTML file. With --gist, uploads the HTML
as a private GitHub gist using the `gh` CLI when available.
)";

const char* kUpdateHelp = R"(Usage:
  pi-cpp update [self|pi|models|packages|plugins|all|<package>]
                [--dry-run] [--json] [--agent-dir <dir>] [--cwd <dir>]

  self|pi      run PI_SELF_UPDATE_COMMAND or settings selfUpdateCommand
  models       run PI_MODELS_UPDATE_COMMAND when configured (no built-in network catalog)
  packages     delegate to `pi-cpp packages update`
  all          self (if configured), models, then packages
)";

const char* kUsageHelp = R"(Usage:
  pi-cpp usage [--all] [--since <duration>] [--json] [--agent-dir <dir>] [--cwd <dir>]

Aggregates local session token usage and cost by provider/model. Subscription
quota endpoints are not queried (offline command).
)";

}  // namespace

ShareSessionResult shareSessionStore(const pi::session::SessionStore& store,
                                     const std::string& cwd, const std::string& outputPath,
                                     bool gist) {
  ShareSessionResult result;
  const std::string html = generateSessionHtml(store);
  fs::path output;
  if (!outputPath.empty()) {
    output = outputPath;
    if (output.is_relative()) output = fs::path(cwd) / output;
  } else {
    output = fs::path(cwd) /
             ("pi-cpp-share-" + shortId(store.sessionId(), 12) + ".html");
  }
  std::error_code ec;
  output = fs::absolute(output, ec).lexically_normal();
  std::string writeError;
  if (!writeFileText(output, html, &writeError)) {
    result.error = writeError;
    return result;
  }
  std::string gistUrl;
  if (gist) {
    std::string ghCheck;
    if (runShellCapture("gh auth status >/dev/null 2>&1", &ghCheck) != 0) {
      result.error =
          "share --gist requires GitHub CLI (`gh`) to be installed and logged in";
      return result;
    }
    std::string capture;
    const std::string command =
        "gh gist create --public=false " + shellQuote(output.string()) + " 2>&1";
    const int status = runShellCapture(command, &capture);
    if (status != 0) {
      result.error = "gist upload failed: " + trimAscii(capture);
      return result;
    }
    std::istringstream lines(capture);
    std::string line;
    while (std::getline(lines, line)) {
      const std::string trimmed = trimAscii(line);
      if (trimmed.rfind("https://", 0) == 0 || trimmed.rfind("http://", 0) == 0) {
        gistUrl = trimmed;
        break;
      }
    }
    if (gistUrl.empty()) gistUrl = trimAscii(capture);
  }
  result.ok = true;
  result.path = output.string();
  result.url = gistUrl;
  return result;
}

int runShareCli(int argc, char** argv) {
  bool jsonOutput = false;
  bool gist = false;
  bool help = false;
  std::string agentDir;
  std::string sessionDir;
  std::string cwdArg;
  std::string outputPath;
  std::string sessionArg;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    auto nextValue = [&](const std::string& option, std::string* out) -> bool {
      if (i + 1 >= argc) {
        std::cerr << "pi-cpp: missing value for " << option << "\n";
        return false;
      }
      *out = argv[++i];
      return true;
    };
    if (arg == "--help" || arg == "-h") help = true;
    else if (arg == "--json") jsonOutput = true;
    else if (arg == "--gist") gist = true;
    else if (arg == "--agent-dir") { if (!nextValue(arg, &agentDir)) return 2; }
    else if (arg == "--session-dir") { if (!nextValue(arg, &sessionDir)) return 2; }
    else if (arg == "--cwd") { if (!nextValue(arg, &cwdArg)) return 2; }
    else if (arg == "--output" || arg == "-o") { if (!nextValue(arg, &outputPath)) return 2; }
    else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "pi-cpp: unknown share option: " << arg << "\n";
      return 2;
    } else if (sessionArg.empty()) {
      sessionArg = arg;
    } else {
      outputPath = arg;
    }
  }
  if (help) {
    std::cout << kShareHelp;
    return 0;
  }
  CliOptions options;
  options.mode = "rpc";
  options.noSession = true;
  options.noExtensions = true;
  options.noMcp = true;
  options.noSkills = true;
  options.noPromptTemplates = true;
  options.noContextFiles = true;
  options.agentDir = agentDir;
  options.sessionDir = sessionDir;
  options.cwd = cwdArg;
  std::string error;
  RuntimeConfig config = loadConfig(options, &error);
  if (!error.empty()) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  fs::path sessionPath;
  if (!sessionArg.empty()) {
    const SessionLookup lookup =
        resolveSessionArgument(sessionArg, config.cwd, config.sessionDir, config.sessionConfigDir);
    if (lookup.kind == SessionLookupKind::NotFound) {
      std::cerr << "pi-cpp: session not found: " << sessionArg << "\n";
      return 1;
    }
    sessionPath = lookup.path;
  } else {
    auto infos = listSessions(config.cwd, config.sessionDir, config.sessionConfigDir);
    if (infos.empty()) {
      std::cerr << "pi-cpp: no sessions found for " << config.cwd << "\n";
      return 1;
    }
    sessionPath = infos.front().path;
  }
  pi::session::SessionStore store;
  if (!pi::session::SessionStore::loadFromFile(sessionPath, store, &error)) {
    std::cerr << "pi-cpp: cannot load session: " << error << "\n";
    return 1;
  }
  const ShareSessionResult result = shareSessionStore(store, config.cwd, outputPath, gist);
  if (!result.ok) {
    std::cerr << "pi-cpp: " << result.error << "\n";
    return 1;
  }
  if (jsonOutput) {
    Json out = Json::object();
    out.set("path", result.path);
    out.set("sessionId", store.sessionId());
    if (!result.url.empty()) out.set("url", result.url);
    std::cout << out.dump() << "\n";
  } else if (!result.url.empty()) {
    std::cout << result.url << "\n";
  } else {
    std::cout << result.path << "\n";
  }
  return 0;
}

BugReportResult buildBugReport(const std::string& hint, const std::string& cwdArg,
                               const std::string& agentDir, const std::string& outputPath,
                               bool jsonOutput) {
  BugReportResult result;
  std::error_code ec;
  fs::path cwd = cwdArg.empty() ? fs::current_path(ec) : fs::path(cwdArg);
  if (cwd.is_relative()) cwd = fs::current_path(ec) / cwd;
  cwd = fs::absolute(cwd, ec).lexically_normal();
  const fs::path piCppDir = defaultAgentDirPath();
  const fs::path agentDirPath = agentDir.empty() ? piCppDir : fs::path(agentDir);

  Json report = Json::object();
  report.set("schemaVersion", static_cast<int64_t>(1));
  report.set("version", "phase-4b");
  report.set("platform",
#if defined(_WIN32)
             "windows"
#elif defined(__APPLE__)
             "macos"
#else
             "linux"
#endif
  );
  report.set("cwd", cwd.string());
  report.set("agentDir", agentDirPath.string());
  if (!hint.empty()) report.set("hint", hint);
  Json env = Json::object();
  env.set("TERM", getEnv("TERM"));
  env.set("SHELL", getEnv("SHELL"));
  env.set("TERM_PROGRAM", getEnv("TERM_PROGRAM"));
  env.set("CI", !getEnv("CI").empty());
  Json envNames = Json::array();
  for (const auto& item : [&]() {
         std::vector<std::string> names;
         for (const char* name : {"PI_CPP_AGENT_DIR", "PI_MODELS_JSON",
                                  "PI_SESSION_DIR", "PI_PACKAGE_DIR", "PI_OFFLINE"}) {
           if (!getEnv(name).empty()) names.push_back(name);
         }
         return names;
       }()) {
    envNames.push(item);
  }
  report.set("piEnvironmentVariables", std::move(envNames));
  report.set("environment", std::move(env));
  Json settings = Json::object();
  auto includeSettings = [&](const std::string& label, const fs::path& path) {
    std::string text;
    if (!readTextFile(path, &text) || trimAscii(text).empty()) return;
    std::string parseError;
    Json parsed = Json::parse(text, &parseError);
    if (!parseError.empty()) {
      Json info = Json::object();
      info.set("parseError", parseError);
      settings.set(label, std::move(info));
      return;
    }
    redactSecrets(parsed);
    settings.set(label, std::move(parsed));
  };
  includeSettings("userConfig", piCppDir / "settings.json");
  includeSettings("projectConfig", cwd / ".pi-cpp" / "settings.json");
  report.set("settings", std::move(settings));
  Json providers = Json::array();
  AuthStore authStore(agentDirPath / "auth.json", fs::path());
  std::vector<std::string> providerIds;
  std::string authError;
  if (authStore.listProviders(&providerIds, &authError)) {
    for (const auto& id : providerIds) providers.push(id);
  }
  report.set("credentialProviders", std::move(providers));
  if (!authError.empty()) report.set("credentialError", authError);
  Json mcpFiles = Json::array();
  for (const fs::path& path : {agentDirPath / "mcp.json", cwd / ".pi-cpp" / "mcp.json"}) {
    std::error_code existsEc;
    if (fs::is_regular_file(path, existsEc) && !existsEc) mcpFiles.push(path.string());
  }
  report.set("mcpFiles", std::move(mcpFiles));

  // Upstream parity (core/bug-report.ts): include recent crash records from
  // the agent-dir crash log, redacted through the same secret filter.
  Json crashes = Json::array();
  for (const fs::path& path : {agentDirPath / "crashes.json"}) {
    std::string text;
    if (!readTextFile(path, &text) || trimAscii(text).empty()) continue;
    std::string parseError;
    Json parsed = Json::parse(text, &parseError);
    if (!parseError.empty() || !parsed.isArray()) {
      // Line-style records appended by the signal handler: recover each
      // embedded {...} object.
      for (size_t start = text.find('{'); start != std::string::npos;
           start = text.find('{', start + 1)) {
        const size_t end = text.find('}', start);
        if (end == std::string::npos) break;
        const std::string candidate = text.substr(start, end - start + 1);
        Json item = Json::parse(candidate, &parseError);
        if (!parseError.empty() || !item.isObject()) continue;
        redactSecrets(item);
        crashes.push(std::move(item));
      }
      continue;
    }
    for (auto& item : parsed.asArray()) {
      redactSecrets(item);
      crashes.push(item);
    }
  }
  report.set("crashes", std::move(crashes));

  const std::string jsonText = report.dump();
  const std::string markdown =
      "# pi-cpp bug report\n\n"
      "```json\n" + report.dump() + "\n```\n";
  const std::string content = jsonOutput ? (jsonText + "\n") : markdown;
  result.ok = true;
  result.content = content;
  if (!outputPath.empty()) {
    fs::path target = outputPath;
    if (target.is_relative()) target = cwd / target;
    target = fs::absolute(target, ec).lexically_normal();
    std::string error;
    if (!writeFileText(target, content, &error)) {
      result.ok = false;
      result.error = error;
      return result;
    }
    result.path = target.string();
  }
  return result;
}

BugReportResult buildBugReportArchive(const std::string& hint, const std::string& cwdArg,
                                      const std::string& agentDir, const std::string& outputPath,
                                      const std::string& summary, const std::string& transcript) {
  BugReportResult result;
  std::error_code ec;
  fs::path cwd = cwdArg.empty() ? fs::current_path(ec) : fs::path(cwdArg);
  if (cwd.is_relative()) cwd = fs::current_path(ec) / cwd;
  cwd = fs::absolute(cwd, ec).lexically_normal();

  BugReportResult report = buildBugReport(hint, cwd.string(), agentDir, "", true);
  if (!report.ok) {
    result.error = report.error.empty() ? "failed to build the bug report metadata" : report.error;
    return result;
  }

  pi::runtime::ZipWriter archive;
  std::string error;
  if (!archive.addFile("bug-report.json", report.content, &error)) {
    result.error = error;
    return result;
  }
  if (!summary.empty() && !archive.addFile("summary.md", summary, &error)) {
    result.error = error;
    return result;
  }
  if (!transcript.empty() && !archive.addFile("session.jsonl", transcript, &error)) {
    result.error = error;
    return result;
  }

  fs::path target = outputPath.empty() ? fs::path() : fs::path(outputPath);
  if (target.empty()) {
    const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    target = cwd / ("pi-cpp-bug-report-" + std::to_string(stamp) + ".zip");
  } else if (target.is_relative()) {
    target = cwd / target;
  }
  target = fs::absolute(target, ec).lexically_normal();
  if (!archive.write(target.string(), &error)) {
    result.error = error;
    return result;
  }
  result.ok = true;
  result.path = target.string();
  result.content = report.content;
  return result;
}

int runBugCli(int argc, char** argv) {
  bool jsonOutput = false;
  bool help = false;
  std::string outputPath;
  std::string agentDir;
  std::string cwdArg;
  std::string message;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") help = true;
    else if (arg == "--json") jsonOutput = true;
    else if (arg == "--output" || arg == "-o") {
      if (i + 1 >= argc) {
        std::cerr << "pi-cpp: missing value for " << arg << "\n";
        return 2;
      }
      outputPath = argv[++i];
    } else if (arg == "--agent-dir") {
      if (i + 1 >= argc) return 2;
      agentDir = argv[++i];
    } else if (arg == "--cwd") {
      if (i + 1 >= argc) return 2;
      cwdArg = argv[++i];
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "pi-cpp: unknown bug option: " << arg << "\n";
      return 2;
    } else {
      if (!message.empty()) message += " ";
      message += arg;
    }
  }
  if (help) {
    std::cout << kBugHelp;
    return 0;
  }
  const BugReportResult result =
      buildBugReport(message, cwdArg, agentDir, outputPath, jsonOutput);
  if (!result.ok) {
    std::cerr << "pi-cpp: " << result.error << "\n";
    return 1;
  }
  if (!result.path.empty()) {
    std::cout << result.path << "\n";
  } else {
    std::cout << result.content;
  }
  return 0;
}

int runUsageCli(int argc, char** argv) {
  CommonCliArgs args;
  std::string error;
  if (!parseCommonArgs(argc, argv, &args, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  if (args.help) {
    std::cout << kUsageHelp;
    return 0;
  }
  if (!args.since.empty() && !parseDurationMs(args.since, nullptr)) {
    std::cerr << "pi-cpp: invalid --since duration: " << args.since << "\n";
    return 2;
  }
  SessionScope scope;
  if (!resolveSessionScope(args, &scope, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 2;
  }
  const auto sessions = collectSessions(args, scope, args.since);
  const StatsReport report = computeStats(sessions);
  Json out = statsReportToJson(report, args.all);
  out.set("quotaAvailable", false);
  out.set("quotaNote",
          "Offline usage only; provider subscription quota endpoints are not queried.");
  // Aggregate by provider from byModel.
  std::map<std::string, AggregateBucket> providerBuckets;
  for (const auto& item : report.byModel) {
    const size_t slash = item.first.find('/');
    const std::string provider =
        slash == std::string::npos ? std::string("(unknown)") : item.first.substr(0, slash);
    auto& bucket = providerBuckets[provider];
    bucket.assistantTurns += item.second.assistantTurns;
    bucket.stats.input += item.second.stats.input;
    bucket.stats.output += item.second.stats.output;
    bucket.stats.cacheRead += item.second.stats.cacheRead;
    bucket.stats.cacheWrite += item.second.stats.cacheWrite;
    bucket.stats.totalTokens += item.second.stats.totalTokens;
    bucket.stats.cost += item.second.stats.cost;
  }
  Json byProvider = Json::array();
  for (const auto& item : providerBuckets) {
    Json row = Json::object();
    row.set("provider", item.first);
    row.set("assistantTurns", item.second.assistantTurns);
    Json stats = statsToJson(item.second.stats);
    for (const auto& kv : stats.asObject()) row.set(kv.first, kv.second);
    byProvider.push(std::move(row));
  }
  out.set("byProvider", std::move(byProvider));
  if (args.json) {
    std::cout << out.dump() << "\n";
    return 0;
  }
  std::cout << "Usage scope: " << (args.all ? "all projects" : "current project") << "\n";
  std::cout << "Sessions: " << report.sessions << "\n";
  std::cout << "Assistant turns: " << report.assistantTurns << "\n";
  std::cout << "Total tokens: " << report.totals.totalTokens << "\n";
  char costLine[64];
  std::snprintf(costLine, sizeof(costLine), "Cost: $%.4f", report.totals.cost);
  std::cout << costLine << "\n";
  if (!providerBuckets.empty()) {
    std::cout << "\nBy provider:\n";
    for (const auto& item : providerBuckets) {
      char line[256];
      std::snprintf(line, sizeof(line), "  %-30s  %4d turns  %10lld tokens  $%.4f\n",
                    item.first.c_str(), item.second.assistantTurns,
                    static_cast<long long>(item.second.stats.totalTokens),
                    item.second.stats.cost);
      std::cout << line;
    }
  }
  std::cout << "Note: offline local usage only; subscription quota is not queried.\n";
  return 0;
}

int runUpdateCli(int argc, char** argv) {
  bool dryRun = false;
  bool jsonOutput = false;
  bool force = false;
  bool help = false;
  std::vector<std::string> rest;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") help = true;
    else if (arg == "--dry-run") dryRun = true;
    else if (arg == "--json") jsonOutput = true;
    else if (arg == "--force") force = true;
    else rest.push_back(arg);
  }
  if (help) {
    std::cout << kUpdateHelp;
    return 0;
  }
  std::string target = rest.empty() ? "self" : rest.front();
  std::vector<std::string> extra;
  if (!rest.empty()) extra.assign(rest.begin() + 1, rest.end());
  auto runSelf = [&]() -> int {
    std::string command = trimAscii(getEnv("PI_SELF_UPDATE_COMMAND"));
    if (command.empty()) command = readSettingsCommand("selfUpdateCommand");
    if (command.empty()) {
      const std::string message =
          "Self-update is not configured. Set PI_SELF_UPDATE_COMMAND or settings "
          "selfUpdateCommand (argv array or whitespace-separated command).";
      if (jsonOutput) {
        Json out = Json::object();
        out.set("target", "self");
        out.set("updated", false);
        out.set("message", message);
        std::cout << out.dump() << "\n";
      } else {
        std::cerr << "pi-cpp: " << message << "\n";
      }
      return 1;
    }
    auto replaceAll = [](std::string value, const std::string& from, const std::string& to) {
      size_t pos = 0;
      while ((pos = value.find(from, pos)) != std::string::npos) {
        value.replace(pos, from.size(), to);
        pos += to.size();
      }
      return value;
    };
    command = replaceAll(command, "{packageName}", "pi-cpp");
    command = replaceAll(command, "{version}", "latest");
    command = replaceAll(command, "{installSpec}", "pi-cpp@latest");
    if (dryRun) {
      if (jsonOutput) {
        Json out = Json::object();
        out.set("target", "self");
        out.set("dryRun", true);
        out.set("command", command);
        std::cout << out.dump() << "\n";
      } else {
        std::cout << command << "\n";
      }
      return 0;
    }
    const int status = std::system(command.c_str());
    if (status != 0) {
      std::cerr << "pi-cpp: self-update command failed\n";
      return 1;
    }
    if (jsonOutput) {
      Json out = Json::object();
      out.set("target", "self");
      out.set("updated", true);
      out.set("command", command);
      std::cout << out.dump() << "\n";
    } else {
      std::cout << "Self-update command completed.\n";
    }
    return 0;
  };
  auto runModels = [&]() -> int {
    std::string command = trimAscii(getEnv("PI_MODELS_UPDATE_COMMAND"));
    if (command.empty()) command = readSettingsCommand("modelsUpdateCommand");
    std::string modelsAgentDir;
    std::string modelsCwd;
    bool modelsJson = jsonOutput;
    for (size_t i = 0; i < extra.size(); ++i) {
      if (extra[i] == "--agent-dir" && i + 1 < extra.size()) {
        modelsAgentDir = extra[++i];
      } else if (extra[i] == "--cwd" && i + 1 < extra.size()) {
        modelsCwd = extra[++i];
      }
    }
    if (!command.empty()) {
      if (dryRun) {
        if (modelsJson) {
          Json out = Json::object();
          out.set("target", "models");
          out.set("dryRun", true);
          out.set("command", command);
          std::cout << out.dump() << "\n";
        } else {
          std::cout << command << "\n";
        }
        return 0;
      }
      const int status = std::system(command.c_str());
      if (status != 0) {
        std::cerr << "pi-cpp: models update command failed\n";
        return 1;
      }
      if (!modelsJson) std::cout << "Model catalog update command completed.\n";
      return 0;
    }
    if (dryRun) {
      if (modelsJson) {
        Json out = Json::object();
        out.set("target", "models");
        out.set("dryRun", true);
        out.set("message", "Refresh model catalogs from pi.dev for configured built-in providers");
        std::cout << out.dump() << "\n";
      } else {
        std::cout << "Refresh model catalogs from pi.dev for configured built-in providers\n";
      }
      return 0;
    }
    const ModelCatalogRefreshResult refresh =
        refreshModelCatalogs(modelsAgentDir, modelsCwd, 15000);
    if (!refresh.ok) {
      if (modelsJson) {
        Json out = Json::object();
        out.set("target", "models");
        out.set("updated", false);
        out.set("error", refresh.error);
        Json errors = Json::object();
        for (const auto& item : refresh.errors) errors.set(item.first, item.second);
        out.set("errors", std::move(errors));
        std::cout << out.dump() << "\n";
      } else {
        std::cerr << "pi-cpp: " << refresh.error << "\n";
      }
      return 1;
    }
    if (modelsJson) {
      Json out = Json::object();
      out.set("target", "models");
      out.set("updated", true);
      out.set("refreshed", refresh.refreshed);
      out.set("message", "Model catalogs refreshed");
      std::cout << out.dump() << "\n";
    } else {
      std::cout << "Model catalogs refreshed (" << refresh.refreshed << " providers)\n";
    }
    return 0;
  };
  auto runPackages = [&](const std::string& packageName) -> int {
    std::vector<std::string> storage = {"pi-cpp", "packages", "update"};
    if (!packageName.empty()) storage.push_back(packageName);
    if (force) storage.push_back("--force");
    for (const auto& value : extra) {
      if (value == "--json" || value == "--scope" || value == "--agent-dir" ||
          value == "--cwd" || value == "--approve" || value == "--no-approve") {
        storage.push_back(value);
      }
    }
    // Preserve --scope value / paths appearing in extra after flags.
    for (size_t i = 0; i < extra.size(); ++i) {
      if (extra[i] == "--scope" || extra[i] == "--agent-dir" || extra[i] == "--cwd") {
        if (i + 1 < extra.size()) {
          storage.push_back(extra[i]);
          storage.push_back(extra[i + 1]);
          ++i;
        }
      }
    }
    std::vector<std::vector<char>> buffers;
    std::vector<char*> pointers;
    for (auto& text : storage) {
      buffers.emplace_back(text.begin(), text.end());
      buffers.back().push_back('\0');
      pointers.push_back(buffers.back().data());
    }
    return runPackagesCli(static_cast<int>(pointers.size()), pointers.data());
  };
  if (target == "all") {
    int status = 0;
    const bool hasSelf = !trimAscii(getEnv("PI_SELF_UPDATE_COMMAND")).empty() ||
                         !readSettingsCommand("selfUpdateCommand").empty();
    if (hasSelf) status = runSelf() != 0 ? status : status;
    if (runModels() != 0) status = 1;
    if (runPackages("") != 0) status = 1;
    return status;
  }
  if (target == "self" || target == "pi") return runSelf();
  if (target == "models") return runModels();
  if (target == "packages") return runPackages("");
  if (target == "plugins") return runPackages("");
  return runPackages(target);
}

}  // namespace pi::runtime::detail
