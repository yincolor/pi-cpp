#include "js_ts_transpile.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#include "pi/ai/sha256.hpp"

namespace pi::runtime::js {

namespace {
std::atomic<uint64_t> g_tempCounter{0};

bool endsWithIgnoreCase(const std::string& value, const char* suffix) {
  const size_t len = std::char_traits<char>::length(suffix);
  if (value.size() < len) return false;
  const size_t start = value.size() - len;
  for (size_t i = 0; i < len; ++i) {
    char a = value[start + i];
    char b = suffix[i];
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

void ensureCacheDir(const std::string& dir) {
  if (dir.empty()) return;
  std::error_code ec;
  const bool existed = std::filesystem::exists(dir, ec);
  std::filesystem::create_directories(dir, ec);
  if (!existed && !ec) {
    std::filesystem::permissions(
        dir, std::filesystem::perms::owner_all,
        std::filesystem::perm_options::replace, ec);
  }
}

bool readFile(const std::filesystem::path& path, std::string& content) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buf;
  buf << in.rdbuf();
  if (in.bad()) return false;
  content = buf.str();
  return true;
}

}  // namespace

TsTranspiler::TsTranspiler(std::string cache_dir) : cache_dir_(std::move(cache_dir)) {}

bool TsTranspiler::isTypeScriptPath(const std::string& filename) {
  std::filesystem::path path(filename);
  const std::string ext = path.extension().string();
  return ext == ".ts" || ext == ".mts" || ext == ".cts" || ext == ".tsx";
}

std::string TsTranspiler::cacheKeyFor(const std::string& source) const {
  // Include a format version so changing the stripper invalidates old entries.
  std::string key = "pi-ts-strip-v1";
  key.push_back('\0');
  key.append(source);
  return pi::ai::sha256Hex(key);
}

std::optional<TsTranspileOutput> TsTranspiler::transpile(const std::string& filename,
                                                         const std::string& source,
                                                         std::string* diagnostics) {
  if (diagnostics) diagnostics->clear();
  if (!isTypeScriptPath(filename)) {
    return TsTranspileOutput{source, false};
  }
  if (endsWithIgnoreCase(filename, ".d.ts")) {
    if (diagnostics) *diagnostics = filename + ": declaration files cannot be loaded";
    return std::nullopt;
  }

  std::string cache_path;
  if (!cache_dir_.empty()) {
    ensureCacheDir(cache_dir_);
    cache_path = (std::filesystem::path(cache_dir_) / (cacheKeyFor(source) + ".js")).string();
    std::string cached;
    if (readFile(cache_path, cached)) {
      return TsTranspileOutput{std::move(cached), true};
    }
  }

  std::string strip_diag;
  std::optional<std::string> stripped = pi::ts_strip::strip(source, strip_diag);
  if (!stripped) {
    if (diagnostics) *diagnostics = filename + ":" + strip_diag;
    return std::nullopt;
  }

  if (!cache_path.empty()) {
    const std::string tmp_path =
        cache_path + ".tmp." +
        std::to_string(static_cast<uint64_t>(std::chrono::steady_clock::now()
                                                 .time_since_epoch()
                                                 .count())) +
        "." + std::to_string(g_tempCounter.fetch_add(1));
    {
      std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
      if (out) {
        out.write(stripped->data(), static_cast<std::streamsize>(stripped->size()));
        out.close();
      }
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, cache_path, ec);
    if (ec) {
      // Another process may have created the cache entry concurrently, or
      // rename failed; remove temp and keep going (cache is an optimization).
      std::error_code remove_ec;
      std::filesystem::remove(tmp_path, remove_ec);
    }
  }
  return TsTranspileOutput{std::move(*stripped), false};
}

}  // namespace pi::runtime::js
