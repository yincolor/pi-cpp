#include "packages.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#include <process.h>
#endif

#ifdef PI_CPP_HAS_ZLIB
#include <zlib.h>
#endif

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::ai::Json;

namespace {

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string readTextFile(const fs::path& path, bool* ok = nullptr) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (ok) *ok = false;
    return {};
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  std::string text = buffer.str();
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    text.erase(0, 3);
  }
  if (ok) *ok = true;
  return text;
}

bool writeTextFile(const fs::path& path, const std::string& text, std::string* error) {
  std::error_code ec;
  if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
  const fs::path temp = path.string() + ".tmp";
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot write " + path.string();
      return false;
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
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
#ifdef _WIN32
  // Default ACLs on Windows.
#else
  ::chmod(path.c_str(), 0600);
#endif
  return true;
}

bool isValidPackageName(const std::string& name) {
  if (name.empty() || name.size() > 100) return false;
  if (!(std::isalnum(static_cast<unsigned char>(name[0])))) return false;
  for (char c : name) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (!(std::isalnum(uc) || c == '.' || c == '_' || c == '-')) return false;
  }
  if (name == "." || name == "..") return false;
  return true;
}

bool pathInsideRoot(const fs::path& rootCanonical, const fs::path& candidate) {
  std::error_code ec;
  const fs::path canonical = fs::weakly_canonical(candidate, ec);
  const fs::path normalized = ec ? candidate.lexically_normal() : canonical;
  const std::string rootText = rootCanonical.string();
  const std::string pathText = normalized.string();
#ifdef _WIN32
  const std::string rootLower = lowerAscii(rootText);
  const std::string pathLower = lowerAscii(pathText);
  if (pathLower == rootLower) return true;
  if (pathLower.size() <= rootLower.size()) return false;
  return pathLower.compare(0, rootLower.size(), rootLower) == 0 &&
         (pathLower[rootLower.size()] == '/' || pathLower[rootLower.size()] == '\\');
#else
  if (pathText == rootText) return true;
  if (pathText.size() <= rootText.size()) return false;
  return pathText.compare(0, rootText.size(), rootText) == 0 &&
         pathText[rootText.size()] == '/';
#endif
}

bool validateResourcePath(const fs::path& root, const std::string& raw, std::string* resolved,
                          std::string* error) {
  if (raw.empty()) {
    *error = "resource path must not be empty";
    return false;
  }
  fs::path path(raw);
  if (path.is_absolute() || raw[0] == '/' || raw[0] == '\\') {
    *error = "resource path must be relative: " + raw;
    return false;
  }
  if (raw.find('\0') != std::string::npos) {
    *error = "resource path contains NUL: " + raw;
    return false;
  }
  fs::path normalized = path.lexically_normal();
  for (const auto& part : normalized) {
    if (part == "..") {
      *error = "resource path must not contain '..': " + raw;
      return false;
    }
  }
  std::error_code ec;
  fs::path rootCanonical = fs::weakly_canonical(root, ec);
  if (ec) rootCanonical = fs::absolute(root, ec).lexically_normal();
  fs::path candidate = root / normalized;
  if (!pathInsideRoot(rootCanonical, candidate)) {
    *error = "resource path escapes package root: " + raw;
    return false;
  }
  fs::path canonical = fs::weakly_canonical(candidate, ec);
  if (ec) canonical = candidate.lexically_normal();
  *resolved = canonical.string();
  return true;
}

