#include "pi/ai/google_interactions.hpp"

#include "pi/ai/identity.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string toLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string trim(std::string value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool isBlank(const std::string& value) {
  for (unsigned char c : value) {
    if (!std::isspace(c)) return false;
  }
  return true;
}

bool hasHeader(const std::vector<std::pair<std::string, std::string>>& headers,
               const std::string& lowerName) {
  for (const auto& header : headers) {
    if (toLower(header.first) == lowerName) return true;
  }
  return false;
}

std::string headerValue(const std::vector<std::pair<std::string, std::string>>& headers,
                        const std::string& lowerName) {
  for (const auto& header : headers) {
    if (toLower(header.first) == lowerName) return header.second;
  }
  return {};
}

std::string sanitizeText(const std::string& value) {
  // The upstream sanitizer replaces lone UTF-16 surrogates. Our strings are
  // UTF-8; dropping invalid sequences is out of scope here and normal pi-cpp
  // JSON strings are already valid Unicode.
  return value;
}

bool sameSourceModel(const ChatMessage& message, const Model& model) {
  if (message.sourceProvider.empty() && message.sourceApi.empty() && message.sourceModel.empty()) {
    return true;
  }
  return message.sourceProvider == model.provider && message.sourceApi == model.api &&
         message.sourceModel == model.id;
}

const Json* thinkingLevelMapEntry(const Model& model, const std::string& level) {
  const Json* map = model.raw.find("thinkingLevelMap");
  if (!map || !map->isObject()) return nullptr;
  return map->find(level);
}

std::string clampThinkingLevel(const Model& model, const std::string& level) {
  static const std::vector<std::string> kExtended = {
      "off", "minimal", "low", "medium", "high", "xhigh", "max"};
  std::vector<std::string> available;
  if (!model.reasoning) {
    available.push_back("off");
  } else {
    const Json* map = model.raw.find("thinkingLevelMap");
    const Json* mapObject = map && map->isObject() ? map : nullptr;
    for (const auto& candidate : kExtended) {
      const Json* mapped = mapObject ? mapObject->find(candidate) : nullptr;
      if (mapped && mapped->isNull()) continue;
      if ((candidate == "xhigh" || candidate == "max") && !mapped) continue;
      available.push_back(candidate);
    }
  }
  auto has = [&](const std::string& value) {
    return std::find(available.begin(), available.end(), value) != available.end();
  };
  if (has(level)) return level;
  auto requested = std::find(kExtended.begin(), kExtended.end(), level);
  if (requested == kExtended.end()) return available.empty() ? "off" : available.front();
  const size_t requestedIndex = static_cast<size_t>(requested - kExtended.begin());
  for (size_t i = requestedIndex; i < kExtended.size(); ++i) {
    if (has(kExtended[i])) return kExtended[i];
  }
  for (size_t i = requestedIndex; i-- > 0;) {
    if (has(kExtended[i])) return kExtended[i];
  }
  return available.empty() ? "off" : available.front();
}

std::string resolveThinkingLevel(const Model& model, const std::string& effort) {
  if (effort.empty() || effort == "off") return {};
  const std::string level = clampThinkingLevel(model, effort);
  if (level == "off") return {};
  const Json* mappedValue = thinkingLevelMapEntry(model, level);
  std::string mapped = level;
  if (mappedValue && mappedValue->isString()) mapped = toLower(mappedValue->asString());
  if (mapped == "minimal" || mapped == "low" || mapped == "medium" || mapped == "high" ||
      mapped == "xhigh") {
    return mapped;
  }
  std::string mappedText = "undefined";
  if (mappedValue) {
    if (mappedValue->isNull()) mappedText = "null";
    else if (mappedValue->isString()) mappedText = mappedValue->asString();
    else mappedText = mappedValue->dump();
  }
  throw std::runtime_error("Unsupported Google thinking level mapping for " + model.provider +
                           "/" + model.id + ": " + level + " -> " + mappedText);
}

