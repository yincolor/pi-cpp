#include "pi/ai/google.hpp"

#include "pi/ai/identity.hpp"
#include "pi/ai/google_vertex_auth.hpp"
#include "pi/ai/constrained_sampling.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string envString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool beginsWith(const std::string& value, const std::string& prefix) {
  return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

int geminiMajorVersion(const std::string& modelId) {
  const std::string lower = toLowerAscii(modelId);
  const std::string marker = "gemini-";
  size_t search = 0;
  while ((search = lower.find(marker, search)) != std::string::npos) {
    size_t pos = search + marker.size();
    if (lower.compare(pos, 5, "live-") == 0) pos += 5;
    if (pos < lower.size() && std::isdigit(static_cast<unsigned char>(lower[pos]))) {
      int major = 0;
      while (pos < lower.size() && std::isdigit(static_cast<unsigned char>(lower[pos]))) {
        major = major * 10 + (lower[pos] - '0');
        ++pos;
      }
      return major;
    }
    search += marker.size();
  }
  return 0;
}

bool isGemini3OrLaterById(const std::string& id) {
  return geminiMajorVersion(id) >= 3;
}

bool usesThinkingLevelById(const std::string& modelId) {
  const std::string id = toLowerAscii(modelId);
  size_t search = 0;
  while ((search = id.find("gemini-3", search)) != std::string::npos) {
    size_t pos = search + 8;
    if (pos < id.size() && id[pos] == '.') {
      ++pos;
      while (pos < id.size() && std::isdigit(static_cast<unsigned char>(id[pos]))) ++pos;
    }
    if (pos < id.size() && id[pos] == '-' &&
        (id.compare(pos + 1, 3, "pro") == 0 || id.compare(pos + 1, 5, "flash") == 0)) {
      return true;
    }
    ++search;
  }
  if (geminiMajorVersion(id) >= 4) return true;
  if (id == "gemini-flash-latest" || id == "gemini-flash-lite-latest") return true;
  return id.find("gemma4") != std::string::npos || id.find("gemma-4") != std::string::npos;
}

bool usesThinkingLevel(const Model& model) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* config = compat->find("thinkingConfig"); config) {
      return config->isString() && config->asString() == "level";
    }
  }
  return usesThinkingLevelById(model.id);
}

bool hasImageInput(const Model& model) {
  return std::find(model.input.begin(), model.input.end(), "image") != model.input.end();
}

const Json* thinkingLevelMap(const Model& model) {
  const Json* map = model.raw.find("thinkingLevelMap");
  return map && map->isObject() ? map : nullptr;
}

const Json* thinkingLevelMapEntry(const Model& model, const std::string& level) {
  const Json* map = thinkingLevelMap(model);
  return map ? map->find(level) : nullptr;
}

std::vector<std::string> supportedThinkingLevels(const Model& model) {
  if (!model.reasoning) return {"off"};
  static const std::vector<std::string> kExtended = {
      "off", "minimal", "low", "medium", "high", "xhigh", "max"};
  std::vector<std::string> levels;
  const Json* map = thinkingLevelMap(model);
  for (const auto& level : kExtended) {
    const Json* mapped = map ? map->find(level) : nullptr;
    if (mapped && mapped->isNull()) continue;
    if ((level == "xhigh" || level == "max") && !mapped) continue;
    levels.push_back(level);
  }
  return levels;
}

