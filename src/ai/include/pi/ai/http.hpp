#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace pi::ai {

struct PreparedRequest {
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

struct HttpResult {
  long status = 0;
  std::string error;  // transport-level error (empty on success)
  std::string body;   // populated for non-streaming requests
  std::vector<std::pair<std::string, std::string>> headers;
};

// Receives body bytes as they arrive. Return false to abort the transfer.
using HttpDataCallback = std::function<bool(const char* data, size_t size)>;
// Receives HTTP status and response headers as soon as a response header block completes.
using HttpHeadersCallback = std::function<void(long status,
                                                const std::vector<std::pair<std::string, std::string>>& headers)>;
// Polled periodically during the transfer; return true to cancel.
using HttpCancelCallback = std::function<bool()>;

struct HttpOptions {
  long connectTimeoutMs = 30000;
  long timeoutMs = 600000;
  long lowSpeedLimitBytes = 0;
  long lowSpeedTimeSeconds = 0;
  HttpCancelCallback isCancelled;
};

// Process-wide settings applied to every libcurl request (settings.json
// httpProxy / httpIdleTimeoutMs).
struct HttpGlobalOptions {
  std::string proxy;
  // 0 disables the idle timeout.
  long idleTimeoutMs = 300000;
};
void setHttpGlobalOptions(const HttpGlobalOptions& options);
HttpGlobalOptions httpGlobalOptions();

// Minimal libcurl easy-handle wrapper. Thread-safe as long as each call uses
// its own handles (curl_global_init is performed once via std::once_flag).
class HttpClient {
 public:
  HttpClient();
  ~HttpClient();

  // POST with streaming body callback. Returns transport status and response
  // headers; response body is delivered incrementally to onData.
  HttpResult postStream(const PreparedRequest& request, const HttpDataCallback& onData,
                        const HttpOptions& options = HttpOptions());

  // POST and collect the full response body.
  HttpResult post(const PreparedRequest& request, const HttpOptions& options = HttpOptions());

  // GET and collect the full response body.
  HttpResult get(const PreparedRequest& request, const HttpOptions& options = HttpOptions());

  // PUT and collect the full response body.
  HttpResult put(const PreparedRequest& request, const HttpOptions& options = HttpOptions());

  // Arbitrary HTTP method (GET/POST/PUT/PATCH/DELETE/HEAD/OPTIONS/...),
  // collecting the full response body. Used by extension fetch().
  HttpResult request(const std::string& method, const PreparedRequest& request,
                     const HttpOptions& options = HttpOptions());

  // Arbitrary HTTP method with incremental body and response-header callbacks.
  HttpResult requestStream(const std::string& method, const PreparedRequest& request,
                           const HttpDataCallback& onData,
                           const HttpHeadersCallback& onHeaders,
                           const HttpOptions& options = HttpOptions());

 private:
  HttpResult postInternal(const PreparedRequest& request, const HttpDataCallback* onData,
                          const HttpOptions& options, const std::string& method,
                          const HttpHeadersCallback* onHeaders = nullptr);
};

}  // namespace pi::ai
