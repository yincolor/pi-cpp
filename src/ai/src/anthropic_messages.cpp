#include "pi/ai/anthropic_messages.hpp"

#include "pi/ai/identity.hpp"
#include "pi/ai/cloudflare.hpp"
#include "pi/ai/constrained_sampling.hpp"
#include "pi/ai/strict_tool_rejections.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

constexpr const char* kAnthropicVersion = "2023-06-01";

Json convertUserContent(const std::vector<ContentBlock>& blocks) {
  bool hasImage = false;
  for (const auto& block : blocks) {
    if (block.type == ContentType::Image) hasImage = true;
  }
  if (!hasImage) {
    std::string text;
    for (const auto& block : blocks) {
      if (block.type == ContentType::Text) {
        if (!text.empty()) text.push_back('\n');
        text += block.text;
      }
    }
    return Json(text);
  }
  Json parts = Json::array();
  for (const auto& block : blocks) {
    if (block.type == ContentType::Text) {
      if (block.text.empty()) continue;
      Json part = Json::object();
      part.set("type", "text");
      part.set("text", block.text);
      parts.push(part);
    } else if (block.type == ContentType::Image) {
      Json source = Json::object();
      source.set("type", "base64");
      source.set("media_type", block.mimeType);
      source.set("data", block.imageData);
      Json part = Json::object();
      part.set("type", "image");
      part.set("source", source);
      parts.push(part);
    }
  }
  return parts;
}

const std::vector<std::string>& claudeCodeToolNames() {
  static const std::vector<std::string> names = {
      "Read", "Write", "Edit", "Bash", "Grep", "Glob", "AskUserQuestion",
      "EnterPlanMode", "ExitPlanMode", "KillShell", "NotebookEdit", "Skill",
      "Task", "TaskOutput", "TodoWrite", "WebFetch", "WebSearch"};
  return names;
}

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string toClaudeCodeName(const std::string& name) {
  const std::string lower = toLowerAscii(name);
  for (const auto& candidate : claudeCodeToolNames()) {
    if (toLowerAscii(candidate) == lower) return candidate;
  }
  return name;
}

std::string fromClaudeCodeName(const std::string& name,
                               const std::map<std::string, std::string>& toolNames) {
  auto found = toolNames.find(toLowerAscii(name));
  return found == toolNames.end() ? name : found->second;
}

std::string resolveAnthropicCacheRetention(const StreamRequest& request) {
  if (!request.cacheRetention.empty()) return request.cacheRetention;
  const char* env = std::getenv("PI_CACHE_RETENTION");
  if (env) {
    const std::string value(env);
    if (value == "long") return "long";
    if (value == "none") return "none";
  }
  return "short";
}

Json makeAnthropicCacheControl(const Model& model, const std::string& retention) {
  if (retention == "none") return Json();
  Json cacheControl = Json::object();
  cacheControl.set("type", "ephemeral");
  if (retention == "long" && modelCompatBool(model, "supportsLongCacheRetention", true)) {
    cacheControl.set("ttl", "1h");
  }
  return cacheControl;
}

bool isAnthropicStrictUnsupportedKeyword(const std::string& key, const Json& value) {
  static const std::set<std::string> unsupported = {
      "minimum", "maximum", "exclusiveMinimum", "exclusiveMaximum", "multipleOf",
      "maxItems", "uniqueItems", "minContains", "maxContains", "minProperties",
      "maxProperties"};
  if (unsupported.count(key)) return true;
  if (key == "minItems") {
    return !value.isNumber() || (value.asDouble() != 0.0 && value.asDouble() != 1.0);
  }
  if (key == "format") {
    if (!value.isString()) return true;
    static const std::set<std::string> formats = {"date-time", "time", "date", "duration",
                                                    "email", "hostname", "uri", "ipv4",
                                                    "ipv6", "uuid"};
    return !formats.count(value.asString());
  }
  return false;
}

