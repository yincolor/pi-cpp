#include "pi/ai/http.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace pi::ai {

namespace {

std::once_flag gCurlInit;
std::mutex gHttpOptionsMutex;
HttpGlobalOptions gHttpOptions = []() {
  HttpGlobalOptions options;
  const char* envTimeout = std::getenv("PI_CPP_HTTP_IDLE_TIMEOUT_MS");
  if (envTimeout) {
    try {
      const long parsed = std::stol(envTimeout);
      if (parsed >= 0) options.idleTimeoutMs = parsed;
    } catch (...) {
    }
  }
  const char* envProxy = std::getenv("PI_CPP_HTTP_PROXY");
  if (envProxy) options.proxy = envProxy;
  return options;
}();

struct WriteContext {
  const HttpDataCallback* onData = nullptr;
  std::string* body = nullptr;
  bool aborted = false;
};

size_t writeCallback(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* context = static_cast<WriteContext*>(userdata);
  const size_t bytes = size * nmemb;
  if (context->onData) {
    if (!(*context->onData)(ptr, bytes)) {
      context->aborted = true;
      return 0;  // signals abort to libcurl
    }
  } else if (context->body) {
    context->body->append(ptr, bytes);
  }
  return bytes;
}

struct HeaderContext {
  std::vector<std::pair<std::string, std::string>>* headers = nullptr;
  long status = 0;
  const HttpHeadersCallback* onHeaders = nullptr;
};

size_t headerCallback(char* buffer, size_t size, size_t nitems, void* userdata) {
  auto* context = static_cast<HeaderContext*>(userdata);
  auto* headers = context->headers;
  const size_t bytes = size * nitems;
  std::string line(buffer, bytes);
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
    line.pop_back();
  }
  if (line.empty()) {
    if (context->onHeaders && context->status > 0) {
      (*context->onHeaders)(context->status, *headers);
    }
    return bytes;
  }
  // Parse the HTTP status line and start a fresh header block.
  if (line.rfind("HTTP/", 0) == 0) {
    const size_t space = line.find(' ');
    if (space != std::string::npos) {
      long parsed = 0;
      const char* begin = line.c_str() + space + 1;
      while (*begin == ' ') ++begin;
      if (std::isdigit(static_cast<unsigned char>(*begin))) {
        parsed = std::strtol(begin, nullptr, 10);
      }
      if (parsed > 0) context->status = parsed;
    }
    headers->clear();
    return bytes;
  }
  size_t colon = line.find(':');
  if (colon != std::string::npos) {
    std::string name = line.substr(0, colon);
    std::string value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
      value.erase(0, 1);
    }
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    headers->emplace_back(std::move(name), std::move(value));
  }
  return bytes;
}

struct ProgressContext {
  const HttpCancelCallback* isCancelled = nullptr;
  WriteContext* write = nullptr;
};

int progressCallback(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  auto* context = static_cast<ProgressContext*>(userdata);
  if (context->write && context->write->aborted) {
    return 1;
  }
  if (context->isCancelled && *context->isCancelled && (*context->isCancelled)()) {
    return 1;
  }
  return 0;
}

}  // namespace

void setHttpGlobalOptions(const HttpGlobalOptions& options) {
  std::lock_guard<std::mutex> lock(gHttpOptionsMutex);
  gHttpOptions = options;
}

HttpGlobalOptions httpGlobalOptions() {
  std::lock_guard<std::mutex> lock(gHttpOptionsMutex);
  return gHttpOptions;
}

HttpClient::HttpClient() { std::call_once(gCurlInit, []() { curl_global_init(CURL_GLOBAL_DEFAULT); }); }

HttpClient::~HttpClient() = default;

HttpResult HttpClient::postStream(const PreparedRequest& request, const HttpDataCallback& onData,
                                  const HttpOptions& options) {
  return postInternal(request, &onData, options, "POST");
}

HttpResult HttpClient::post(const PreparedRequest& request, const HttpOptions& options) {
  return postInternal(request, nullptr, options, "POST");
}

