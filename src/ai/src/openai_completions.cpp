#include "pi/ai/openai_completions.hpp"

#include "pi/ai/identity.hpp"
#include "pi/ai/azure.hpp"
#include "pi/ai/cloudflare.hpp"
#include "pi/ai/constrained_sampling.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool isNonOpenAiMaxTokensProvider(const ProviderConfig& provider, const std::string& baseUrl) {
  const std::string lowerUrl = [&]() {
    std::string value = baseUrl;
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
  }();
  static const char* kProviders[] = {"deepseek", "moonshotai", "moonshotai-cn", "together", "xai", "nvidia",
                                     "cerebras", "zai", "zai-coding-cn", "ant-ling",
                                     "cloudflare-ai-gateway"};
  for (const char* id : kProviders) {
    if (provider.id == id) return true;
  }
  static const char* kUrlFragments[] = {"deepseek.com", "moonshot.", "together.ai", "together.xyz", "api.x.ai",
                                        "chutes.ai", "nvidia.com", "cerebras.ai", "z.ai", "bigmodel.cn",
                                        "gateway.ai.cloudflare.com"};
  for (const char* fragment : kUrlFragments) {
    if (lowerUrl.find(fragment) != std::string::npos) return true;
  }
  return false;
}

bool isOpenAiProvider(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "openai" || baseUrl.find("api.openai.com") != std::string::npos;
}

std::string lowerCopy(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool isOpenRouterModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "openrouter" || baseUrl.find("openrouter.ai") != std::string::npos;
}

bool isTogetherModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "together" || baseUrl.find("api.together.ai") != std::string::npos ||
         baseUrl.find("api.together.xyz") != std::string::npos;
}

bool isZaiModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "zai" || provider.id == "zai-coding-cn" ||
         baseUrl.find("api.z.ai") != std::string::npos ||
         baseUrl.find("open.bigmodel.cn") != std::string::npos;
}

bool isMoonshotModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "moonshotai" || provider.id == "moonshotai-cn" ||
         baseUrl.find("api.moonshot.") != std::string::npos;
}

bool isCloudflareWorkersModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "cloudflare-workers-ai" || provider.id == "cloudflare-workers-ai-system-one" ||
         baseUrl.find("api.cloudflare.com") != std::string::npos;
}

bool isCloudflareGatewayModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "cloudflare-ai-gateway" ||
         baseUrl.find("gateway.ai.cloudflare.com") != std::string::npos;
}

bool isNvidiaModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "nvidia" || baseUrl.find("integrate.api.nvidia.com") != std::string::npos;
}

bool isAntLingModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "ant-ling" || baseUrl.find("api.ant-ling.com") != std::string::npos;
}

bool isDeepSeekModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "deepseek" || lowerCopy(baseUrl).find("deepseek.com") != std::string::npos;
}

bool isCerebrasModel(const ProviderConfig& provider, const std::string& baseUrl) {
  return provider.id == "cerebras" || baseUrl.find("cerebras.ai") != std::string::npos;
}

std::string detectCacheControlFormat(const ProviderConfig& provider, const Model& model) {
  return provider.id == "openrouter" && model.id.rfind("anthropic/", 0) == 0 ? "anthropic" : "";
}

bool detectSupportsLongCacheRetention(const ProviderConfig& provider, const std::string& baseUrl) {
  return !(isTogetherModel(provider, baseUrl) || isCloudflareWorkersModel(provider, baseUrl) ||
           isCloudflareGatewayModel(provider, baseUrl) || isNvidiaModel(provider, baseUrl) ||
           isAntLingModel(provider, baseUrl));
}

bool detectSupportsStore(const ProviderConfig& provider, const std::string& baseUrl) {
  return !(isNvidiaModel(provider, baseUrl) || isCerebrasModel(provider, baseUrl) ||
           provider.id == "xai" || baseUrl.find("api.x.ai") != std::string::npos ||
           isTogetherModel(provider, baseUrl) || baseUrl.find("chutes.ai") != std::string::npos ||
           isDeepSeekModel(provider, baseUrl) || isZaiModel(provider, baseUrl) ||
           isMoonshotModel(provider, baseUrl) || provider.id == "opencode" ||
           baseUrl.find("opencode.ai") != std::string::npos ||
           isCloudflareWorkersModel(provider, baseUrl) ||
           isCloudflareGatewayModel(provider, baseUrl) || isAntLingModel(provider, baseUrl));
}

bool detectSupportsReasoningEffort(const ProviderConfig& provider, const std::string& baseUrl) {
  const bool isGrok = provider.id == "xai" || baseUrl.find("api.x.ai") != std::string::npos;
  return !isGrok && !isZaiModel(provider, baseUrl) && !isMoonshotModel(provider, baseUrl) &&
         !isTogetherModel(provider, baseUrl) && !isCloudflareGatewayModel(provider, baseUrl) &&
         !isNvidiaModel(provider, baseUrl) && !isAntLingModel(provider, baseUrl);
}


Json contentToOpenAiUser(const std::vector<ContentBlock>& blocks) {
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
      Json imageUrl = Json::object();
      imageUrl.set("url", "data:" + block.mimeType + ";base64," + block.imageData);
      Json part = Json::object();
      part.set("type", "image_url");
      part.set("image_url", imageUrl);
      parts.push(part);
    }
  }
  return parts;
}