Json anthropicInputSchema(const Json& parameters, bool strict) {
  Json base = Json::object();
  base.set("type", "object");
  const Json* properties = parameters.isObject() ? parameters.find("properties") : nullptr;
  base.set("properties", properties && properties->isObject() ? *properties : Json::object());
  const Json* required = parameters.isObject() ? parameters.find("required") : nullptr;
  base.set("required", required && required->isArray() ? *required : Json::array());
  if (parameters.isObject()) {
    for (const char* key : {"additionalProperties", "$schema", "$defs", "definitions"}) {
      if (const Json* value = parameters.find(key)) base.set(key, *value);
    }
  }
  if (!strict || !parameters.isObject()) return base;
  Json full = parameters;
  for (const auto& kv : base.asObject()) full.set(kv.first, kv.second);
  return full;
}

Json convertTools(const std::vector<ToolDefinition>& tools, const Model& model,
                  bool claudeCodeNames, const Json& cacheControl,
                  bool supportsCacheControlOnTools, bool disablePreferredStrictTools) {
  Json result = Json::array();
  const bool supportsStrict = modelCompatBool(model, "supportsStrictTools", false);
  for (size_t index = 0; index < tools.size(); ++index) {
    const auto& tool = tools[index];
    bool strictValue = false;
    Json parameters = tool.parameters;
    if (!(disablePreferredStrictTools && prefersJsonSchemaStrictSampling(tool))) {
      StrictToolResolution strict = resolveJsonSchemaStrictSampling(
          tool, supportsStrict, isAnthropicStrictUnsupportedKeyword);
      if (!strict.error.empty()) throw std::runtime_error(strict.error);
      strictValue = strict.strict;
      parameters = strict.parameters;
    }
    Json entry = Json::object();
    entry.set("name", claudeCodeNames ? toClaudeCodeName(tool.name) : tool.name);
    if (!tool.description.empty()) entry.set("description", tool.description);
    entry.set("input_schema", anthropicInputSchema(parameters, strictValue));
    if (strictValue) entry.set("strict", true);
    if (cacheControl.isObject() && supportsCacheControlOnTools && index + 1 == tools.size()) {
      entry.set("cache_control", cacheControl);
    }
    result.push(entry);
  }
  return result;
}

void applyAnthropicCacheControl(Json& messages, const Json& cacheControl) {
  if (!cacheControl.isObject() || !messages.isArray() || messages.asArray().empty()) return;
  Json& last = messages.asArray().back();
  if (!last.isObject() || last.stringOr("role") != "user") return;
  Json* content = nullptr;
  for (auto& kv : last.asObject()) {
    if (kv.first == "content") {
      content = &kv.second;
      break;
    }
  }
  if (!content) return;
  if (content->isString()) {
    Json block = Json::object();
    block.set("type", "text");
    block.set("text", content->asString());
    block.set("cache_control", cacheControl);
    Json array = Json::array();
    array.push(std::move(block));
    *content = std::move(array);
    return;
  }
  if (content->isArray() && !content->asArray().empty()) {
    Json& lastBlock = content->asArray().back();
    if (!lastBlock.isObject()) return;
    const std::string type = lastBlock.stringOr("type");
    if (type == "text" || type == "image" || type == "tool_result") {
      lastBlock.set("cache_control", cacheControl);
    }
  }
}

std::string normalizeToolCallId(const std::string& id) {
  std::string out;
  out.reserve(id.size());
  for (unsigned char c : id) {
    if (std::isalnum(c) || c == '_' || c == '-') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('_');
    }
    if (out.size() == 64) break;
  }
  return out;
}

