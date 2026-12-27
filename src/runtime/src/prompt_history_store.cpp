#include "prompt_history_store.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

#include "pi/ai/json.hpp"
#include "pi/session/session.hpp"

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

struct HistoryRecord {
  std::string text;
  int64_t timestamp = 0;
  std::string cwd;
};

std::string readText(const fs::path& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  *ok = true;
  std::string text = buffer.str();
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  return text;
}

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

bool parseRecords(const std::string& content, std::vector<HistoryRecord>* records,
                  std::vector<std::string>* diagnostics) {
  records->clear();
  std::istringstream stream(content);
  std::string line;
  size_t lineNumber = 0;
  while (std::getline(stream, line)) {
    ++lineNumber;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find_first_not_of(" \t") == std::string::npos) continue;
    std::string parseError;
    Json parsed = Json::parse(line, &parseError);
    if (!parseError.empty() || !parsed.isObject()) {
      if (diagnostics) {
        diagnostics->push_back("prompt-history line " + std::to_string(lineNumber) +
                               ": invalid JSON");
      }
      continue;
    }
    const std::string text = parsed.stringOr("text");
    if (text.empty()) {
      if (diagnostics) {
        diagnostics->push_back("prompt-history line " + std::to_string(lineNumber) +
                               ": missing text");
      }
      continue;
    }
    HistoryRecord record;
    record.text = text;
    record.timestamp = parsed.intOr("timestamp", 0);
    record.cwd = parsed.stringOr("cwd");
    records->push_back(std::move(record));
  }
  return true;
}

void dedupeAndTrim(std::vector<HistoryRecord>* records, size_t maxEntries) {
  std::vector<HistoryRecord> unique;
  unique.reserve(records->size());
  for (auto& record : *records) {
    unique.erase(std::remove_if(unique.begin(), unique.end(), [&](const HistoryRecord& item) {
                   return item.text == record.text;
                 }),
                 unique.end());
    unique.push_back(std::move(record));
  }
  if (maxEntries > 0 && unique.size() > maxEntries) {
    unique.erase(unique.begin(), unique.end() - static_cast<std::ptrdiff_t>(maxEntries));
  }
  *records = std::move(unique);
}

bool writeRecords(const fs::path& path, const std::vector<HistoryRecord>& records,
                  std::string* error) {
  std::error_code ec;
  if (path.has_parent_path()) {
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      if (error) *error = "cannot create directory " + path.parent_path().string();
      return false;
    }
  }
  const fs::path temp = path.string() + ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot write " + path.string();
      return false;
    }
    for (const auto& record : records) {
      Json item = Json::object();
      item.set("text", record.text);
      item.set("timestamp", record.timestamp);
      item.set("cwd", record.cwd);
      out << item.dump() << "\n";
    }
    if (!out) {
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

class HistoryLock {
 public:
  explicit HistoryLock(fs::path lockPath) : lockPath_(std::move(lockPath)) {}
  ~HistoryLock() {
    if (locked_) {
      std::error_code ec;
      fs::remove_all(lockPath_, ec);
    }
  }
  bool acquire(std::string* error) {
    std::error_code ec;
    if (lockPath_.has_parent_path()) {
      fs::create_directories(lockPath_.parent_path(), ec);
      if (ec) {
        if (error) *error = "cannot create lock directory: " + ec.message();
        return false;
      }
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (true) {
      std::error_code createEc;
      if (fs::create_directory(lockPath_, createEc)) {
        locked_ = true;
        return true;
      }
      if (createEc) {
        if (error) *error = "cannot acquire prompt history lock: " + createEc.message();
        return false;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (error) *error = "timed out waiting for prompt history lock";
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

 private:
  fs::path lockPath_;
  bool locked_ = false;
};

}  // namespace

bool loadPromptHistoryFile(const fs::path& path, pi::session::PromptHistory* history,
                           size_t maxEntries, std::vector<std::string>* diagnostics) {
  if (!history) return false;
  bool ok = false;
  const std::string content = readText(path, &ok);
  pi::session::PromptHistory loaded;
  if (ok) {
    std::vector<HistoryRecord> records;
    parseRecords(content, &records, diagnostics);
    dedupeAndTrim(&records, maxEntries);
    std::vector<pi::session::PromptHistoryEntry> entries;
    for (const auto& record : records) {
      pi::session::PromptHistoryEntry entry;
      entry.text = record.text;
      entry.timestamp = record.timestamp;
      entries.push_back(std::move(entry));
    }
    loaded.load(entries);
  }
  *history = std::move(loaded);
  return true;
}

bool appendPromptHistoryFile(const fs::path& path, const std::string& text, const std::string& cwd,
                             size_t maxEntries, std::string* error) {
  if (text.empty() || text.find_first_not_of(" \t\r\n") == std::string::npos) return true;
  HistoryLock lock(path.string() + ".lock");
  if (!lock.acquire(error)) return false;
  bool ok = false;
  std::string content = readText(path, &ok);
  std::vector<HistoryRecord> records;
  parseRecords(content, &records, nullptr);
  records.erase(std::remove_if(records.begin(), records.end(), [&](const HistoryRecord& item) {
                  return item.text == text;
                }),
                records.end());
  HistoryRecord record;
  record.text = text;
  record.timestamp = nowMs();
  record.cwd = cwd;
  records.push_back(std::move(record));
  if (maxEntries > 0 && records.size() > maxEntries) {
    records.erase(records.begin(), records.end() - static_cast<std::ptrdiff_t>(maxEntries));
  }
  return writeRecords(path, records, error);
}

}  // namespace pi::runtime::detail