Json convertTools(const std::vector<ToolDefinition>& tools, const Model& model,
                  const ProviderConfig& provider, const std::string& baseUrl) {
  Json result = Json::array();
  const bool supportsStrict = modelCompatBool(model, "supportsStrictMode", false);
  const bool supportsGrammar =
      modelCompatBool(model, "supportsOpenAIGrammarTools", false);
  (void)provider;
  (void)baseUrl;
  for (const auto& tool : tools) {
    GrammarConstrainedSampling grammar;
    std::string grammarError;
    if (resolveGrammarConstrainedSampling(tool, supportsGrammar, &grammar, &grammarError)) {
      Json grammarObj = Json::object();
      grammarObj.set("syntax", grammar.format);
      grammarObj.set("definition", grammar.definition);
      Json format = Json::object();
      format.set("type", "grammar");
      format.set("grammar", std::move(grammarObj));
      Json custom = Json::object();
      custom.set("name", tool.name);
      custom.set("description", tool.description);
      custom.set("format", std::move(format));
      Json entry = Json::object();
      entry.set("type", "custom");
      entry.set("custom", std::move(custom));
      result.push(std::move(entry));
      continue;
    }
    if (!grammarError.empty()) throw std::runtime_error(grammarError);

    StrictToolResolution strict =
        resolveJsonSchemaStrictSampling(tool, supportsStrict);
    if (!strict.error.empty()) throw std::runtime_error(strict.error);
    Json function = Json::object();
    function.set("name", tool.name);
    function.set("description", tool.description);
    function.set("parameters", strict.parameters);
    if (supportsStrict) {
      function.set("strict", strict.strict);
    }
    Json entry = Json::object();
    entry.set("type", "function");
    entry.set("function", std::move(function));
    result.push(std::move(entry));
  }
  return result;
}

Json buildToolGrammarProperties(const std::vector<ToolDefinition>& tools, const Model& model) {
  Json result = Json::object();
  const bool supportsGrammar =
      modelCompatBool(model, "supportsOpenAIGrammarTools", false);
  for (const auto& tool : tools) {
    GrammarConstrainedSampling grammar;
    std::string error;
    if (resolveGrammarConstrainedSampling(tool, supportsGrammar, &grammar, &error)) {
      result.set(tool.name, grammar.inputProperty);
    } else if (!error.empty()) {
      throw std::runtime_error(error);
    }
  }
  return result;
}

void addCacheControlToTextContent(Json& message, const Json& cacheControl) {
  if (!message.isObject()) return;
  Json* content = nullptr;
  for (auto& kv : message.asObject()) {
    if (kv.first == "content") {
      content = &kv.second;
      break;
    }
  }
  if (!content) return;
  if (content->isString()) {
    const std::string text = content->asString();
    if (text.empty()) return;
    Json part = Json::object();
    part.set("type", "text");
    part.set("text", text);
    part.set("cache_control", cacheControl);
    *content = Json::array({std::move(part)});
    return;
  }
  if (!content->isArray()) return;
  for (auto it = content->asArray().rbegin(); it != content->asArray().rend(); ++it) {
    if (it->isObject() && it->stringOr("type") == "text") {
      it->set("cache_control", cacheControl);
      return;
    }
  }
}

void applyAnthropicCacheControl(Json& messages, Json* tools, const Json& cacheControl) {
  // First system/developer message.
  for (auto& message : messages.asArray()) {
    if (!message.isObject()) continue;
    const std::string role = message.stringOr("role");
    if (role == "system" || role == "developer") {
      addCacheControlToTextContent(message, cacheControl);
      break;
    }
  }
  // Last tool definition.
  if (tools && tools->isArray() && !tools->asArray().empty()) {
    tools->asArray().back().set("cache_control", cacheControl);
  }
  // Last user/assistant/tool message with text content.
  for (auto it = messages.asArray().rbegin(); it != messages.asArray().rend(); ++it) {
    if (!it->isObject()) continue;
    const std::string role = it->stringOr("role");
    if (role != "user" && role != "assistant" && role != "tool") continue;
    // Only consider messages that actually have text content.
    const Json* content = it->find("content");
    if (!content) continue;
    if (content->isString()) {
      if (content->asString().empty()) continue;
    } else if (content->isArray()) {
      bool hasText = false;
      for (const auto& part : content->asArray()) {
        if (part.isObject() && part.stringOr("type") == "text") hasText = true;
      }
      if (!hasText) continue;
    } else {
      continue;
    }
    addCacheControlToTextContent(*it, cacheControl);
    break;
  }
}

void parseOpenAiUsage(const Json& raw, const Model& model, Usage& usage) {
  const int64_t promptTokens = raw.intOr("prompt_tokens", 0);
  int64_t cacheRead = 0;
  int64_t cacheWrite = 0;
  if (const Json* details = raw.find("prompt_tokens_details"); details && details->isObject()) {
    if (const Json* cached = details->find("cached_tokens"); cached && cached->isNumber()) {
      cacheRead = cached->asInt();
    }
    if (const Json* write = details->find("cache_write_tokens"); write && write->isNumber()) {
      cacheWrite = write->asInt();
    }
  }
  if (cacheRead == 0) {
    if (const Json* hit = raw.find("prompt_cache_hit_tokens"); hit && hit->isNumber()) {
      cacheRead = hit->asInt();
    } else if (const Json* cached = raw.find("cached_tokens"); cached && cached->isNumber()) {
      cacheRead = cached->asInt();
    }
  }
  const int64_t outputTokens = raw.intOr("completion_tokens", 0);
  int64_t reasoningTokens = 0;
  if (const Json* details = raw.find("completion_tokens_details"); details && details->isObject()) {
    if (const Json* reasoning = details->find("reasoning_tokens"); reasoning && reasoning->isNumber()) {
      reasoningTokens = reasoning->asInt();
    }
  }
  if (const Json* reasoning = raw.find("reasoning_tokens"); reasoning && reasoning->isNumber()) {
    reasoningTokens = reasoning->asInt();
  }
  usage.input = std::max<int64_t>(0, promptTokens - cacheRead - cacheWrite);
  usage.output = outputTokens;
  usage.cacheRead = cacheRead;
  usage.cacheWrite = cacheWrite;
  usage.reasoning = reasoningTokens;
  usage.totalTokens = usage.input + usage.output + usage.cacheRead + usage.cacheWrite;
  applyCost(model, usage);
}