HttpResult HttpClient::get(const PreparedRequest& request, const HttpOptions& options) {
  return postInternal(request, nullptr, options, "GET");
}

HttpResult HttpClient::put(const PreparedRequest& request, const HttpOptions& options) {
  return postInternal(request, nullptr, options, "PUT");
}

HttpResult HttpClient::request(const std::string& method, const PreparedRequest& request,
                               const HttpOptions& options) {
  std::string upper = method;
  std::transform(upper.begin(), upper.end(), upper.begin(),
                 [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  if (upper.empty()) upper = "GET";
  return postInternal(request, nullptr, options, upper);
}

HttpResult HttpClient::requestStream(const std::string& method, const PreparedRequest& request,
                                     const HttpDataCallback& onData,
                                     const HttpHeadersCallback& onHeaders,
                                     const HttpOptions& options) {
  std::string upper = method;
  std::transform(upper.begin(), upper.end(), upper.begin(),
                 [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
  if (upper.empty()) upper = "GET";
  return postInternal(request, &onData, options, upper, onHeaders ? &onHeaders : nullptr);
}

HttpResult HttpClient::postInternal(const PreparedRequest& request, const HttpDataCallback* onData,
                                    const HttpOptions& options, const std::string& method,
                                    const HttpHeadersCallback* onHeaders) {
  HttpResult result;
  CURL* curl = curl_easy_init();
  if (!curl) {
    result.error = "curl_easy_init failed";
    return result;
  }

  WriteContext writeContext;
  writeContext.onData = onData;
  if (!onData) {
    writeContext.body = &result.body;
  }

  curl_slist* headerList = nullptr;
  for (const auto& header : request.headers) {
    std::string line = header.first + ": " + header.second;
    headerList = curl_slist_append(headerList, line.c_str());
  }
  // Ask libcurl to not treat "Expect: 100-continue" specially for large bodies.
  headerList = curl_slist_append(headerList, "Expect:");

  ProgressContext progress;
  progress.isCancelled = &options.isCancelled;
  progress.write = &writeContext;

  curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
  if (method == "GET") {
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
  } else if (method == "HEAD") {
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
  } else if (method == "POST" || method == "PUT" || method == "PATCH") {
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                     static_cast<curl_off_t>(request.body.size()));
  } else {
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (!request.body.empty()) {
      curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.data());
      curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                       static_cast<curl_off_t>(request.body.size()));
    }
  }
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headerList);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, options.connectTimeoutMs);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, options.timeoutMs);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &writeContext);
  HeaderContext headerContext;
  headerContext.headers = &result.headers;
  headerContext.onHeaders = onHeaders;
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headerCallback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &headerContext);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progressCallback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress);
  const HttpGlobalOptions globalOptions = httpGlobalOptions();
  if (!globalOptions.proxy.empty()) {
    curl_easy_setopt(curl, CURLOPT_PROXY, globalOptions.proxy.c_str());
  }
  if (options.lowSpeedLimitBytes > 0 && options.lowSpeedTimeSeconds > 0) {
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, options.lowSpeedLimitBytes);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, options.lowSpeedTimeSeconds);
  } else if (globalOptions.idleTimeoutMs == 0) {
    // Idle timeout disabled: effectively no total transfer timeout (mirrors pi).
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 2147483647L);
  } else if (globalOptions.idleTimeoutMs > 0) {
    const long seconds = std::max(1L, (globalOptions.idleTimeoutMs + 999) / 1000);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, seconds);
  }

  CURLcode code = curl_easy_perform(curl);
  long status = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  if (status <= 0) status = headerContext.status;
  result.status = status;

  if (code != CURLE_OK) {
    if (code == CURLE_ABORTED_BY_CALLBACK) {
      result.error = "aborted";
    } else {
      result.error = curl_easy_strerror(code);
    }
  }
  // When a HTTP error status is returned we still deliver the parsed response
  // status; adapters decide whether to surface the body.

  curl_slist_free_all(headerList);
  curl_easy_cleanup(curl);
  return result;
}

}  // namespace pi::ai