std::string clampThinkingLevel(const Model& model, const std::string& level) {
  static const std::vector<std::string> kExtended = {
      "off", "minimal", "low", "medium", "high", "xhigh", "max"};
  const std::vector<std::string> available = supportedThinkingLevels(model);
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

std::string resolveGoogleThinkingLevel(const Model& model, const std::string& level) {
  const Json* mapped = thinkingLevelMapEntry(model, level);
  std::string resolved = level;
  if (mapped && mapped->isString()) resolved = toLowerAscii(mapped->asString());
  if (resolved == "minimal" || resolved == "low" || resolved == "medium" ||
      resolved == "high" || resolved == "xhigh") {
    return resolved;
  }
  std::string mappedText = "undefined";
  if (mapped) {
    if (mapped->isNull()) mappedText = "null";
    else if (mapped->isString()) mappedText = mapped->asString();
    else mappedText = mapped->dump();
  }
  throw std::runtime_error("Unsupported Google thinking level mapping for " + model.provider +
                           "/" + model.id + ": " + level + " -> " + mappedText);
}

std::string googleThinkingLevel(const std::string& resolvedLevel) {
  if (resolvedLevel == "minimal") return "MINIMAL";
  if (resolvedLevel == "low") return "LOW";
  if (resolvedLevel == "medium") return "MEDIUM";
  if (resolvedLevel == "xhigh") return "XHIGH";
  return "HIGH";
}

int64_t googleBudget(const Model& model, const std::string& resolvedLevel,
                     const std::map<std::string, int64_t>& customBudgets) {
  const std::string level = resolvedLevel == "xhigh" ? "high" : resolvedLevel;
  if (auto it = customBudgets.find(level); it != customBudgets.end()) return it->second;
  const std::string id = model.id;
  if (id.find("2.5-pro") != std::string::npos) {
    if (level == "minimal") return 128;
    if (level == "low") return 2048;
    if (level == "medium") return 8192;
    return 32768;
  }
  if (id.find("2.5-flash-lite") != std::string::npos) {
    if (level == "minimal") return 512;
    if (level == "low") return 2048;
    if (level == "medium") return 8192;
    return 24576;
  }
  if (id.find("2.5-flash") != std::string::npos) {
    if (level == "minimal") return 128;
    if (level == "low") return 2048;
    if (level == "medium") return 8192;
    return 24576;
  }
  return -1;
}

Json disabledGoogleThinkingConfig(const Model& model) {
  Json thinking = Json::object();
  if (!usesThinkingLevel(model)) {
    thinking.set("thinkingBudget", 0);
    return thinking;
  }
  const std::string fallback = clampThinkingLevel(model, "off");
  if (fallback == "off") {
    thinking.set("thinkingBudget", 0);
    return thinking;
  }
  thinking.set("thinkingLevel", googleThinkingLevel(resolveGoogleThinkingLevel(model, fallback)));
  return thinking;
}

bool requiresToolCallId(const Model& model) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* value = compat->find("requiresToolCallId"); value && value->isBool()) {
      return value->asBool();
    }
  }
  const std::string& id = model.id;
  if (beginsWith(id, "claude-") || beginsWith(id, "gpt-oss-")) return true;
  return isGemini3OrLaterById(id);
}

bool supportsMultimodalFunctionResponse(const Model& model) {
  const int major = geminiMajorVersion(model.id);
  return major == 0 || major >= 3;
}

bool sameSourceModel(const ChatMessage& message, const Model& model) {
  if (message.sourceProvider.empty() && message.sourceApi.empty() && message.sourceModel.empty()) {
    return true;
  }
  return message.sourceProvider == model.provider && message.sourceApi == model.api &&
         message.sourceModel == model.id;
}

bool isValidThoughtSignature(const std::string& signature) {
  if (signature.empty() || signature.size() % 4 != 0) return false;
  size_t pos = 0;
  while (pos < signature.size() && signature[pos] != '=') {
    const unsigned char c = static_cast<unsigned char>(signature[pos]);
    if (!(std::isalnum(c) || c == '+' || c == '/' || c == '_' || c == '-')) return false;
    ++pos;
  }
  if (pos == 0) return false;
  size_t padding = 0;
  while (pos < signature.size()) {
    if (signature[pos] != '=') return false;
    ++padding;
    ++pos;
  }
  return padding <= 2;
}

std::string resolveThoughtSignature(bool sameProviderAndModel, const std::string& signature) {
  return sameProviderAndModel && isValidThoughtSignature(signature) ? signature : std::string();
}

bool isBlankText(const std::string& value) {
  for (unsigned char c : value) {
    if (!std::isspace(c)) return false;
  }
  return true;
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

Json inlineImagePart(const ContentBlock& block) {
  Json inlineData = Json::object();
  inlineData.set("mimeType", block.mimeType);
  inlineData.set("data", block.imageData);
  Json part = Json::object();
  part.set("inlineData", std::move(inlineData));
  return part;
}

bool supportsGoogleStrictSampling(const Model& model) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* value = compat->find("supportsStrictMode"); value && value->isBool()) {
      return value->asBool();
    }
  }
  return geminiMajorVersion(model.id) >= 3;
}

Json rewriteConstAsEnum(const Json& value, bool isNameMap = false) {
  if (value.isArray()) {
    Json out = Json::array();
    for (const auto& item : value.asArray()) out.push(rewriteConstAsEnum(item, false));
    return out;
  }
  if (!value.isObject()) return value;
  static const std::vector<std::string> kSchemaKeys = {
      "properties", "patternProperties", "$defs", "definitions", "dependentSchemas",
      "dependencies", "items", "anyOf", "oneOf", "allOf", "not", "if", "then", "else",
      "additionalProperties", "contains", "propertyNames", "prefixItems"};
  static const std::vector<std::string> kNameMapKeys = {
      "properties", "patternProperties", "$defs", "definitions", "dependentSchemas",
      "dependencies"};
  if (isNameMap) {
    Json out = Json::object();
    for (const auto& kv : value.asObject()) {
      out.set(kv.first, rewriteConstAsEnum(kv.second, false));
    }
    return out;
  }
  Json out = Json::object();
  for (const auto& kv : value.asObject()) {
    const bool nameMapKey =
        std::find(kNameMapKeys.begin(), kNameMapKeys.end(), kv.first) != kNameMapKeys.end();
    const bool schemaKey =
        std::find(kSchemaKeys.begin(), kSchemaKeys.end(), kv.first) != kSchemaKeys.end();
    if (nameMapKey && kv.second.isObject()) {
      out.set(kv.first, rewriteConstAsEnum(kv.second, true));
    } else if (schemaKey) {
      out.set(kv.first, rewriteConstAsEnum(kv.second, false));
    } else {
      out.set(kv.first, kv.second);
    }
  }
  if (const Json* constant = out.find("const");
      constant && !out.find("enum") && (constant->isString() || constant->isNumber())) {
    Json enumArray = Json::array({*constant});
    out.erase("const");
    out.set("enum", std::move(enumArray));
  }
  return out;
}

