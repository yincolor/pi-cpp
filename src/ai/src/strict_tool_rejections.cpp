#include "pi/ai/strict_tool_rejections.hpp"

#include <chrono>
#include <deque>
#include <mutex>
#include <unordered_set>

namespace pi::ai {

namespace {

constexpr size_t kMaxSessionsWithRejectedStrictTools = 10000;

std::mutex& strictRejectionMutex() {
  static std::mutex mutex;
  return mutex;
}

std::deque<std::string>& strictRejectionOrder() {
  static std::deque<std::string> order;
  return order;
}

std::unordered_set<std::string>& strictRejectionSet() {
  static std::unordered_set<std::string> set;
  return set;
}

}  // namespace

std::string strictToolRejectionReason(const std::string& message) {
  static const char* kLimitMessages[] = {
      "The compiled grammar is too large",
      "Too many strict tools (",
      "Schemas contains too many parameters with union types (",
  };
  for (const char* marker : kLimitMessages) {
    if (message.find(marker) != std::string::npos) {
      return "strict_tool_limits_exceeded";
    }
  }
  if (message.find("is not supported, because it is not a JSON Schema keyword") !=
      std::string::npos) {
    return "strict_tool_schema_unsupported";
  }
  return "";
}

void markStrictToolsRejected(const std::string& sessionId) {
  if (sessionId.empty()) return;
  std::lock_guard<std::mutex> lock(strictRejectionMutex());
  auto& set = strictRejectionSet();
  if (set.count(sessionId)) return;
  auto& order = strictRejectionOrder();
  order.push_back(sessionId);
  set.insert(sessionId);
  while (order.size() > kMaxSessionsWithRejectedStrictTools) {
    set.erase(order.front());
    order.pop_front();
  }
}

bool haveStrictToolsBeenRejected(const std::string& sessionId) {
  if (sessionId.empty()) return false;
  std::lock_guard<std::mutex> lock(strictRejectionMutex());
  return strictRejectionSet().count(sessionId) > 0;
}

void clearStrictToolsRejectedForTests() {
  std::lock_guard<std::mutex> lock(strictRejectionMutex());
  strictRejectionOrder().clear();
  strictRejectionSet().clear();
}

Json makeStrictToolFallbackDiagnostic(const std::string& providerPrefix,
                                      const std::string& reason,
                                      const std::string& errorMessage,
                                      int64_t timestamp) {
  if (timestamp <= 0) {
    timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count();
  }
  Json diagnostic = Json::object();
  diagnostic.set("type", providerPrefix + "_strict_tools_fallback");
  diagnostic.set("timestamp", timestamp);
  if (!errorMessage.empty()) {
    Json error = Json::object();
    error.set("message", errorMessage);
    diagnostic.set("error", std::move(error));
  }
  Json details = Json::object();
  details.set("reason", reason);
  diagnostic.set("details", std::move(details));
  return diagnostic;
}

void appendAssistantMessageDiagnostic(AssistantMessage& message, Json diagnostic) {
  if (!message.diagnostics.isArray()) message.diagnostics = Json::array();
  message.diagnostics.push(std::move(diagnostic));
}

}  // namespace pi::ai