class OpenAiStreamDecoder final : public StreamDecoder {
 public:
  explicit OpenAiStreamDecoder(const Model& model,
                               std::map<std::string, std::string> grammarProperties = {})
      : model_(model), grammarProperties_(std::move(grammarProperties)) {
    message_.api = model.api.empty() ? "openai-completions" : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    if (event.data.empty()) return;
    if (event.data == "[DONE]") return;
    std::string parseError;
    Json chunk = Json::parse(event.data, &parseError);
    if (!parseError.empty()) {
      fail("Failed to parse provider chunk: " + parseError);
      return;
    }
    if (!chunk.isObject()) return;
    if (!started_) {
      started_ = true;
      emit(sink, StreamEvent::Type::Start, -1);
    }

    if (auto* id = chunk.find("id"); id && id->isString() && !id->asString().empty() && !message_.responseId) {
      message_.responseId = id->asString();
    }
    if (auto* model = chunk.find("model"); model && model->isString() && !model->asString().empty() &&
        model->asString() != model_.id && !message_.responseModel) {
      message_.responseModel = model->asString();
    }
    if (const Json* usage = chunk.find("usage"); usage && usage->isObject()) {
      parseOpenAiUsage(*usage, model_, message_.usage);
    }

    const Json* choices = chunk.find("choices");
    if (!choices || !choices->isArray() || choices->asArray().empty()) return;
    const Json& choice = choices->asArray().front();
    if (!choice.isObject()) return;

    if (const Json* choiceUsage = choice.find("usage");
        choiceUsage && choiceUsage->isObject() && !(chunk.find("usage") && chunk.find("usage")->isObject())) {
      parseOpenAiUsage(*choiceUsage, model_, message_.usage);
    }

    if (const Json* finishReason = choice.find("finish_reason");
        finishReason && finishReason->isString() && !finishReason->asString().empty()) {
      message_.rawStopReason = finishReason->asString();
      std::string errorMessage;
      message_.stopReason = mapOpenAiFinishReason(finishReason->asString(), &errorMessage);
      if (!errorMessage.empty()) message_.errorMessage = errorMessage;
      hasFinishReason_ = true;
    }

    const Json* delta = choice.find("delta");
    if (!delta || !delta->isObject()) return;

    // Reasoning before content, matching pi.
    static const char* kReasoningFields[] = {"reasoning_content", "reasoning", "reasoning_text"};
    for (const char* field : kReasoningFields) {
      const Json* value = delta->find(field);
      if (value && value->isString() && !value->asString().empty()) {
        ensureThinking(field, sink);
        ContentBlock& block = message_.content[static_cast<size_t>(thinkingIndex_)];
        block.text += value->asString();
        emitDelta(sink, StreamEvent::Type::ThinkingDelta, thinkingIndex_, value->asString());
        break;
      }
    }

    if (const Json* content = delta->find("content"); content && content->isString() && !content->asString().empty()) {
      ensureText(sink);
      ContentBlock& block = message_.content[static_cast<size_t>(textIndex_)];
      block.text += content->asString();
      emitDelta(sink, StreamEvent::Type::TextDelta, textIndex_, content->asString());
    }

    if (const Json* toolCalls = delta->find("tool_calls"); toolCalls && toolCalls->isArray()) {
      for (const Json& toolCall : toolCalls->asArray()) {
        if (!toolCall.isObject()) continue;
        const int streamIndex = static_cast<int>(toolCall.intOr("index", -1));
        const std::string id = toolCall.stringOr("id");
        std::string name = toolCall.stringOr("name");
        std::string argsDelta;
        bool custom = false;
        std::string customInput;
        if (const Json* fn = toolCall.find("function"); fn && fn->isObject()) {
          const std::string fnName = fn->stringOr("name");
          if (!fnName.empty()) name = fnName;
          argsDelta = fn->stringOr("arguments");
        }
        if (const Json* customObj = toolCall.find("custom"); customObj && customObj->isObject()) {
          custom = true;
          const std::string customName = customObj->stringOr("name");
          if (!customName.empty()) name = customName;
          customInput = customObj->stringOr("input");
          if (toolCall.stringOr("type") == "custom" || !customName.empty() ||
              !customInput.empty()) {
            custom = true;
          }
        } else if (toolCall.stringOr("type") == "custom") {
          custom = true;
        }
        if (custom) {
          handleCustomToolCall(streamIndex, id, name, customInput, sink);
        } else {
          handleToolCall(streamIndex, id, name, argsDelta, sink);
        }
      }
    }
  }

  void finish(const StreamEventSink& sink) override {
    if (finished_) return;
    finished_ = true;

    if (failed_) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = error_;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }

    // Emit end events for every content block in order.
    for (size_t i = 0; i < message_.content.size(); ++i) {
      const int index = static_cast<int>(i);
      ContentBlock& block = message_.content[i];
      if (block.type == ContentType::Text) {
        StreamEvent event;
        event.type = StreamEvent::Type::TextEnd;
        event.contentIndex = index;
        event.content = block.text;
        event.partial = &message_;
        sink(event);
      } else if (block.type == ContentType::Thinking) {
        StreamEvent event;
        event.type = StreamEvent::Type::ThinkingEnd;
        event.contentIndex = index;
        event.content = block.text;
        event.partial = &message_;
        sink(event);
      } else if (block.type == ContentType::ToolCall) {
        finalizeToolCall(i, sink);
        StreamEvent event;
        event.type = StreamEvent::Type::ToolCallEnd;
        event.contentIndex = index;
        event.toolCall = &block;
        event.partial = &message_;
        sink(event);
      }
    }

