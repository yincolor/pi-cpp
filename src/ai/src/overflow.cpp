#include "pi/ai/overflow.hpp"

#include <cctype>
#include <regex>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

bool matchesAny(const std::string& text, const std::vector<std::string>& patterns) {
  for (const auto& pattern : patterns) {
    try {
      if (std::regex_search(text,
                            std::regex(pattern, std::regex::icase | std::regex::ECMAScript))) {
        return true;
      }
    } catch (const std::regex_error&) {
    }
  }
  return false;
}

const std::vector<std::string>& overflowPatterns() {
  static const std::vector<std::string> patterns = {
      "prompt (?:is )?too long",
      "prompt exceeds max length",
      "decoded body exceeds \\d+ bytes",
      "input is too long for requested model",
      "exceeds the context window",
      "exceeds (?:the )?(?:model'?s )?maximum context length(?: of [\\d,]+ tokens?|\\s*\\([\\d,]+\\))",
      "context window exceeded",
      "input token count.*exceeds the maximum",
      "maximum prompt length is \\d+",
      "reduce the length of the messages",
      "maximum context length is \\d+ tokens",
      "exceeds (?:the )?maximum allowed input length of [\\d,]+ tokens?",
      "input \\(\\d+ tokens\\) is longer than the model'?s context length \\(\\d+ tokens\\)",
      "exceeds the limit of \\d+",
      "exceeds the available context size",
      "greater than the context length",
      "context window exceeds limit",
      "exceeded model token limit",
      "too large for model with \\d+ maximum context length",
      "prompt has [\\d,]+ tokens?, but the configured context size is [\\d,]+ tokens?",
      "model_context_window_exceeded",
      "prompt too long; exceeded (?:max )?context length",
      "range of input length should be",
      "context[_ ]length[_ ]exceeded",
      "too many tokens",
      "token limit exceeded",
      "^(?:[\\w -]+ API error \\(413\\):|413(?:\\s|:|$))",
  };
  return patterns;
}

const std::vector<std::string>& nonOverflowPatterns() {
  static const std::vector<std::string> patterns = {
      "^(Throttling error|Service unavailable):",
      "rate limit",
      "too many requests",
  };
  return patterns;
}

}  // namespace

bool containsRequestTooLargeToken(const std::string& text) {
  std::string lower;
  lower.reserve(text.size());
  for (unsigned char c : text) lower.push_back(static_cast<char>(std::tolower(c)));
  const std::string token = "request_too_large";
  size_t pos = 0;
  while ((pos = lower.find(token, pos)) != std::string::npos) {
    auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    const bool leftOk = pos == 0 || !word(lower[pos - 1]);
    const size_t end = pos + token.size();
    const bool rightOk = end >= lower.size() || !word(lower[end]);
    if (leftOk && rightOk) return true;
    ++pos;
  }
  return false;
}

bool isContextOverflow(const AssistantMessage& message, int64_t contextWindow) {
  if (message.stopReason == StopReason::Error && message.errorMessage &&
      !message.errorMessage->empty()) {
    const std::string& error = *message.errorMessage;
    if (!matchesAny(error, nonOverflowPatterns())) {
      if (matchesAny(error, overflowPatterns()) || containsRequestTooLargeToken(error)) return true;
      if (message.provider == "cerebras" &&
          matchesAny(error, {"^4(?:00|13)\\s*(?:status code)?\\s*\\(no body\\)"})) {
        return true;
      }
    }
  }
  if (contextWindow > 0 && message.stopReason == StopReason::Stop) {
    const int64_t inputTokens = message.usage.input + message.usage.cacheRead;
    if (inputTokens > contextWindow) return true;
  }
  if (contextWindow > 0 && message.stopReason == StopReason::Length &&
      message.usage.output == 0) {
    const int64_t inputTokens = message.usage.input + message.usage.cacheRead;
    if (static_cast<double>(inputTokens) >= static_cast<double>(contextWindow) * 0.99) {
      return true;
    }
  }
  return false;
}

bool isRecoverableLength(const AssistantMessage& message, int64_t desiredMaxOutput) {
  return message.stopReason == StopReason::Length && desiredMaxOutput > 0 &&
         message.usage.output < desiredMaxOutput;
}

}  // namespace pi::ai
