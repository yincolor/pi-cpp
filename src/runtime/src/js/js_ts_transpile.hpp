#pragma once

#include <optional>
#include <string>

#include "ts_strip.hpp"

namespace pi::runtime::js {

struct TsTranspileOutput {
  std::string code;
  bool from_cache = false;
};

// TypeScript -> JavaScript type stripping with an optional on-disk content
// addressed cache (<cache_dir>/<sha256>.js). Cache writes are atomic via a
// temp file + rename; cache directories are created with 0700 permissions on
// POSIX where supported.
class TsTranspiler {
 public:
  explicit TsTranspiler(std::string cache_dir = "");

  const std::string& cacheDir() const { return cache_dir_; }

  // `filename` is used only for diagnostics and extension detection.
  // Returns nullopt and fills `diagnostics` (prefixed with filename) on
  // unsupported syntax.
  std::optional<TsTranspileOutput> transpile(const std::string& filename,
                                             const std::string& source,
                                             std::string* diagnostics = nullptr);

  static bool isTypeScriptPath(const std::string& filename);

 private:
  std::string cache_dir_;
  std::string cacheKeyFor(const std::string& source) const;
};

}  // namespace pi::runtime::js