    if (message_.stopReason == StopReason::Error || message_.stopReason == StopReason::Aborted) {
      if (!message_.errorMessage) {
        message_.errorMessage = message_.rawStopReason ? "Provider finish_reason: " + *message_.rawStopReason
                                                       : std::string("Provider returned an error");
      }
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = message_.stopReason;
      event.partial = &message_;
      sink(event);
      return;
    }

    if (!hasFinishReason_ && modelCompatBool(model_, "supportsFinishReason", true)) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = "Stream ended without finish_reason";
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (!hasFinishReason_) {
      message_.stopReason =
          std::any_of(message_.content.begin(), message_.content.end(),
                      [](const ContentBlock& b) { return b.type == ContentType::ToolCall; })
              ? StopReason::ToolUse
              : StopReason::Stop;
    }
    if (message_.stopReason == StopReason::Pending) {
      message_.stopReason =
          std::any_of(message_.content.begin(), message_.content.end(),
                      [](const ContentBlock& b) { return b.type == ContentType::ToolCall; })
              ? StopReason::ToolUse
              : StopReason::Stop;
    }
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

 private:
  void fail(std::string error) {
    if (failed_) return;
    failed_ = true;
    error_ = std::move(error);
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

  void ensureText(const StreamEventSink& sink) {
    if (textIndex_ >= 0) return;
    message_.content.push_back(ContentBlock::makeText(""));
    textIndex_ = static_cast<int>(message_.content.size()) - 1;
    emit(sink, StreamEvent::Type::TextStart, textIndex_);
  }

  void ensureThinking(const std::string& signature, const StreamEventSink& sink) {
    if (thinkingIndex_ >= 0) return;
    message_.content.push_back(ContentBlock::makeThinking("", signature));
    thinkingIndex_ = static_cast<int>(message_.content.size()) - 1;
    emit(sink, StreamEvent::Type::ThinkingStart, thinkingIndex_);
  }

  int ensureToolCall(int streamIndex, const std::string& id, const std::string& name,
                     const StreamEventSink& sink, bool custom = false) {
    int contentIndex = -1;
    if (streamIndex >= 0) {
      auto it = toolCallByStreamIndex_.find(streamIndex);
      if (it != toolCallByStreamIndex_.end()) contentIndex = it->second;
    }
    if (contentIndex < 0 && !id.empty()) {
      auto it = toolCallById_.find(id);
      if (it != toolCallById_.end()) contentIndex = it->second;
    }
    if (contentIndex < 0) {
      Json initialArgs = Json::object();
      if (custom) {
        const std::string prop = grammarPropertyFor(name);
        initialArgs.set(prop, "");
      }
      message_.content.push_back(ContentBlock::makeToolCall(id, name, initialArgs));
      contentIndex = static_cast<int>(message_.content.size()) - 1;
      toolCallArgsRaw_.resize(message_.content.size());
      if (custom) {
        GrammarToolInputBuffer buffer;
        buffer.inputProperty = grammarPropertyFor(name);
        grammarBuffers_[contentIndex] = std::move(buffer);
      }
      if (streamIndex >= 0) toolCallByStreamIndex_[streamIndex] = contentIndex;
      if (!id.empty()) toolCallById_[id] = contentIndex;
      emit(sink, StreamEvent::Type::ToolCallStart, contentIndex);
      return contentIndex;
    }
    ContentBlock& block = message_.content[static_cast<size_t>(contentIndex)];
    if (block.toolCallId.empty() && !id.empty()) {
      block.toolCallId = id;
      toolCallById_[id] = contentIndex;
    }
    if (block.toolName.empty() && !name.empty()) {
      block.toolName = name;
    }
    if (grammarProperties_.count(block.toolName) &&
        grammarBuffers_.find(contentIndex) == grammarBuffers_.end()) {
      GrammarToolInputBuffer buffer;
      buffer.inputProperty = grammarPropertyFor(block.toolName);
      grammarBuffers_[contentIndex] = std::move(buffer);
      block.arguments = Json::object({{buffer.inputProperty, ""}});
    }
    if (streamIndex >= 0) toolCallByStreamIndex_[streamIndex] = contentIndex;
    return contentIndex;
  }

  std::string grammarPropertyFor(const std::string& toolName) const {
    auto it = grammarProperties_.find(toolName);
    return it == grammarProperties_.end() ? std::string("input") : it->second;
  }

  void handleToolCall(int streamIndex, const std::string& id, const std::string& name,
                      const std::string& argsDelta, const StreamEventSink& sink) {
    const int contentIndex = ensureToolCall(streamIndex, id, name, sink, false);
    toolCallArgsRaw_[static_cast<size_t>(contentIndex)] += argsDelta;
    emitDelta(sink, StreamEvent::Type::ToolCallDelta, contentIndex, argsDelta);
  }

  void handleCustomToolCall(int streamIndex, const std::string& id, const std::string& name,
                            const std::string& inputDelta, const StreamEventSink& sink) {
    const int contentIndex = ensureToolCall(streamIndex, id, name, sink, true);
    ContentBlock& block = message_.content[static_cast<size_t>(contentIndex)];
    auto it = grammarBuffers_.find(contentIndex);
    if (it == grammarBuffers_.end()) {
      GrammarToolInputBuffer buffer;
      buffer.inputProperty = grammarPropertyFor(block.toolName.empty() ? name : block.toolName);
      it = grammarBuffers_.emplace(contentIndex, std::move(buffer)).first;
    }
    GrammarToolInputBuffer& buffer = it->second;
    try {
      const std::string jsonDelta = buffer.append(inputDelta);
      if (!jsonDelta.empty()) {
        toolCallArgsRaw_[static_cast<size_t>(contentIndex)] += jsonDelta;
        emitDelta(sink, StreamEvent::Type::ToolCallDelta, contentIndex, jsonDelta);
      }
      block.arguments = Json::object({{buffer.inputProperty, buffer.input}});
    } catch (const std::exception& error) {
      fail(error.what());
    }
  }

  void finalizeToolCall(size_t contentIndex, const StreamEventSink& sink) {
    ContentBlock& block = message_.content[contentIndex];
    auto grammar = grammarBuffers_.find(static_cast<int>(contentIndex));
    if (grammar != grammarBuffers_.end()) {
      std::string closeError;
      const std::string closeDelta = grammar->second.close(nullptr, &closeError);
      if (!closeError.empty()) {
        block.arguments = Json::object();
        block.argumentsError = closeError;
        return;
      }
      if (!closeDelta.empty()) {
        toolCallArgsRaw_[contentIndex] += closeDelta;
        emitDelta(sink, StreamEvent::Type::ToolCallDelta, static_cast<int>(contentIndex),
                  closeDelta);
      }
      block.arguments = Json::object({{grammar->second.inputProperty, grammar->second.input}});
      return;
    }
    const std::string& raw = toolCallArgsRaw_[contentIndex];
    if (raw.empty()) {
      block.arguments = Json::object();
      return;
    }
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
  std::map<std::string, std::string> grammarProperties_;
  std::map<int, GrammarToolInputBuffer> grammarBuffers_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool hasFinishReason_ = false;
  std::string error_;
  int textIndex_ = -1;
  int thinkingIndex_ = -1;
  std::map<int, int> toolCallByStreamIndex_;
  std::map<std::string, int> toolCallById_;
  std::vector<std::string> toolCallArgsRaw_;
};

}  // namespace

PreparedRequest OpenAiCompletionsAdapter::buildRequest(const ProviderConfig& provider, const Model& model,
                                                       const StreamRequest& request) const {
  PreparedRequest prepared;
  const bool isAzure = provider.id == "azure" || provider.id == "azure-openai-responses";
  const std::string baseUrl =
      isAzure ? resolveAzureBaseUrl(model, provider, &request)
              : trimTrailingSlash(resolveCloudflareBaseUrl(
                    !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl, provider));
  const std::string apiKey = resolveApiKey(provider);

  std::string endpoint;
  if (baseUrl.size() >= 16 && baseUrl.compare(baseUrl.size() - 16, 16, "/chat/completions") == 0) {
    endpoint = baseUrl;
  } else {
    endpoint = baseUrl + "/chat/completions";
  }
  prepared.url = endpoint;

  prepared.headers.emplace_back("Content-Type", "application/json");
  prepared.headers.emplace_back("Accept", "text/event-stream");
  appendAuthHeaders(provider, apiKey, prepared.headers);
  const bool cloudflareGateway =
      provider.id == "cloudflare-ai-gateway" ||
      baseUrl.find("gateway.ai.cloudflare.com") != std::string::npos;
  const bool openRouter = isOpenRouterModel(provider, baseUrl);
  std::string cacheRetention = request.cacheRetention;
  if (cacheRetention.empty()) {
    const char* envRetention = std::getenv("PI_CACHE_RETENTION");
    if (envRetention && std::string(envRetention) == "long") cacheRetention = "long";
    else if (envRetention && std::string(envRetention) == "none") cacheRetention = "none";
    else cacheRetention = "short";
  }
  const bool cacheDisabled = cacheRetention == "none";
  if (!request.sessionId.empty() && !cacheDisabled &&
      modelCompatBool(model, "sendSessionAffinityHeaders", openRouter)) {
    const std::string format =
        modelCompatString(model, "sessionAffinityFormat", openRouter ? "openrouter" : "openai");
    if (format == "openrouter") {
      prepared.headers.emplace_back("x-session-id", request.sessionId);
    } else {
      if (format == "openai") prepared.headers.emplace_back("session_id", request.sessionId);
      prepared.headers.emplace_back("x-client-request-id", request.sessionId);
      prepared.headers.emplace_back("x-session-affinity", request.sessionId);
    }
  }
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);