class AnthropicStreamDecoder final : public StreamDecoder {
 public:
  explicit AnthropicStreamDecoder(const Model& model,
                                  std::map<std::string, std::string> toolNames = {})
      : model_(model), toolNames_(std::move(toolNames)) {
    message_.api = model.api.empty() ? "anthropic-messages" : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    if (event.event == "error") {
      fail(event.data.empty() ? "Anthropic stream error" : event.data);
      return;
    }
    // Anthropic sends several auxiliary events (ping, etc.); only handle
    // message events, matching pi.
    static const char* kKnown[] = {"message_start", "message_delta", "message_stop", "content_block_start",
                                   "content_block_delta", "content_block_stop"};
    bool known = false;
    for (const char* name : kKnown) {
      if (event.event == name) {
        known = true;
        break;
      }
    }
    if (event.event.empty()) {
      // Some proxies omit event names; fall back to the JSON `type` field.
      known = true;
    }
    if (!known) return;
    if (event.data.empty()) return;

    std::string parseError;
    Json json = Json::parse(event.data, &parseError);
    if (!parseError.empty()) {
      fail("Could not parse Anthropic SSE event: " + parseError);
      return;
    }
    if (!json.isObject()) return;
    const std::string type = json.stringOr("type", event.event);
    if (type == "ping" || type.empty()) return;

    if (!started_) {
      started_ = true;
      emit(sink, StreamEvent::Type::Start, -1);
    }

    if (type == "message_start") {
      if (sawMessageStart_ || messageStop_) {
        fail("Unexpected Anthropic message_start");
        return;
      }
      sawMessageStart_ = true;
      const Json* message = json.find("message");
      if (!message || !message->isObject()) return;
      const std::string id = message->stringOr("id");
      if (!id.empty()) message_.responseId = id;
      const std::string responseModel = message->stringOr("model");
      if (!responseModel.empty() && responseModel != model_.id) {
        message_.responseModel = responseModel;
      }
      const Json* usage = message->find("usage");
      if (usage && usage->isObject()) {
        const int64_t input = usage->intOr("input_tokens", 0);
        const int64_t output = usage->intOr("output_tokens", 0);
        const int64_t cacheRead = usage->intOr("cache_read_input_tokens", 0);
        const int64_t cacheWrite = usage->intOr("cache_creation_input_tokens", 0);
        message_.usage.input = input;
        message_.usage.output = output;
        message_.usage.cacheRead = cacheRead;
        message_.usage.cacheWrite = cacheWrite;
        if (const Json* cacheCreation = usage->find("cache_creation");
            cacheCreation && cacheCreation->isObject()) {
          if (const Json* h1 = cacheCreation->find("ephemeral_1h_input_tokens"); h1 && h1->isNumber()) {
            message_.usage.cacheWrite1h = h1->asInt();
          }
        }
        message_.usage.totalTokens = input + output + cacheRead + cacheWrite;
        applyCost(model_, message_.usage);
      }
    } else if (type == "content_block_start") {
      const int blockIndex = static_cast<int>(json.intOr("index", -1));
      const Json* contentBlock = json.find("content_block");
      if (!contentBlock || !contentBlock->isObject() || blockIndex < 0) return;
      const std::string blockType = contentBlock->stringOr("type");
      if (blockType == "text") {
        message_.content.push_back(ContentBlock::makeText(contentBlock->stringOr("text")));
        openBlocks_[blockIndex] = {static_cast<int>(message_.content.size()) - 1, false};
        emit(sink, StreamEvent::Type::TextStart, static_cast<int>(message_.content.size()) - 1);
      } else if (blockType == "thinking") {
        message_.content.push_back(
            ContentBlock::makeThinking(contentBlock->stringOr("thinking"), contentBlock->stringOr("signature")));
        openBlocks_[blockIndex] = {static_cast<int>(message_.content.size()) - 1, false};
        emit(sink, StreamEvent::Type::ThinkingStart, static_cast<int>(message_.content.size()) - 1);
      } else if (blockType == "redacted_thinking") {
        ContentBlock block = ContentBlock::makeThinking("[Reasoning redacted]", contentBlock->stringOr("data"));
        block.redacted = true;
        message_.content.push_back(std::move(block));
        openBlocks_[blockIndex] = {static_cast<int>(message_.content.size()) - 1, false};
        emit(sink, StreamEvent::Type::ThinkingStart, static_cast<int>(message_.content.size()) - 1);
      } else if (blockType == "tool_use") {
        ContentBlock block = ContentBlock::makeToolCall(
            contentBlock->stringOr("id"),
            fromClaudeCodeName(contentBlock->stringOr("name"), toolNames_), Json::object());
        if (const Json* input = contentBlock->find("input"); input && input->isObject()) {
          block.arguments = *input;
        }
        message_.content.push_back(std::move(block));
        const int contentIndex = static_cast<int>(message_.content.size()) - 1;
        toolArgsRaw_.resize(message_.content.size());
        openBlocks_[blockIndex] = {contentIndex, true};
        emit(sink, StreamEvent::Type::ToolCallStart, contentIndex);
      }
    } else if (type == "content_block_delta") {
      const int blockIndex = static_cast<int>(json.intOr("index", -1));
      auto openIt = openBlocks_.find(blockIndex);
      if (openIt == openBlocks_.end()) return;
      const int contentIndex = openIt->second.contentIndex;
      const Json* delta = json.find("delta");
      if (!delta || !delta->isObject()) return;
      const std::string deltaType = delta->stringOr("type");
      if (contentIndex < 0 || contentIndex >= static_cast<int>(message_.content.size())) return;
      ContentBlock& block = message_.content[static_cast<size_t>(contentIndex)];
      if (deltaType == "text_delta" && block.type == ContentType::Text) {
        const std::string text = delta->stringOr("text");
        block.text += text;
        emitDelta(sink, StreamEvent::Type::TextDelta, contentIndex, text);
      } else if (deltaType == "thinking_delta" && block.type == ContentType::Thinking) {
        const std::string thinking = delta->stringOr("thinking");
        block.text += thinking;
        emitDelta(sink, StreamEvent::Type::ThinkingDelta, contentIndex, thinking);
      } else if (deltaType == "input_json_delta" && block.type == ContentType::ToolCall) {
        const std::string partial = delta->stringOr("partial_json");
        toolArgsRaw_[static_cast<size_t>(contentIndex)] += partial;
        emitDelta(sink, StreamEvent::Type::ToolCallDelta, contentIndex, partial);
      } else if (deltaType == "signature_delta" && block.type == ContentType::Thinking) {
        block.thinkingSignature += delta->stringOr("signature");
      }
    } else if (type == "content_block_stop") {
      const int blockIndex = static_cast<int>(json.intOr("index", -1));
      auto it = openBlocks_.find(blockIndex);
      if (it == openBlocks_.end()) return;
      const int contentIndex = it->second.contentIndex;
      openBlocks_.erase(it);
      if (contentIndex < 0 || contentIndex >= static_cast<int>(message_.content.size())) return;
      ContentBlock& block = message_.content[static_cast<size_t>(contentIndex)];
      if (block.type == ContentType::Text) {
        StreamEvent endEvent;
        endEvent.type = StreamEvent::Type::TextEnd;
        endEvent.contentIndex = contentIndex;
        endEvent.content = block.text;
        endEvent.partial = &message_;
        sink(endEvent);
      } else if (block.type == ContentType::Thinking) {
        StreamEvent endEvent;
        endEvent.type = StreamEvent::Type::ThinkingEnd;
        endEvent.contentIndex = contentIndex;
        endEvent.content = block.text;
        endEvent.partial = &message_;
        sink(endEvent);
      } else if (block.type == ContentType::ToolCall) {
        finalizeToolCall(static_cast<size_t>(contentIndex));
        StreamEvent endEvent;
        endEvent.type = StreamEvent::Type::ToolCallEnd;
        endEvent.contentIndex = contentIndex;
        endEvent.toolCall = &block;
        endEvent.partial = &message_;
        sink(endEvent);
      }
    } else if (type == "message_delta") {
      if (const Json* delta = json.find("delta"); delta && delta->isObject()) {
        const std::string stopReason = delta->stringOr("stop_reason");
        if (!stopReason.empty()) {
          message_.rawStopReason = stopReason;
          std::string errorMessage;
          message_.stopReason = mapAnthropicStopReason(stopReason, &errorMessage);
          if (!errorMessage.empty()) message_.errorMessage = errorMessage;
          hasStopReason_ = true;
        }
      }
      const Json* usage = json.find("usage");
      if (usage && usage->isObject()) {
        if (const Json* input = usage->find("input_tokens"); input && input->isNumber()) {
          message_.usage.input = input->asInt();
        }
        if (const Json* output = usage->find("output_tokens"); output && output->isNumber()) {
          message_.usage.output = output->asInt();
        }
        if (const Json* cacheRead = usage->find("cache_read_input_tokens");
            cacheRead && cacheRead->isNumber()) {
          message_.usage.cacheRead = cacheRead->asInt();
        }
        if (const Json* cacheWrite = usage->find("cache_creation_input_tokens");
            cacheWrite && cacheWrite->isNumber()) {
          message_.usage.cacheWrite = cacheWrite->asInt();
        }
        if (const Json* cacheCreation = usage->find("cache_creation");
            cacheCreation && cacheCreation->isObject()) {
          if (const Json* h1 = cacheCreation->find("ephemeral_1h_input_tokens"); h1 && h1->isNumber()) {
            message_.usage.cacheWrite1h = h1->asInt();
          }
        }
        if (const Json* outputDetails = usage->find("output_tokens_details");
            outputDetails && outputDetails->isObject()) {
          if (const Json* thinking = outputDetails->find("thinking_tokens"); thinking && thinking->isNumber()) {
            message_.usage.reasoning = thinking->asInt();
          }
        }
        message_.usage.totalTokens = message_.usage.input + message_.usage.output + message_.usage.cacheRead +
                                     message_.usage.cacheWrite;
        applyCost(model_, message_.usage);
      }
    } else if (type == "message_stop") {
      messageStop_ = true;
    }
  }

