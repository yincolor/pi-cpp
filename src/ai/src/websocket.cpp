#include "pi/ai/websocket.hpp"

#include <curl/curl.h>
#if LIBCURL_VERSION_NUM >= 0x075600
#include <curl/websockets.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/select.h>
#endif

namespace pi::ai {

namespace {

std::once_flag gWsCurlInit;

int64_t monotonicMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

bool webSocketSupported() {
#if LIBCURL_VERSION_NUM >= 0x075600
  const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
  if (info && info->protocols) {
    for (const char* const* protocol = info->protocols; *protocol; ++protocol) {
      if (std::strcmp(*protocol, "ws") == 0) return true;
    }
  }
#endif
  return false;
}

struct WebSocketClient::Impl {
  CURL* curl = nullptr;
  curl_slist* headerList = nullptr;
  curl_socket_t sock = CURL_SOCKET_BAD;
  bool connected = false;
  bool broken = false;
  long idleTimeoutMs = 600000;
  HttpCancelCallback isCancelled;

  void cleanup() {
    if (curl) {
      curl_easy_cleanup(curl);
      curl = nullptr;
    }
    if (headerList) {
      curl_slist_free_all(headerList);
      headerList = nullptr;
    }
    sock = CURL_SOCKET_BAD;
    connected = false;
  }
};

WebSocketClient::WebSocketClient() : impl_(new Impl()) {
  std::call_once(gWsCurlInit, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

WebSocketClient::~WebSocketClient() {
  if (impl_) {
    impl_->cleanup();
    delete impl_;
    impl_ = nullptr;
  }
}

#if LIBCURL_VERSION_NUM >= 0x075600
bool WebSocketClient::connect(const std::string& url,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              const WebSocketOptions& options, std::string* error) {
  impl_->cleanup();
  impl_->broken = false;
  impl_->idleTimeoutMs = options.idleTimeoutMs;
  impl_->isCancelled = options.isCancelled;
  if (!webSocketSupported()) {
    if (error) *error = "libcurl WebSocket support is unavailable";
    return false;
  }
  impl_->curl = curl_easy_init();
  if (!impl_->curl) {
    if (error) *error = "curl_easy_init failed";
    return false;
  }
  for (const auto& header : headers) {
    const std::string line = header.second.empty() ? (header.first + ":")
                                                   : (header.first + ": " + header.second);
    impl_->headerList = curl_slist_append(impl_->headerList, line.c_str());
  }
  curl_easy_setopt(impl_->curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(impl_->curl, CURLOPT_HTTPHEADER, impl_->headerList);
  curl_easy_setopt(impl_->curl, CURLOPT_CONNECT_ONLY, 2L);
  curl_easy_setopt(impl_->curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(impl_->curl, CURLOPT_CONNECTTIMEOUT_MS, options.connectTimeoutMs);
  curl_easy_setopt(impl_->curl, CURLOPT_TIMEOUT_MS,
                   options.connectTimeoutMs > 0 ? options.connectTimeoutMs : 30000L);
  curl_easy_setopt(impl_->curl, CURLOPT_WS_OPTIONS, 0L);
  const HttpGlobalOptions globalOptions = httpGlobalOptions();
  if (!globalOptions.proxy.empty()) {
    curl_easy_setopt(impl_->curl, CURLOPT_PROXY, globalOptions.proxy.c_str());
  }
  CURLcode code = curl_easy_perform(impl_->curl);
  if (code != CURLE_OK) {
    if (error) *error = curl_easy_strerror(code);
    impl_->cleanup();
    return false;
  }
  long status = 0;
  curl_easy_getinfo(impl_->curl, CURLINFO_RESPONSE_CODE, &status);
  if (status > 0 && status != 101) {
    if (error) *error = "WebSocket handshake failed: HTTP " + std::to_string(status);
    impl_->cleanup();
    return false;
  }
  curl_socket_t sock = CURL_SOCKET_BAD;
  if (curl_easy_getinfo(impl_->curl, CURLINFO_ACTIVESOCKET, &sock) != CURLE_OK ||
      sock == CURL_SOCKET_BAD) {
    if (error) *error = "WebSocket connection has no active socket";
    impl_->cleanup();
    return false;
  }
  impl_->sock = sock;
  impl_->connected = true;
  return true;
}

bool WebSocketClient::sendText(const std::string& text, std::string* error) {
  if (!impl_ || !impl_->connected || !impl_->curl) {
    if (error) *error = "WebSocket is not connected";
    return false;
  }
  size_t offset = 0;
  const int64_t deadline = impl_->idleTimeoutMs > 0 ? monotonicMs() + impl_->idleTimeoutMs : 0;
  while (offset < text.size()) {
    if (impl_->isCancelled && impl_->isCancelled()) {
      if (error) *error = "aborted";
      impl_->broken = true;
      return false;
    }
    size_t sent = 0;
    CURLcode code = curl_ws_send(impl_->curl, text.data() + offset, text.size() - offset,
                                 &sent, 0, CURLWS_TEXT);
    if (code == CURLE_OK && sent > 0) {
      offset += sent;
      continue;
    }
    if (code != CURLE_AGAIN && code != CURLE_OK) {
      if (error) *error = curl_easy_strerror(code);
      impl_->broken = true;
      return false;
    }
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(impl_->sock, &wfds);
    timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 50000;
#ifdef _WIN32
    int ready = select(0, nullptr, &wfds, nullptr, &tv);
#else
    int ready = select(static_cast<int>(impl_->sock) + 1, nullptr, &wfds, nullptr, &tv);
#endif
    if (ready < 0) continue;
    if (deadline > 0 && monotonicMs() > deadline) {
      if (error) *error = "WebSocket idle timeout while sending";
      impl_->broken = true;
      return false;
    }
  }
  return true;
}

void WebSocketClient::setCancelCallback(HttpCancelCallback callback) {
  if (impl_) impl_->isCancelled = std::move(callback);
}

WebSocketClient::RecvResult WebSocketClient::recvText(std::string* message, std::string* error,
                                                      bool* timedOut) {
  if (timedOut) *timedOut = false;
  if (!impl_ || !impl_->connected || !impl_->curl) {
    if (error) *error = "WebSocket is not connected";
    return RecvResult::Closed;
  }
  std::string assembled;
  int64_t lastActivity = monotonicMs();
  while (true) {
    if (impl_->isCancelled && impl_->isCancelled()) {
      if (error) *error = "Request was aborted";
      return RecvResult::Cancelled;
    }
    if (impl_->idleTimeoutMs > 0 && monotonicMs() - lastActivity > impl_->idleTimeoutMs) {
      if (error) *error = "WebSocket idle timeout after " + std::to_string(impl_->idleTimeoutMs) + "ms";
      if (timedOut) *timedOut = true;
      impl_->broken = true;
      return RecvResult::Error;
    }
    char buffer[16384];
    size_t received = 0;
#if LIBCURL_VERSION_NUM >= 0x080200
    const struct curl_ws_frame* meta = nullptr;
#else
    struct curl_ws_frame* meta = nullptr;
#endif
    CURLcode code = curl_ws_recv(impl_->curl, buffer, sizeof(buffer), &received, &meta);
    if (code == CURLE_AGAIN) {
      fd_set rfds;
      FD_ZERO(&rfds);
      FD_SET(impl_->sock, &rfds);
      timeval tv;
      tv.tv_sec = 0;
      tv.tv_usec = 50000;
#ifdef _WIN32
      select(0, &rfds, nullptr, nullptr, &tv);
#else
      select(static_cast<int>(impl_->sock) + 1, &rfds, nullptr, nullptr, &tv);
#endif
      continue;
    }
    if (code != CURLE_OK) {
      if (error) *error = curl_easy_strerror(code);
      impl_->broken = true;
      return RecvResult::Closed;
    }
    const int flags = meta ? meta->flags : 0;
    if (received > 0) {
      lastActivity = monotonicMs();
      assembled.append(buffer, received);
    }
    if (flags & CURLWS_CLOSE) {
      std::string detail = "WebSocket closed";
      if (assembled.size() >= 2) {
        const uint16_t closeCode = static_cast<uint16_t>((static_cast<unsigned char>(assembled[0]) << 8) |
                                                          static_cast<unsigned char>(assembled[1]));
        detail += " " + std::to_string(closeCode);
        if (assembled.size() > 2) detail += " " + assembled.substr(2);
      }
      if (error) *error = detail;
      impl_->broken = true;
      return RecvResult::Closed;
    }
    if (flags & CURLWS_PING || flags & CURLWS_PONG) {
      continue;
    }
    if (meta && meta->bytesleft > 0) {
      // Partial frame chunk; keep reading.
      continue;
    }
    if (flags & CURLWS_CONT) {
      // Continuation fragments accumulate until the next TEXT/BINARY frame.
      continue;
    }
    if (flags & (CURLWS_TEXT | CURLWS_BINARY)) {
      if (message) *message = std::move(assembled);
      return RecvResult::Message;
    }
  }
}

bool WebSocketClient::reusable() const {
  return impl_ && impl_->connected && !impl_->broken;
}

void WebSocketClient::close(uint16_t code, const std::string& reason) {
  if (!impl_) return;
  if (impl_->curl && impl_->connected && !impl_->broken) {
    std::string payload;
    payload.push_back(static_cast<char>((code >> 8) & 0xFF));
    payload.push_back(static_cast<char>(code & 0xFF));
    payload += reason;
    size_t sent = 0;
    curl_ws_send(impl_->curl, payload.data(), payload.size(), &sent, 0, CURLWS_CLOSE);
  }
  impl_->cleanup();
}
#else
bool WebSocketClient::connect(const std::string&, const std::vector<std::pair<std::string, std::string>>&,
                              const WebSocketOptions&, std::string* error) {
  if (error) *error = "libcurl WebSocket support is unavailable";
  return false;
}
bool WebSocketClient::sendText(const std::string&, std::string* error) {
  if (error) *error = "libcurl WebSocket support is unavailable";
  return false;
}
void WebSocketClient::setCancelCallback(HttpCancelCallback) {}
WebSocketClient::RecvResult WebSocketClient::recvText(std::string*, std::string* error, bool*) {
  if (error) *error = "libcurl WebSocket support is unavailable";
  return RecvResult::Error;
}
bool WebSocketClient::reusable() const { return false; }
void WebSocketClient::close(uint16_t, const std::string&) {}
#endif

}  // namespace pi::ai
