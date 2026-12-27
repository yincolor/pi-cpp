#include "pi/ai/schema_resolver.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "pi/ai/http.hpp"

namespace pi::ai {

namespace {

std::string lowerAscii(std::string value) {
  for (char& c : value) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return value;
}

bool isHttpUrl(const std::string& uri) {
  if (uri.empty()) return false;
  const std::string lower = lowerAscii(uri);
  if (lower.rfind("http://", 0) == 0) return uri.size() > 7;
  if (lower.rfind("https://", 0) == 0) return uri.size() > 8;
  return false;
}

}  // namespace

ExternalSchemaResolver createHttpSchemaResolver(const HttpSchemaResolverOptions& options) {
  struct Cache {
    std::mutex mutex;
    std::unordered_map<std::string, Json> entries;
  };
  auto cache = std::make_shared<Cache>();

  return [cache, options](const std::string& uri) -> Json {
    if (!isHttpUrl(uri)) return Json();
    {
      std::lock_guard<std::mutex> lock(cache->mutex);
      const auto found = cache->entries.find(uri);
      if (found != cache->entries.end()) return found->second;
    }

    // Fetch without holding the cache mutex across network I/O.
    Json loaded;
    PreparedRequest request;
    request.url = uri;
    request.headers.emplace_back("Accept", "application/schema+json, application/json;q=0.9, */*;q=0.1");

    std::string body;
    bool tooLarge = false;
    HttpClient client;
    HttpOptions httpOptions;
    httpOptions.connectTimeoutMs = options.connectTimeoutMs;
    httpOptions.timeoutMs = options.timeoutMs;
    httpOptions.lowSpeedLimitBytes = 1;
    httpOptions.lowSpeedTimeSeconds = std::max<long>(1, (options.timeoutMs + 999) / 1000);
    HttpResult response = client.requestStream(
        "GET", request,
        [&](const char* data, size_t size) {
          if (body.size() + size > options.maxBytes) {
            tooLarge = true;
            return false;
          }
          body.append(data, size);
          return true;
        },
        nullptr, httpOptions);

    const bool okStatus = response.status >= 200 && response.status < 300;
    if (response.error.empty() && okStatus && !tooLarge && !body.empty()) {
      std::string parseError;
      Json parsed = Json::parse(body, &parseError);
      if (parseError.empty() && !parsed.isNull()) {
        loaded = std::move(parsed);
      }
    }

    {
      std::lock_guard<std::mutex> lock(cache->mutex);
      auto inserted = cache->entries.emplace(uri, loaded);
      return inserted.first->second;
    }
  };
}

}  // namespace pi::ai