  const Json* compatRaw = model.raw.find("compat");
  auto compatField = [&](const char* key) -> const Json* {
    if (!compatRaw || !compatRaw->isObject()) return nullptr;
    return compatRaw->find(key);
  };
  const bool supportsMidConvoSystemMessages =
      modelCompatBool(model, "supportsMidConvoSystemMessages", false);
  // Explicit compatibility boundary: pi-cpp's ChatMessage has no per-message
  // toolsAdded/toolsRemoved declarations, so Kimi-style mid-conversation tool
  // declarations cannot be represented. Accept the upstream compat flag in model
  // data but keep the top-level tools list authoritative; full transcript tool
  // declarations remain a separate medium-term item.
  [[maybe_unused]] const bool supportsMidConvoToolAdditions =
      modelCompatBool(model, "supportsMidConvoToolAdditions", false);
  const bool requiresAssistantAfterToolResult =
      modelCompatBool(model, "requiresAssistantAfterToolResult", false);
  const bool requiresThinkingAsText =
      modelCompatBool(model, "requiresThinkingAsText", false);
  const bool requiresToolResultName =
      modelCompatBool(model, "requiresToolResultName", false);
  const bool requiresToolsWithToolHistory =
      modelCompatBool(model, "requiresToolsWithToolHistory", false);
  const bool requiresNonNullAssistantContent =
      requiresAssistantAfterToolResult ||
      modelCompatBool(model, "requiresNonNullAssistantContent", false);

