#include "pi/runtime/trust.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

#include "pi/ai/json.hpp"

namespace pi::runtime {

namespace {

namespace fs = std::filesystem;
using pi::ai::Json;

std::string readText(const fs::path& path, bool* missing, std::string* error) {
  if (missing) *missing = false;
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    if (ec) {
      if (error) *error = "cannot access " + path.string() + ": " + ec.message();
      return {};
    }
    if (missing) *missing = true;
    return {};
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    if (error) *error = "cannot open " + path.string();
    return {};
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  std::string text = buffer.str();
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  return text;
}

bool readTrustObject(const fs::path& path, std::map<std::string, std::optional<bool>>* out,
                     std::string* error) {
  out->clear();
  bool missing = false;
  const std::string text = readText(path, &missing, error);
  if (missing) return true;
  if (error && !error->empty()) return false;
  std::string trimmed = text;
  const size_t start = trimmed.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) return true;
  std::string parseError;
  Json parsed = Json::parse(trimmed, &parseError);
  if (!parseError.empty()) {
    if (error) *error = "Failed to read trust store " + path.string() + ": " + parseError;
    return false;
  }
  if (!parsed.isObject()) {
    if (error) *error = "Invalid trust store " + path.string() + ": expected an object";
    return false;
  }
  for (const auto& kv : parsed.asObject()) {
    if (kv.second.isBool()) {
      (*out)[kv.first] = kv.second.asBool();
    } else if (kv.second.isNull()) {
      (*out)[kv.first] = std::nullopt;
    } else {
      if (error) {
        *error = "Invalid trust store " + path.string() + ": value for \"" + kv.first +
                 "\" must be true, false, or null";
      }
      return false;
    }
  }
  return true;
}

bool writeTrustObject(const fs::path& path, const std::map<std::string, std::optional<bool>>& data,
                      std::string* error) {
  std::error_code ec;
  const fs::path parent = path.parent_path();
  if (!parent.empty()) {
    fs::create_directories(parent, ec);
    if (ec) {
      if (error) *error = "cannot create directory " + parent.string() + ": " + ec.message();
      return false;
    }
  }
  Json root = Json::object();
  for (const auto& kv : data) {
    if (!kv.second.has_value()) root.set(kv.first, nullptr);
    else root.set(kv.first, *kv.second);
  }
  const std::string text = root.dump() + "\n";
  const fs::path temp = path.string() + ".tmp";
  {
    std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
    if (!stream) {
      if (error) *error = "cannot write " + path.string();
      return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream) {
      if (error) *error = "failed writing " + path.string();
      return false;
    }
  }
  fs::rename(temp, path, ec);
  if (ec) {
    std::error_code removeEc;
    fs::remove(path, removeEc);
    ec.clear();
    fs::rename(temp, path, ec);
    if (ec) {
      std::error_code ignore;
      fs::remove(temp, ignore);
      if (error) *error = "cannot replace " + path.string() + ": " + ec.message();
      return false;
    }
  }
  return true;
}

class TrustLock {
 public:
  explicit TrustLock(fs::path lockPath) : lockPath_(std::move(lockPath)) {}
  ~TrustLock() {
    if (locked_) {
      std::error_code ec;
      fs::remove_all(lockPath_, ec);
    }
  }
  bool acquire(std::string* error) {
    std::error_code ec;
    const fs::path parent = lockPath_.parent_path();
    if (!parent.empty()) {
      fs::create_directories(parent, ec);
      if (ec) {
        if (error) *error = "cannot create lock directory: " + ec.message();
        return false;
      }
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (true) {
      std::error_code createEc;
      if (fs::create_directory(lockPath_, createEc)) {
        locked_ = true;
        return true;
      }
      if (createEc) {
        if (error) *error = "cannot acquire trust lock: " + createEc.message();
        return false;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (error) *error = "timed out waiting for trust lock";
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

 private:
  fs::path lockPath_;
  bool locked_ = false;
};

[[maybe_unused]] std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool pathsEqual(const std::string& a, const std::string& b) {
#ifdef _WIN32
  return lowerAscii(a) == lowerAscii(b);
#else
  return a == b;
#endif
}

}  // namespace

std::string canonicalizeTrustPath(const fs::path& path) {
  std::error_code ec;
  fs::path absolute = fs::absolute(path, ec);
  if (ec) absolute = path;
  fs::path canonical = fs::weakly_canonical(absolute, ec);
  if (ec) canonical = absolute.lexically_normal();
  std::string result = canonical.string();
  while (result.size() > 1 && (result.back() == '/' || result.back() == '\\')) result.pop_back();
  return result;
}

bool hasTrustRequiringProjectResources(const std::filesystem::path& cwd) {
  const fs::path root = fs::path(canonicalizeTrustPath(cwd));
  const char* names[] = {"settings.json", "mcp.json", "packages.json", "packages",
                         "extensions", "skills", "prompts", "SYSTEM.md", "APPEND_SYSTEM.md"};
  for (const char* dir : {".pi", ".pi-cpp"}) {
    for (const char* name : names) {
      std::error_code ec;
      if (fs::exists(root / dir / name, ec) && !ec) return true;
    }
  }
  std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
  if (home.empty()) home = std::getenv("USERPROFILE") ? std::getenv("USERPROFILE") : "";
  std::string userAgentsSkills;
  if (!home.empty()) {
    userAgentsSkills = canonicalizeTrustPath(fs::path(home) / ".agents" / "skills");
  }
  fs::path current = root;
  while (true) {
    const fs::path candidate = current / ".agents" / "skills";
    std::error_code ec;
    if (fs::exists(candidate, ec) && !ec) {
      const std::string canonical = canonicalizeTrustPath(candidate);
      if (userAgentsSkills.empty() || !pathsEqual(canonical, userAgentsSkills)) return true;
    }
    const fs::path parent = current.parent_path();
    if (parent == current) break;
    current = parent;
  }
  return false;
}

std::optional<std::string> projectTrustParentPath(const std::string& cwd) {
  const std::string trustPath = canonicalizeTrustPath(cwd);
  const fs::path parent = fs::path(trustPath).parent_path();
  if (parent.empty() || parent == fs::path(trustPath)) return std::nullopt;
  std::string value = canonicalizeTrustPath(parent);
  if (value == trustPath) return std::nullopt;
  return value;
}

std::vector<ProjectTrustOption> projectTrustOptions(const std::string& cwd,
                                                    bool includeSessionOnly) {
  const std::string trustPath = canonicalizeTrustPath(cwd);
  std::vector<ProjectTrustOption> options;
  ProjectTrustOption trust;
  trust.label = "Trust";
  trust.trusted = true;
  trust.updates.push_back({trustPath, true});
  trust.savedPath = trustPath;
  options.push_back(std::move(trust));
  if (const auto parent = projectTrustParentPath(cwd)) {
    ProjectTrustOption parentOption;
    parentOption.label = "Trust parent folder (" + *parent + ")";
    parentOption.trusted = true;
    parentOption.updates.push_back({*parent, true});
    parentOption.updates.push_back({trustPath, std::nullopt});
    parentOption.savedPath = *parent;
    options.push_back(std::move(parentOption));
  }
  if (includeSessionOnly) {
    ProjectTrustOption trustSession;
    trustSession.label = "Trust (this session only)";
    trustSession.trusted = true;
    options.push_back(std::move(trustSession));
  }
  ProjectTrustOption reject;
  reject.label = "Do not trust";
  reject.trusted = false;
  reject.updates.push_back({trustPath, false});
  reject.savedPath = trustPath;
  options.push_back(std::move(reject));
  if (includeSessionOnly) {
    ProjectTrustOption rejectSession;
    rejectSession.label = "Do not trust (this session only)";
    rejectSession.trusted = false;
    options.push_back(std::move(rejectSession));
  }
  return options;
}

ProjectTrustStore::ProjectTrustStore(std::filesystem::path agentDir)
    : path_(std::move(agentDir) / "trust.json") {}

std::optional<ProjectTrustEntry> ProjectTrustStore::getEntry(const std::filesystem::path& cwd,
                                                             std::string* error) const {
  TrustLock lock(path_.string() + ".lock");
  if (!lock.acquire(error)) return std::nullopt;
  std::map<std::string, std::optional<bool>> data;
  if (!readTrustObject(path_, &data, error)) return std::nullopt;
  std::string current = canonicalizeTrustPath(cwd);
  while (true) {
    for (const auto& kv : data) {
      if (pathsEqual(kv.first, current) && kv.second.has_value()) {
        ProjectTrustEntry entry;
        entry.path = kv.first;
        entry.decision = *kv.second;
        return entry;
      }
    }
    const fs::path fsCurrent(current);
    const fs::path parent = fsCurrent.parent_path();
    if (parent == fsCurrent || parent.empty()) break;
    const std::string next = canonicalizeTrustPath(parent);
    if (next == current) break;
    current = next;
  }
  return std::nullopt;
}

std::optional<bool> ProjectTrustStore::get(const std::filesystem::path& cwd,
                                           std::string* error) const {
  const auto entry = getEntry(cwd, error);
  if (!entry) return std::nullopt;
  return entry->decision;
}

bool ProjectTrustStore::set(const std::filesystem::path& cwd, std::optional<bool> decision,
                            std::string* error) const {
  return setMany({{canonicalizeTrustPath(cwd), decision}}, error);
}

bool ProjectTrustStore::setMany(const std::vector<ProjectTrustUpdate>& updates,
                                std::string* error) const {
  TrustLock lock(path_.string() + ".lock");
  if (!lock.acquire(error)) return false;
  std::map<std::string, std::optional<bool>> data;
  if (!readTrustObject(path_, &data, error)) return false;
  for (const auto& update : updates) {
    const std::string key = canonicalizeTrustPath(update.path);
    for (auto it = data.begin(); it != data.end();) {
      if (pathsEqual(it->first, key)) it = data.erase(it);
      else ++it;
    }
    if (update.decision.has_value()) data[key] = update.decision;
  }
  return writeTrustObject(path_, data, error);
}

}  // namespace pi::runtime