class StateLock {
 public:
  explicit StateLock(fs::path lockPath) : lockPath_(std::move(lockPath)) {}
  ~StateLock() {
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
        if (error) *error = "cannot create directory " + parent.string() + ": " + ec.message();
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
        if (error) *error = "cannot acquire packages lock: " + createEc.message();
        return false;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (error) *error = "timed out waiting for packages lock";
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

 private:
  fs::path lockPath_;
  bool locked_ = false;
};

bool relPathSafe(const std::string& raw, fs::path* out, std::string* error) {
  if (raw.empty()) return true;
  std::string normalized = raw;
  std::replace(normalized.begin(), normalized.end(), '\\', '/');
  if (normalized[0] == '/') {
    if (error) *error = "archive entry uses absolute path: " + raw;
    return false;
  }
  if (normalized.size() >= 2 && std::isalpha(static_cast<unsigned char>(normalized[0])) &&
      normalized[1] == ':') {
    if (error) *error = "archive entry uses absolute path: " + raw;
    return false;
  }
  fs::path result;
  size_t start = 0;
  while (start <= normalized.size()) {
    size_t slash = normalized.find('/', start);
    std::string part = slash == std::string::npos ? normalized.substr(start)
                                                   : normalized.substr(start, slash - start);
    if (!part.empty() && part != ".") {
      if (part == "..") {
        if (error) *error = "archive entry escapes destination: " + raw;
        return false;
      }
      result /= part;
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  *out = result;
  return true;
}

bool writeExtractedFile(const fs::path& destinationRoot, const fs::path& relative,
                        const uint8_t* data, size_t size, std::string* error) {
  const fs::path target = destinationRoot / relative;
  std::error_code ec;
  if (relative.empty()) return true;
  // Ensure no pre-existing symlink component redirects writes.
  fs::path current = destinationRoot;
  for (const auto& part : relative) {
    current /= part;
    std::error_code statusEc;
    const fs::file_status status = fs::symlink_status(current, statusEc);
    if (!statusEc && fs::is_symlink(status)) {
      if (error) *error = "archive entry traverses a symlink: " + relative.string();
      return false;
    }
  }
  if (target.has_parent_path()) {
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
      if (error) *error = "cannot create directory for " + relative.string() + ": " + ec.message();
      return false;
    }
  }
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (error) *error = "cannot write extracted file " + target.string();
    return false;
  }
  if (size > 0) out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
  if (!out) {
    if (error) *error = "failed writing extracted file " + target.string();
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Tar archive extraction
// ---------------------------------------------------------------------------

uint64_t parseTarNumber(const uint8_t* data, size_t length) {
  if (length > 0 && (data[0] & 0x80)) {
    uint64_t value = 0;
    for (size_t i = 1; i < length; ++i) value = (value << 8) | data[i];
    return value;
  }
  uint64_t value = 0;
  for (size_t i = 0; i < length; ++i) {
    if (data[i] == 0 || data[i] == ' ') continue;
    if (data[i] < '0' || data[i] > '7') break;
    value = (value << 3) | static_cast<uint64_t>(data[i] - '0');
  }
  return value;
}

bool isTarZeroBlock(const uint8_t* block) {
  for (size_t i = 0; i < 512; ++i) {
    if (block[i] != 0) return false;
  }
  return true;
}

bool extractTarBytes(const std::string& bytes, const fs::path& destinationRoot,
                     std::string* error) {
  size_t offset = 0;
  std::string nextName;
  while (offset + 512 <= bytes.size()) {
    const auto* header = reinterpret_cast<const uint8_t*>(bytes.data() + offset);
    if (isTarZeroBlock(header)) break;
    // Checksum: treat checksum field as spaces.
    const int storedChecksum = static_cast<int>(parseTarNumber(header + 148, 8));
    int computedChecksum = 0;
    for (size_t i = 0; i < 512; ++i) {
      computedChecksum += (i >= 148 && i < 156) ? ' ' : static_cast<unsigned char>(header[i]);
    }
    if (storedChecksum != computedChecksum) {
      if (error) *error = "invalid tar header checksum";
      return false;
    }
    const std::string nameField(reinterpret_cast<const char*>(header), 100);
    const std::string prefixField(reinterpret_cast<const char*>(header + 345), 155);
    std::string name = nameField.substr(0, nameField.find('\0'));
    if (!prefixField.empty() && prefixField[0] != '\0') {
      std::string prefix = prefixField.substr(0, prefixField.find('\0'));
      if (!prefix.empty()) name = prefix + "/" + name;
    }
    if (!nextName.empty()) {
      name = nextName;
      nextName.clear();
    }
    const uint64_t size = parseTarNumber(header + 124, 12);
    const char type = static_cast<char>(header[156]);
    offset += 512;
    if (size > bytes.size() - offset) {
      if (error) *error = "truncated tar archive";
      return false;
    }
    const std::string data = bytes.substr(offset, static_cast<size_t>(size));
    offset += static_cast<size_t>((size + 511) / 512 * 512);
    if (offset > bytes.size()) {
      if (error) *error = "truncated tar archive padding";
      return false;
    }
    if (type == 'L') {
      nextName = data.substr(0, data.find('\0'));
      continue;
    }
    if (type == 'x' || type == 'g') {
      // PAX extended headers: parse path override.
      size_t pos = 0;
      while (pos < data.size()) {
        const size_t space = data.find(' ', pos);
        if (space == std::string::npos) break;
        size_t recordLength = 0;
        try {
          recordLength = static_cast<size_t>(std::stoull(data.substr(pos, space - pos)));
        } catch (...) {
          break;
        }
        if (recordLength == 0 || pos + recordLength > data.size()) break;
        const std::string record = data.substr(space + 1, pos + recordLength - space - 1);
        const size_t equals = record.find('=');
        if (equals != std::string::npos) {
          const std::string key = record.substr(0, equals);
          std::string value = record.substr(equals + 1);
          while (!value.empty() && (value.back() == '\n' || value.back() == '\0')) value.pop_back();
          if (key == "path") {
            if (type == 'x') nextName = value;
          }
        }
        pos += recordLength;
      }
      continue;
    }
    if (type == 'K') continue;
    if (type != '0' && type != '\0' && type != '5') {
      if (error) *error = std::string("unsupported tar entry type '") + type + "' for " + name;
      return false;
    }
    fs::path relative;
    if (!relPathSafe(name, &relative, error)) return false;
    if (relative.empty()) continue;
    if (type == '5') {
      std::error_code ec;
      fs::create_directories(destinationRoot / relative, ec);
      if (ec) {
        if (error) *error = "cannot create directory " + relative.string() + ": " + ec.message();
        return false;
      }
      continue;
    }
    if (!writeExtractedFile(destinationRoot, relative,
                            reinterpret_cast<const uint8_t*>(data.data()), data.size(), error)) {
      return false;
    }
  }
  return true;
}

#ifdef PI_CPP_HAS_ZLIB
bool gunzipBytes(const fs::path& archive, std::string* out, std::string* error) {
  gzFile file = gzopen(archive.string().c_str(), "rb");
  if (!file) {
    if (error) *error = "cannot open gzip archive: " + archive.string();
    return false;
  }
  out->clear();
  char buffer[16384];
  int bytes = 0;
  while ((bytes = gzread(file, buffer, sizeof(buffer))) > 0) {
    out->append(buffer, static_cast<size_t>(bytes));
  }
  int gzError = Z_OK;
  const char* gzMessage = gzerror(file, &gzError);
  (void)gzMessage;
  gzclose(file);
  if (bytes < 0 || (gzError != Z_OK && gzError != Z_STREAM_END)) {
    if (error) *error = "failed to decompress gzip archive: " + archive.string();
    return false;
  }
  return true;
}
#endif

// ---------------------------------------------------------------------------
// Zip archive extraction
// ---------------------------------------------------------------------------

uint16_t readLe16(const std::vector<uint8_t>& data, size_t offset) {
  return static_cast<uint16_t>(data[offset] | (static_cast<uint16_t>(data[offset + 1]) << 8));
}
uint32_t readLe32(const std::vector<uint8_t>& data, size_t offset) {
  return static_cast<uint32_t>(data[offset]) | (static_cast<uint32_t>(data[offset + 1]) << 8) |
         (static_cast<uint32_t>(data[offset + 2]) << 16) |
         (static_cast<uint32_t>(data[offset + 3]) << 24);
}

bool extractZipBytes(const std::vector<uint8_t>& data, const fs::path& destinationRoot,
                     std::string* error) {
  if (data.size() < 22) {
    if (error) *error = "invalid zip archive";
    return false;
  }
  size_t eocd = std::string::npos;
  const size_t minPos = data.size() > 65557 ? data.size() - 65557 : 0;
  for (size_t pos = data.size() - 22;; --pos) {
    if (readLe32(data, pos) == 0x06054b50u) {
      eocd = pos;
      break;
    }
    if (pos == minPos) break;
  }
  if (eocd == std::string::npos) {
    if (error) *error = "invalid zip archive: end-of-central-directory not found";
    return false;
  }
  const uint16_t entryCount = readLe16(data, eocd + 10);
  const uint32_t cdSize = readLe32(data, eocd + 12);
  const uint32_t cdOffset = readLe32(data, eocd + 16);
  if (cdOffset > data.size() || cdSize > data.size() - cdOffset) {
    if (error) *error = "invalid zip archive: bad central directory";
    return false;
  }
  if (entryCount == 0xFFFF || cdOffset == 0xFFFFFFFFu) {
    if (error) *error = "zip64 archives are not supported";
    return false;
  }
  size_t pos = cdOffset;
  for (uint16_t index = 0; index < entryCount; ++index) {
    if (pos + 46 > data.size() || readLe32(data, pos) != 0x02014b50u) {
      if (error) *error = "invalid zip archive: bad central directory entry";
      return false;
    }
    const uint16_t versionMade = readLe16(data, pos + 4);
    const uint16_t flags = readLe16(data, pos + 8);
    const uint16_t method = readLe16(data, pos + 10);
    const uint32_t compressedSize = readLe32(data, pos + 20);
    const uint32_t uncompressedSize = readLe32(data, pos + 24);
    const uint16_t nameLen = readLe16(data, pos + 28);
    const uint16_t extraLen = readLe16(data, pos + 30);
    const uint16_t commentLen = readLe16(data, pos + 32);
    const uint32_t externalAttr = readLe32(data, pos + 38);
    const uint32_t localOffset = readLe32(data, pos + 42);
    if (pos + 46 + nameLen + extraLen + commentLen > data.size()) {
      if (error) *error = "invalid zip archive: truncated central directory";
      return false;
    }
    const std::string name(reinterpret_cast<const char*>(data.data() + pos + 46), nameLen);
    pos += 46 + nameLen + extraLen + commentLen;
    if (flags & 1u) {
      if (error) *error = "encrypted zip entries are not supported";
      return false;
    }
    if ((versionMade >> 8) == 3 || (versionMade >> 8) == 19) {
      const uint32_t mode = externalAttr >> 16;
      if ((mode & 0170000u) == 0120000u) {
        if (error) *error = "zip entry is a symbolic link: " + name;
        return false;
      }
    }
    if (compressedSize == 0xFFFFFFFFu || uncompressedSize == 0xFFFFFFFFu ||
        localOffset == 0xFFFFFFFFu) {
      if (error) *error = "zip64 entries are not supported";
      return false;
    }
    fs::path relative;
    if (!relPathSafe(name, &relative, error)) return false;
    if (relative.empty()) continue;
    const bool isDirectory = !name.empty() && (name.back() == '/' || name.back() == '\\');
    if (isDirectory) {
      std::error_code ec;
      fs::create_directories(destinationRoot / relative, ec);
      if (ec) {
        if (error) *error = "cannot create directory " + relative.string() + ": " + ec.message();
        return false;
      }
      continue;
    }
    if (localOffset + 30 > data.size() || readLe32(data, localOffset) != 0x04034b50u) {
      if (error) *error = "invalid zip archive: bad local header for " + name;
      return false;
    }
    const uint16_t localNameLen = readLe16(data, localOffset + 26);
    const uint16_t localExtraLen = readLe16(data, localOffset + 28);
    const size_t dataStart = static_cast<size_t>(localOffset) + 30 + localNameLen + localExtraLen;
    if (dataStart + compressedSize > data.size()) {
      if (error) *error = "invalid zip archive: truncated entry data for " + name;
      return false;
    }
    const uint8_t* compressed = data.data() + dataStart;
    std::vector<uint8_t> output;
    if (method == 0) {
      output.assign(compressed, compressed + compressedSize);
    } else if (method == 8) {
#ifdef PI_CPP_HAS_ZLIB
      output.resize(uncompressedSize);
      z_stream stream{};
      stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(compressed));
      stream.avail_in = compressedSize;
      stream.next_out = reinterpret_cast<Bytef*>(output.data());
      stream.avail_out = uncompressedSize;
      if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
        if (error) *error = "failed to initialize zip decompression";
        return false;
      }
      const int result = inflate(&stream, Z_FINISH);
      const uLong produced = stream.total_out;
      inflateEnd(&stream);
      if (result != Z_STREAM_END || produced != uncompressedSize) {
        if (error) *error = "failed to decompress zip entry " + name;
        return false;
      }
#else
      if (error) *error = "compressed zip entries require zlib support";
      return false;
#endif
    } else {
      if (error) *error = "unsupported zip compression method for " + name;
      return false;
    }
    if (!writeExtractedFile(destinationRoot, relative, output.data(), output.size(), error)) {
      return false;
    }
  }
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Manifest / state / resolution
// ---------------------------------------------------------------------------

bool parsePackageManifest(const fs::path& root, PackageManifest* out,
                          std::vector<std::string>* diagnostics, bool strictChecks) {
  auto addDiag = [&](const std::string& message) {
    if (diagnostics) diagnostics->push_back(message);
  };
  const fs::path manifestPath = root / "pi-cpp-package.json";
  std::string text;
  bool ok = false;
  text = readTextFile(manifestPath, &ok);
  if (!ok) {
    std::error_code legacyEc;
    if (fs::is_regular_file(root / "pi-package.json", legacyEc)) {
      addDiag("legacy pi-package.json is no longer supported; rename to pi-cpp-package.json");
    } else {
      addDiag("missing pi-cpp-package.json in " + root.string());
    }
    return false;
  }
  std::string parseError;
  Json manifest = Json::parse(text, &parseError);
  if (!parseError.empty() || !manifest.isObject()) {
    addDiag("invalid pi-cpp-package.json: " +
            (parseError.empty() ? std::string("expected object") : parseError));
    return false;
  }
  const std::string name = manifest.stringOr("name");
  if (name.empty() || !isValidPackageName(name)) {
    addDiag("invalid or missing package name");
    return false;
  }
  const std::string version = manifest.stringOr("version");
  if (version.empty()) {
    addDiag("missing package version");
    return false;
  }
  if (const Json* description = manifest.find("description");
      description && !description->isString()) {
    addDiag("description must be a string");
    return false;
  }
  if (const Json* license = manifest.find("license"); license && !license->isString()) {
    addDiag("license must be a string");
    return false;
  }
  PackageManifest result;
  result.name = name;
  result.version = version;
  result.description = manifest.stringOr("description");
  result.license = manifest.stringOr("license");
  result.rootPath = root;
  result.manifestPath = manifestPath;

  auto resolveList = [&](const std::string& kind, const Json& list,
                         std::vector<std::string>* target) {
    if (!list.isArray()) {
      addDiag("resources." + kind + " must be an array of paths");
      return;
    }
    for (const auto& item : list.asArray()) {
      if (!item.isString() || item.asString().empty()) {
        addDiag("resources." + kind + " entries must be non-empty strings");
        continue;
      }
      const std::string raw = item.asString();
      std::string resolved;
      std::string pathError;
      if (!validateResourcePath(root, raw, &resolved, &pathError)) {
        addDiag("resources." + kind + ": " + pathError);
        continue;
      }
      std::error_code ec;
      if (!fs::exists(resolved, ec)) {
        addDiag("resources." + kind + " path does not exist: " + raw);
        continue;
      }
      target->push_back(resolved);
    }
  };

  const Json* resources = manifest.find("resources");
  if (!resources) {
    // Auto-discover conventional directories.
    const std::pair<const char*, std::vector<std::string>*> kinds[] = {
        {"plugins", &result.plugins},
        {"skills", &result.skills},
        {"prompts", &result.prompts}};
    for (const auto& item : kinds) {
      std::error_code ec;
      const fs::path candidate = root / item.first;
      if (fs::is_directory(candidate, ec) && !ec) {
        std::string resolved;
        std::string pathError;
        if (validateResourcePath(root, item.first, &resolved, &pathError)) {
          item.second->push_back(resolved);
        } else {
          addDiag(std::string("auto-discovered ") + item.first + ": " + pathError);
        }
      }
    }
  } else if (!resources->isObject()) {
    addDiag("resources must be an object");
    return false;
  } else {
    for (const auto& kv : resources->asObject()) {
      if (kv.first == "plugins") resolveList("plugins", kv.second, &result.plugins);
      else if (kv.first == "skills") resolveList("skills", kv.second, &result.skills);
      else if (kv.first == "prompts") resolveList("prompts", kv.second, &result.prompts);
      else if (kv.first == "extensions") {
        addDiag("resources.extensions is no longer supported; use resources.plugins");
      } else {
        addDiag("unsupported resource type: " + kv.first);
      }
    }
    // Any omitted resource types in an explicit resources object are empty.
  }
  if (strictChecks && diagnostics && !diagnostics->empty()) return false;
  if (!diagnostics) {
    // No diagnostics sink: treat structural issues as failure only in strict mode.
  }
  if (out) *out = std::move(result);
  return true;
}

bool loadPackageState(const fs::path& scopeDir, PackageState* out, std::string* error,
                      std::vector<std::string>* diagnostics) {
  PackageState state;
  state.scopeDir = scopeDir;
  state.statePath = scopeDir / "packages.json";
  state.managedDir = scopeDir / "packages";
  std::string text;
  bool ok = false;
  text = readTextFile(state.statePath, &ok);
  if (!ok) {
    if (out) *out = std::move(state);
    return true;
  }
  std::string trimmed = text;
  const size_t firstNonSpace = trimmed.find_first_not_of(" \t\r\n");
  if (firstNonSpace == std::string::npos) {
    if (out) *out = std::move(state);
    return true;
  }
  std::string parseError;
  Json root = Json::parse(text, &parseError);
  if (!parseError.empty() || !root.isObject()) {
    if (error) {
      *error = "invalid packages.json at " + state.statePath.string() + ": " +
               (parseError.empty() ? std::string("expected object") : parseError);
    }
    return false;
  }
  Json extra = root;
  const Json* packages = root.find("packages");
  extra.erase("packages");
  state.extraRoot = std::move(extra);
  if (!packages) {
    if (out) *out = std::move(state);
    return true;
  }
  if (!packages->isObject()) {
    if (error) *error = "invalid packages.json: 'packages' must be an object";
    return false;
  }
  for (const auto& kv : packages->asObject()) {
    const std::string& name = kv.first;
    if (!kv.second.isObject()) {
      if (diagnostics) diagnostics->push_back("ignoring invalid package record '" + name + "'");
      continue;
    }
    const Json& entry = kv.second;
    PackageRecord record;
    record.name = name;
    record.version = entry.stringOr("version");
    record.description = entry.stringOr("description");
    record.license = entry.stringOr("license");
    record.source = entry.stringOr("source");
    record.path = entry.stringOr("path");
    record.archivePath = entry.stringOr("archivePath");
    record.enabled = entry.boolOr("enabled", true);
    record.installedAt = entry.stringOr("installedAt");
    if (record.path.empty()) {
      if (diagnostics) diagnostics->push_back("ignoring package record '" + name + "' with missing path");
      continue;
    }
    if (record.source.empty()) record.source = "directory";
    state.rawEntries[name] = entry;
    state.records[name] = std::move(record);
  }
  if (out) *out = std::move(state);
  return true;
}

bool savePackageState(const PackageState& state, std::string* error) {
  StateLock lock(state.statePath.string() + ".lock");
  if (!lock.acquire(error)) return false;
  Json root = state.extraRoot.isObject() ? state.extraRoot : Json::object();
  Json packages = Json::object();
  for (const auto& kv : state.records) {
    const PackageRecord& record = kv.second;
    Json entry = Json::object();
    auto rawIt = state.rawEntries.find(record.name);
    if (rawIt != state.rawEntries.end() && rawIt->second.isObject()) entry = rawIt->second;
    entry.set("name", record.name);
    entry.set("version", record.version);
    entry.set("description", record.description);
    entry.set("license", record.license);
    entry.set("source", record.source);
    entry.set("path", record.path);
    if (!record.archivePath.empty()) entry.set("archivePath", record.archivePath);
    entry.set("enabled", record.enabled);
    entry.set("installedAt", record.installedAt);
    packages.set(record.name, std::move(entry));
  }
  root.set("packages", std::move(packages));
  return writeTextFile(state.statePath, root.dump() + "\n", error);
}

PackageResolution resolvePackages(const fs::path& userDir, const fs::path& cwd,
                                  bool projectTrusted) {
  PackageResolution resolution;
  std::vector<std::pair<std::string, PackageState>> scopes;
  std::string error;
  std::vector<std::string> stateDiagnostics;
  PackageState userState;
  if (!loadPackageState(userDir, &userState, &error, &stateDiagnostics)) {
    resolution.diagnostics.push_back(error);
  } else {
    scopes.emplace_back("user", std::move(userState));
  }
  for (const auto& diagnostic : stateDiagnostics) resolution.diagnostics.push_back(diagnostic);

  const fs::path projectScopeDir = cwd / ".pi-cpp";
  PackageState projectState;
  std::error_code existsEc;
  const bool hasProjectState =
      fs::exists(projectScopeDir / "packages.json", existsEc) ||
      fs::exists(projectScopeDir / "packages", existsEc);
  if (!projectTrusted) {
    if (hasProjectState) {
      resolution.diagnostics.push_back(
          "project packages are ignored because this project is not trusted");
    }
  } else {
    stateDiagnostics.clear();
    error.clear();
    if (!loadPackageState(projectScopeDir, &projectState, &error, &stateDiagnostics)) {
      resolution.diagnostics.push_back(error);
    } else {
      scopes.emplace_back("project", std::move(projectState));
      for (const auto& diagnostic : stateDiagnostics) {
        resolution.diagnostics.push_back("project: " + diagnostic);
      }
    }
  }

  std::set<std::string> userNames;
  for (const auto& scope : scopes) {
    if (scope.first == "user") {
      for (const auto& kv : scope.second.records) userNames.insert(kv.first);
    }
  }

  for (const auto& scopeEntry : scopes) {
    const std::string& scope = scopeEntry.first;
    const PackageState& state = scopeEntry.second;
    for (const auto& kv : state.records) {
      const PackageRecord& record = kv.second;
      LoadedPackage loaded;
      loaded.record = record;
      loaded.scope = scope;
      loaded.enabled = record.enabled;
      if (scope == "project" && userNames.count(record.name)) {
        if (record.enabled) {
          resolution.diagnostics.push_back(
              "conflicting package '" + record.name +
              "' exists in both user and project scopes; skipping project package");
        }
        continue;
      }
      std::vector<std::string> manifestDiagnostics;
      const fs::path root(record.path);
      if (parsePackageManifest(root, &loaded.manifest, &manifestDiagnostics, false) &&
          manifestDiagnostics.empty()) {
        loaded.valid = true;
      } else {
        resolution.diagnostics.push_back("package '" + record.name + "' (" + scope + "): " +
                                         (manifestDiagnostics.empty()
                                              ? std::string("invalid package")
                                              : manifestDiagnostics.front()));
      }
      for (const auto& diagnostic : manifestDiagnostics) {
        loaded.diagnostics.push_back(diagnostic);
        resolution.diagnostics.push_back("package '" + record.name + "' (" + scope + "): " +
                                         diagnostic);
      }
      if (loaded.valid && record.enabled) {
        for (const auto& path : loaded.manifest.plugins)
          resolution.extensionPaths.push_back(path);
        for (const auto& path : loaded.manifest.skills) resolution.skillPaths.push_back(path);
        for (const auto& path : loaded.manifest.prompts)
          resolution.promptPaths.push_back(path);
      }
      resolution.packages.push_back(std::move(loaded));
    }
  }
  return resolution;
}

bool isSupportedArchivePath(const fs::path& path) {
  const std::string filename = lowerAscii(path.filename().string());
  auto endsWith = [&](const std::string& suffix) {
    return filename.size() >= suffix.size() &&
           filename.compare(filename.size() - suffix.size(), suffix.size(), suffix) == 0;
  };
  return endsWith(".zip") || endsWith(".tar") || endsWith(".tar.gz") || endsWith(".tgz");
}

bool extractPackageArchive(const fs::path& archive, const fs::path& tempDir,
                           fs::path* packageRoot, std::string* error) {
  std::error_code ec;
  fs::create_directories(tempDir, ec);
  if (ec) {
    if (error) *error = "cannot create temporary directory " + tempDir.string() + ": " +
                        ec.message();
    return false;
  }
  const std::string filename = lowerAscii(archive.filename().string());
  auto endsWith = [&](const std::string& suffix) {
    return filename.size() >= suffix.size() &&
           filename.compare(filename.size() - suffix.size(), suffix.size(), suffix) == 0;
  };
  if (endsWith(".zip")) {
    std::ifstream in(archive, std::ios::binary);
    if (!in) {
      if (error) *error = "cannot open archive: " + archive.string();
      return false;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
    if (!extractZipBytes(bytes, tempDir, error)) return false;
  } else if (endsWith(".tar.gz") || endsWith(".tgz")) {
#ifdef PI_CPP_HAS_ZLIB
    std::string bytes;
    if (!gunzipBytes(archive, &bytes, error)) return false;
    if (!extractTarBytes(bytes, tempDir, error)) return false;
#else
    if (error) *error = "compressed tar archives require zlib support";
    return false;
#endif
  } else if (endsWith(".tar")) {
    bool ok = false;
    std::string bytes = readTextFile(archive, &ok);
    if (!ok) {
      if (error) *error = "cannot open archive: " + archive.string();
      return false;
    }
    if (!extractTarBytes(bytes, tempDir, error)) return false;
  } else {
    if (error) *error = "unsupported archive format: " + archive.string();
    return false;
  }
  if (fs::is_regular_file(tempDir / "pi-cpp-package.json", ec)) {
    if (packageRoot) *packageRoot = tempDir;
    return true;
  }
  std::vector<fs::path> dirs;
  for (fs::directory_iterator it(tempDir, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->is_directory(ec)) dirs.push_back(it->path());
  }
  if (dirs.size() == 1 && fs::is_regular_file(dirs.front() / "pi-cpp-package.json", ec)) {
    if (packageRoot) *packageRoot = dirs.front();
    return true;
  }
  if (error) *error = "archive does not contain pi-cpp-package.json at its root";
  return false;
}

std::string packageTimestampUtc() {
  const time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  struct tm tm {};
#ifdef _WIN32
  gmtime_s(&tm, &now);
#else
  gmtime_r(&now, &tm);
#endif
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ", tm.tm_year + 1900,
                tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
  return buffer;
}

std::string canonicalPackagePath(const fs::path& path) {
  std::error_code ec;
  fs::path absolute = fs::absolute(path, ec);
  if (ec) absolute = path;
  fs::path canonical = fs::weakly_canonical(absolute, ec);
  if (ec) canonical = absolute.lexically_normal();
  return canonical.string();
}

}  // namespace pi::runtime::detail
