#pragma once

#include <cstddef>

#include "pi/ai/tool_schema.hpp"

namespace pi::ai {

// Options for the built-in HTTP(S) external JSON Schema resolver.
// Only http:// and https:// document URIs are fetched; file://, data:,
// ftp:// and relative paths are rejected without touching the network.
struct HttpSchemaResolverOptions {
  long connectTimeoutMs = 3000;
  long timeoutMs = 5000;
  size_t maxBytes = 1024 * 1024;  // 1 MiB response cap
};

// Returns a thread-safe resolver with an internal per-resolver cache.
// Successful documents and failures (including timeouts, non-2xx responses,
// invalid JSON and oversized bodies) are both cached so repeated validation
// does not repeatedly hit the network.
ExternalSchemaResolver createHttpSchemaResolver(const HttpSchemaResolverOptions& options = {});

}  // namespace pi::ai