Json convertContentBlock(const ContentBlock& block) {
  Json item = Json::object();
  if (block.type == ContentType::Image) {
    item.set("type", "image");
    item.set("mime_type", block.mimeType);
    item.set("data", block.imageData);
  } else {
    item.set("type", "text");
    item.set("text", sanitizeText(block.text));
  }
  return item;
}

void appendModelOutputText(Json& steps, const std::string& text) {
  Json contentItem = Json::object();
  contentItem.set("type", "text");
  contentItem.set("text", sanitizeText(text));
  auto& array = steps.asArray();
  if (!array.empty() && array.back().isObject() &&
      array.back().stringOr("type") == "model_output") {
    Json previousContent =
        array.back().find("content") && array.back().at("content").isArray()
            ? array.back().at("content")
            : Json::array();
    previousContent.push(std::move(contentItem));
    array.back().set("content", std::move(previousContent));
    return;
  }
  Json step = Json::object();
  step.set("type", "model_output");
  step.set("content", Json::array({std::move(contentItem)}));
  steps.push(std::move(step));
}

Json convertMessages(const Model& model, const StreamRequest& request) {
  Json steps = Json::array();
  for (const auto& message : request.messages) {
    if (message.role == "system") continue;
    if (message.role == "user") {
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          Json item = Json::object();
          item.set("type", "text");
          item.set("text", sanitizeText(block.text));
          content.push(std::move(item));
        } else if (block.type == ContentType::Image) {
          content.push(convertContentBlock(block));
        }
      }
      if (!content.asArray().empty()) {
        Json step = Json::object();
        step.set("type", "user_input");
        step.set("content", std::move(content));
        steps.push(std::move(step));
      }
    } else if (message.role == "assistant") {
      const bool replayThoughts = sameSourceModel(message, model);
      bool signedThought = false;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Thinking) {
          if (!replayThoughts) continue;
          const bool hasSignature = !block.thinkingSignature.empty();
          if (!hasSignature && !block.redacted && isBlank(block.text)) continue;
          signedThought = signedThought || hasSignature;
          Json step = Json::object();
          step.set("type", "thought");
          if (hasSignature) step.set("signature", block.thinkingSignature);
          if (!isBlank(block.text)) {
            Json text = Json::object();
            text.set("type", "text");
            text.set("text", sanitizeText(block.text));
            step.set("summary", Json::array({std::move(text)}));
          }
          steps.push(std::move(step));
        } else if (block.type == ContentType::Text) {
          if (block.text.empty()) continue;
          appendModelOutputText(steps, block.text);
        } else if (block.type == ContentType::ToolCall) {
          if (!signedThought) {
            Json sentinel = Json::object();
            sentinel.set("type", "thought");
            sentinel.set("signature", "skip_thought_signature_validator");
            steps.push(std::move(sentinel));
            signedThought = true;
          }
          Json step = Json::object();
          step.set("type", "function_call");
          step.set("id", block.toolCallId);
          step.set("name", block.toolName);
          step.set("arguments", block.arguments);
          steps.push(std::move(step));
        }
      }
    } else if (message.role == "toolResult") {
      std::string text;
      std::vector<const ContentBlock*> images;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        } else if (block.type == ContentType::Image) {
          images.push_back(&block);
        }
      }
      Json step = Json::object();
      step.set("type", "function_result");
      step.set("call_id", message.toolCallId);
      step.set("name", message.toolName);
      if (!images.empty()) {
        Json result = Json::array();
        if (!text.empty()) {
          Json textItem = Json::object();
          textItem.set("type", "text");
          textItem.set("text", sanitizeText(text));
          result.push(std::move(textItem));
        }
        for (const ContentBlock* image : images) result.push(convertContentBlock(*image));
        step.set("result", std::move(result));
      } else {
        step.set("result", sanitizeText(text));
      }
      if (message.isError) step.set("is_error", true);
      steps.push(std::move(step));
    }
  }
  return steps;
}