std::string mapGoogleToolChoice(const std::string& choice) {
  if (choice == "none") return "NONE";
  if (choice == "any") return "ANY";
  return "AUTO";
}

Json buildGoogleBody(const Model& model, const StreamRequest& request) {
  Json body = Json::object();

  std::string systemText = request.systemPrompt;
  auto appendSystem = [&](const std::string& text) {
    if (text.empty()) return;
    if (!systemText.empty()) systemText += "\n\n";
    systemText += text;
  };

  Json contents = Json::array();
  for (const auto& message : request.messages) {
    if (message.role == "system") {
      std::string text;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!text.empty()) text.push_back('\n');
          text += block.text;
        }
      }
      appendSystem(text);
    } else if (message.role == "user") {
      Json parts = Json::array();
      const bool acceptsImages = hasImageInput(model);
      bool previousWasImagePlaceholder = false;
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          Json part = Json::object();
          part.set("text", block.text);
          parts.push(std::move(part));
          previousWasImagePlaceholder = false;
        } else if (block.type == ContentType::Image) {
          if (acceptsImages) {
            parts.push(inlineImagePart(block));
          } else if (!previousWasImagePlaceholder) {
            Json placeholder = Json::object();
            placeholder.set("text", "(image omitted: model does not support images)");
            parts.push(std::move(placeholder));
          }
          previousWasImagePlaceholder = true;
        }
      }
      if (parts.asArray().empty()) continue;
      Json entry = Json::object();
      entry.set("role", "user");
      entry.set("parts", std::move(parts));
      contents.push(std::move(entry));
    } else if (message.role == "assistant") {
      Json parts = Json::array();
      const bool includeIds = requiresToolCallId(model);
      const bool sameModel = sameSourceModel(message, model);
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          const std::string signature =
              resolveThoughtSignature(sameModel, block.thinkingSignature);
          if (isBlankText(block.text) && signature.empty()) continue;
          Json part = Json::object();
          part.set("text", block.text);
          if (!signature.empty()) part.set("thoughtSignature", signature);
          parts.push(std::move(part));
        } else if (block.type == ContentType::Thinking) {
          // Thinking is only replayed to the same provider/api/model. Cross-model
          // thinking is dropped rather than leaked as visible assistant text.
          if (!sameModel) continue;
          const std::string signature =
              resolveThoughtSignature(sameModel, block.thinkingSignature);
          if (isBlankText(block.text) && signature.empty()) continue;
          Json part = Json::object();
          part.set("thought", true);
          part.set("text", block.text);
          if (!signature.empty()) part.set("thoughtSignature", signature);
          parts.push(std::move(part));
        } else if (block.type == ContentType::ToolCall) {
          const std::string signature =
              resolveThoughtSignature(sameModel, block.thinkingSignature);
          Json functionCall = Json::object();
          functionCall.set("name", block.toolName);
          functionCall.set("args", block.arguments);
          if (includeIds) {
            functionCall.set("id", normalizeToolCallId(block.toolCallId));
          }
          Json part = Json::object();
          part.set("functionCall", std::move(functionCall));
          if (!signature.empty()) part.set("thoughtSignature", signature);
          parts.push(std::move(part));
        }
      }
      if (parts.asArray().empty()) continue;
      Json entry = Json::object();
      entry.set("role", "model");
      entry.set("parts", std::move(parts));
      contents.push(std::move(entry));
    } else if (message.role == "toolResult") {
      std::string textResult;
      std::vector<const ContentBlock*> images;
      const bool acceptsImages = hasImageInput(model);
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!textResult.empty()) textResult.push_back('\n');
          textResult += block.text;
        } else if (block.type == ContentType::Image) {
          if (acceptsImages) {
            images.push_back(&block);
          } else {
            if (!textResult.empty()) textResult.push_back('\n');
            textResult += "(tool image omitted: model does not support images)";
          }
        }
      }
      const bool hasImages = !images.empty();
      const bool hasText = !isBlankText(textResult);
      Json response = Json::object();
      const std::string value = hasText ? textResult : (hasImages ? "(see attached image)" : "");
      response.set(message.isError ? "error" : "output", value);

      Json functionResponse = Json::object();
      functionResponse.set("name", message.toolName);
      functionResponse.set("response", std::move(response));
      if (requiresToolCallId(model)) {
        functionResponse.set("id", normalizeToolCallId(message.toolCallId));
      }
      const bool multimodal = supportsMultimodalFunctionResponse(model);
      Json imageParts = Json::array();
      for (const ContentBlock* image : images) imageParts.push(inlineImagePart(*image));
      if (hasImages && multimodal) {
        functionResponse.set("parts", imageParts);
      }
      Json part = Json::object();
      part.set("functionResponse", std::move(functionResponse));

      bool merged = false;
      if (!contents.asArray().empty()) {
        Json& last = contents.asArray().back();
        const Json* lastParts = last.find("parts");
        if (last.isObject() && last.stringOr("role") == "user" && lastParts && lastParts->isArray()) {
          bool hasFunctionResponse = false;
          for (const auto& existing : lastParts->asArray()) {
            if (existing.isObject() && existing.find("functionResponse")) {
              hasFunctionResponse = true;
              break;
            }
          }
          if (hasFunctionResponse) {
            Json updated = *lastParts;
            updated.push(part);
            last.set("parts", std::move(updated));
            merged = true;
          }
        }
      }
      if (!merged) {
        Json entry = Json::object();
        entry.set("role", "user");
        entry.set("parts", Json::array({part}));
        contents.push(std::move(entry));
      }
      if (hasImages && !multimodal) {
        Json extraParts = Json::array();
        Json label = Json::object();
        label.set("text", "Tool result image:");
        extraParts.push(std::move(label));
        for (const ContentBlock* image : images) extraParts.push(inlineImagePart(*image));
        Json extra = Json::object();
        extra.set("role", "user");
        extra.set("parts", std::move(extraParts));
        contents.push(std::move(extra));
      }
    }
  }
  body.set("contents", std::move(contents));

  if (!systemText.empty()) {
    Json textPart = Json::object();
    textPart.set("text", systemText);
    Json systemInstruction = Json::object();
    systemInstruction.set("parts", Json::array({textPart}));
    body.set("systemInstruction", std::move(systemInstruction));
  }

  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  Json generationConfig = Json::object();
  if (maxTokens > 0) generationConfig.set("maxOutputTokens", maxTokens);
  if (request.temperature) generationConfig.set("temperature", *request.temperature);
  if (model.reasoning) {
    const std::string requested =
        request.reasoningEffort.empty() ? std::string("off") : request.reasoningEffort;
    const std::string clamped = clampThinkingLevel(model, requested);
    if (clamped == "off") {
      generationConfig.set("thinkingConfig", disabledGoogleThinkingConfig(model));
    } else {
      const std::string resolved = resolveGoogleThinkingLevel(model, clamped);
      Json thinking = Json::object();
      thinking.set("includeThoughts", true);
      if (usesThinkingLevel(model)) {
        thinking.set("thinkingLevel", googleThinkingLevel(resolved));
      } else {
        thinking.set("thinkingBudget", googleBudget(model, resolved, request.thinkingBudgets));
      }
      generationConfig.set("thinkingConfig", std::move(thinking));
    }
  }
  if (!generationConfig.asObject().empty()) {
    body.set("generationConfig", std::move(generationConfig));
  }

  if (!request.tools.empty()) {
    const bool supportsStrict = supportsGoogleStrictSampling(model);
    bool useStrictMode = false;
    Json declarations = Json::array();
    for (const auto& tool : request.tools) {
      StrictToolResolution strict = resolveJsonSchemaStrictSampling(tool, supportsStrict);
      if (!strict.error.empty()) throw std::runtime_error(strict.error);
      if (strict.strict) useStrictMode = true;
      Json declaration = Json::object();
      declaration.set("name", tool.name);
      declaration.set("description", tool.description);
      declaration.set("parametersJsonSchema", rewriteConstAsEnum(strict.parameters));
      declarations.push(std::move(declaration));
    }
    Json tools = Json::object();
    tools.set("functionDeclarations", std::move(declarations));
    body.set("tools", Json::array({tools}));

    std::string mode;
    if (request.toolChoice == "none" || request.toolChoice == "any") {
      mode = mapGoogleToolChoice(request.toolChoice);
    } else if (useStrictMode) {
      mode = "VALIDATED";
    } else if (!request.toolChoice.empty()) {
      mode = mapGoogleToolChoice(request.toolChoice);
    }
    if (!mode.empty()) {
      Json functionCallingConfig = Json::object();
      functionCallingConfig.set("mode", mode);
      Json toolConfig = Json::object();
      toolConfig.set("functionCallingConfig", std::move(functionCallingConfig));
      body.set("toolConfig", std::move(toolConfig));
    }
  }
  return body;
}