  void finish(const StreamEventSink& sink) override {
    if (finished_) return;
    finished_ = true;

    if (failed_) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      emitError(sink, StopReason::Error);
      return;
    }
    if (sawMessageStart_ && !messageStop_) {
      fail("Anthropic stream ended before message_stop");
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      emitError(sink, StopReason::Error);
      return;
    }
    if (message_.stopReason == StopReason::Error || message_.stopReason == StopReason::Aborted) {
      if (!message_.errorMessage) message_.errorMessage = "Anthropic returned an error stop reason";
      emitError(sink, message_.stopReason);
      return;
    }
    if (!hasStopReason_ || message_.stopReason == StopReason::Pending) {
      fail("Anthropic stream ended without a stop reason");
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      emitError(sink, StopReason::Error);
      return;
    }

    // Close any blocks that were never explicitly stopped (malformed proxy).
    for (auto& entry : openBlocks_) {
      const int contentIndex = entry.second.contentIndex;
      if (contentIndex < 0 || contentIndex >= static_cast<int>(message_.content.size())) continue;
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
        finalizeToolCall(static_cast<size_t>(contentIndex));
        StreamEvent event;
        event.type = StreamEvent::Type::ToolCallEnd;
        event.contentIndex = contentIndex;
        event.toolCall = &block;
        event.partial = &message_;
        sink(event);
      }
    }
    openBlocks_.clear();

    StreamEvent done;
    done.type = StreamEvent::Type::Done;
    done.reason = message_.stopReason;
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
  void appendDiagnostic(const Json& diagnostic) override {
    appendAssistantMessageDiagnostic(message_, diagnostic);
  }

 private:
  struct OpenBlock {
    int contentIndex = -1;
    bool isTool = false;
  };

  void emitError(const StreamEventSink& sink, StopReason reason) {
    StreamEvent event;
    event.type = StreamEvent::Type::Error;
    event.reason = reason;
    event.partial = &message_;
    sink(event);
  }

  void emit(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.partial = &message_;
    sink(event);
  }

  void emitDelta(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex, const std::string& delta) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.delta = delta;
    event.partial = &message_;
    sink(event);
  }

  void fail(std::string error) {
    if (failed_) return;
    failed_ = true;
    error_ = std::move(error);
  }

  void finalizeToolCall(size_t contentIndex) {
    ContentBlock& block = message_.content[contentIndex];
    if (contentIndex >= toolArgsRaw_.size()) return;
    const std::string& raw = toolArgsRaw_[contentIndex];
    if (raw.empty()) return;  // keep initial `input` object from content_block_start
    std::string parseError;
    Json parsed = Json::parse(raw, &parseError);
    if (!parseError.empty() || !parsed.isObject()) {
      block.arguments = Json::object();
      block.argumentsError = parseError.empty() ? ("Tool arguments must be a JSON object: " + raw)
                                                : ("Invalid tool arguments JSON: " + parseError + "; raw=" + raw);
      return;
    }
    block.arguments = std::move(parsed);
  }

  Model model_;
  std::map<std::string, std::string> toolNames_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool sawMessageStart_ = false;
  bool messageStop_ = false;
  bool hasStopReason_ = false;
  std::string error_;
  std::map<int, OpenBlock> openBlocks_;
  std::vector<std::string> toolArgsRaw_;
};

}  // namespace