std::string buildSystemInstruction(const StreamRequest& request) {
  std::string systemText = request.systemPrompt;
  auto appendSystem = [&](const std::string& text) {
    if (text.empty()) return;
    if (!systemText.empty()) systemText += "\n\n";
    systemText += text;
  };
  for (const auto& message : request.messages) {
    if (message.role != "system") continue;
    std::string text;
    for (const auto& block : message.content) {
      if (block.type == ContentType::Text) {
        if (!text.empty()) text.push_back('\n');
        text += block.text;
      }
    }
    appendSystem(text);
  }
  return systemText;
}

Json buildRequestPayload(const Model& model, const StreamRequest& request) {
  Json body = Json::object();
  body.set("model", model.id);
  body.set("store", false);
  body.set("stream", true);

  const std::string systemInstruction = buildSystemInstruction(request);
  if (!systemInstruction.empty()) {
    body.set("system_instruction", sanitizeText(systemInstruction));
  }

  if (!request.tools.empty()) {
    Json tools = Json::array();
    for (const auto& tool : request.tools) {
      Json entry = Json::object();
      entry.set("type", "function");
      entry.set("name", tool.name);
      entry.set("description", tool.description);
      entry.set("parameters", tool.parameters);
      tools.push(std::move(entry));
    }
    body.set("tools", std::move(tools));
  }

  Json generation = Json::object();
  const std::string thinkingLevel = resolveThinkingLevel(model, request.reasoningEffort);
  if (!thinkingLevel.empty()) {
    generation.set("thinking_level", thinkingLevel);
    generation.set("thinking_summaries", "auto");
  }
  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  if (maxTokens > 0) generation.set("max_output_tokens", maxTokens);
  if (!request.tools.empty() && !request.toolChoice.empty()) {
    generation.set("tool_choice", request.toolChoice);
  }
  if (!generation.asObject().empty()) body.set("generation_config", std::move(generation));

  body.set("input", convertMessages(model, request));
  return body;
}

// ---------------------------------------------------------------------------
// HTTP error classification for the Google AI Ultra endpoint
// ---------------------------------------------------------------------------

struct GoogleInteractionsErrorBody {
  std::string message;
  std::string reason;
  bool hasQuota = false;
  bool quotaAllowance = false;
  bool hasLimit = false;
  double limit = 0;
};

std::string trimWhitespace(const std::string& value) { return trim(value); }

