#include "pi/ai/stream_client.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <random>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <cmath>
#include <thread>
#include <sstream>
#include <locale>

#include "pi/ai/websocket.hpp"
#include "pi/ai/strict_tool_rejections.hpp"
#include "pi/ai/zstd.hpp"

namespace pi::ai {

namespace {

int64_t scNowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string splitCallId(const std::string& id) {
  const size_t pipe = id.find('|');
  return pipe == std::string::npos ? id : id.substr(0, pipe);
}

std::string splitItemId(const std::string& id) {
  const size_t pipe = id.find('|');
  return pipe == std::string::npos ? std::string() : id.substr(pipe + 1);
}

Json parseObjectOrNull(const std::string& raw) {
  if (raw.empty()) return Json();
  std::string parseError;
  Json parsed = Json::parse(raw, &parseError);
  if (!parseError.empty() || !parsed.isObject()) return Json();
  return parsed;
}

struct WsContinuation {
  Json lastRequestBody;
  std::string lastResponseId;
  Json lastResponseItems = Json::array();
};

struct WsCachedConnection {
  std::shared_ptr<WebSocketClient> socket;
  bool busy = false;
  int64_t createdAt = 0;
  int64_t lastUsedAt = 0;
  bool hasContinuation = false;
  WsContinuation continuation;
};

std::mutex gWsCacheMutex;
std::map<std::string, std::shared_ptr<WsCachedConnection>> gWsConnections;
std::set<std::string> gWsFallbackSessions;

constexpr int64_t kWsSessionIdleTtlMs = 5 * 60 * 1000;
constexpr int64_t kWsSessionMaxAgeMs = 45 * 60 * 1000;

std::string wsCacheKey(const ProviderConfig& provider, const Model& model, const std::string& sessionId) {
  const std::string baseUrl = !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl;
  return provider.id + "|" + baseUrl + "|" + sessionId;
}

std::string makeRequestId() {
  static std::atomic<uint64_t> counter{0};
  const uint64_t value = counter.fetch_add(1) + 1;
  return "pi-ws-" + std::to_string(scNowMs()) + "-" + std::to_string(value);
}

std::string wsUrlFor(const std::string& httpUrl) {
  if (httpUrl.rfind("https://", 0) == 0) return "wss://" + httpUrl.substr(8);
  if (httpUrl.rfind("http://", 0) == 0) return "ws://" + httpUrl.substr(7);
  if (httpUrl.rfind("wss://", 0) == 0 || httpUrl.rfind("ws://", 0) == 0) return httpUrl;
  return httpUrl;
}

std::vector<std::pair<std::string, std::string>> buildWsHeaders(
    const PreparedRequest& prepared, const std::string& sessionId, const std::string& requestId) {
  std::vector<std::pair<std::string, std::string>> headers;
  for (const auto& header : prepared.headers) {
    const std::string lower = lowerAscii(header.first);
    if (lower == "accept" || lower == "content-type" || lower == "openai-beta" ||
        lower == "session-id" || lower == "x-client-request-id") {
      continue;
    }
    headers.push_back(header);
  }
  headers.emplace_back("Accept", "");
  headers.emplace_back("Content-Type", "");
  headers.emplace_back("OpenAI-Beta", "responses_websockets=2026-02-06");
  if (!sessionId.empty()) {
    std::string value = sessionId;
    if (value.size() > 64) value.resize(64);
    headers.emplace_back("session-id", value);
    headers.emplace_back("x-client-request-id", value);
  } else {
    headers.emplace_back("session-id", requestId);
    headers.emplace_back("x-client-request-id", requestId);
  }
  return headers;
}

Json makeResponseItems(const AssistantMessage& message, size_t assistantMessageIndex) {
  Json items = Json::array();
  int textIndex = 0;
  const std::string fallbackMessageId = "msg_pi_" + std::to_string(assistantMessageIndex);
  for (const auto& block : message.content) {
    if (block.type == ContentType::Thinking) {
      if (!block.thinkingSignature.empty()) {
        std::string parseError;
        Json parsed = Json::parse(block.thinkingSignature, &parseError);
        if (parseError.empty() && parsed.isObject()) {
          items.push(std::move(parsed));
          continue;
        }
      }
      Json summary = Json::object();
      summary.set("type", "summary_text");
      summary.set("text", block.text);
      Json item = Json::object();
      item.set("type", "reasoning");
      item.set("summary", Json::array({std::move(summary)}));
      items.push(std::move(item));
    } else if (block.type == ContentType::Text) {
      Json textItem = Json::object();
      textItem.set("type", "output_text");
      textItem.set("text", block.text);
      textItem.set("annotations", Json::array());
      Json item = Json::object();
      item.set("type", "message");
      item.set("role", "assistant");
      item.set("content", Json::array({std::move(textItem)}));
      item.set("status", "completed");
      const std::string id = textIndex == 0
                                  ? fallbackMessageId
                                  : (fallbackMessageId + "_" + std::to_string(textIndex));
      item.set("id", id);
      ++textIndex;
      items.push(std::move(item));
    } else if (block.type == ContentType::ToolCall) {
      const std::string callId = splitCallId(block.toolCallId);
      const std::string itemId = splitItemId(block.toolCallId);
      Json item = Json::object();
      item.set("type", "function_call");
      if (itemId.rfind("fc_", 0) == 0 && itemId.size() <= 64) item.set("id", itemId);
      item.set("call_id", callId);
      item.set("name", block.toolName);
      item.set("arguments", block.arguments.dump());
      item.set("status", "completed");
      items.push(std::move(item));
    }
  }
  return items;
}

Json bodyWithoutInput(const Json& body) {
  Json copy = body.isObject() ? body : Json::object();
  if (!copy.isObject()) return copy;
  // Json has no erase; rebuild object excluding the volatile keys.
  Json out = Json::object();
  for (const auto& kv : copy.asObject()) {
    if (kv.first == "input" || kv.first == "previous_response_id" ||
        kv.first == "max_output_tokens") {
      continue;
    }
    out.set(kv.first, kv.second);
  }
  return out;
}

bool applyWsContinuation(const Json& fullBody, const WsContinuation& continuation, Json* out) {
  if (!fullBody.isObject() || continuation.lastResponseId.empty() ||
      !continuation.lastRequestBody.isObject() || !continuation.lastResponseItems.isArray()) {
    return false;
  }
  if (bodyWithoutInput(fullBody).dump() != bodyWithoutInput(continuation.lastRequestBody).dump()) {
    return false;
  }
  const Json* currentInput = fullBody.find("input");
  const Json* previousInput = continuation.lastRequestBody.find("input");
  if (!currentInput || !currentInput->isArray() || !previousInput || !previousInput->isArray()) {
    return false;
  }
  std::vector<std::string> baseline;
  for (const auto& item : previousInput->asArray()) baseline.push_back(item.dump());
  for (const auto& item : continuation.lastResponseItems.asArray()) baseline.push_back(item.dump());
  if (currentInput->asArray().size() < baseline.size()) return false;
  for (size_t i = 0; i < baseline.size(); ++i) {
    if (currentInput->asArray()[i].dump() != baseline[i]) return false;
  }
  Json delta = Json::array();
  for (size_t i = baseline.size(); i < currentInput->asArray().size(); ++i) {
    delta.push(currentInput->asArray()[i]);
  }
  Json body = fullBody;
  body.set("previous_response_id", continuation.lastResponseId);
  body.set("input", std::move(delta));
  *out = std::move(body);
  return true;
}

Json makeResponseCreateFrame(const Json& body) {
  Json frame = Json::object();
  frame.set("type", "response.create");
  if (body.isObject()) {
    for (const auto& kv : body.asObject()) {
      if (kv.first == "type") continue;
      frame.set(kv.first, kv.second);
    }
  }
  return frame;
}

void extractWsErrorInfo(const Json& event, std::string* code, std::string* message) {
  if (!event.isObject()) return;
  const std::string type = event.stringOr("type");
  if (const Json* error = event.find("error"); error && error->isObject()) {
    if (code->empty()) *code = error->stringOr("code");
    if (message->empty()) *message = error->stringOr("message");
  }
  if (code->empty()) *code = event.stringOr("code");
  if (message->empty()) *message = event.stringOr("message");
  if (type == "response.failed") {
    if (const Json* response = event.find("response"); response && response->isObject()) {
      if (const Json* error = response->find("error"); error && error->isObject()) {
        if (code->empty()) *code = error->stringOr("code");
        if (message->empty()) *message = error->stringOr("message");
      }
    }
  }
}

std::string wsErrorAssistantText(const std::string& code, const std::string& message,
                                 const Json& event) {
  if (!message.empty()) return "Codex error: " + message;
  if (!code.empty()) return "Codex error: " + code;
  return "Codex error: " + event.dump();
}

struct WsLease {
  std::shared_ptr<WebSocketClient> socket;
  std::shared_ptr<WsCachedConnection> entry;
  std::string key;
  bool cached = false;
  bool reused = false;
};

void releaseWsLease(WsLease& lease, bool keep) {
  if (lease.socket) lease.socket->setCancelCallback(HttpCancelCallback{});
  if (lease.socket && !keep) {
    lease.socket->close();
  }
  lease.socket.reset();
  if (lease.cached && lease.entry) {
    std::lock_guard<std::mutex> lock(gWsCacheMutex);
    lease.entry->busy = false;
    lease.entry->lastUsedAt = scNowMs();
    if (!keep || !lease.entry->socket || !lease.entry->socket->reusable()) {
      if (lease.entry->socket) lease.entry->socket->close();
      auto it = gWsConnections.find(lease.key);
      if (it != gWsConnections.end() && it->second == lease.entry) gWsConnections.erase(it);
    }
  }
  lease.entry.reset();
  lease.socket.reset();
}

bool acquireWsLease(const std::string& url,
                    const std::vector<std::pair<std::string, std::string>>& headers,
                    const WebSocketOptions& wsOptions, const std::string& cacheSessionId,
                    const std::string& key, WsLease* lease, std::string* error) {
  const int64_t now = scNowMs();
  std::shared_ptr<WsCachedConnection> existing;
  if (!cacheSessionId.empty()) {
    std::lock_guard<std::mutex> lock(gWsCacheMutex);
    auto it = gWsConnections.find(key);
    if (it != gWsConnections.end()) {
      const auto& entry = it->second;
      const bool expired = now - entry->createdAt > kWsSessionMaxAgeMs ||
                           now - entry->lastUsedAt > kWsSessionIdleTtlMs;
      if (expired || (!entry->busy && (!entry->socket || !entry->socket->reusable()))) {
        if (entry->socket) entry->socket->close();
        gWsConnections.erase(it);
      } else if (!entry->busy && entry->socket && entry->socket->reusable()) {
        entry->busy = true;
        lease->socket = entry->socket;
        lease->entry = entry;
        lease->key = key;
        lease->cached = true;
        lease->reused = true;
        return true;
      } else {
        existing = entry;
      }
    }
  }
  auto socket = std::make_shared<WebSocketClient>();
  if (!socket->connect(url, headers, wsOptions, error)) return false;
  if (!cacheSessionId.empty() && !existing) {
    auto entry = std::make_shared<WsCachedConnection>();
    entry->socket = socket;
    entry->busy = true;
    entry->createdAt = now;
    entry->lastUsedAt = now;
    bool inserted = false;
    {
      std::lock_guard<std::mutex> lock(gWsCacheMutex);
      if (gWsConnections.find(key) == gWsConnections.end()) {
        gWsConnections[key] = entry;
        inserted = true;
      }
    }
    if (inserted) {
      lease->entry = entry;
      lease->key = key;
      lease->cached = true;
    }
  }
  lease->socket = socket;
  lease->reused = false;
  return true;
}

struct WsOutcome {
  StreamClient::Result result;
  bool fallback = false;
};

WsOutcome makeWsErrorResult(const Model& model, const std::string& error, StopReason reason) {
  WsOutcome out;
  out.result.ok = false;
  out.result.error = error;
  out.result.message.api = model.api;
  out.result.message.provider = model.provider;
  out.result.message.model = model.id;
  out.result.message.stopReason = reason;
  out.result.message.errorMessage = error;
  out.result.message.timestamp = scNowMs();
  return out;
}

WsOutcome runCodexWebSocket(const ProviderConfig& provider, const Model& model,
                            const StreamRequest& request, const PreparedRequest& prepared,
                            ProtocolAdapter& adapter, const StreamEventSink& safeSink,
                            const HttpOptions& httpOptions) {
  WsOutcome outcome;
  const std::string transport = request.transport.empty() ? "sse" : request.transport;
  const bool useCached = transport == "websocket-cached" || transport == "auto";
  const std::string cacheSessionId =
      request.cacheRetention == "none" ? std::string() : request.sessionId;
  const Json parsedBody = parseObjectOrNull(prepared.body);
  if (!parsedBody.isObject()) {
    outcome.fallback = true;
    return outcome;
  }
  const Json fullBody = parsedBody;
  const std::string key = wsCacheKey(provider, model, cacheSessionId);
  const std::string url = wsUrlFor(prepared.url);
  const std::string requestId = makeRequestId();
  const auto headers = buildWsHeaders(prepared, cacheSessionId, requestId);
  WebSocketOptions wsOptions;
  wsOptions.connectTimeoutMs = request.websocketConnectTimeoutMs > 0
                                   ? static_cast<long>(request.websocketConnectTimeoutMs)
                                   : 15000L;
  wsOptions.idleTimeoutMs = request.timeoutMs > 0 ? static_cast<long>(request.timeoutMs)
                                                  : httpOptions.timeoutMs;
  wsOptions.isCancelled = httpOptions.isCancelled;

  bool retriedConnectionLimit = false;
  bool retriedMissingContinuation = false;
  bool retriedReusedSend = false;

  auto recordFallback = [&]() {
    if (!cacheSessionId.empty()) {
      std::lock_guard<std::mutex> lock(gWsCacheMutex);
      gWsFallbackSessions.insert(cacheSessionId);
    }
  };
  auto clearContinuation = [&](const std::shared_ptr<WsCachedConnection>& entry) {
    if (entry) entry->hasContinuation = false;
  };

  while (true) {
    WsLease lease;
    std::string connectError;
    if (!acquireWsLease(url, headers, wsOptions, cacheSessionId, key, &lease, &connectError)) {
      const std::string lower = lowerAscii(connectError);
      if (lower.find("websocket_connection_limit_reached") != std::string::npos &&
          !retriedConnectionLimit) {
        retriedConnectionLimit = true;
        continue;
      }
      recordFallback();
      outcome.fallback = true;
      return outcome;
    }
    lease.socket->setCancelCallback(httpOptions.isCancelled);

    Json sendBody = fullBody;
    if (useCached && lease.entry && lease.entry->hasContinuation) {
      Json nextBody;
      if (applyWsContinuation(fullBody, lease.entry->continuation, &nextBody)) {
        sendBody = std::move(nextBody);
      } else {
        lease.entry->hasContinuation = false;
      }
    }

    std::unique_ptr<StreamDecoder> decoder = adapter.createDecoderForRequest(provider, model, request);
    bool startedOutput = false;
    std::string frameError;
    const Json frame = makeResponseCreateFrame(sendBody);
    if (!lease.socket->sendText(frame.dump(), &frameError)) {
      const bool wasReused = lease.reused;
      releaseWsLease(lease, false);
      if (wasReused && !retriedReusedSend) {
        retriedReusedSend = true;
        continue;
      }
      if ((httpOptions.isCancelled && httpOptions.isCancelled()) ||
          lowerAscii(frameError) == "aborted") {
        return makeWsErrorResult(model, "Request was aborted", StopReason::Aborted);
      }
      recordFallback();
      outcome.fallback = true;
      return outcome;
    }

    bool terminalSeen = false;
    bool aborted = false;
    bool fallback = false;
    bool retry = false;
    std::string failureError;

    while (!terminalSeen) {
      if (httpOptions.isCancelled && httpOptions.isCancelled()) {
        aborted = true;
        break;
      }
      std::string text;
      std::string recvError;
      bool timedOut = false;
      auto recvResult = lease.socket->recvText(&text, &recvError, &timedOut);
      if (recvResult == WebSocketClient::RecvResult::Cancelled) {
        aborted = true;
        break;
      }
      if (recvResult != WebSocketClient::RecvResult::Message) {
        failureError = recvError.empty() ? "WebSocket closed before response.completed" : recvError;
        const std::string lower = lowerAscii(failureError);
        if (!startedOutput && !retriedConnectionLimit &&
            lower.find("websocket_connection_limit_reached") != std::string::npos) {
          retriedConnectionLimit = true;
          retriedReusedSend = false;
          retry = true;
          break;
        }
        if (!startedOutput && !retriedMissingContinuation &&
            lower.find("previous_response_not_found") != std::string::npos) {
          retriedMissingContinuation = true;
          clearContinuation(lease.entry);
          retriedReusedSend = false;
          retry = true;
          break;
        }
        if (!startedOutput) {
          fallback = true;
        } else {
          decoder->failWith(failureError, StopReason::Error);
        }
        break;
      }

      std::string parseError;
      Json event = Json::parse(text, &parseError);
      const std::string type = event.isObject() ? event.stringOr("type") : std::string();
      const bool isErrorEvent = type == "error" || type == "response.failed";
      std::string errorCode;
      std::string errorMessage;
      if (isErrorEvent) extractWsErrorInfo(event, &errorCode, &errorMessage);

      if (isErrorEvent && !startedOutput) {
        const std::string combined = lowerAscii(errorCode + " " + errorMessage + " " + text);
        if (!retriedConnectionLimit &&
            combined.find("websocket_connection_limit_reached") != std::string::npos) {
          retriedConnectionLimit = true;
          retriedReusedSend = false;
          retry = true;
          break;
        }
        if (!retriedMissingContinuation &&
            combined.find("previous_response_not_found") != std::string::npos) {
          retriedMissingContinuation = true;
          clearContinuation(lease.entry);
          retriedReusedSend = false;
          retry = true;
          break;
        }
        if (combined.find("websocket_connection_limit_reached") != std::string::npos) {
          fallback = true;
          break;
        }
        const std::string errorText = wsErrorAssistantText(errorCode, errorMessage, event);
        decoder->failWith(errorText, StopReason::Error);
        failureError = errorText;
        break;
      }

      if (!isErrorEvent) startedOutput = true;
      SseEvent sse;
      sse.data = text;
      try {
        decoder->onSse(sse, safeSink);
      } catch (const StreamClient::CancelException&) {
        aborted = true;
        break;
      } catch (const std::exception& error) {
        decoder->failWith(error.what(), StopReason::Error);
        failureError = error.what();
        break;
      }
      if (decoder->failed()) {
        const std::string decoderError = decoder->error();
        const std::string combined = lowerAscii(errorCode + " " + errorMessage + " " + decoderError + " " + text);
        if (!startedOutput && !retriedConnectionLimit &&
            combined.find("websocket_connection_limit_reached") != std::string::npos) {
          retriedConnectionLimit = true;
          retriedReusedSend = false;
          retry = true;
          break;
        }
        if (!startedOutput && !retriedMissingContinuation &&
            combined.find("previous_response_not_found") != std::string::npos) {
          retriedMissingContinuation = true;
          clearContinuation(lease.entry);
          retriedReusedSend = false;
          retry = true;
          break;
        }
        if (combined.find("websocket_connection_limit_reached") != std::string::npos) {
          fallback = true;
          break;
        }
        failureError = decoderError;
        break;
      }
      if (type == "response.completed" || type == "response.done" ||
          type == "response.incomplete" || type == "response.failed" || type == "error") {
        terminalSeen = true;
      }
    }

    if (aborted) {
      releaseWsLease(lease, false);
      try {
        decoder->abortWith("Request was aborted");
        decoder->finish(safeSink);
      } catch (...) {
      }
      WsOutcome abortedResult = makeWsErrorResult(model, "Request was aborted", StopReason::Aborted);
      abortedResult.result.message = decoder->message();
      abortedResult.result.message.stopReason = StopReason::Aborted;
      abortedResult.result.message.errorMessage = "Request was aborted";
      return abortedResult;
    }
    if (retry) {
      releaseWsLease(lease, false);
      continue;
    }
    if (fallback) {
      releaseWsLease(lease, false);
      recordFallback();
      outcome.fallback = true;
      return outcome;
    }

    try {
      decoder->finish(safeSink);
    } catch (const StreamClient::CancelException&) {
      releaseWsLease(lease, false);
      return makeWsErrorResult(model, "Request was aborted", StopReason::Aborted);
    } catch (const std::exception& error) {
      releaseWsLease(lease, false);
      return makeWsErrorResult(model, error.what(), StopReason::Error);
    }
    const AssistantMessage& finalMessage = decoder->message();
    if (decoder->failed() || finalMessage.stopReason == StopReason::Error ||
        finalMessage.stopReason == StopReason::Aborted) {
      const std::string error =
          decoder->error().empty()
              ? finalMessage.errorMessage.value_or(failureError.empty() ? "Codex response failed"
                                                                        : failureError)
              : decoder->error();
      releaseWsLease(lease, false);
      WsOutcome failed = makeWsErrorResult(model, error, finalMessage.stopReason == StopReason::Aborted
                                                           ? StopReason::Aborted
                                                           : StopReason::Error);
      failed.result.message = finalMessage;
      if (!failed.result.message.errorMessage) failed.result.message.errorMessage = error;
      return failed;
    }

    if (useCached && lease.entry && finalMessage.responseId &&
        !finalMessage.responseId->empty()) {
      size_t assistantIndex = 0;
      for (const auto& message : request.messages) {
        if (message.role != "system") ++assistantIndex;
      }
      lease.entry->hasContinuation = true;
      lease.entry->continuation.lastRequestBody = fullBody;
      lease.entry->continuation.lastResponseId = *finalMessage.responseId;
      lease.entry->continuation.lastResponseItems =
          makeResponseItems(finalMessage, assistantIndex);
      lease.entry->lastUsedAt = scNowMs();
    }
    releaseWsLease(lease, true);
    outcome.result.ok = true;
    outcome.result.message = finalMessage;
    return outcome;
  }
}

std::string headerValueLower(const std::vector<std::pair<std::string, std::string>>& headers,
                            const std::string& lowerName) {
  for (const auto& header : headers) {
    if (lowerAscii(header.first) == lowerName) return header.second;
  }
  return {};
}

int64_t parseHttpDateMs(const std::string& text) {
  std::tm tm{};
  std::istringstream in(text);
  in.imbue(std::locale::classic());
  in >> std::get_time(&tm, "%a, %d %b %Y %H:%M:%S GMT");
  if (in.fail()) {
    in.clear();
    in.str(text);
    in >> std::get_time(&tm, "%a, %d-%b-%y %H:%M:%S GMT");
  }
  if (in.fail()) return -1;
  const int y = tm.tm_year + 1900 - (tm.tm_mon + 1 <= 2 ? 1 : 0);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153u * static_cast<unsigned>(tm.tm_mon + 1 + (tm.tm_mon + 1 > 2 ? -3 : 9)) + 2u) / 5u +
                       static_cast<unsigned>(tm.tm_mday) - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  const int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
  return (days * 86400 + tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec) * 1000;
}

struct ProviderRetryPlan {
  bool retryable = false;
  bool overrideDecision = false;
  bool capError = false;
  int64_t delayMs = 0;
};

ProviderRetryPlan planProviderRetry(long status,
                                    const std::vector<std::pair<std::string, std::string>>& headers,
                                    const std::string& errorMessage, int retryIndex,
                                    int64_t maxRetryDelayMs) {
  ProviderRetryPlan plan;
  const std::string shouldRetry = lowerAscii(headerValueLower(headers, "x-should-retry"));
  if (shouldRetry == "true") {
    plan.retryable = true;
  } else if (shouldRetry == "false") {
    plan.retryable = false;
    return plan;
  } else if (status == 0) {
    plan.retryable = true;
  } else {
    plan.retryable = status == 408 || status == 409 || status == 429 || status >= 500;
  }
  if (!plan.retryable) return plan;
  const int64_t cap = maxRetryDelayMs == -1 ? 60000 : maxRetryDelayMs;
  auto validate = [&](int64_t delayMs) {
    if (cap > 0 && delayMs > cap) {
      plan.capError = true;
      plan.delayMs = delayMs;
      plan.retryable = false;
      return;
    }
    plan.delayMs = delayMs;
  };
  const std::string retryAfterMs = headerValueLower(headers, "retry-after-ms");
  if (!retryAfterMs.empty()) {
    char* end = nullptr;
    const double value = std::strtod(retryAfterMs.c_str(), &end);
    if (end && end != retryAfterMs.c_str() && std::isfinite(value)) {
      validate(static_cast<int64_t>(value));
      return plan;
    }
  }
  const std::string retryAfter = headerValueLower(headers, "retry-after");
  if (!retryAfter.empty()) {
    char* end = nullptr;
    const double seconds = std::strtod(retryAfter.c_str(), &end);
    if (end && end != retryAfter.c_str() && std::isfinite(seconds)) {
      validate(static_cast<int64_t>(seconds * 1000.0));
      return plan;
    }
    const int64_t dateMs = parseHttpDateMs(retryAfter);
    if (dateMs >= 0) {
      validate(std::max<int64_t>(0, dateMs - scNowMs()));
      return plan;
    }
  }
  static std::mutex rngMutex;
  static std::mt19937_64 rng(std::random_device{}());
  double jitter = 0.875;
  {
    std::lock_guard<std::mutex> lock(rngMutex);
    std::uniform_real_distribution<double> dist(0.0, 0.25);
    jitter = 1.0 - dist(rng);
  }
  const double baseSeconds = std::min(0.5 * std::pow(2.0, retryIndex), 8.0);
  plan.delayMs = static_cast<int64_t>(baseSeconds * 1000.0 * jitter);
  (void)errorMessage;
  return plan;
}

std::string providerErrorMessageFromResult(const HttpResult& result,
                                           const std::string& fallback) {
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty() && parsed.isObject()) {
      if (const Json* error = parsed.find("error")) {
        if (error->isObject()) {
          const std::string message = error->stringOr("message");
          if (!message.empty()) return message;
        } else if (error->isString() && !error->asString().empty()) {
          return error->asString();
        }
      }
      const std::string message = parsed.stringOr("message", parsed.stringOr("Message"));
      if (!message.empty()) return message;
    }
  }
  return fallback;
}