PreparedRequest AnthropicMessagesAdapter::buildRequest(const ProviderConfig& provider, const Model& model,
                                                       const StreamRequest& request) const {
  PreparedRequest prepared;
  std::string baseUrl = trimTrailingSlash(resolveCloudflareBaseUrl(
      !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl, provider));
  if (baseUrl.size() >= 11 && baseUrl.compare(baseUrl.size() - 11, 11, "/v1/messages") == 0) {
    prepared.url = baseUrl;
  } else if (baseUrl.size() >= 3 && baseUrl.compare(baseUrl.size() - 3, 3, "/v1") == 0) {
    prepared.url = baseUrl + "/messages";
  } else {
    prepared.url = baseUrl + "/v1/messages";
  }

  const std::string apiKey = resolveApiKey(provider);
  const bool isOAuthToken = apiKey.find("sk-ant-oat") != std::string::npos;
  const bool claudeCodeNames = isOAuthToken &&
      modelCompatBool(model, "claudeCodeToolNames", true);
  prepared.headers.emplace_back("Content-Type", "application/json");
  prepared.headers.emplace_back("Accept", "text/event-stream");
  prepared.headers.emplace_back("anthropic-version", kAnthropicVersion);
  if (provider.authScheme == "bearer") {
    appendAuthHeaders(provider, apiKey, prepared.headers);
  } else if (isOAuthToken) {
    if (!isHeaderSuppressed(provider, "authorization")) {
      prepared.headers.emplace_back("Authorization", "Bearer " + apiKey);
    }
    prepared.headers.emplace_back("user-agent", "claude-cli/2.1.322");
    prepared.headers.emplace_back("x-app", "cli");
  } else if (!apiKey.empty()) {
    if (!isHeaderSuppressed(provider, "x-api-key")) {
      prepared.headers.emplace_back("x-api-key", apiKey);
    }
  }
  const bool openRouter = provider.id == "openrouter" ||
                          baseUrl.find("openrouter.ai") != std::string::npos;
  const std::string cacheRetention = resolveAnthropicCacheRetention(request);
  const bool cacheDisabled = cacheRetention == "none";
  const Json cacheControl = makeAnthropicCacheControl(model, cacheRetention);
  const bool disablePreferredStrictTools =
      request.disablePreferredStrictTools || haveStrictToolsBeenRejected(request.sessionId);
  if (!request.sessionId.empty() && !cacheDisabled &&
      modelCompatBool(model, "sendSessionAffinityHeaders", openRouter)) {
    const std::string format =
        modelCompatString(model, "sessionAffinityFormat", openRouter ? "openrouter" : "openai");
    const std::string header = format == "openrouter" ? "x-session-id" : "x-session-affinity";
    prepared.headers.emplace_back(header, request.sessionId);
  }
  if (!isOAuthToken) appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);
  if (isOAuthToken) {
    bool hasConfiguredBeta = false;
    for (const auto& header : prepared.headers) {
      std::string lower = header.first;
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (lower == "anthropic-beta") {
        hasConfiguredBeta = true;
        break;
      }
    }
    if (!hasConfiguredBeta) {
      std::string beta = "claude-code-20250219,oauth-2025-04-20";
      bool adaptiveForced = false;
      if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
        if (const Json* forced = compat->find("forceAdaptiveThinking");
            forced && forced->isBool() && forced->asBool()) {
          adaptiveForced = true;
        }
      }
      if (model.reasoning && !request.reasoningEffort.empty() && !adaptiveForced) {
        beta += ",interleaved-thinking-2025-05-14";
      }
      prepared.headers.emplace_back("anthropic-beta", beta);
    }
  }

  Json body = Json::object();
  body.set("model", model.id);
  body.set("stream", true);
  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  body.set("max_tokens", maxTokens);

  std::string systemText = request.systemPrompt;
  Json messages = Json::array();
  for (const auto& message : request.messages) {
    if (message.role == "system") {
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!systemText.empty()) systemText.push_back('\n');
          systemText += block.text;
        }
      }
    } else if (message.role == "user") {
      Json entry = Json::object();
      entry.set("role", "user");
      entry.set("content", convertUserContent(message.content));
      messages.push(entry);
    } else if (message.role == "assistant") {
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (block.text.empty()) continue;
          Json item = Json::object();
          item.set("type", "text");
          item.set("text", block.text);
          content.push(item);
        } else if (block.type == ContentType::Thinking) {
          if (block.redacted) {
            Json item = Json::object();
            item.set("type", "redacted_thinking");
            item.set("data", block.thinkingSignature);
            content.push(item);
          } else if (!block.thinkingSignature.empty()) {
            Json item = Json::object();
            item.set("type", "thinking");
            item.set("thinking", block.text);
            item.set("signature", block.thinkingSignature);
            content.push(item);
          }
        } else if (block.type == ContentType::ToolCall) {
          Json item = Json::object();
          item.set("type", "tool_use");
          item.set("id", normalizeToolCallId(block.toolCallId));
          item.set("name", claudeCodeNames ? toClaudeCodeName(block.toolName) : block.toolName);
          item.set("input", block.arguments);
          content.push(item);
        }
      }
      if (content.asArray().empty()) continue;
      Json entry = Json::object();
      entry.set("role", "assistant");
      entry.set("content", content);
      messages.push(entry);
    } else if (message.role == "toolResult") {
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          Json item = Json::object();
          item.set("type", "text");
          item.set("text", block.text);
          content.push(item);
        } else if (block.type == ContentType::Image) {
          Json source = Json::object();
          source.set("type", "base64");
          source.set("media_type", block.mimeType);
          source.set("data", block.imageData);
          Json item = Json::object();
          item.set("type", "image");
          item.set("source", source);
          content.push(item);
        }
      }
      if (content.asArray().empty()) {
        Json item = Json::object();
        item.set("type", "text");
        item.set("text", "(no tool output)");
        content.push(item);
      }
      Json block = Json::object();
      block.set("type", "tool_result");
      block.set("tool_use_id", normalizeToolCallId(message.toolCallId));
      block.set("content", content);
      if (message.isError) block.set("is_error", true);
      Json entry = Json::object();
      entry.set("role", "user");
      entry.set("content", Json::array({block}));
      // Consecutive tool results are merged into one user message.
      bool merged = false;
      if (!messages.asArray().empty()) {
        Json& last = messages.asArray().back();
        const Json* lastContent = last.find("content");
        if (last.isObject() && last.stringOr("role") == "user" && lastContent && lastContent->isArray()) {
          bool onlyToolResults = true;
          for (const auto& item : lastContent->asArray()) {
            if (!item.isObject() || item.stringOr("type") != "tool_result") {
              onlyToolResults = false;
              break;
            }
          }
          if (onlyToolResults) {
            Json updatedContent = *lastContent;
            updatedContent.push(block);
            last.set("content", std::move(updatedContent));
            merged = true;
          }
        }
      }
      if (!merged) {
        messages.push(entry);
      }
    }
  }
  applyAnthropicCacheControl(messages, cacheControl);
  body.set("messages", messages);
  if (isOAuthToken) {
    Json systemBlocks = Json::array();
    Json identity = Json::object();
    identity.set("type", "text");
    identity.set("text", "You are Claude Code, Anthropic's official CLI for Claude.");
    if (cacheControl.isObject()) identity.set("cache_control", cacheControl);
    systemBlocks.push(std::move(identity));
    if (!systemText.empty()) {
      Json promptBlock = Json::object();
      promptBlock.set("type", "text");
      promptBlock.set("text", systemText);
      if (cacheControl.isObject()) promptBlock.set("cache_control", cacheControl);
      systemBlocks.push(std::move(promptBlock));
    }
    body.set("system", std::move(systemBlocks));
  } else if (!systemText.empty()) {
    Json systemBlocks = Json::array();
    Json promptBlock = Json::object();
    promptBlock.set("type", "text");
    promptBlock.set("text", systemText);
    if (cacheControl.isObject()) promptBlock.set("cache_control", cacheControl);
    systemBlocks.push(std::move(promptBlock));
    body.set("system", std::move(systemBlocks));
  }

  if (!request.tools.empty()) {
    const Json toolCacheControl =
        modelCompatBool(model, "supportsCacheControlOnTools", true) ? cacheControl : Json();
    body.set("tools", convertTools(request.tools, model, claudeCodeNames, toolCacheControl,
                                   modelCompatBool(model, "supportsCacheControlOnTools", true),
                                   disablePreferredStrictTools));
  }
  if (request.temperature && !(model.reasoning && !request.reasoningEffort.empty())) {
    body.set("temperature", *request.temperature);
  }
  if (!request.reasoningEffort.empty() && model.reasoning) {
    const std::string level = (request.reasoningEffort == "xhigh" || request.reasoningEffort == "max")
                                  ? "high"
                                  : request.reasoningEffort;
    int64_t budget = 16384;
    if (level == "minimal") budget = 1024;
    else if (level == "low") budget = 2048;
    else if (level == "medium") budget = 8192;
    else budget = 16384;
    if (auto it = request.thinkingBudgets.find(level); it != request.thinkingBudgets.end()) {
      budget = it->second;
    }
    budget = std::min<int64_t>(budget, std::max<int64_t>(1024, maxTokens - 1024));
    Json thinking = Json::object();
    thinking.set("type", "enabled");
    thinking.set("budget_tokens", budget);
    body.set("thinking", thinking);
  }

  if (!request.toolChoice.empty()) {
    if (request.toolChoice == "auto") {
      body.set("tool_choice", Json::object({{"type", "auto"}}));
    } else if (request.toolChoice == "any" || request.toolChoice == "required") {
      body.set("tool_choice", Json::object({{"type", "any"}}));
    } else if (request.toolChoice == "none") {
      // Anthropic has no explicit none tool_choice; omit tools instead.
      Json filtered = Json::array();
      if (const Json* tools = body.find("tools"); tools && tools->isArray()) {
        (void)tools;
      }
    } else if (const Json* tools = body.find("tools"); tools && tools->isArray()) {
      for (const auto& tool : tools->asArray()) {
        if (tool.isObject() && tool.stringOr("name") == request.toolChoice) {
          body.set("tool_choice", Json::object({{"type", "tool"}, {"name", request.toolChoice}}));
          break;
        }
      }
    }
  }

  if (request.metadata.isObject()) {
    if (const Json* userId = request.metadata.find("user_id"); userId && userId->isString()) {
      Json metadata = Json::object();
      metadata.set("user_id", userId->asString());
      body.set("metadata", std::move(metadata));
    }
  }
  prepared.body = body.dump();
  return prepared;
}

