#include "session_resolve.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "pi/session/session.hpp"

namespace pi::runtime::detail {

namespace fs = std::filesystem;

namespace {

std::string stripBom(std::string value) {
  if (value.size() >= 3 && static_cast<unsigned char>(value[0]) == 0xEF &&
      static_cast<unsigned char>(value[1]) == 0xBB &&
      static_cast<unsigned char>(value[2]) == 0xBF) {
    value.erase(0, 3);
  }
  return value;
}

std::string expandHome(const std::string& value) {
  if (value == "~" || value.rfind("~/", 0) == 0 || value.rfind("~\\", 0) == 0) {
    const char* home = std::getenv("HOME");
    if (!home || !*home) home = std::getenv("USERPROFILE");
    if (home && *home) return std::string(home) + value.substr(1);
  }
  return value;
}

std::string normalizedPathString(const fs::path& path) {
  std::error_code ec;
  fs::path resolved = fs::weakly_canonical(path, ec);
  if (ec) resolved = fs::absolute(path, ec);
  if (ec) resolved = path;
  return resolved.lexically_normal().generic_string();
}

bool endsWith(const std::string& value, const std::string& suffix) {
  return value.size() >= suffix.size() &&
         value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

int64_t fileMtimeMs(const fs::path& path) {
  std::error_code ec;
  auto time = fs::last_write_time(path, ec);
  if (ec) return 0;
  return std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count();
}

void sortRecentFirst(std::vector<SessionFileInfo>& sessions) {
  std::stable_sort(sessions.begin(), sessions.end(),
                   [](const SessionFileInfo& a, const SessionFileInfo& b) {
                     return a.mtimeMs > b.mtimeMs;
                   });
}

}  // namespace

bool validateSessionId(const std::string& id, std::string* error) {
  if (id.empty()) {
    if (error) *error = "Session IDs must not be empty";
    return false;
  }
  auto isAlnum = [](unsigned char c) { return std::isalnum(c) != 0; };
  if (!isAlnum(static_cast<unsigned char>(id.front())) ||
      !isAlnum(static_cast<unsigned char>(id.back()))) {
    if (error) *error = "Session IDs must start and end with a letter or number";
    return false;
  }
  for (unsigned char c : id) {
    if (!std::isalnum(c) && c != '.' && c != '_' && c != '-') {
      if (error) {
        *error = "Session IDs may only contain letters, numbers, '.', '_', and '-'";
      }
      return false;
    }
  }
  return true;
}

std::string sanitizeSessionTimestamp(const std::string& timestamp) {
  std::string out = timestamp;
  for (char& c : out) {
    if (c == ':' || c == '.') c = '-';
  }
  return out;
}

bool readSessionFileHeader(const fs::path& path, std::string* id, std::string* cwd,
                           std::string* timestamp, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open session file: " + path.string();
    return false;
  }
  std::string line;
  if (!std::getline(in, line)) {
    if (error) *error = "session file is empty: " + path.string();
    return false;
  }
  if (!line.empty() && line.back() == '\r') line.pop_back();
  line = stripBom(line);
  std::string parseError;
  pi::ai::Json parsed = pi::ai::Json::parse(line, &parseError);
  if (!parseError.empty() || !parsed.isObject() || parsed.stringOr("type") != "session") {
    if (error) *error = "session file has no valid header: " + path.string();
    return false;
  }
  std::string parsedId = parsed.stringOr("id");
  if (parsedId.empty()) {
    if (error) *error = "session header missing id: " + path.string();
    return false;
  }
  if (id) *id = parsedId;
  if (cwd) *cwd = parsed.stringOr("cwd");
  if (timestamp) *timestamp = parsed.stringOr("timestamp");
  return true;
}

std::vector<SessionFileInfo> listSessionsInDir(const fs::path& dir) {
  std::vector<SessionFileInfo> out;
  std::error_code ec;
  if (!fs::is_directory(dir, ec) || ec) return out;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (ec) break;
    if (!entry.is_regular_file(ec) || ec) continue;
    const std::string filename = entry.path().filename().string();
    if (!endsWith(filename, ".jsonl")) continue;
    std::string id, cwd, timestamp, error;
    if (!readSessionFileHeader(entry.path(), &id, &cwd, &timestamp, &error)) continue;
    SessionFileInfo info;
    info.path = fs::absolute(entry.path(), ec);
    if (ec) info.path = entry.path();
    info.id = id;
    info.cwd = cwd;
    info.timestamp = timestamp;
    info.mtimeMs = fileMtimeMs(entry.path());
    out.push_back(std::move(info));
  }
  sortRecentFirst(out);
  return out;
}

std::vector<SessionFileInfo> listSessions(const std::string& cwd, const std::string& sessionDir,
                                          const std::string& sessionConfigDir) {
  const fs::path defaultDir = pi::session::defaultSessionDir(cwd, sessionConfigDir);
  fs::path dir = sessionDir.empty() ? defaultDir : fs::path(sessionDir);
  std::vector<SessionFileInfo> sessions = listSessionsInDir(dir);
  bool filterCwd = false;
  if (!sessionDir.empty()) {
    filterCwd = normalizedPathString(dir) != normalizedPathString(defaultDir);
  }
  if (!filterCwd) return sessions;
  const std::string resolvedCwd = normalizedPathString(cwd);
  std::vector<SessionFileInfo> filtered;
  for (auto& session : sessions) {
    if (!session.cwd.empty() && normalizedPathString(session.cwd) == resolvedCwd) {
      filtered.push_back(std::move(session));
    }
  }
  return filtered;
}

