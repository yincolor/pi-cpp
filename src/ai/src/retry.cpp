#include "pi/ai/retry.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <regex>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool isWordChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

// Matches a token only when not adjacent to an ASCII letter/digit, approximating
// the negative lookaround boundaries used by pi-ai's regex patterns.
bool containsBoundaryToken(const std::string& lower, const std::string& token,
                           bool underscoreIsWord = false) {
  if (token.empty()) return false;
  const std::string needle = lowerAscii(token);
  auto word = [&](char c) {
    return isWordChar(c) || (underscoreIsWord && c == '_');
  };
  size_t pos = 0;
  while ((pos = lower.find(needle, pos)) != std::string::npos) {
    const bool leftOk = pos == 0 || !word(lower[pos - 1]);
    const size_t end = pos + needle.size();
    const bool rightOk = end >= lower.size() || !word(lower[end]);
    if (leftOk && rightOk) return true;
    pos += 1;
  }
  return false;
}

bool matchesAnyRegex(const std::string& text, const std::vector<std::string>& patterns) {
  for (const auto& pattern : patterns) {
    try {
      std::regex re(pattern, std::regex::icase | std::regex::ECMAScript);
      if (std::regex_search(text, re)) return true;
    } catch (const std::regex_error&) {
      // Ignore malformed optional patterns; classification falls back to literal checks.
    }
  }
  return false;
}

const std::vector<std::string>& nonRetryablePatterns() {
  static const std::vector<std::string> patterns = {
      "GoUsageLimitError",
      "FreeUsageLimitError",
      "Monthly usage limit reached",
      "available balance",
      "insufficient_quota",
      "out of budget",
      "quota exceeded",
      "billing",
      "subscription_sharing_usage_limit_exceeded",
      "subscription_sharing_workplace_individual_usage_limit_exceeded",
      "\"code\"\\s*:\\s*\"?1308(?![0-9])",
      "reached (?:your monthly|today's) .*?(?:allowance|limit)",
      "Monthly Google AI Ultra allowance reached",
      "is not available on the Google AI Ultra plan",
  };
  return patterns;
}

const std::vector<std::string>& retryablePatterns() {
  static const std::vector<std::string> patterns = {
      "overloaded",
      "server_busy",
      "servers are currently busy",
      "currently experiencing high demand",
      "model is at capacity",
      "admission ceiling",
      "rate.?limit",
      "too many requests",
      "rate increased too quickly",
      "service.?(?:is.?)?(?:temporarily.?)?unavailable",
      "provider.?(?:is.?)?temporarily.?unavailable",
      "server.?error",
      "internal.?error",
      "provider.?returned.?(?:an.?)?error",
      "\"type\"\\s*:\\s*\"api_error\"",
      "exceeded request buffer limit while retrying upstream",
      "unable to forward upstream",
      "upstream.?request.?failed",
      "upstream_stream_read_error",
      "stream was interrupted",
      "http/?2 stream failed",
      "upstream.?sse.?stream.?failed",
      "network.?error",
      "connection.?error",
      "connection.?refused",
      "connection.?lost",
      "connection.?closed",
      "other side closed",
      "fetch failed",
      "request to \\S+ failed, reason:",
      "getaddrinfo",
      "connection reset by peer",
      "ENOTFOUND",
      "EAI_AGAIN",
      "upstream.?connect",
      "reset before headers",
      "socket hang up",
      "socket connection was closed",
      "timed? out",
      "timeout",
      "terminated",
      "schema_enforcement_failed",
      "websocket.?closed",
      "websocket.?error",
      "websocket.?connection.?limit.?reached",
      "ended without",
      "stream ended before message_stop",
      "stream ended before a terminal response event",
      "http2 request did not get a response",
      "provider finish_reason: error",
      "provider stopped with: error",
      "provider stopped with: malformed_response",
      "returned an empty response",
      "stopped before completing the response",
      "stream disconnected before completion",
      "cut short after the reply had begun",
      "ended the response before it was complete",
      "connection to the provider was reset",
      "reported a failure while generating the response",
      "pending stream has been canceled",
      "retry delay",
      "you can retry your request",
      "try your request again",
      "please retry your request",
      "repeat the request later",
      "ResourceExhausted",
      "subscription_sharing_usage_unavailable",
      "subscription_sharing_user_unavailable",
  };
  return patterns;
}

const std::vector<std::string>& retryableStatusTokens() {
  static const std::vector<std::string> tokens = {
      "429", "500", "502", "503", "504", "520", "524", "525"};
  return tokens;
}

const std::vector<std::string>& retryableSocketTokens() {
  static const std::vector<std::string> tokens = {
      "ECONNRESET", "ECONNABORTED", "ECONNREFUSED", "ETIMEDOUT", "EPIPE"};
  return tokens;
}

}  // namespace

int64_t retryDelayMs(const RetryPolicy& policy, int attempt) {
  const int exponent = std::max(0, attempt - 1);
  int64_t delay = policy.baseDelayMs;
  for (int i = 0; i < exponent; ++i) {
    if (delay > (std::numeric_limits<int64_t>::max() / 2)) {
      delay = std::numeric_limits<int64_t>::max();
      break;
    }
    delay *= 2;
  }
  const int64_t cap = policy.maxAgentDelayMs > 0 ? policy.maxAgentDelayMs : 60000;
  return std::min(delay, cap);
}

bool isRetryableErrorMessage(const std::string& errorMessage) {
  if (errorMessage.empty()) return false;
  if (matchesAnyRegex(errorMessage, nonRetryablePatterns())) return false;

  const std::string lower = lowerAscii(errorMessage);
  if (lower.rfind("throttling error:", 0) == 0) return true;
  for (const auto& token : retryableStatusTokens()) {
    if (containsBoundaryToken(lower, token)) return true;
  }
  for (const auto& token : retryableSocketTokens()) {
    if (containsBoundaryToken(lower, token, true)) return true;
  }
  return matchesAnyRegex(errorMessage, retryablePatterns());
}

bool isRetryableAssistantError(const AssistantMessage& message) {
  if (message.stopReason != StopReason::Error) return false;
  return isRetryableErrorMessage(message.errorMessage.value_or(""));
}

bool isRetryableAssistantError(StopReason stopReason, const std::string& errorMessage) {
  if (stopReason != StopReason::Error) return false;
  return isRetryableErrorMessage(errorMessage);
}

}  // namespace pi::ai