  Json body = Json::object();
  body.set("model", isAzure ? resolveAzureDeploymentName(model, provider, &request) : model.id);
  body.set("stream", true);
  if (modelCompatBool(model, "supportsStore", detectSupportsStore(provider, baseUrl))) {
    body.set("store", false);
  }
  const bool supportsLongCacheRetention =
      modelCompatBool(model, "supportsLongCacheRetention",
                      detectSupportsLongCacheRetention(provider, baseUrl));
  const Json grammarProperties = buildToolGrammarProperties(request.tools, model);

  Json messages = Json::array();
  const bool supportsDeveloperRole = modelCompatBool(
      model, "supportsDeveloperRole", isOpenAiProvider(provider, baseUrl));
  const bool useDeveloperRole = model.reasoning && supportsDeveloperRole;
  const std::string maxTokensField = modelCompatString(model, "maxTokensField", "");
  const bool useMaxTokens =
      !maxTokensField.empty()
          ? maxTokensField == "max_tokens"
          : (isNonOpenAiMaxTokensProvider(provider, baseUrl) || cloudflareGateway);

  auto appendSystem = [&](const std::string& text) {
    if (text.empty()) return;
    Json message = Json::object();
    message.set("role", useDeveloperRole ? "developer" : "system");
    message.set("content", text);
    messages.push(message);
  };