GoogleInteractionsErrorBody parseGoogleErrorBody(const std::string& raw) {
  GoogleInteractionsErrorBody out;
  const std::string trimmed = trimWhitespace(raw);
  std::string jsonText;
  if (!trimmed.empty() && (trimmed[0] == '[' || trimmed[0] == '{')) {
    jsonText = trimmed;
  } else {
    size_t pos = 0;
    while (pos <= trimmed.size()) {
      size_t end = trimmed.find('\n', pos);
      std::string line = end == std::string::npos ? trimmed.substr(pos)
                                                  : trimmed.substr(pos, end - pos);
      if (line.rfind("data:", 0) == 0) {
        jsonText = trimWhitespace(line.substr(5));
        break;
      }
      if (end == std::string::npos) break;
      pos = end + 1;
    }
  }
  std::string parseError;
  Json parsed = Json::parse(jsonText, &parseError);
  if (!jsonText.empty() && parseError.empty() && parsed.isArray() && !parsed.asArray().empty()) {
    Json first = parsed.asArray().front();
    parsed = std::move(first);
  }
  if (!jsonText.empty() && parseError.empty() && parsed.isObject()) {
    const Json* error = parsed.find("error");
    if (error && error->isObject()) {
      const std::string message = error->stringOr("message");
      if (!message.empty()) {
        out.message = message;
        const Json* details = error->find("details");
        if (details && details->isArray()) {
          for (const auto& detail : details->asArray()) {
            if (!detail.isObject()) continue;
            const std::string type = detail.stringOr("@type");
            if (!out.reason.empty() && out.hasQuota) continue;
            if (type.size() >= std::string("google.rpc.ErrorInfo").size() &&
                type.compare(type.size() - std::string("google.rpc.ErrorInfo").size(),
                             std::string("google.rpc.ErrorInfo").size(),
                             "google.rpc.ErrorInfo") == 0) {
              const std::string reason = detail.stringOr("reason");
              if (!reason.empty()) out.reason = reason;
            }
            if (type.size() >= std::string("google.rpc.QuotaFailure").size() &&
                type.compare(type.size() - std::string("google.rpc.QuotaFailure").size(),
                             std::string("google.rpc.QuotaFailure").size(),
                             "google.rpc.QuotaFailure") == 0) {
              const Json* violations = detail.find("violations");
              if (violations && violations->isArray()) {
                const Json* chosen = nullptr;
                for (const auto& violation : violations->asArray()) {
                  if (!violation.isObject()) continue;
                  if (!chosen) chosen = &violation;
                  const std::string quotaId = violation.stringOr("quotaId");
                  if (quotaId.find("Month") != std::string::npos ||
                      quotaId.find("Per30Days") != std::string::npos ||
                      quotaId.find("Week") != std::string::npos ||
                      quotaId.find("PerDay") != std::string::npos) {
                    chosen = &violation;
                    break;
                  }
                }
                if (chosen) {
                  const std::string quotaId = chosen->stringOr("quotaId");
                  out.hasQuota = true;
                  out.quotaAllowance = quotaId.find("Month") != std::string::npos ||
                                       quotaId.find("Per30Days") != std::string::npos ||
                                       quotaId.find("Week") != std::string::npos ||
                                       quotaId.find("PerDay") != std::string::npos;
                  const Json* value = chosen->find("quotaValue");
                  bool valid = false;
                  double limit = 0;
                  if (value && value->isNumber()) {
                    limit = value->asDouble();
                    valid = true;
                  } else if (value && value->isString()) {
                    const std::string text = trimWhitespace(value->asString());
                    if (!text.empty()) {
                      char* end = nullptr;
                      limit = std::strtod(text.c_str(), &end);
                      if (end && *end == '\0') valid = true;
                    }
                  }
                  if (valid && std::isfinite(limit)) {
                    out.hasLimit = true;
                    out.limit = limit;
                  }
                }
              }
            }
          }
        }
        return out;
      }
    }
  }
  out.message = trimmed;
  return out;
}

std::string formatDurationSeconds(int64_t seconds) {
  const int64_t totalMinutes = static_cast<int64_t>(std::ceil(seconds / 60.0));
  const int64_t days = totalMinutes / 1440;
  const int64_t hours = (totalMinutes % 1440) / 60;
  const int64_t minutes = totalMinutes % 60;
  if (days > 0) return std::to_string(days) + "d " + std::to_string(hours) + "h";
  if (hours > 0) return std::to_string(hours) + "h " + std::to_string(minutes) + "m";
  return std::to_string(minutes) + "m";
}

std::string notOnPlanMessage(const std::string& modelId) {
  return (modelId.empty() ? std::string("This model") : modelId) +
         " is not available on the Google AI Ultra plan. Choose another model.";
}

struct GoogleInteractionsErrorClassification {
  std::string message;
  bool final = false;
};