StopReason mapGoogleFinishReason(const std::string& reason, std::string* errorMessage) {
  if (reason == "STOP") return StopReason::Stop;
  if (reason == "MAX_TOKENS" || reason == "CONTINUATION") return StopReason::Length;
  static const std::vector<std::string> kErrorReasons = {
      "BLOCKLIST", "PROHIBITED_CONTENT", "SPII", "SAFETY", "IMAGE_SAFETY",
      "IMAGE_PROHIBITED_CONTENT", "IMAGE_RECITATION", "IMAGE_OTHER", "RECITATION",
      "FINISH_REASON_UNSPECIFIED", "OTHER", "LANGUAGE", "MALFORMED_FUNCTION_CALL",
      "UNEXPECTED_TOOL_CALL", "TOO_MANY_TOOL_CALLS", "NO_IMAGE",
      "MISSING_THOUGHT_SIGNATURE", "MALFORMED_RESPONSE", "ESCALATION",
      "PUP_LIMITED_DISABLED", "MODEL_ARMOR"};
  if (std::find(kErrorReasons.begin(), kErrorReasons.end(), reason) == kErrorReasons.end()) {
    if (errorMessage) *errorMessage = "Unhandled stop reason: " + reason;
    return StopReason::Error;
  }
  if (errorMessage) *errorMessage = "Provider stopped with: " + reason;
  return StopReason::Error;
}