  if (!supportsMidConvoSystemMessages) {
    std::string combinedSystem;
    auto addSystemText = [&](const std::string& text) {
      if (text.empty()) return;
      if (!combinedSystem.empty()) combinedSystem += "\n\n";
      combinedSystem += text;
    };
    addSystemText(request.systemPrompt);
    for (const auto& message : request.messages) {
      if (message.role != "system") continue;
      std::string text;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        }
      }
      addSystemText(text);
    }
    appendSystem(combinedSystem);
  } else if (!request.systemPrompt.empty()) {
    appendSystem(request.systemPrompt);
  }

  std::string lastRole;
  auto hasToolHistory = false;
  for (const auto& message : request.messages) {
    if (message.role == "system") {
      if (!supportsMidConvoSystemMessages) continue;
      std::string text;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        }
      }
      appendSystem(text);
      lastRole = "system";
    } else if (message.role == "user") {
      if (requiresAssistantAfterToolResult && lastRole == "toolResult") {
        Json bridge = Json::object();
        bridge.set("role", "assistant");
        bridge.set("content", "I have processed the tool results.");
        messages.push(bridge);
      }
      Json entry = Json::object();
      entry.set("role", "user");
      entry.set("content", contentToOpenAiUser(message.content));
      messages.push(entry);
      lastRole = "user";
    } else if (message.role == "assistant") {
      for (const auto& block : message.content) {
        if (block.type == ContentType::ToolCall) hasToolHistory = true;
      }
      Json entry = Json::object();
      entry.set("role", "assistant");
      std::string text;
      std::string thinkingText;
      Json toolCalls = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        } else if (block.type == ContentType::Thinking && !block.redacted &&
                   !block.text.empty()) {
          if (!thinkingText.empty()) thinkingText.push_back('\n');
          thinkingText += block.text;
        } else if (block.type == ContentType::ToolCall) {
          hasToolHistory = true;
          Json call = Json::object();
          call.set("id", block.toolCallId);
          if (const Json* prop = grammarProperties.find(block.toolName);
              prop && prop->isString()) {
            const std::string key = prop->asString();
            std::string input;
            if (const Json* value = block.arguments.find(key); value && value->isString()) {
              input = value->asString();
            }
            Json custom = Json::object();
            custom.set("name", block.toolName);
            custom.set("input", input);
            call.set("type", "custom");
            call.set("custom", std::move(custom));
          } else {
            Json function = Json::object();
            function.set("name", block.toolName);
            function.set("arguments", block.arguments.dump());
            call.set("type", "function");
            call.set("function", function);
          }
          toolCalls.push(call);
        }
      }
      if (requiresThinkingAsText && !thinkingText.empty()) {
        Json parts = Json::array();
        parts.push(Json::object({{ "type", "text" }, { "text", thinkingText }}));
        if (!text.empty()) {
          parts.push(Json::object({{ "type", "text" }, { "text", text }}));
        }
        entry.set("content", std::move(parts));
      } else if (!text.empty() || toolCalls.asArray().empty()) {
        entry.set("content", text);
      } else if (requiresNonNullAssistantContent) {
        entry.set("content", "");
      } else {
        entry.set("content", nullptr);
      }
      if (!toolCalls.asArray().empty()) {
        entry.set("tool_calls", toolCalls);
      }
      if (!requiresThinkingAsText &&
          modelCompatBool(model, "requiresReasoningContentOnAssistantMessages",
                          isDeepSeekModel(provider, baseUrl)) &&
          model.reasoning) {
        entry.set("reasoning_content", thinkingText);
      }
      messages.push(entry);
      lastRole = "assistant";
    } else if (message.role == "toolResult") {
      hasToolHistory = true;
      std::string text;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        }
      }
      if (text.empty()) text = "(no tool output)";
      Json entry = Json::object();
      entry.set("role", "tool");
      entry.set("tool_call_id", message.toolCallId);
      if (requiresToolResultName && !message.toolName.empty()) {
        entry.set("name", message.toolName);
      }
      entry.set("content", text);
      messages.push(entry);
      lastRole = "toolResult";
    }
  }
  body.set("messages", messages);

  Json tools = Json::array();
  if (!request.tools.empty()) {
    tools = convertTools(request.tools, model, provider, baseUrl);
    body.set("tools", tools);
    if (modelCompatBool(model, "zaiToolStream", false)) {
      body.set("tool_stream", true);
    }
  } else if (requiresToolsWithToolHistory && hasToolHistory) {
    body.set("tools", Json::array());
  }
  if (!request.toolChoice.empty()) {
    if (request.toolChoice == "auto" || request.toolChoice == "none" ||
        request.toolChoice == "required" || request.toolChoice == "any") {
      body.set("tool_choice", request.toolChoice);
    } else {
      Json choice = Json::object();
      if (grammarProperties.find(request.toolChoice)) {
        Json custom = Json::object();
        custom.set("name", request.toolChoice);
        choice.set("type", "custom");
        choice.set("custom", std::move(custom));
      } else {
        Json function = Json::object();
        function.set("name", request.toolChoice);
        choice.set("type", "function");
        choice.set("function", std::move(function));
      }
      body.set("tool_choice", std::move(choice));
    }
  }
  std::string promptCacheKeyMode = modelCompatString(model, "promptCacheKeyMode", "");
  if (promptCacheKeyMode.empty()) {
    promptCacheKeyMode =
        modelCompatBool(model, "supportsPromptCacheKey", false) ? "enabled" : "auto";
  }
  const bool supportsPromptCacheKey =
      !isAzure && !cacheDisabled && promptCacheKeyMode != "disabled" &&
      (promptCacheKeyMode == "enabled" ||
       (promptCacheKeyMode == "auto" &&
        (baseUrl.find("api.openai.com") != std::string::npos ||
         (cacheRetention == "long" && supportsLongCacheRetention))));
  if (!request.sessionId.empty() && supportsPromptCacheKey) {
    body.set("prompt_cache_key", clampPromptCacheKey(request.sessionId));
  }
  if (!isAzure && cacheRetention == "long" && supportsLongCacheRetention) {
    body.set("prompt_cache_retention", "24h");
  }
  const std::string cacheControlFormat =
      modelCompatString(model, "cacheControlFormat",
                        detectCacheControlFormat(provider, model));
  if (!cacheDisabled && cacheControlFormat == "anthropic") {
    Json cacheControl = Json::object();
    cacheControl.set("type", "ephemeral");
    if (cacheRetention == "long" && supportsLongCacheRetention) {
      cacheControl.set("ttl", "1h");
    }
    applyAnthropicCacheControl(messages, request.tools.empty() ? nullptr : &tools, cacheControl);
    body.set("messages", messages);
    if (!request.tools.empty()) body.set("tools", tools);
  }

  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  if (maxTokens > 0) {
    body.set(useMaxTokens ? "max_tokens" : "max_completion_tokens", maxTokens);
  }
  if (request.temperature) {
    body.set("temperature", *request.temperature);
  }
  const bool supportsReasoningEffort = modelCompatBool(
      model, "supportsReasoningEffort", detectSupportsReasoningEffort(provider, baseUrl));
  std::string configuredThinkingFormat = modelCompatString(model, "thinkingFormat", "");
  if (configuredThinkingFormat == "ant-ling") configuredThinkingFormat = "deepseek";
  const std::string thinkingFormat = !configuredThinkingFormat.empty()
                                         ? configuredThinkingFormat
                                         : (isDeepSeekModel(provider, baseUrl) ||
                                                    isAntLingModel(provider, baseUrl)
                                                ? "deepseek"
                                            : isZaiModel(provider, baseUrl) ? "zai"
                                            : isTogetherModel(provider, baseUrl) ? "together"
                                            : isOpenRouterModel(provider, baseUrl) ? "openrouter"
                                                                                   : "openai");
  auto resolveThinkingBudget = [&](const std::string& level) -> int64_t {
    const std::string clamped = (level == "xhigh" || level == "max") ? "high" : level;
    int64_t budget = 16384;
    if (clamped == "minimal") budget = 1024;
    else if (clamped == "low") budget = 2048;
    else if (clamped == "medium") budget = 8192;
    else budget = 16384;
    if (auto it = request.thinkingBudgets.find(clamped);
        it != request.thinkingBudgets.end()) {
      budget = it->second;
    }
    const int64_t ceiling = maxTokens > 0 ? maxTokens : model.maxTokens;
    return std::min<int64_t>(budget, std::max<int64_t>(0, ceiling - 1024));
  };
  const Json* thinkingMap = model.raw.find("thinkingLevelMap");
  const std::string& effort = request.reasoningEffort;
  const bool hasThinkingBudget = model.reasoning && !effort.empty();
  const int64_t thinkingBudget = hasThinkingBudget ? resolveThinkingBudget(effort) : 0;
  auto mappedRaw = [&](const std::string& level) -> const Json* {
    if (!thinkingMap || !thinkingMap->isObject()) return nullptr;
    return thinkingMap->find(level);
  };
  auto mappedOrEffort = [&](const std::string& level) -> std::string {
    const Json* mapped = mappedRaw(level);
    if (mapped && mapped->isString()) return mapped->asString();
    return level;
  };
  auto mappedStrict = [&](const std::string& level) -> std::optional<std::string> {
    const Json* mapped = mappedRaw(level);
    if (!mapped) return level;
    if (mapped->isString()) return mapped->asString();
    return std::nullopt;
  };
  const Json* offEntry = mappedRaw("off");
  const bool offIsNull = offEntry && offEntry->isNull();
  auto buildChatTemplateValues = [&](const Json* definitions) -> Json {
    Json values = Json::object();
    if (!definitions || !definitions->isObject()) return values;
    for (const auto& kv : definitions->asObject()) {
      const Json& definition = kv.second;
      if (!definition.isObject()) {
        values.set(kv.first, definition);
        continue;
      }
      if (definition.boolOr("omitWhenOff", false) && effort.empty()) continue;
      const std::string var = definition.stringOr("$var");
      if (var == "thinking.enabled") {
        values.set(kv.first, !effort.empty());
        continue;
      }
      if (var == "thinking.budget") {
        if (thinkingBudget > 0) values.set(kv.first, thinkingBudget);
        continue;
      }
      if (auto resolved = mappedStrict(effort.empty() ? "off" : effort)) {
        values.set(kv.first, *resolved);
      }
    }
    return values;
  };
  if (model.reasoning && thinkingFormat == "zai") {
    Json thinking = !effort.empty()
                        ? Json::object({{"type", "enabled"}, {"clear_thinking", false}})
                        : Json::object({{"type", "disabled"}});
    body.set("thinking", std::move(thinking));
    if (!effort.empty() && supportsReasoningEffort) {
      if (auto mapped = mappedStrict(effort)) body.set("reasoning_effort", *mapped);
    }
  } else if (model.reasoning && thinkingFormat == "qwen") {
    body.set("enable_thinking", !effort.empty());
    if (!effort.empty() && supportsReasoningEffort) {
      body.set("reasoning_effort", mappedOrEffort(effort));
    }
  } else if (model.reasoning && thinkingFormat == "qwen-chat-template") {
    body.set("chat_template_kwargs",
             Json::object({{"enable_thinking", !effort.empty()}, {"preserve_thinking", true}}));
  } else if (model.reasoning && thinkingFormat == "chat-template") {
    Json kwargs = buildChatTemplateValues(compatField("chatTemplateKwargs"));
    if (!kwargs.asObject().empty()) body.set("chat_template_kwargs", std::move(kwargs));
  } else if (model.reasoning && thinkingFormat == "baseten") {
    Json args = buildChatTemplateValues(compatField("chatTemplateArgs"));
    if (!args.asObject().empty()) body.set("chat_template_args", std::move(args));
    if (supportsReasoningEffort) {
      const Json* mapped = mappedRaw(effort.empty() ? "off" : effort);
      if (mapped) {
        if (mapped->isString()) body.set("reasoning_effort", mapped->asString());
      } else if (!effort.empty()) {
        body.set("reasoning_effort", effort);
      }
    }
  } else if (model.reasoning && thinkingFormat == "deepseek") {
    if (!effort.empty()) {
      body.set("thinking", Json::object({{"type", "enabled"}}));
    } else if (!offIsNull) {
      body.set("thinking", Json::object({{"type", "disabled"}}));
    }
    if (!effort.empty() && supportsReasoningEffort) {
      body.set("reasoning_effort", mappedOrEffort(effort));
    }
  } else if (model.reasoning && thinkingFormat == "openrouter") {
    if (!effort.empty()) {
      body.set("reasoning", Json::object({{"effort", mappedOrEffort(effort)}}));
    } else if (!offIsNull) {
      std::string off = "none";
      if (offEntry && offEntry->isString()) off = offEntry->asString();
      body.set("reasoning", Json::object({{"effort", off}}));
    }
  } else if (model.reasoning && thinkingFormat == "together") {
    body.set("reasoning", Json::object({{"enabled", !effort.empty()}}));
    if (!effort.empty() && supportsReasoningEffort) {
      body.set("reasoning_effort", mappedOrEffort(effort));
    }
  } else if (model.reasoning && thinkingFormat == "string-thinking") {
    if (!effort.empty()) {
      body.set("thinking", mappedOrEffort(effort));
    } else if (!offIsNull) {
      std::string off = "none";
      if (offEntry && offEntry->isString()) off = offEntry->asString();
      body.set("thinking", off);
    }
  } else if (!effort.empty() && model.reasoning && supportsReasoningEffort) {
    body.set("reasoning_effort", mappedOrEffort(effort));
  } else if (effort.empty() && model.reasoning && supportsReasoningEffort &&
             offEntry && offEntry->isString()) {
    body.set("reasoning_effort", offEntry->asString());
  }
  std::string budgetField = modelCompatString(model, "thinkingTokenBudgetField", "");
  if (budgetField.empty() && modelCompatBool(model, "supportsThinkingTokenBudget", false)) {
    budgetField = "thinking_token_budget";
  }
  if (!budgetField.empty() && thinkingBudget > 0) {
    body.set(budgetField, thinkingBudget);
  }
  if (const Json* priority = compatField("vllmPriority"); priority && priority->isNumber()) {
    body.set("priority", *priority);
  }
  if (const Json* routing = compatField("openRouterRouting"); routing && !routing->isNull()) {
    body.set("provider", *routing);
  }
  if (const Json* routing = compatField("vercelGatewayRouting");
      routing && routing->isObject()) {
    Json gateway = Json::object();
    if (const Json* only = routing->find("only"); only && only->isArray()) {
      gateway.set("only", *only);
    }
    if (const Json* order = routing->find("order"); order && order->isArray()) {
      gateway.set("order", *order);
    }
    if (!gateway.asObject().empty()) {
      body.set("providerOptions", Json::object({{"gateway", std::move(gateway)}}));
    }
  }
  if (modelCompatBool(model, "supportsUsageInStreaming", true)) {
    body.set("stream_options", Json::object({{"include_usage", true}}));
  }

  if (request.samplingParams.isObject()) {
    for (const auto& kv : request.samplingParams.asObject()) body.set(kv.first, kv.second);
  }
prepared.body = body.dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> OpenAiCompletionsAdapter::createDecoder(const Model& model) const {
  return std::make_unique<OpenAiStreamDecoder>(model);
}

std::unique_ptr<StreamDecoder> OpenAiCompletionsAdapter::createDecoderForRequest(
    const ProviderConfig& provider, const Model& model, const StreamRequest& request) const {
  (void)provider;
  Json grammarProperties = buildToolGrammarProperties(request.tools, model);
  std::map<std::string, std::string> map;
  if (grammarProperties.isObject()) {
    for (const auto& kv : grammarProperties.asObject()) {
      if (kv.second.isString()) map[kv.first] = kv.second.asString();
    }
  }
  return std::make_unique<OpenAiStreamDecoder>(model, std::move(map));
}

}  // namespace pi::ai
