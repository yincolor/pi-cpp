#pragma once

#include <string>

namespace pi::ai {

// Compress a request body as a Zstandard frame when zstd support was linked.
// Returns false when no compressor is available (caller falls back to raw JSON).
bool zstdCompress(const std::string& input, std::string* output);

// True when built with a Zstandard compressor.
bool zstdAvailable();

}  // namespace pi::ai