bool AnthropicMessagesAdapter::usesPreferredStrictTools(const Model& model,
                                                        const StreamRequest& request) const {
  if (request.disablePreferredStrictTools || haveStrictToolsBeenRejected(request.sessionId)) {
    return false;
  }
  if (!modelCompatBool(model, "supportsStrictTools", false)) return false;
  for (const auto& tool : request.tools) {
    if (!prefersJsonSchemaStrictSampling(tool)) continue;
    StrictToolResolution strict = resolveJsonSchemaStrictSampling(
        tool, true, isAnthropicStrictUnsupportedKeyword);
    if (strict.error.empty() && strict.strict) return true;
  }
  return false;
}

bool AnthropicMessagesAdapter::strictToolFallbackReason(
    const Model& model, const StreamRequest& request, long status,
    const std::string& formattedError,
    const std::vector<std::pair<std::string, std::string>>& headers, std::string* reason) const {
  (void)headers;
  if (status != 400) return false;
  if (!usesPreferredStrictTools(model, request)) return false;
  const std::string detected = strictToolRejectionReason(formattedError);
  if (detected.empty()) return false;
  if (reason) *reason = detected;
  return true;
}

std::unique_ptr<StreamDecoder> AnthropicMessagesAdapter::createDecoder(const Model& model) const {
  return std::make_unique<AnthropicStreamDecoder>(model);
}

std::unique_ptr<StreamDecoder> AnthropicMessagesAdapter::createDecoderForRequest(
    const ProviderConfig& provider, const Model& model,
    const StreamRequest& request) const {
  const std::string apiKey = resolveApiKey(provider);
  const bool isOAuthToken = apiKey.find("sk-ant-oat") != std::string::npos;
  const bool claudeCodeNames = isOAuthToken &&
      modelCompatBool(model, "claudeCodeToolNames", true);
  std::map<std::string, std::string> toolNames;
  if (claudeCodeNames) {
    for (const auto& tool : request.tools) {
      toolNames[toLowerAscii(tool.name)] = tool.name;
    }
  }
  return std::make_unique<AnthropicStreamDecoder>(model, std::move(toolNames));
}

}  // namespace pi::ai
