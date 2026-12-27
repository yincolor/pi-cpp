#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pi::runtime::detail {

struct SessionFileInfo {
  std::filesystem::path path;
  std::string id;
  std::string cwd;
  std::string timestamp;
  int64_t mtimeMs = 0;
};

enum class SessionLookupKind { NotFound, Path, Local, Global };

struct SessionLookup {
  SessionLookupKind kind = SessionLookupKind::NotFound;
  std::filesystem::path path;
  std::string cwd;
  std::string arg;
};

bool validateSessionId(const std::string& id, std::string* error);
std::string sanitizeSessionTimestamp(const std::string& timestamp);
bool readSessionFileHeader(const std::filesystem::path& path, std::string* id, std::string* cwd,
                           std::string* timestamp, std::string* error);
std::vector<SessionFileInfo> listSessionsInDir(const std::filesystem::path& dir);
std::vector<SessionFileInfo> listSessions(const std::string& cwd, const std::string& sessionDir,
                                          const std::string& sessionConfigDir);
std::vector<SessionFileInfo> listAllSessions(const std::string& cwd, const std::string& sessionDir,
                                             const std::string& sessionConfigDir);
SessionLookup resolveSessionArgument(const std::string& arg, const std::string& cwd,
                                     const std::string& sessionDir,
                                     const std::string& sessionConfigDir);
bool forkSessionFile(const std::filesystem::path& sourcePath, const std::string& targetCwd,
                     const std::string& sessionDir, const std::string& sessionConfigDir,
                     const std::optional<std::string>& requestedId,
                     std::filesystem::path* outPath, std::string* outId, std::string* error);

}  // namespace pi::runtime::detail