std::vector<SessionFileInfo> listAllSessions(const std::string& cwd, const std::string& sessionDir,
                                             const std::string& sessionConfigDir) {
  if (!sessionDir.empty()) return listSessionsInDir(fs::path(sessionDir));
  const fs::path root = pi::session::defaultSessionDir(cwd, sessionConfigDir).parent_path();
  std::vector<SessionFileInfo> out;
  std::error_code ec;
  if (!fs::is_directory(root, ec) || ec) return out;
  for (const auto& entry : fs::directory_iterator(root, ec)) {
    if (ec) break;
    std::error_code typeEc;
    if (!entry.is_directory(typeEc) || typeEc) continue;
    auto sessions = listSessionsInDir(entry.path());
    out.insert(out.end(), std::make_move_iterator(sessions.begin()),
               std::make_move_iterator(sessions.end()));
  }
  sortRecentFirst(out);
  return out;
}

SessionLookup resolveSessionArgument(const std::string& arg, const std::string& cwd,
                                     const std::string& sessionDir,
                                     const std::string& sessionConfigDir) {
  SessionLookup lookup;
  lookup.arg = arg;
  if (arg.empty()) return lookup;
  if (arg.find('/') != std::string::npos || arg.find('\\') != std::string::npos ||
      endsWith(arg, ".jsonl")) {
    lookup.kind = SessionLookupKind::Path;
    fs::path path(expandHome(arg));
    if (path.is_relative()) path = fs::path(cwd) / path;
    std::error_code ec;
    fs::path absolute = fs::absolute(path, ec);
    if (ec) absolute = path;
    lookup.path = absolute.lexically_normal();
    std::string id, cwdValue, timestamp;
    if (readSessionFileHeader(lookup.path, &id, &cwdValue, &timestamp, nullptr)) {
      lookup.cwd = cwdValue;
    }
    return lookup;
  }

  const auto localSessions = listSessions(cwd, sessionDir, sessionConfigDir);
  for (const auto& session : localSessions) {
    if (session.id == arg) {
      lookup.kind = SessionLookupKind::Local;
      lookup.path = session.path;
      lookup.cwd = session.cwd;
      return lookup;
    }
  }
  for (const auto& session : localSessions) {
    if (session.id.rfind(arg, 0) == 0) {
      lookup.kind = SessionLookupKind::Local;
      lookup.path = session.path;
      lookup.cwd = session.cwd;
      return lookup;
    }
  }

  const auto allSessions = listAllSessions(cwd, sessionDir, sessionConfigDir);
  for (const auto& session : allSessions) {
    if (session.id == arg) {
      lookup.kind = SessionLookupKind::Global;
      lookup.path = session.path;
      lookup.cwd = session.cwd;
      return lookup;
    }
  }
  for (const auto& session : allSessions) {
    if (session.id.rfind(arg, 0) == 0) {
      lookup.kind = SessionLookupKind::Global;
      lookup.path = session.path;
      lookup.cwd = session.cwd;
      return lookup;
    }
  }
  return lookup;
}

bool forkSessionFile(const fs::path& sourcePath, const std::string& targetCwd,
                     const std::string& sessionDir, const std::string& sessionConfigDir,
                     const std::optional<std::string>& requestedId, fs::path* outPath,
                     std::string* outId, std::string* error) {
  std::error_code ec;
  fs::path absoluteSource = fs::absolute(sourcePath, ec);
  if (ec) absoluteSource = sourcePath;
  absoluteSource = absoluteSource.lexically_normal();

  std::vector<pi::ai::Json> records;
  std::string readError;
  if (!pi::session::readJsonlFile(absoluteSource, records, &readError)) {
    if (error) *error = "Cannot fork: source session file is empty or invalid: " +
                        absoluteSource.string() + (readError.empty() ? "" : " (" + readError + ")");
    return false;
  }
  if (records.empty() || !records.front().isObject() ||
      records.front().stringOr("type") != "session") {
    if (error) *error = "Cannot fork: source session has no header: " + absoluteSource.string();
    return false;
  }
  pi::session::SessionHeader sourceHeader;
  if (!pi::session::SessionHeader::fromJson(records.front(), sourceHeader, error)) {
    if (error) *error = "Cannot fork: source session has no header: " + absoluteSource.string();
    return false;
  }

  std::string newId = requestedId ? *requestedId : pi::session::generateSessionId();
  if (requestedId) {
    std::string idError;
    if (!validateSessionId(newId, &idError)) {
      if (error) *error = idError;
      return false;
    }
  }
  pi::session::SessionHeader newHeader;
  newHeader.version = 3;
  newHeader.id = newId;
  newHeader.timestamp = pi::session::nowIso8601();
  newHeader.cwd = targetCwd;
  newHeader.parentSession = absoluteSource.string();

  fs::path targetDir = sessionDir.empty()
                           ? pi::session::defaultSessionDir(targetCwd, sessionConfigDir)
                           : fs::path(sessionDir);
  fs::create_directories(targetDir, ec);
  if (ec) {
    if (error) *error = "Cannot create session directory " + targetDir.string() + ": " + ec.message();
    return false;
  }
  fs::path targetPath =
      targetDir / (sanitizeSessionTimestamp(newHeader.timestamp) + "_" + newId + ".jsonl");
  if (fs::exists(targetPath, ec) && !ec) {
    if (error) *error = "Cannot fork: session file already exists: " + targetPath.string();
    return false;
  }

  std::vector<pi::ai::Json> output;
  output.reserve(records.size());
  output.push_back(newHeader.toJson());
  for (size_t i = 1; i < records.size(); ++i) {
    if (!records[i].isObject()) continue;
    if (records[i].stringOr("type") == "session") continue;
    output.push_back(records[i]);
  }
  if (!pi::session::writeJsonlFile(targetPath, output, error)) return false;
  if (outPath) *outPath = targetPath;
  if (outId) *outId = newId;
  return true;
}

}  // namespace pi::runtime::detail