GoogleInteractionsErrorClassification classifyGoogleInteractionsErrorDetail(const HttpResult& result,
                                                                            const std::string& modelId) {
  const auto error = parseGoogleErrorBody(result.body);
  auto buildMessage = [&](const std::string& hint) {
    std::string out = std::to_string(result.status);
    if (!error.message.empty()) out += " " + error.message;
    if (!hint.empty()) out += " " + hint;
    return out;
  };
  const std::string upgradeUrl = "https://ai.dev/ultra";
  const std::string guideUrl = "https://ai.dev/connect";
  const std::string signInAgain = "Run /login to sign in again.";
  const std::string learnMore = "Learn more: " + guideUrl;
  if (result.status == 429) {
    const std::string retryAfterText = headerValue(result.headers, "retry-after");
    bool hasWait = false;
    double wait = -1;
    if (!retryAfterText.empty()) {
      char* end = nullptr;
      const double parsed = std::strtod(retryAfterText.c_str(), &end);
      if (end && *end == '\0' && std::isfinite(parsed) && parsed >= 0) {
        hasWait = true;
        wait = parsed;
      }
    }
    static const std::regex allowanceRegex(
        "reached\\s+(?:your\\s+monthly|today's)\\s+.*?(?:allowance|limit)",
        std::regex::icase);
    static const std::regex sanitizedRegex(
        "rate limit exceeded(?: for model \\S+)? \\((?:limit: (\\d+) )?"
        "(?:tokens|requests|usage|allowance) per (?:month|day)\\)",
        std::regex::icase);
    const bool allowanceMessage = std::regex_search(error.message, allowanceRegex);
    std::smatch sanitizedMatch;
    const bool hasSanitized = std::regex_search(error.message, sanitizedMatch, sanitizedRegex);
    std::string sanitizedLimit;
    if (hasSanitized && sanitizedMatch.size() >= 2) sanitizedLimit = sanitizedMatch[1].str();
    const std::string lowerMessage = toLower(error.message);
    const std::string lowerTrimmed = trim(error.message);
    const bool upgradeOnly =
        error.message.find("Please upgrade your tier") != std::string::npos &&
        error.message.find("Please retry in") == std::string::npos && !hasWait;
    const bool notOnPlan =
        sanitizedLimit == "0" ||
        (!allowanceMessage && ((error.hasLimit && error.limit == 0) || upgradeOnly));
    const bool allowance =
        allowanceMessage || hasSanitized || (error.hasQuota && error.quotaAllowance) ||
        (hasWait && wait >= 300);
    if (notOnPlan) return {buildMessage(notOnPlanMessage(modelId)), true};
    if (allowance) {
      const bool hasReset = hasWait && wait >= 300;
      const std::string resetsIn =
          hasReset ? formatDurationSeconds(static_cast<int64_t>(wait)) : std::string();
      std::string hint;
      if (allowanceMessage) {
        if (hasReset) hint += "Resets in " + resetsIn + ".";
        if (!hint.empty()) hint += " ";
        hint += learnMore;
      } else {
        hint = "Monthly Google AI Ultra allowance reached";
        if (hasReset) hint += " (resets in " + resetsIn + ")";
        hint += ". Use a Gemini API key until then. " + learnMore;
      }
      return {buildMessage(hint), true};
    }
    return {buildMessage(""), false};
  }
  if (result.status == 400) {
    static const std::regex notSupportedRegex(
        "not supported for per-user quota|(?:isn't|aren't) supported for this request",
        std::regex::icase);
    if (std::regex_search(error.message, notSupportedRegex)) {
      return {buildMessage(notOnPlanMessage(modelId)), false};
    }
  }
  if (result.status == 401) return {buildMessage(signInAgain), false};
  if (result.status == 403) {
    static const std::regex insufficientScopes("insufficient authentication scopes",
                                               std::regex::icase);
    static const std::regex oauthNotAuthorized("oauth client is not authorized",
                                               std::regex::icase);
    if (error.reason == "ACCESS_TOKEN_SCOPE_INSUFFICIENT" ||
        std::regex_search(error.message, insufficientScopes)) {
      return {buildMessage(signInAgain), false};
    }
    if (error.reason == "SERVICE_DISABLED" ||
        std::regex_search(error.message, oauthNotAuthorized)) {
      return {buildMessage("The Google AI Ultra plan is currently unavailable in Pi."), false};
    }
  }
  if (result.status == 402 || result.status == 403) {
    return {buildMessage("Your Google account does not have an eligible Google AI Ultra plan. "
                         "Upgrade at " + upgradeUrl + ", or use a Gemini API key."),
            false};
  }
  return {buildMessage(""), false};
}