bool abortableSleepMs(int64_t delayMs, const HttpCancelCallback& isCancelled) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max<int64_t>(0, delayMs));
  while (std::chrono::steady_clock::now() < deadline) {
    if (isCancelled && isCancelled()) return false;
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining.count() <= 0) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min<int64_t>(25, remaining.count())));
  }
  return !(isCancelled && isCancelled());
}

}  // namespace

StreamClient::Result StreamClient::stream(const ProviderConfig& provider, const Model& model,
                                          const StreamRequest& request, const StreamEventSink& sink,
                                          const HttpOptions& httpOptions, const RequestHooks& hooks) {
  Result result;
  const StreamEventSink safeSink =
      sink ? sink : StreamEventSink([](const StreamEvent&) {});
  result.message.api = model.api;
  result.message.provider = model.provider;
  result.message.model = model.id;

  const std::string apiType = !model.api.empty() ? model.api : provider.api;
  std::unique_ptr<ProtocolAdapter> adapter;
  try {
    adapter = createProtocolAdapter(apiType);
  } catch (const std::exception& error) {
    result.error = error.what();
    return result;
  }
  if (!adapter) {
    result.error = "Unsupported api type: " + apiType;
    result.message.stopReason = StopReason::Error;
    result.message.errorMessage = result.error;
    return result;
  }

  HttpOptions options = httpOptions;
  if (request.timeoutMs > 0) options.timeoutMs = static_cast<long>(request.timeoutMs);
  bool cancelledBySink = false;
  bool aborted = false;
  std::string sinkError;
  const HttpCancelCallback originalCancel = options.isCancelled;
  options.isCancelled = [&]() {
    if (aborted) return true;
    return originalCancel ? originalCancel() : false;
  };

  StreamRequest currentRequest = request;
  PreparedRequest prepared;
  auto buildRequest = [&]() {
    prepared = adapter->buildRequest(provider, model, currentRequest);
    if (currentRequest.onPayload) {
      std::string parseError;
      Json payload = Json::parse(prepared.body, &parseError);
      if (!parseError.empty()) {
        throw std::runtime_error("Provider request body is not valid JSON: " + parseError);
      }
      std::optional<Json> rewritten = currentRequest.onPayload(payload, model);
      if (rewritten.has_value()) prepared.body = rewritten->dump();
    }
    if (hooks.beforeSend) hooks.beforeSend(prepared);
  };
  try {
    buildRequest();
  } catch (const std::exception& error) {
    result.error = error.what();
    result.message.stopReason = StopReason::Error;
    result.message.errorMessage = result.error;
    return result;
  }

  const std::string transport = request.transport.empty() ? "sse" : request.transport;
  const std::string cacheSessionId =
      request.cacheRetention == "none" ? std::string() : request.sessionId;
  if (apiType == "openai-codex-responses" && transport != "sse") {
    bool skipWebSocket = false;
    if (!cacheSessionId.empty()) {
      std::lock_guard<std::mutex> lock(gWsCacheMutex);
      skipWebSocket = gWsFallbackSessions.count(cacheSessionId) > 0;
    }
    if (!skipWebSocket) {
      WsOutcome wsOutcome =
          runCodexWebSocket(provider, model, request, prepared, *adapter, safeSink, options);
      if (!wsOutcome.fallback) {
        return wsOutcome.result;
      }
    }
  }

  if (apiType == "openai-codex-responses" && !prepared.body.empty()) {
    std::string compressed;
    if (zstdCompress(prepared.body, &compressed)) {
      prepared.body = std::move(compressed);
      bool replaced = false;
      for (auto& header : prepared.headers) {
        std::string lower = header.first;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "content-encoding") {
          header.second = "zstd";
          replaced = true;
          break;
        }
      }
      if (!replaced) prepared.headers.emplace_back("Content-Encoding", "zstd");
    }
  }

  const int maxRetries = request.maxRetries < 0 ? 0 : request.maxRetries;
  const int64_t maxRetryDelayMs = request.maxRetryDelayMs < 0 ? 60000 : request.maxRetryDelayMs;
  int retriesRemaining = maxRetries;
  int retryIndex = 0;
  std::vector<Json> pendingDiagnostics;

  for (;;) {
    std::unique_ptr<StreamDecoder> decoder =
        adapter->createDecoderForRequest(provider, model, currentRequest);
    for (const auto& diagnostic : pendingDiagnostics) {
      decoder->appendDiagnostic(diagnostic);
    }
    SseParser parser;
    const bool rawTransport = decoder->rawTransport();
    bool emittedAnyEvent = false;
    cancelledBySink = false;
    aborted = false;
    sinkError.clear();

    auto emitEvents = [&](const std::vector<SseEvent>& events) {
      for (const auto& event : events) {
        try {
          decoder->onSse(event, safeSink);
          emittedAnyEvent = true;
        } catch (const CancelException&) {
          cancelledBySink = true;
          aborted = true;
          return;
        } catch (const std::exception& error) {
          sinkError = error.what();
          aborted = true;
          return;
        }
      }
      if (!events.empty()) emittedAnyEvent = true;
    };

    std::string rawBodyPreview;
    long responseStatus = 0;
    HttpDataCallback onData = [&](const char* data, size_t size) -> bool {
      if (aborted) return false;
      if (rawBodyPreview.size() < 16384) {
        const size_t remaining = 16384 - rawBodyPreview.size();
        rawBodyPreview.append(data, std::min(size, remaining));
      }
      if (responseStatus >= 400) return !aborted;
      if (rawTransport) {
        try {
          decoder->onBytes(data, size, safeSink);
          emittedAnyEvent = true;
        } catch (const CancelException&) {
          cancelledBySink = true;
          aborted = true;
        } catch (const std::exception& error) {
          sinkError = error.what();
          aborted = true;
        }
        return !aborted;
      }
      auto events = parser.feed(std::string_view(data, size));
      emitEvents(events);
      return !aborted;
    };

    HttpClient client;
    HttpResult httpResult;
    bool headersAborted = false;
    HttpHeadersCallback onHeaders = [&](long status,
                                        const std::vector<std::pair<std::string, std::string>>& headers) {
      responseStatus = status;
      if (headersAborted) return;
      if (hooks.onHeaders) {
        try {
          hooks.onHeaders(status, headers);
        } catch (const std::exception& error) {
          headersAborted = true;
          aborted = true;
          sinkError = error.what();
        } catch (...) {
          headersAborted = true;
          aborted = true;
          sinkError = "response hook failed";
        }
      }
    };
    httpResult = client.requestStream("POST", prepared, onData, onHeaders, options);
    if (httpResult.status > 0) responseStatus = httpResult.status;

    if (aborted || httpResult.error == "aborted") {
      decoder->abortWith(cancelledBySink ? "Request was aborted" : (sinkError.empty() ? "Request was aborted" : sinkError));
      try {
        decoder->finish(safeSink);
      } catch (...) {
      }
      result.message = decoder->message();
      result.error = decoder->error();
      result.ok = false;
      return result;
    }

    // Provider-level retry on transient HTTP/transport failures before any
    // response content has been delivered to the caller.
    const bool transportError = !httpResult.error.empty();
    const bool httpError = httpResult.status >= 400 || httpResult.status == 0;

    // Claude (Anthropic and Bedrock) strict tool fallback: retry once without
    // strict:"prefer" schemas and attach a diagnostic to the final message.
    if (!transportError && httpError && !emittedAnyEvent) {
      HttpResult preview = httpResult;
      if (preview.body.empty() && !rawBodyPreview.empty()) preview.body = rawBodyPreview;
      const std::string errorText = adapter->formatHttpError(preview);
      std::string fallbackReason;
      if (adapter->strictToolFallbackReason(model, currentRequest, httpResult.status, errorText,
                                            httpResult.headers, &fallbackReason)) {
        const std::string rawMessage = providerErrorMessageFromResult(preview, errorText);
        const std::string providerPrefix =
            apiType == "anthropic-messages" ? "anthropic" : "bedrock";
        pendingDiagnostics.push_back(makeStrictToolFallbackDiagnostic(
            providerPrefix, fallbackReason, rawMessage, scNowMs()));
        markStrictToolsRejected(currentRequest.sessionId);
        currentRequest.disablePreferredStrictTools = true;
        try {
          buildRequest();
        } catch (const std::exception& error) {
          for (const auto& diagnostic : pendingDiagnostics) {
            decoder->appendDiagnostic(diagnostic);
          }
          decoder->failWith(error.what(), StopReason::Error);
          try {
            decoder->finish(safeSink);
          } catch (...) {
          }
          result.message = decoder->message();
          result.error = error.what();
          result.ok = false;
          return result;
        }
        continue;
      }
    }

    if ((transportError || httpError) && !emittedAnyEvent && retriesRemaining > 0) {
      std::string errorText;
      if (transportError) {
        errorText = httpResult.error;
      } else {
        HttpResult preview = httpResult;
        if (preview.body.empty() && !rawBodyPreview.empty()) preview.body = rawBodyPreview;
        errorText = adapter->formatHttpError(preview);
      }
      const ProviderRetryPlan plan =
          adapter->shouldSkipHttpRetry(httpResult, errorText)
              ? ProviderRetryPlan{}
              : planProviderRetry(transportError ? 0 : httpResult.status, httpResult.headers,
                                  errorText, retryIndex, maxRetryDelayMs);
      if (plan.capError) {
        const int64_t cap = maxRetryDelayMs == -1 ? 60000 : maxRetryDelayMs;
        const std::string message =
            "Server requested " + std::to_string(static_cast<long long>((plan.delayMs + 999) / 1000)) +
            "s retry delay (max: " + std::to_string(static_cast<long long>((cap + 999) / 1000)) +
            "s). " + errorText;
        decoder->failWith(message, StopReason::Error);
        try {
          decoder->finish(safeSink);
        } catch (...) {
        }
        result.message = decoder->message();
        result.error = message;
        result.ok = false;
        return result;
      }
      if (plan.retryable && retriesRemaining > 0) {
          if (!abortableSleepMs(plan.delayMs, options.isCancelled)) {
          decoder->abortWith("Request was aborted");
          try {
            decoder->finish(safeSink);
          } catch (...) {
          }
          result.message = decoder->message();
          result.error = "Request was aborted";
          result.ok = false;
          return result;
        }
        --retriesRemaining;
        ++retryIndex;
        continue;
      }
    }

    if (!httpResult.error.empty()) {
      decoder->failWith(httpResult.error, StopReason::Error);
      try {
        decoder->finish(safeSink);
      } catch (...) {
      }
      result.message = decoder->message();
      result.error = httpResult.error;
      result.ok = false;
      return result;
    }

    if (httpResult.status >= 400 || httpResult.status == 0) {
      HttpResult errorResult = httpResult;
      if (errorResult.body.empty() && !rawBodyPreview.empty()) {
        errorResult.body = rawBodyPreview;
      }
      std::string message = adapter->formatHttpError(errorResult);
      Json failureDiagnostic = adapter->httpErrorDiagnostic(errorResult);
      if (failureDiagnostic.isObject()) decoder->appendDiagnostic(failureDiagnostic);
      decoder->failWith(message, StopReason::Error);
      try {
        decoder->finish(safeSink);
      } catch (...) {
      }
      result.message = decoder->message();
      result.error = message;
      result.ok = false;
      return result;
    }

    if (!rawTransport) emitEvents(parser.end());
    if (!aborted) {
      try {
        decoder->finish(safeSink);
      } catch (const CancelException&) {
        aborted = true;
      } catch (const std::exception& error) {
        sinkError = error.what();
        aborted = true;
      }
    }

    result.message = decoder->message();
    if (aborted) {
      result.error = sinkError.empty() ? "Request was aborted" : sinkError;
      result.ok = false;
      return result;
    }
    if (result.message.rawStopReason &&
        *result.message.rawStopReason == "schema_enforcement_failed" &&
        adapter->usesPreferredStrictTools(model, currentRequest)) {
      markStrictToolsRejected(currentRequest.sessionId);
      appendAssistantMessageDiagnostic(
          result.message,
          makeStrictToolFallbackDiagnostic("anthropic", "schema_enforcement_failed", "", scNowMs()));
    }
    if (decoder->failed() || result.message.stopReason == StopReason::Error ||
        result.message.stopReason == StopReason::Aborted) {
      result.error = decoder->error().empty()
                         ? result.message.errorMessage.value_or("Provider error")
                         : decoder->error();
      result.ok = false;
      return result;
    }
    result.ok = true;
    return result;
  }
}

}  // namespace pi::ai