std::string formatPromptBlockError(const std::string& providerName, const Json& feedback) {
  std::string out;
  const std::string blockReason = feedback.stringOr("blockReason");
  out = providerName + " prompt blocked: " +
        (blockReason.empty() ? std::string("unknown reason") : blockReason);
  const std::string message = feedback.stringOr("blockReasonMessage");
  if (!message.empty()) out += ". " + message;
  if (const Json* ratings = feedback.find("safetyRatings"); ratings && ratings->isArray()) {
    std::string list;
    size_t count = 0;
    for (const auto& rating : ratings->asArray()) {
      if (!rating.isObject()) continue;
      const std::string category = rating.stringOr("category");
      if (category.empty()) continue;
      const std::string probability = rating.stringOr("probability");
      if (!list.empty()) list += ", ";
      list += category;
      if (!probability.empty()) list += " (" + probability + ")";
      ++count;
    }
    if (!list.empty()) {
      out += ". Safety rating" + std::string(count == 1 ? "" : "s") + ": " + list;
    }
  }
  return out;
}

void parseGoogleUsage(const Json& raw, const Model& model, Usage& usage) {
  const int64_t prompt = raw.intOr("promptTokenCount", 0);
  const int64_t cached = raw.intOr("cachedContentTokenCount", 0);
  const int64_t candidates = raw.intOr("candidatesTokenCount", 0);
  const int64_t thoughts = raw.intOr("thoughtsTokenCount", 0);
  usage.input = std::max<int64_t>(0, prompt - cached);
  usage.output = candidates + thoughts;
  usage.cacheRead = cached;
  usage.cacheWrite = 0;
  usage.reasoning = thoughts;
  usage.totalTokens = raw.intOr("totalTokenCount", 0);
  applyCost(model, usage);
}

class GoogleStreamDecoder final : public StreamDecoder {
 public:
  GoogleStreamDecoder(const Model& model, std::string defaultApi) : model_(model) {
    message_.api = model.api.empty() ? std::move(defaultApi) : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = nowMs();
  }