std::string classifyGoogleInteractionsError(const HttpResult& result, const std::string& modelId) {
  return classifyGoogleInteractionsErrorDetail(result, modelId).message;
}

// ---------------------------------------------------------------------------
// Stream decoder
// ---------------------------------------------------------------------------

StopReason mapGoogleInteractionStatus(const std::string& status) {
  if (status == "completed") return StopReason::Stop;
  if (status == "requires_action") return StopReason::ToolUse;
  if (status == "incomplete") return StopReason::Length;
  return StopReason::Error;
}

class GoogleInteractionsStreamDecoder final : public StreamDecoder {
 public:
  explicit GoogleInteractionsStreamDecoder(const Model& model) : model_(model) {
    message_.api = model.api.empty() ? "google-interactions" : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    if (event.data.empty()) return;
    if (event.data == "[DONE]") return;
    ensureStarted(sink);
    std::string parseError;
    Json chunk = Json::parse(event.data, &parseError);
    if (!parseError.empty() || !chunk.isObject()) {
      fail("Could not parse Google Interactions SSE event: " +
           (parseError.empty() ? std::string("expected object") : parseError));
      return;
    }
    const std::string eventType = chunk.stringOr("event_type");
    if (eventType == "step.start") {
      handleStepStart(chunk, sink);
    } else if (eventType == "step.delta") {
      handleStepDelta(chunk, sink);
    } else if (eventType == "step.stop") {
      handleStepStop(chunk, sink);
    } else if (eventType == "interaction.completed") {
      handleInteractionCompleted(chunk);
    } else if (eventType == "error") {
      const Json* error = chunk.find("error");
      std::string message = "Google stream error";
      if (error && error->isObject()) {
        const std::string nested = error->stringOr("message");
        if (!nested.empty()) message = nested;
      } else if (error && error->isString() && !error->asString().empty()) {
        message = error->asString();
      }
      fail(message);
    }
  }

  void finish(const StreamEventSink& sink) override {
    if (finished_) return;
    finished_ = true;
    if (failed_) {
      if (message_.stopReason != StopReason::Aborted) message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = message_.stopReason;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (!completed_) {
      ensureStarted(sink);
      fail("Google stream ended before interaction.completed");
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }
    message_.rawStopReason = status_;
    const StopReason reason = mapGoogleInteractionStatus(status_);
    if (reason == StopReason::Error) {
      fail("Interaction ended with status " + status_);
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }
    message_.stopReason = reason;
    StreamEvent done;
    done.type = StreamEvent::Type::Done;
    done.reason = reason;
    done.partial = &message_;
    sink(done);
  }

  void failWith(const std::string& error, StopReason reason) override {
    failed_ = true;
    error_ = error;
    message_.stopReason = reason;
    message_.errorMessage = error;
  }

  void abortWith(const std::string& error) override {
    error_ = error;
    message_.stopReason = StopReason::Aborted;
    message_.errorMessage = error;
  }

  const AssistantMessage& message() const override { return message_; }
  bool finished() const override { return finished_; }
  bool failed() const override { return failed_; }
  const std::string& error() const override { return error_; }

 private:
  void fail(std::string error) {
    if (failed_) return;
    failed_ = true;
    error_ = std::move(error);
  }

  void ensureStarted(const StreamEventSink& sink) {
    if (started_) return;
    started_ = true;
    emit(sink, StreamEvent::Type::Start, -1);
  }

  void emit(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.partial = &message_;
    sink(event);
  }

  void emitDelta(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex,
                 const std::string& delta) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.delta = delta;
    event.partial = &message_;
    sink(event);
  }

