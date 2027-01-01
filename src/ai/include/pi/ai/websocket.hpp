#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/http.hpp"

namespace pi::ai {

// Returns true when the linked libcurl was built with WebSocket (ws/wss)
// protocol support. Version checks alone are not enough because some distro
// packages ship headers with the ws API but compile the protocol out.
bool webSocketSupported();

struct WebSocketOptions {
  long connectTimeoutMs = 30000;
  long idleTimeoutMs = 600000;
  HttpCancelCallback isCancelled;
};

// Minimal blocking WebSocket client built on libcurl's WebSocket API.
// One instance owns one connection; sendText/recvText are synchronous and
// poll the active socket so cancellation and idle timeouts are honored.
class WebSocketClient {
 public:
  WebSocketClient();
  ~WebSocketClient();
  WebSocketClient(const WebSocketClient&) = delete;
  WebSocketClient& operator=(const WebSocketClient&) = delete;

  bool connect(const std::string& url,
               const std::vector<std::pair<std::string, std::string>>& headers,
               const WebSocketOptions& options, std::string* error);

  bool sendText(const std::string& text, std::string* error);

  // Updates the per-operation cancellation callback. Cached connections are
  // reused across requests, so callers must install a callback that stays
  // valid for the duration of the current lease and clear it on release.
  void setCancelCallback(HttpCancelCallback callback);

  enum class RecvResult { Message, Cancelled, Closed, Error };
  // Waits for one complete text/binary message. Returns Message on success.
  // On Closed/Error, `error` contains a human readable description.
  RecvResult recvText(std::string* message, std::string* error, bool* timedOut = nullptr);

  void close(uint16_t code = 1000, const std::string& reason = "");
  bool reusable() const;

 private:
  struct Impl;
  Impl* impl_ = nullptr;
};

}  // namespace pi::ai