  void onSse(const SseEvent& event, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    if (event.data.empty()) return;
    if (!started_) {
      started_ = true;
      emit(sink, StreamEvent::Type::Start, -1);
    }
    std::string parseError;
    Json chunk = Json::parse(event.data, &parseError);
    if (!parseError.empty()) {
      fail("Could not parse Google SSE event: " + parseError);
      return;
    }
    if (!chunk.isObject()) return;
    ++receivedChunks_;

    if (const Json* responseId = chunk.find("responseId");
        responseId && responseId->isString() && !responseId->asString().empty() &&
        !message_.responseId) {
      message_.responseId = responseId->asString();
    }
    if (const Json* modelVersion = chunk.find("modelVersion");
        modelVersion && modelVersion->isString() && !modelVersion->asString().empty() &&
        !message_.responseModel && modelVersion->asString() != model_.id) {
      message_.responseModel = modelVersion->asString();
    }
    if (const Json* feedback = chunk.find("promptFeedback"); feedback && feedback->isObject()) {
      if (feedback->stringOr("blockReason") != "" && promptBlockError_.empty()) {
        const std::string providerName =
            model_.api == "google-vertex" ? "Google Vertex" : "Google";
        promptBlockError_ = formatPromptBlockError(providerName, *feedback);
      }
    }

    if (const Json* candidates = chunk.find("candidates");
        candidates && candidates->isArray() && !candidates->asArray().empty()) {
      const Json& candidate = candidates->asArray().front();
      if (candidate.isObject()) {
        if (const Json* content = candidate.find("content"); content && content->isObject()) {
          if (const Json* parts = content->find("parts"); parts && parts->isArray()) {
            for (const auto& part : parts->asArray()) {
              if (!part.isObject()) continue;
              processPart(part, sink);
            }
          }
        }
        const std::string finishReason = candidate.stringOr("finishReason");
        if (!finishReason.empty()) {
          message_.rawStopReason = finishReason;
          std::string errorMessage;
          message_.stopReason = mapGoogleFinishReason(finishReason, &errorMessage);
          if (!errorMessage.empty()) message_.errorMessage = errorMessage;
          hasFinishReason_ = true;
        }
      }
    }

    if (const Json* usage = chunk.find("usageMetadata"); usage && usage->isObject()) {
      parseGoogleUsage(*usage, model_, message_.usage);
    }

    if (hasFinishReason_) {
      bool hasToolCall = false;
      for (const auto& block : message_.content) {
        if (block.type == ContentType::ToolCall) {
          hasToolCall = true;
          break;
        }
      }
      if (hasToolCall && message_.stopReason == StopReason::Stop) {
        message_.stopReason = StopReason::ToolUse;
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
    closeCurrentBlock(sink);

    if (message_.stopReason == StopReason::Error || message_.stopReason == StopReason::Aborted) {
      if (!message_.errorMessage || message_.errorMessage->empty()) {
        message_.errorMessage = message_.rawStopReason
                                    ? "Provider stopped with: " + *message_.rawStopReason
                                    : std::string("An unknown error occurred");
      }
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = message_.stopReason;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (message_.stopReason == StopReason::Pending) {
      std::string message = promptBlockError_;
      if (message.empty()) {
        const std::string label = receivedChunks_ == 1 ? "chunk" : "chunks";
        message = "Google stream ended without a finish reason after receiving " +
                  std::to_string(receivedChunks_) + " " + label;
      }
      message_.stopReason = StopReason::Error;
      message_.errorMessage = message;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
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

  void emitDelta(const StreamEventSink& sink, StreamEvent::Type type, int contentIndex,
                 const std::string& delta) {
    StreamEvent event;
    event.type = type;
    event.contentIndex = contentIndex;
    event.delta = delta;
    event.partial = &message_;
    sink(event);
  }

  void closeCurrentBlock(const StreamEventSink& sink) {
    if (currentIndex_ < 0) return;
    const int index = currentIndex_;
    currentIndex_ = -1;
    if (index >= static_cast<int>(message_.content.size())) return;
    ContentBlock& block = message_.content[static_cast<size_t>(index)];
    StreamEvent event;
    event.type = block.type == ContentType::Thinking ? StreamEvent::Type::ThinkingEnd
                                                      : StreamEvent::Type::TextEnd;
    event.contentIndex = index;
    event.content = block.text;
    event.partial = &message_;
    sink(event);
  }

  void appendInlineText(const std::string& text, const StreamEventSink& sink) {
    if (text.empty()) return;
    if (currentIndex_ < 0 || currentThinking_) {
      closeCurrentBlock(sink);
      message_.content.push_back(ContentBlock::makeText(""));
      currentIndex_ = static_cast<int>(message_.content.size()) - 1;
      currentThinking_ = false;
      emit(sink, StreamEvent::Type::TextStart, currentIndex_);
    }
    ContentBlock& block = message_.content[static_cast<size_t>(currentIndex_)];
    block.text += text;
    emitDelta(sink, StreamEvent::Type::TextDelta, currentIndex_, text);
  }

  void processPart(const Json& part, const StreamEventSink& sink) {
    if (const Json* executable = part.find("executableCode"); executable && executable->isObject()) {
      const std::string language = executable->stringOr("language");
      const std::string code = executable->stringOr("code");
      if (!code.empty()) {
        appendInlineText("```" + language + "\n" + code + "\n```\n", sink);
      }
    }
    if (const Json* result = part.find("codeExecutionResult"); result && result->isObject()) {
      const std::string output = result->stringOr("output");
      const std::string outcome = result->stringOr("outcome");
      if (!output.empty()) appendInlineText(output, sink);
      else if (!outcome.empty()) appendInlineText(outcome, sink);
    }
    if (const Json* text = part.find("text"); text && text->isString()) {
      const bool isThinking = part.boolOr("thought", false);
      if (currentIndex_ < 0 || currentThinking_ != isThinking) {
        closeCurrentBlock(sink);
        bool thinking = isThinking;
        message_.content.push_back(thinking ? ContentBlock::makeThinking("") : ContentBlock::makeText(""));
        currentIndex_ = static_cast<int>(message_.content.size()) - 1;
        currentThinking_ = thinking;
        emit(sink, thinking ? StreamEvent::Type::ThinkingStart : StreamEvent::Type::TextStart,
             currentIndex_);
      }
      ContentBlock& block = message_.content[static_cast<size_t>(currentIndex_)];
      block.text += text->asString();
      if (const Json* signature = part.find("thoughtSignature");
          signature && signature->isString() && !signature->asString().empty()) {
        block.thinkingSignature = signature->asString();
      }
      emitDelta(sink, currentThinking_ ? StreamEvent::Type::ThinkingDelta : StreamEvent::Type::TextDelta,
                currentIndex_, text->asString());
    }

    if (const Json* functionCall = part.find("functionCall");
        functionCall && functionCall->isObject()) {
      closeCurrentBlock(sink);
      const std::string name = functionCall->stringOr("name");
      Json args = Json::object();
      if (const Json* rawArgs = functionCall->find("args"); rawArgs && rawArgs->isObject()) {
        args = *rawArgs;
      }
      std::string id = functionCall->stringOr("id");
      bool needsNewId = id.empty();
      if (!needsNewId) {
        for (const auto& block : message_.content) {
          if (block.type == ContentType::ToolCall && block.toolCallId == id) {
            needsNewId = true;
            break;
          }
        }
      }
      if (needsNewId) {
        id = name + "_" + std::to_string(nowMs()) + "_" + std::to_string(++toolCallCounter_);
      }
      ContentBlock block = ContentBlock::makeToolCall(id, name, args);
      if (const Json* signature = part.find("thoughtSignature");
          signature && signature->isString()) {
        block.thinkingSignature = signature->asString();
      }
      message_.content.push_back(std::move(block));
      const int index = static_cast<int>(message_.content.size()) - 1;
      emit(sink, StreamEvent::Type::ToolCallStart, index);
      emitDelta(sink, StreamEvent::Type::ToolCallDelta, index, args.dump());
      StreamEvent end;
      end.type = StreamEvent::Type::ToolCallEnd;
      end.contentIndex = index;
      end.toolCall = &message_.content[static_cast<size_t>(index)];
      end.partial = &message_;
      sink(end);
    }
  }

  Model model_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool hasFinishReason_ = false;
  std::string error_;
  std::string promptBlockError_;
  int receivedChunks_ = 0;
  int currentIndex_ = -1;
  bool currentThinking_ = false;
  long long toolCallCounter_ = 0;
};

void addGoogleHeaders(const ProviderConfig& provider, const StreamRequest& request,
                      const Model& model, const std::string& apiKey, PreparedRequest& prepared) {
  prepared.headers.emplace_back("Content-Type", "application/json");
  prepared.headers.emplace_back("Accept", "text/event-stream");
  if (!apiKey.empty()) prepared.headers.emplace_back("x-goog-api-key", apiKey);
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);
}

std::string providerEnvValue(const ProviderConfig& provider, const char* name) {
  auto found = provider.env.find(name);
  if (found != provider.env.end() && !found->second.empty()) return found->second;
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

bool isVertexPlaceholderApiKey(const std::string& key) {
  if (key == "gcp-vertex-credentials") return true;
  if (key.size() > 2 && key.front() == '<' && key.back() == '>' &&
      key.find('>', 1) == key.size() - 1) {
    return true;
  }
  return false;
}

std::string trimWhitespaceString(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool baseUrlHasVersion(const std::string& baseUrl) {
  size_t pos = baseUrl.find_last_of('/');
  if (pos == std::string::npos) return false;
  std::string last = baseUrl.substr(pos + 1);
  if (last.size() < 2 || last[0] != 'v') return false;
  size_t i = 1;
  while (i < last.size() && std::isdigit(static_cast<unsigned char>(last[i]))) ++i;
  if (i == 1) return false;
  if (i == last.size()) return true;
  return last.compare(i, 4, "beta") == 0;
}

}  // namespace

PreparedRequest GoogleGenerativeAiAdapter::buildRequest(const ProviderConfig& provider,
                                                        const Model& model,
                                                        const StreamRequest& request) const {
  const std::string apiKey = resolveApiKey(provider);
  if (apiKey.empty()) {
    throw std::runtime_error("No API key for provider: " + provider.id);
  }
  std::string baseUrl = trimTrailingSlash(!model.baseUrl.empty() ? model.baseUrl : provider.baseUrl);
  if (baseUrl.empty()) baseUrl = "https://generativelanguage.googleapis.com/v1beta";
  if (!baseUrlHasVersion(baseUrl) &&
      baseUrl.find("generativelanguage.googleapis.com") != std::string::npos) {
    baseUrl += "/v1beta";
  }
  PreparedRequest prepared;
  prepared.url = baseUrl + "/models/" + model.id + ":streamGenerateContent?alt=sse";
  addGoogleHeaders(provider, request, model, apiKey, prepared);
  prepared.body = buildGoogleBody(model, request).dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> GoogleGenerativeAiAdapter::createDecoder(const Model& model) const {
  return std::make_unique<GoogleStreamDecoder>(model, "google-generative-ai");
}

PreparedRequest GoogleVertexAdapter::buildRequest(const ProviderConfig& provider, const Model& model,
                                                  const StreamRequest& request) const {
  std::string apiKey;
  try {
    apiKey = trimWhitespaceString(resolveApiKey(provider));
  } catch (...) {
    apiKey.clear();
  }
  const bool useApiKey = !apiKey.empty() && !isVertexPlaceholderApiKey(apiKey);
  std::string baseUrl = trimTrailingSlash(!model.baseUrl.empty() ? model.baseUrl : provider.baseUrl);

  PreparedRequest prepared;
  if (useApiKey) {
    if (baseUrl.empty()) baseUrl = "https://aiplatform.googleapis.com";
    if (baseUrl.find("{location}") != std::string::npos) {
      std::string location = providerEnvValue(provider, "GOOGLE_CLOUD_LOCATION");
      if (location.empty()) location = envString("GOOGLE_CLOUD_LOCATION");
      if (location.empty()) {
        throw std::runtime_error("Vertex AI requires a location. Set GOOGLE_CLOUD_LOCATION.");
      }
      size_t pos = 0;
      while ((pos = baseUrl.find("{location}", pos)) != std::string::npos) {
        baseUrl.replace(pos, 10, location);
        pos += location.size();
      }
    }
    if (!baseUrlHasVersion(baseUrl)) baseUrl += "/v1";
    prepared.url = baseUrl + "/publishers/google/models/" + model.id + ":streamGenerateContent?alt=sse";
    addGoogleHeaders(provider, request, model, apiKey, prepared);
    prepared.body = buildGoogleBody(model, request).dump();
    return prepared;
  }

  // Application Default Credentials: project + location from provider env
  // (populated by auth resolution), falling back to the process environment.
  std::string project = providerEnvValue(provider, "GOOGLE_CLOUD_PROJECT");
  if (project.empty()) project = providerEnvValue(provider, "GCLOUD_PROJECT");
  if (project.empty()) project = envString("GCLOUD_PROJECT");
  if (project.empty()) {
    throw std::runtime_error(
        "Vertex AI requires a project ID. Set GOOGLE_CLOUD_PROJECT/GCLOUD_PROJECT or pass project in "
        "options.");
  }
  std::string location = providerEnvValue(provider, "GOOGLE_CLOUD_LOCATION");
  if (location.empty()) {
    throw std::runtime_error(
        "Vertex AI requires a location. Set GOOGLE_CLOUD_LOCATION or pass location in options.");
  }
  const bool customBase = !baseUrl.empty() && baseUrl.find("{location}") == std::string::npos;
  if (customBase) {
    std::string base = trimTrailingSlash(baseUrl);
    if (!baseUrlHasVersion(base)) base += "/v1";
    prepared.url = base + "/publishers/google/models/" + model.id + ":streamGenerateContent?alt=sse";
  } else {
    std::string endpoint;
    if (location == "global") {
      endpoint = "https://aiplatform.googleapis.com";
    } else if (location == "us" || location == "eu") {
      endpoint = "https://aiplatform." + location + ".rep.googleapis.com";
    } else {
      endpoint = "https://" + location + "-aiplatform.googleapis.com";
    }
    prepared.url = endpoint + "/v1/projects/" + project + "/locations/" + location +
                   "/publishers/google/models/" + model.id + ":streamGenerateContent?alt=sse";
  }
  GoogleVertexToken token;
  std::string tokenError;
  if (!fetchGoogleVertexToken(provider.env, &token, &tokenError)) {
    throw std::runtime_error(tokenError.empty() ? "Failed to obtain Google Vertex AI credentials"
                                                : tokenError);
  }
  prepared.headers.emplace_back("Content-Type", "application/json");
  prepared.headers.emplace_back("Accept", "text/event-stream");
  prepared.headers.emplace_back("Authorization", "Bearer " + token.accessToken);
  if (!token.quotaProject.empty()) {
    prepared.headers.emplace_back("x-goog-user-project", token.quotaProject);
  }
  appendIdentityHeaders(prepared.headers, provider, model, request.identity, request.sessionId);
  appendProviderHeaders(provider, request, prepared.headers, &model);
  prepared.body = buildGoogleBody(model, request).dump();
  return prepared;
}

std::unique_ptr<StreamDecoder> GoogleVertexAdapter::createDecoder(const Model& model) const {
  return std::make_unique<GoogleStreamDecoder>(model, "google-vertex");
}

}  // namespace pi::ai