  void handleStepStart(const Json& chunk, const StreamEventSink& sink) {
    const int index = static_cast<int>(chunk.intOr("index", -1));
    const Json* step = chunk.find("step");
    if (index < 0 || !step || !step->isObject()) return;
    const std::string type = step->stringOr("type");
    if (type == "thought") {
      ContentBlock block = ContentBlock::makeThinking("");
      const std::string signature = step->stringOr("signature");
      if (!signature.empty()) block.thinkingSignature = signature;
      message_.content.push_back(std::move(block));
      const int contentIndex = static_cast<int>(message_.content.size()) - 1;
      blocks_[index] = contentIndex;
      emit(sink, StreamEvent::Type::ThinkingStart, contentIndex);
    } else if (type == "model_output") {
      message_.content.push_back(ContentBlock::makeText(""));
      const int contentIndex = static_cast<int>(message_.content.size()) - 1;
      blocks_[index] = contentIndex;
      emit(sink, StreamEvent::Type::TextStart, contentIndex);
    } else if (type == "function_call") {
      const std::string id = step->stringOr("id");
      const std::string name = step->stringOr("name");
      message_.content.push_back(ContentBlock::makeToolCall(id, name, Json::object()));
      const int contentIndex = static_cast<int>(message_.content.size()) - 1;
      blocks_[index] = contentIndex;
      rawArguments_[index] = "";
      emit(sink, StreamEvent::Type::ToolCallStart, contentIndex);
    }
    // Server-side tool steps (code execution, URL context, search) are not sent
    // and not shown yet.
  }

  void handleStepDelta(const Json& chunk, const StreamEventSink& sink) {
    const int index = static_cast<int>(chunk.intOr("index", -1));
    auto found = blocks_.find(index);
    if (found == blocks_.end()) return;
    const int contentIndex = found->second;
    if (contentIndex < 0 || contentIndex >= static_cast<int>(message_.content.size())) return;
    const Json* delta = chunk.find("delta");
    if (!delta || !delta->isObject()) return;
    ContentBlock& block = message_.content[static_cast<size_t>(contentIndex)];
    const std::string type = delta->stringOr("type");
    if (type == "text" && block.type == ContentType::Text) {
      const std::string text = delta->stringOr("text");
      block.text += text;
      emitDelta(sink, StreamEvent::Type::TextDelta, contentIndex, text);
    } else if (type == "thought_summary" && block.type == ContentType::Thinking) {
      const Json* content = delta->find("content");
      if (!content || !content->isObject() || content->stringOr("type") != "text") return;
      const std::string text = content->stringOr("text");
      if (text.empty()) return;
      block.text += text;
      emitDelta(sink, StreamEvent::Type::ThinkingDelta, contentIndex, text);
    } else if (type == "thought_signature" && block.type == ContentType::Thinking) {
      const std::string signature = delta->stringOr("signature");
      if (!signature.empty()) block.thinkingSignature += signature;
    } else if (type == "arguments_delta" && block.type == ContentType::ToolCall) {
      const std::string args = delta->stringOr("arguments");
      if (args.empty()) return;
      rawArguments_[index] += args;
      const std::string& raw = rawArguments_[index];
      std::string parseError;
      Json parsed = Json::parse(raw, &parseError);
      if (parseError.empty() && parsed.isObject()) block.arguments = std::move(parsed);
      emitDelta(sink, StreamEvent::Type::ToolCallDelta, contentIndex, args);
    }
  }

  void handleStepStop(const Json& chunk, const StreamEventSink& sink) {
    const int index = static_cast<int>(chunk.intOr("index", -1));
    auto found = blocks_.find(index);
    if (found == blocks_.end()) return;
    const int contentIndex = found->second;
    blocks_.erase(found);
    if (contentIndex < 0 || contentIndex >= static_cast<int>(message_.content.size())) {
      rawArguments_.erase(index);
      return;
    }
    ContentBlock& block = message_.content[static_cast<size_t>(contentIndex)];
    if (block.type == ContentType::Text) {
      StreamEvent event;
      event.type = StreamEvent::Type::TextEnd;
      event.contentIndex = contentIndex;
      event.content = block.text;
      event.partial = &message_;
      sink(event);
    } else if (block.type == ContentType::Thinking) {
      StreamEvent event;
      event.type = StreamEvent::Type::ThinkingEnd;
      event.contentIndex = contentIndex;
      event.content = block.text;
      event.partial = &message_;
      sink(event);
    } else if (block.type == ContentType::ToolCall) {
      const std::string raw = rawArguments_[index];
      rawArguments_.erase(index);
      if (raw.empty()) {
        block.arguments = Json::object();
      } else {
        std::string parseError;
        Json parsed = Json::parse(raw, &parseError);
        if (!parseError.empty() || !parsed.isObject()) {
          block.arguments = Json::object();
          block.argumentsError =
              parseError.empty()
                  ? ("Tool arguments must be a JSON object: " + raw)
                  : ("Invalid tool arguments JSON: " + parseError + "; raw=" + raw);
        } else {
          block.arguments = std::move(parsed);
        }
      }
      StreamEvent event;
      event.type = StreamEvent::Type::ToolCallEnd;
      event.contentIndex = contentIndex;
      event.toolCall = &block;
      event.partial = &message_;
      sink(event);
    } else {
      rawArguments_.erase(index);
    }
  }

  void handleInteractionCompleted(const Json& chunk) {
    completed_ = true;
    const Json* interaction = chunk.find("interaction");
    if (!interaction || !interaction->isObject()) return;
    const std::string id = interaction->stringOr("id");
    if (!id.empty() && (!message_.responseId || message_.responseId->empty())) {
      message_.responseId = id;
    }
    status_ = interaction->stringOr("status");
    if (const Json* usage = interaction->find("usage"); usage && usage->isObject()) {
      const int64_t cached = usage->intOr("total_cached_tokens", 0);
      const int64_t thought = usage->intOr("total_thought_tokens", 0);
      message_.usage.input = usage->intOr("total_input_tokens", 0) - cached;
      message_.usage.output = usage->intOr("total_output_tokens", 0) + thought;
      message_.usage.cacheRead = cached;
      message_.usage.cacheWrite = 0;
      message_.usage.reasoning = thought;
      message_.usage.totalTokens = usage->intOr("total_tokens", 0);
      applyCost(model_, message_.usage);
    }
  }

  Model model_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool completed_ = false;
  std::string status_;
  std::string error_;
  std::map<int, int> blocks_;
  std::map<int, std::string> rawArguments_;
};

}  // namespace

PreparedRequest GoogleInteractionsAdapter::buildRequest(const ProviderConfig& provider,
                                                        const Model& model,
                                                        const StreamRequest& request) const {
  modelId_ = model.id;
  std::string baseUrl = trimTrailingSlash(!model.baseUrl.empty() ? model.baseUrl : provider.baseUrl);
  if (baseUrl.empty()) baseUrl = "https://generativelanguage.googleapis.com/v1beta";

  PreparedRequest prepared;
  prepared.url = baseUrl + "/interactions:createPerUserQuota";
  prepared.headers.emplace_back("Accept", "text/event-stream");
  prepared.headers.emplace_back("Content-Type", "application/json");
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);

  if (!hasHeader(prepared.headers, "authorization")) {
    const std::string providerId = model.provider.empty() ? provider.id : model.provider;
    throw std::runtime_error("No credentials for provider: " + providerId);
  }
  prepared.body = buildRequestPayload(model, request).dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> GoogleInteractionsAdapter::createDecoder(
    const Model& model) const {
  return std::make_unique<GoogleInteractionsStreamDecoder>(model);
}

std::string GoogleInteractionsAdapter::formatHttpError(const HttpResult& result) const {
  return classifyGoogleInteractionsError(result, modelId_);
}

bool GoogleInteractionsAdapter::shouldSkipHttpRetry(const HttpResult& result,
                                                    const std::string& formattedError) const {
  (void)formattedError;
  if (result.status == 429) {
    return classifyGoogleInteractionsErrorDetail(result, modelId_).final;
  }
  return false;
}

}  // namespace pi::ai
