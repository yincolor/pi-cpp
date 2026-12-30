#include "pi/ai/bedrock.hpp"

#include "pi/ai/identity.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pi/ai/aws_auth.hpp"
#include "pi/ai/constrained_sampling.hpp"
#include "pi/ai/sha256.hpp"
#include "pi/ai/strict_tool_rejections.hpp"

namespace pi::ai {

namespace {

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string envString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

bool isBlank(const std::string& value) {
  for (unsigned char c : value) {
    if (!std::isspace(c)) return false;
  }
  return true;
}

std::vector<std::string> modelMatchCandidates(const Model& model) {
  std::vector<std::string> out;
  auto add = [&](const std::string& value) {
    const std::string lower = toLowerAscii(value);
    out.push_back(lower);
    std::string normalized;
    bool lastSeparator = false;
    for (unsigned char c : lower) {
      if (c == ' ' || c == '_' || c == '.' || c == ':') {
        if (!lastSeparator) normalized.push_back('-');
        lastSeparator = true;
      } else {
        normalized.push_back(static_cast<char>(c));
        lastSeparator = false;
      }
    }
    out.push_back(normalized);
  };
  add(model.id);
  if (!model.name.empty()) add(model.name);
  return out;
}

bool anyCandidateContains(const Model& model, std::initializer_list<const char*> needles) {
  for (const auto& candidate : modelMatchCandidates(model)) {
    for (const char* needle : needles) {
      if (candidate.find(needle) != std::string::npos) return true;
    }
  }
  return false;
}

bool isAnthropicClaudeModel(const Model& model) {
  const std::string id = toLowerAscii(model.id);
  const std::string name = toLowerAscii(model.name);
  return id.find("anthropic.claude") != std::string::npos ||
         id.find("anthropic/claude") != std::string::npos ||
         name.find("anthropic.claude") != std::string::npos ||
         name.find("anthropic/claude") != std::string::npos ||
         name.find("claude") != std::string::npos;
}

bool supportsAdaptiveThinking(const Model& model) {
  return anyCandidateContains(model, {"opus-4-6", "opus-4-7", "opus-4-8", "opus-5", "sonnet-4-6",
                                      "sonnet-5", "haiku-5", "fable-5"});
}

bool supportsNativeXhighEffort(const Model& model) {
  return anyCandidateContains(model, {"opus-4-7", "opus-4-8", "opus-5", "sonnet-5", "haiku-5",
                                      "fable-5"});
}

std::string bedrockEnvValue(const ProviderConfig& provider, const char* name) {
  auto found = provider.env.find(name);
  if (found != provider.env.end() && !found->second.empty()) return found->second;
  return envString(name);
}

std::string resolveBedrockCacheRetention(const StreamRequest& request,
                                         const ProviderConfig& provider) {
  if (!request.cacheRetention.empty()) return request.cacheRetention;
  const std::string envValue = bedrockEnvValue(provider, "PI_CACHE_RETENTION");
  if (envValue == "long") return "long";
  if (envValue == "none") return "none";
  return "short";
}

bool supportsPromptCaching(const Model& model, const ProviderConfig& provider) {
  const auto candidates = modelMatchCandidates(model);
  bool hasClaudeRef = false;
  for (const auto& candidate : candidates) {
    if (candidate.find("claude") != std::string::npos) hasClaudeRef = true;
  }
  if (!hasClaudeRef) return bedrockEnvValue(provider, "AWS_BEDROCK_FORCE_CACHE") == "1";
  for (const auto& candidate : candidates) {
    if (candidate.find("fable-5") != std::string::npos ||
        candidate.find("opus-5") != std::string::npos ||
        candidate.find("sonnet-5") != std::string::npos ||
        candidate.find("haiku-5") != std::string::npos ||
        candidate.find("-4-") != std::string::npos ||
        candidate.find("claude-3-7-sonnet") != std::string::npos ||
        candidate.find("claude-3-5-haiku") != std::string::npos) {
      return true;
    }
  }
  return false;
}

bool supportsReasoningReplay(const Model& model) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    const Json* value = compat->find("supportsReasoningReplay");
    if (value && value->isBool()) return value->asBool();
  }
  return true;
}

std::string mapThinkingEffort(const Model& model, const std::string& effort) {
  if (effort == "xhigh" && supportsNativeXhighEffort(model)) return "xhigh";
  if (const Json* map = model.raw.find("thinkingLevelMap"); map && map->isObject()) {
    if (const Json* mapped = map->find(effort); mapped && mapped->isString()) {
      return mapped->asString();
    }
  }
  if (effort == "minimal" || effort == "low") return "low";
  if (effort == "medium") return "medium";
  if (effort == "high") return "high";
  if (effort == "xhigh" || effort == "max") return "high";
  return "high";
}

Json sanitizeBedrockDocument(const Json& value) {
  if (value.isArray()) {
    Json out = Json::array();
    for (const auto& item : value.asArray()) out.push(sanitizeBedrockDocument(item));
    return out;
  }
  if (value.isObject()) {
    Json out = Json::object();
    for (const auto& kv : value.asObject()) {
      if (kv.first.empty()) continue;
      out.set(kv.first, sanitizeBedrockDocument(kv.second));
    }
    return out;
  }
  return value;
}

std::string normalizeToolCallId(const std::string& id) {
  std::string out;
  out.reserve(std::min<size_t>(id.size(), 64));
  for (char c : id) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (std::isalnum(uc) || c == '_' || c == '-') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
    if (out.size() == 64) break;
  }
  return out;
}

Json createImageBlock(const ContentBlock& block) {
  const std::string mime = toLowerAscii(block.mimeType);
  std::string format;
  if (mime == "image/jpeg" || mime == "image/jpg") format = "jpeg";
  else if (mime == "image/png") format = "png";
  else if (mime == "image/gif") format = "gif";
  else if (mime == "image/webp") format = "webp";
  else throw std::runtime_error("Unknown image type: " + block.mimeType);
  Json source = Json::object();
  source.set("bytes", block.imageData);
  Json image = Json::object();
  image.set("format", format);
  image.set("source", std::move(source));
  return image;
}

Json convertToolResultContent(const std::vector<ContentBlock>& content) {
  Json result = Json::array();
  for (const auto& block : content) {
    if (block.type == ContentType::Image) {
      Json item = Json::object();
      item.set("image", createImageBlock(block));
      result.push(std::move(item));
    } else if (block.type == ContentType::Text) {
      if (!isBlank(block.text)) {
        Json item = Json::object();
        item.set("text", block.text);
        result.push(std::move(item));
      }
    }
  }
  if (result.asArray().empty()) {
    Json item = Json::object();
    item.set("text", "<empty>");
    result.push(std::move(item));
  }
  return result;
}

Json convertMessages(const Model& model, const StreamRequest& request, bool cacheEnabled,
                     bool cacheLong) {
  Json result = Json::array();
  const auto& messages = request.messages;
  for (size_t i = 0; i < messages.size(); ++i) {
    const ChatMessage& message = messages[i];
    if (message.role == "system") continue;
    if (message.role == "user") {
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (!isBlank(block.text)) {
            Json item = Json::object();
            item.set("text", block.text);
            content.push(std::move(item));
          }
        } else if (block.type == ContentType::Image) {
          Json item = Json::object();
          item.set("image", createImageBlock(block));
          content.push(std::move(item));
        }
      }
      if (content.asArray().empty()) {
        Json item = Json::object();
        item.set("text", "<empty>");
        content.push(std::move(item));
      }
      Json entry = Json::object();
      entry.set("role", "user");
      entry.set("content", std::move(content));
      result.push(std::move(entry));
    } else if (message.role == "assistant") {
      if (message.content.empty()) continue;
      Json content = Json::array();
      for (const auto& block : message.content) {
        if (block.type == ContentType::Text) {
          if (isBlank(block.text)) continue;
          Json item = Json::object();
          item.set("text", block.text);
          content.push(std::move(item));
        } else if (block.type == ContentType::ToolCall) {
          Json toolUse = Json::object();
          toolUse.set("toolUseId", normalizeToolCallId(block.toolCallId));
          toolUse.set("name", block.toolName);
          toolUse.set("input", sanitizeBedrockDocument(block.arguments));
          Json item = Json::object();
          item.set("toolUse", std::move(toolUse));
          content.push(std::move(item));
        } else if (block.type == ContentType::Thinking) {
          if (!supportsReasoningReplay(model)) continue;
          if (block.redacted) {
            if (block.thinkingSignature.empty()) continue;
            Json reasoning = Json::object();
            reasoning.set("redactedContent", block.thinkingSignature);
            Json item = Json::object();
            item.set("reasoningContent", std::move(reasoning));
            content.push(std::move(item));
            continue;
          }
          if (isBlank(block.text)) continue;
          Json reasoningText = Json::object();
          reasoningText.set("text", block.text);
          if (isAnthropicClaudeModel(model)) {
            if (block.thinkingSignature.empty() || isBlank(block.thinkingSignature)) {
              Json item = Json::object();
              item.set("text", block.text);
              content.push(std::move(item));
              continue;
            }
            reasoningText.set("signature", block.thinkingSignature);
          }
          Json reasoning = Json::object();
          reasoning.set("reasoningText", std::move(reasoningText));
          Json item = Json::object();
          item.set("reasoningContent", std::move(reasoning));
          content.push(std::move(item));
        }
      }
      if (content.asArray().empty()) continue;
      Json entry = Json::object();
      entry.set("role", "assistant");
      entry.set("content", std::move(content));
      result.push(std::move(entry));
    } else if (message.role == "toolResult") {
      Json toolResults = Json::array();
      size_t j = i;
      while (j < messages.size() && messages[j].role == "toolResult") {
        const ChatMessage& toolMsg = messages[j];
        Json toolResult = Json::object();
        toolResult.set("toolUseId", normalizeToolCallId(toolMsg.toolCallId));
        toolResult.set("content", convertToolResultContent(toolMsg.content));
        toolResult.set("status", toolMsg.isError ? "error" : "success");
        Json item = Json::object();
        item.set("toolResult", std::move(toolResult));
        toolResults.push(std::move(item));
        ++j;
      }
      i = j - 1;
      Json entry = Json::object();
      entry.set("role", "user");
      entry.set("content", std::move(toolResults));
      result.push(std::move(entry));
    }
  }
  if (cacheEnabled && !result.asArray().empty()) {
    Json& last = result.asArray().back();
    if (last.isObject() && last.stringOr("role") == "user") {
      const Json* content = last.find("content");
      if (content && content->isArray()) {
        Json updated = *content;
        Json cachePoint = Json::object();
        cachePoint.set("type", "default");
        if (cacheLong) cachePoint.set("ttl", "ONE_HOUR");
        Json cp = Json::object();
        cp.set("cachePoint", std::move(cachePoint));
        updated.push(std::move(cp));
        last.set("content", std::move(updated));
      }
    }
  }
  return result;
}

Json buildAdditionalModelRequestFields(const Model& model, const StreamRequest& request) {
  if (!model.reasoning) return Json();
  const std::string& effort = request.reasoningEffort;
  const bool isClaude = isAnthropicClaudeModel(model);
  const bool isGpt = anyCandidateContains(model, {"gpt-"});
  if (!isClaude && !isGpt) {
    if (const Json* map = model.raw.find("thinkingLevelMap"); map && map->isObject()) {
      const std::string key = effort.empty() ? "off" : effort;
      if (const Json* mapped = map->find(key); mapped && mapped->isString()) {
        Json out = Json::object();
        out.set("reasoning_effort", mapped->asString());
        return out;
      }
    }
    return Json();
  }
  if (effort.empty() || effort == "off") return Json();
  if (isClaude) {
    Json out = Json::object();
    Json thinking = Json::object();
    if (supportsAdaptiveThinking(model)) {
      thinking.set("type", "adaptive");
      thinking.set("display", "summarized");
      Json outputConfig = Json::object();
      outputConfig.set("effort", mapThinkingEffort(model, effort));
      out.set("thinking", std::move(thinking));
      out.set("output_config", std::move(outputConfig));
    } else {
      const std::string budgetLevel = (effort == "xhigh" || effort == "max") ? "high" : effort;
      int64_t budget = 16384;
      if (budgetLevel == "minimal") budget = 1024;
      else if (budgetLevel == "low") budget = 2048;
      else if (budgetLevel == "medium") budget = 8192;
      else budget = 16384;
      if (auto it = request.thinkingBudgets.find(budgetLevel);
          it != request.thinkingBudgets.end()) {
        budget = it->second;
      }
      thinking.set("type", "enabled");
      thinking.set("budget_tokens", budget);
      thinking.set("display", "summarized");
      out.set("thinking", std::move(thinking));
      out.set("anthropic_beta", Json::array({Json("interleaved-thinking-2025-05-14")}));
    }
    return out;
  }
  if (anyCandidateContains(model, {"gpt-oss"})) {
    Json out = Json::object();
    std::string mapped = "high";
    if (effort == "minimal" || effort == "low") mapped = "low";
    else if (effort == "medium") mapped = "medium";
    else mapped = "high";
    out.set("reasoning_effort", mapped);
    return out;
  }
  Json out = Json::object();
  Json reasoning = Json::object();
  std::string mapped = "high";
  if (effort == "minimal" || effort == "low") mapped = "low";
  else if (effort == "medium") mapped = "medium";
  else if (effort == "high") mapped = "high";
  else if (effort == "xhigh") mapped = "xhigh";
  else if (effort == "max") mapped = "max";
  if (const Json* map = model.raw.find("thinkingLevelMap"); map && map->isObject()) {
    if (const Json* override = map->find(effort); override && override->isString()) {
      mapped = override->asString();
    }
  }
  reasoning.set("effort", mapped);
  out.set("reasoning", std::move(reasoning));
  return out;
}

Json buildRequestBody(const Model& model, const StreamRequest& request,
                       const ProviderConfig& provider) {
  Json body = Json::object();
  const std::string cacheRetention = resolveBedrockCacheRetention(request, provider);
  const bool cacheLong = cacheRetention == "long";
  const bool cacheEnabled =
      cacheRetention != "none" && supportsPromptCaching(model, provider);

  std::string systemText = request.systemPrompt;
  for (const auto& message : request.messages) {
    if (message.role != "system") continue;
    std::string text;
    for (const auto& block : message.content) {
      if (block.type == ContentType::Text) {
        if (!text.empty()) text.push_back('\n');
        text += block.text;
      }
    }
    if (text.empty()) continue;
    if (!systemText.empty()) systemText += "\n\n";
    systemText += text;
  }
  if (!systemText.empty()) {
    Json system = Json::array();
    Json textItem = Json::object();
    textItem.set("text", systemText);
    system.push(std::move(textItem));
    if (cacheEnabled) {
      Json cachePoint = Json::object();
      cachePoint.set("type", "default");
      if (cacheLong) cachePoint.set("ttl", "ONE_HOUR");
      Json cp = Json::object();
      cp.set("cachePoint", std::move(cachePoint));
      system.push(std::move(cp));
    }
    body.set("system", std::move(system));
  }

  body.set("messages", convertMessages(model, request, cacheEnabled, cacheLong));

  Json inference = Json::object();
  const int64_t maxTokens = request.maxTokens > 0 ? request.maxTokens : model.maxTokens;
  if (maxTokens > 0) inference.set("maxTokens", maxTokens);
  if (request.temperature) inference.set("temperature", *request.temperature);
  if (!inference.asObject().empty()) body.set("inferenceConfig", std::move(inference));

  if (!request.tools.empty() && request.toolChoice != "none") {
    const bool supportsStrictMode = modelCompatBool(model, "supportsStrictMode", false);
    const bool disablePreferredStrictTools =
        request.disablePreferredStrictTools || haveStrictToolsBeenRejected(request.sessionId);
    Json tools = Json::array();
    for (const auto& tool : request.tools) {
      bool strictValue = false;
      Json parameters = tool.parameters;
      if (!(disablePreferredStrictTools && prefersJsonSchemaStrictSampling(tool))) {
        StrictToolResolution strict = resolveJsonSchemaStrictSampling(tool, supportsStrictMode);
        if (!strict.error.empty()) throw std::runtime_error(strict.error);
        strictValue = strict.strict;
        parameters = strict.parameters;
      }
      Json toolSpec = Json::object();
      toolSpec.set("name", tool.name);
      toolSpec.set("description", tool.description);
      Json schema = Json::object();
      schema.set("json", sanitizeBedrockDocument(parameters));
      toolSpec.set("inputSchema", std::move(schema));
      if (strictValue) toolSpec.set("strict", true);
      Json item = Json::object();
      item.set("toolSpec", std::move(toolSpec));
      tools.push(std::move(item));
    }
    Json toolConfig = Json::object();
    toolConfig.set("tools", std::move(tools));
    if (!request.toolChoice.empty()) {
      Json choice = Json::object();
      if (request.toolChoice == "auto") {
        choice.set("auto", Json::object());
      } else if (request.toolChoice == "any" || request.toolChoice == "required") {
        choice.set("any", Json::object());
      } else {
        Json named = Json::object();
        named.set("name", request.toolChoice);
        choice.set("tool", std::move(named));
      }
      toolConfig.set("toolChoice", std::move(choice));
    }
    body.set("toolConfig", std::move(toolConfig));
  }

  Json additional = buildAdditionalModelRequestFields(model, request);
  if (!additional.isNull() && additional.isObject() && !additional.asObject().empty()) {
    body.set("additionalModelRequestFields", std::move(additional));
  }
  return body;
}

// ---------------------------------------------------------------------------
// SigV4 / URL helpers
// ---------------------------------------------------------------------------

std::string urlEncodePathSegment(const std::string& value) {
  static const char* digits = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : value) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(digits[c >> 4]);
      out.push_back(digits[c & 0x0f]);
    }
  }
  return out;
}

struct ParsedUrl {
  std::string scheme;
  std::string host;
  std::string path;
};

ParsedUrl parseUrl(const std::string& url) {
  ParsedUrl parsed;
  const size_t schemeEnd = url.find("://");
  size_t start = 0;
  if (schemeEnd != std::string::npos) {
    parsed.scheme = toLowerAscii(url.substr(0, schemeEnd));
    start = schemeEnd + 3;
  }
  const size_t pathStart = url.find('/', start);
  if (pathStart == std::string::npos) {
    parsed.host = url.substr(start);
    parsed.path = "/";
  } else {
    parsed.host = url.substr(start, pathStart - start);
    parsed.path = url.substr(pathStart);
  }
  const size_t query = parsed.path.find('?');
  if (query != std::string::npos) parsed.path = parsed.path.substr(0, query);
  if (parsed.path.empty()) parsed.path = "/";
  return parsed;
}

void setHeader(std::vector<std::pair<std::string, std::string>>& headers, const std::string& name,
               const std::string& value) {
  const std::string lower = toLowerAscii(name);
  for (auto& header : headers) {
    if (toLowerAscii(header.first) == lower) {
      header.second = value;
      return;
    }
  }
  headers.emplace_back(name, value);
}

void addSigV4(const ProviderConfig& provider, PreparedRequest& prepared,
              const std::string& region) {
  AwsCredentials credentials;
  std::string error;
  if (!resolveAwsCredentials(provider.env, "", region, &credentials, &error)) {
    throw std::runtime_error("Failed to load AWS credentials for Bedrock: " +
                             (error.empty() ? "no AWS credentials configured" : error));
  }
  prepared.headers = signAwsRequest("POST", prepared.url, prepared.headers, prepared.body,
                                    credentials, region, "bedrock");
}

// ---------------------------------------------------------------------------
// CRC32 and base64 helpers
// ---------------------------------------------------------------------------

uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t length) {
  static const std::array<uint32_t, 256> table = []() {
    std::array<uint32_t, 256> result{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) {
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      }
      result[i] = c;
    }
    return result;
  }();
  for (size_t i = 0; i < length; ++i) {
    crc = table[(crc ^ data[i]) & 0xffu] ^ (crc >> 8);
  }
  return crc;
}

uint32_t crc32(const uint8_t* data, size_t length) {
  return crc32Update(0xFFFFFFFFu, data, length) ^ 0xFFFFFFFFu;
}

uint32_t readBigEndian32(const uint8_t* data) {
  return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
}

uint16_t readBigEndian16(const uint8_t* data) {
  return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}

std::string base64Encode(const std::vector<uint8_t>& bytes) {
  static const char* alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  size_t i = 0;
  while (i + 2 < bytes.size()) {
    const uint32_t triple = (static_cast<uint32_t>(bytes[i]) << 16) |
                            (static_cast<uint32_t>(bytes[i + 1]) << 8) | bytes[i + 2];
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    out.push_back(alphabet[(triple >> 6) & 0x3f]);
    out.push_back(alphabet[triple & 0x3f]);
    i += 3;
  }
  if (i < bytes.size()) {
    uint32_t triple = static_cast<uint32_t>(bytes[i]) << 16;
    if (i + 1 < bytes.size()) triple |= static_cast<uint32_t>(bytes[i + 1]) << 8;
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    if (i + 1 < bytes.size()) out.push_back(alphabet[(triple >> 6) & 0x3f]);
    else out.push_back('=');
    out.push_back('=');
  }
  return out;
}

int base64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

bool base64Decode(const std::string& input, std::vector<uint8_t>& out) {
  out.clear();
  int accumulated = 0;
  int bits = 0;
  for (char c : input) {
    if (std::isspace(static_cast<unsigned char>(c))) continue;
    if (c == '=') break;
    const int value = base64Value(c);
    if (value < 0) return false;
    accumulated = (accumulated << 6) | value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((accumulated >> bits) & 0xff));
    }
  }
  return true;
}

std::string formatBedrockError(const std::string& prefix, const std::string& message) {
  if (message.empty()) return prefix;
  return prefix + ": " + message;
}

StopReason mapBedrockStopReason(const std::string& reason, std::string* errorMessage) {
  if (reason == "end_turn" || reason == "stop_sequence") return StopReason::Stop;
  if (reason == "max_tokens" || reason == "model_context_window_exceeded") return StopReason::Length;
  if (reason == "tool_use") return StopReason::ToolUse;
  if (!reason.empty()) {
    if (errorMessage) *errorMessage = "Provider stopped with: " + reason;
  }
  return StopReason::Error;
}

class BedrockStreamDecoder final : public StreamDecoder {
 public:
  explicit BedrockStreamDecoder(const Model& model) : model_(model) {
    message_.api = model.api.empty() ? "bedrock-converse-stream" : model.api;
    message_.provider = model.provider;
    message_.model = model.id;
    message_.timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
  }

  bool rawTransport() const override { return true; }

  void onSse(const SseEvent&, const StreamEventSink&) override {}

  void onBytes(const char* data, size_t size, const StreamEventSink& sink) override {
    if (finished_ || failed_) return;
    buffer_.append(data, size);
    while (!failed_ && !finished_) {
      if (buffer_.size() < 12) return;
      const auto* bytes = reinterpret_cast<const uint8_t*>(buffer_.data());
      const uint32_t totalLength = readBigEndian32(bytes);
      const uint32_t headersLength = readBigEndian32(bytes + 4);
      const uint32_t preludeCrc = readBigEndian32(bytes + 8);
      if (totalLength < 16 || totalLength > 64u * 1024u * 1024u ||
          headersLength > totalLength - 16) {
        fail("Invalid Bedrock eventstream message length");
        return;
      }
      if (buffer_.size() < totalLength) return;
      if (crc32(bytes, 8) != preludeCrc) {
        fail("Bedrock eventstream prelude CRC mismatch");
        return;
      }
      const uint32_t messageCrc = readBigEndian32(bytes + totalLength - 4);
      if (crc32(bytes, totalLength - 4) != messageCrc) {
        fail("Bedrock eventstream message CRC mismatch");
        return;
      }
      const std::string frame = buffer_.substr(0, totalLength);
      buffer_.erase(0, totalLength);
      if (!processFrame(frame, headersLength, sink)) return;
    }
  }

  void finish(const StreamEventSink& sink) override {
    if (finished_) return;
    finished_ = true;
    flushRedactedSignatures();
    if (failed_) {
      if (message_.stopReason == StopReason::Pending || message_.stopReason == StopReason::Stop ||
          message_.stopReason == StopReason::Length || message_.stopReason == StopReason::ToolUse) {
        message_.stopReason = StopReason::Error;
      }
      message_.errorMessage = error_;
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = message_.stopReason;
      event.partial = &message_;
      sink(event);
      return;
    }
    if (!hasStopReason_ || message_.stopReason == StopReason::Pending) {
      message_.stopReason = StopReason::Error;
      message_.errorMessage = "Bedrock stream ended without a stop reason";
      StreamEvent event;
      event.type = StreamEvent::Type::Error;
      event.reason = StopReason::Error;
      event.partial = &message_;
      sink(event);
      return;
    }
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
  struct Slot {
    enum class Kind { Text, Thinking, ToolCall };
    Kind kind = Kind::Text;
    int contentIndex = -1;
    std::vector<uint8_t> redactedBytes;
    std::string rawArgs;
  };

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

  void ensureStarted(const StreamEventSink& sink) {
    if (started_) return;
    started_ = true;
    emit(sink, StreamEvent::Type::Start, -1);
  }

  void flushRedactedSignatures() {
    for (auto& entry : slots_) {
      Slot& slot = entry.second;
      if (slot.kind != Slot::Kind::Thinking || slot.redactedBytes.empty()) continue;
      if (slot.contentIndex < 0 ||
          slot.contentIndex >= static_cast<int>(message_.content.size())) {
        continue;
      }
      ContentBlock& block = message_.content[static_cast<size_t>(slot.contentIndex)];
      block.thinkingSignature = base64Encode(slot.redactedBytes);
    }
  }

  bool parseHeaders(const std::string& frame, size_t headerStart, size_t headerEnd,
                    std::map<std::string, std::string>& strings) {
    size_t pos = headerStart;
    while (pos < headerEnd) {
      if (pos + 1 > headerEnd) return false;
      const uint8_t nameLength = static_cast<uint8_t>(frame[pos++]);
      if (pos + nameLength + 1 > headerEnd) return false;
      const std::string name = frame.substr(pos, nameLength);
      pos += nameLength;
      const uint8_t type = static_cast<uint8_t>(frame[pos++]);
      size_t valueLength = 0;
      switch (type) {
        case 0:
        case 1:
          valueLength = 0;
          break;
        case 2:
          valueLength = 1;
          break;
        case 3:
          valueLength = 2;
          break;
        case 4:
          valueLength = 4;
          break;
        case 5:
          valueLength = 8;
          break;
        case 6:
        case 7: {
          if (pos + 2 > headerEnd) return false;
          valueLength = readBigEndian16(reinterpret_cast<const uint8_t*>(frame.data() + pos));
          pos += 2;
          break;
        }
        case 8:
          valueLength = 8;
          break;
        case 9:
          valueLength = 16;
          break;
        default:
          return false;
      }
      if (pos + valueLength > headerEnd) return false;
      if (type == 7) {
        strings[name] = frame.substr(pos, valueLength);
      }
      pos += valueLength;
    }
    return pos == headerEnd;
  }

  void handleEvent(const std::string& eventType, const Json& inner, const StreamEventSink& sink) {
    if (eventType == "messageStart") {
      const std::string role = inner.stringOr("role");
      if (!role.empty() && role != "assistant") {
        fail("Unexpected assistant message start but got user message start instead");
        return;
      }
      if (!started_) {
        started_ = true;
        emit(sink, StreamEvent::Type::Start, -1);
      }
      return;
    }
    ensureStarted(sink);

    if (eventType == "contentBlockStart") {
      const int blockIndex = static_cast<int>(inner.intOr("contentBlockIndex", -1));
      const Json* start = inner.find("start");
      if (blockIndex < 0 || !start || !start->isObject()) return;
      const Json* toolUse = start->find("toolUse");
      if (toolUse && toolUse->isObject()) {
        const std::string id = toolUse->stringOr("toolUseId");
        const std::string name = toolUse->stringOr("name");
        message_.content.push_back(ContentBlock::makeToolCall(id, name, Json::object()));
        Slot slot;
        slot.kind = Slot::Kind::ToolCall;
        slot.contentIndex = static_cast<int>(message_.content.size()) - 1;
        slots_[blockIndex] = std::move(slot);
        emit(sink, StreamEvent::Type::ToolCallStart,
             static_cast<int>(message_.content.size()) - 1);
      }
      return;
    }

    if (eventType == "contentBlockDelta") {
      const int blockIndex = static_cast<int>(inner.intOr("contentBlockIndex", -1));
      const Json* delta = inner.find("delta");
      if (blockIndex < 0 || !delta || !delta->isObject()) return;
      auto found = slots_.find(blockIndex);
      if (const Json* text = delta->find("text"); text && text->isString()) {
        if (found == slots_.end()) {
          message_.content.push_back(ContentBlock::makeText(""));
          Slot slot;
          slot.kind = Slot::Kind::Text;
          slot.contentIndex = static_cast<int>(message_.content.size()) - 1;
          found = slots_.emplace(blockIndex, std::move(slot)).first;
          emit(sink, StreamEvent::Type::TextStart, found->second.contentIndex);
        }
        if (found->second.kind == Slot::Kind::Text) {
          ContentBlock& block = message_.content[static_cast<size_t>(found->second.contentIndex)];
          block.text += text->asString();
          emitDelta(sink, StreamEvent::Type::TextDelta, found->second.contentIndex, text->asString());
        }
        return;
      }
      if (const Json* toolUse = delta->find("toolUse"); toolUse && toolUse->isObject()) {
        if (found == slots_.end() || found->second.kind != Slot::Kind::ToolCall) return;
        const std::string input = toolUse->stringOr("input");
        found->second.rawArgs += input;
        ContentBlock& block = message_.content[static_cast<size_t>(found->second.contentIndex)];
        std::string parseError;
        Json parsed = Json::parse(found->second.rawArgs, &parseError);
        if (parseError.empty() && parsed.isObject()) block.arguments = std::move(parsed);
        emitDelta(sink, StreamEvent::Type::ToolCallDelta, found->second.contentIndex, input);
        return;
      }
      if (const Json* reasoning = delta->find("reasoningContent");
          reasoning && reasoning->isObject()) {
        if (found == slots_.end()) {
          message_.content.push_back(ContentBlock::makeThinking(""));
          Slot slot;
          slot.kind = Slot::Kind::Thinking;
          slot.contentIndex = static_cast<int>(message_.content.size()) - 1;
          found = slots_.emplace(blockIndex, std::move(slot)).first;
          emit(sink, StreamEvent::Type::ThinkingStart, found->second.contentIndex);
        }
        if (found->second.kind != Slot::Kind::Thinking) return;
        ContentBlock& block = message_.content[static_cast<size_t>(found->second.contentIndex)];
        if (const Json* text = reasoning->find("text"); text && text->isString() &&
                                                             !text->asString().empty()) {
          block.text += text->asString();
          emitDelta(sink, StreamEvent::Type::ThinkingDelta, found->second.contentIndex,
                    text->asString());
        }
        if (const Json* signature = reasoning->find("signature");
            signature && signature->isString() && !block.redacted) {
          block.thinkingSignature += signature->asString();
        }
        if (const Json* redacted = reasoning->find("redactedContent")) {
          if (!block.redacted) {
            block.redacted = true;
            block.thinkingSignature.clear();
            block.text += "[Reasoning redacted]";
            emitDelta(sink, StreamEvent::Type::ThinkingDelta, found->second.contentIndex,
                      "[Reasoning redacted]");
          }
          if (redacted->isString()) {
            std::vector<uint8_t> decoded;
            if (!base64Decode(redacted->asString(), decoded)) {
              fail("Invalid Bedrock redactedContent base64");
              return;
            }
            found->second.redactedBytes.insert(found->second.redactedBytes.end(), decoded.begin(),
                                               decoded.end());
          }
        }
      }
      return;
    }

    if (eventType == "contentBlockStop") {
      const int blockIndex = static_cast<int>(inner.intOr("contentBlockIndex", -1));
      auto found = slots_.find(blockIndex);
      if (found == slots_.end()) return;
      Slot slot = std::move(found->second);
      slots_.erase(found);
      if (slot.contentIndex < 0 ||
          slot.contentIndex >= static_cast<int>(message_.content.size())) {
        return;
      }
      ContentBlock& block = message_.content[static_cast<size_t>(slot.contentIndex)];
      if (slot.kind == Slot::Kind::Text) {
        StreamEvent event;
        event.type = StreamEvent::Type::TextEnd;
        event.contentIndex = slot.contentIndex;
        event.content = block.text;
        event.partial = &message_;
        sink(event);
      } else if (slot.kind == Slot::Kind::Thinking) {
        if (!slot.redactedBytes.empty()) block.thinkingSignature = base64Encode(slot.redactedBytes);
        StreamEvent event;
        event.type = StreamEvent::Type::ThinkingEnd;
        event.contentIndex = slot.contentIndex;
        event.content = block.text;
        event.partial = &message_;
        sink(event);
      } else if (slot.kind == Slot::Kind::ToolCall) {
        if (slot.rawArgs.empty()) {
          block.arguments = Json::object();
        } else {
          std::string parseError;
          Json parsed = Json::parse(slot.rawArgs, &parseError);
          if (!parseError.empty() || !parsed.isObject()) {
            block.arguments = Json::object();
            block.argumentsError = parseError.empty()
                                       ? ("Tool arguments must be a JSON object: " + slot.rawArgs)
                                       : ("Invalid tool arguments JSON: " + parseError +
                                          "; raw=" + slot.rawArgs);
          } else {
            block.arguments = std::move(parsed);
          }
        }
        StreamEvent event;
        event.type = StreamEvent::Type::ToolCallEnd;
        event.contentIndex = slot.contentIndex;
        event.toolCall = &block;
        event.partial = &message_;
        sink(event);
      }
      return;
    }

    if (eventType == "messageStop") {
      const std::string reason = inner.stringOr("stopReason");
      message_.rawStopReason = reason;
      std::string errorMessage;
      message_.stopReason = mapBedrockStopReason(reason, &errorMessage);
      if (!errorMessage.empty()) message_.errorMessage = errorMessage;
      hasStopReason_ = true;
      return;
    }

    if (eventType == "metadata") {
      const Json* usage = inner.find("usage");
      if (usage && usage->isObject()) {
        message_.usage.input = usage->intOr("inputTokens", 0);
        message_.usage.output = usage->intOr("outputTokens", 0);
        message_.usage.cacheRead = usage->intOr("cacheReadInputTokens", 0);
        message_.usage.cacheWrite = usage->intOr("cacheWriteInputTokens", 0);
        int64_t cacheWrite1h = 0;
        if (const Json* details = usage->find("cacheDetails"); details && details->isArray()) {
          for (const auto& detail : details->asArray()) {
            if (!detail.isObject()) continue;
            if (detail.stringOr("ttl") == "ONE_HOUR") {
              cacheWrite1h += detail.intOr("inputTokens", 0);
            }
          }
        }
        message_.usage.cacheWrite1h = cacheWrite1h;
        int64_t total = usage->intOr("totalTokens", 0);
        if (total == 0) total = message_.usage.input + message_.usage.output;
        message_.usage.totalTokens = total;
        applyCost(model_, message_.usage);
      }
      return;
    }
  }

  bool processFrame(const std::string& frame, uint32_t headersLength, const StreamEventSink& sink) {
    const size_t headerStart = 12;
    const size_t headerEnd = headerStart + headersLength;
    const size_t payloadEnd = frame.size() - 4;
    if (headerEnd > payloadEnd) {
      fail("Invalid Bedrock eventstream frame");
      return false;
    }
    std::map<std::string, std::string> headers;
    if (!parseHeaders(frame, headerStart, headerEnd, headers)) {
      fail("Invalid Bedrock eventstream headers");
      return false;
    }
    const std::string payload = frame.substr(headerEnd, payloadEnd - headerEnd);
    std::string parseError;
    Json payloadJson = Json::object();
    if (!payload.empty()) {
      payloadJson = Json::parse(payload, &parseError);
      if (!parseError.empty() || !payloadJson.isObject()) {
        fail("Invalid Bedrock eventstream JSON payload: " +
             (parseError.empty() ? "expected object" : parseError));
        return false;
      }
    }
    const std::string messageType = headers[":message-type"];
    if (messageType == "exception" || messageType == "error") {
      std::string exceptionName = headers[":exception-type"];
      if (exceptionName.empty()) exceptionName = headers[":error-code"];
      if (exceptionName.empty()) exceptionName = headers[":event-type"];
      std::string message = payloadJson.stringOr("message", payloadJson.stringOr("Message"));
      if (message.empty()) {
        message = headers[":error-message"];
      }
      if (message.empty()) message = payload;
      std::string prefix = exceptionName;
      if (exceptionName == "InternalServerException") prefix = "Internal server error";
      else if (exceptionName == "ModelStreamErrorException") prefix = "Model stream error";
      else if (exceptionName == "ValidationException") prefix = "Validation error";
      else if (exceptionName == "ThrottlingException") prefix = "Throttling error";
      else if (exceptionName == "ServiceUnavailableException") prefix = "Service unavailable";
      else if (prefix.empty()) prefix = "Bedrock stream error";
      fail(formatBedrockError(prefix, message));
      return false;
    }

    std::string eventType = headers[":event-type"];
    Json inner = payloadJson;
    if (eventType.empty()) {
      static const char* knownEvents[] = {"messageStart", "contentBlockStart", "contentBlockDelta",
                                          "contentBlockStop", "messageStop", "metadata"};
      for (const char* name : knownEvents) {
        if (const Json* value = payloadJson.find(name)) {
          eventType = name;
          inner = *value;
          break;
        }
      }
      if (eventType.empty()) return true;
    }
    handleEvent(eventType, inner, sink);
    return !failed_;
  }

  Model model_;
  AssistantMessage message_;
  bool started_ = false;
  bool finished_ = false;
  bool failed_ = false;
  bool hasStopReason_ = false;
  std::string error_;
  std::string buffer_;
  std::map<int, Slot> slots_;
};

}  // namespace

PreparedRequest BedrockConverseStreamAdapter::buildRequest(const ProviderConfig& provider,
                                                          const Model& model,
                                                          const StreamRequest& request) const {
  auto bedrockEnv = [&](const char* name) {
    auto found = provider.env.find(name);
    if (found != provider.env.end() && !found->second.empty()) return found->second;
    return envString(name);
  };
  std::string region;
  if (model.id.rfind("arn:", 0) == 0) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= model.id.size()) {
      const size_t colon = model.id.find(':', start);
      parts.push_back(colon == std::string::npos ? model.id.substr(start)
                                                 : model.id.substr(start, colon - start));
      if (colon == std::string::npos) break;
      start = colon + 1;
    }
    if (parts.size() > 3) region = parts[3];
  }
  const std::string envRegion = !bedrockEnv("AWS_REGION").empty()
                                    ? bedrockEnv("AWS_REGION")
                                    : bedrockEnv("AWS_DEFAULT_REGION");
  const std::string profile = bedrockEnv("AWS_PROFILE");
  std::string configuredRegion = envRegion;
  if (configuredRegion.empty() && !profile.empty()) {
    configuredRegion = resolveAwsProfileRegion(profile, provider.env);
  }
  std::string baseUrl = !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl;
  size_t trimPos = baseUrl.size();
  while (trimPos > 0 && baseUrl[trimPos - 1] == '/') --trimPos;
  baseUrl.resize(trimPos);

  auto standardEndpoint = [&](const std::string& selectedRegion) {
    return "https://bedrock-runtime." + selectedRegion + ".amazonaws.com";
  };
  bool standardBase = baseUrl.find("bedrock-runtime") != std::string::npos &&
                      baseUrl.find("amazonaws.com") != std::string::npos;
  if (region.empty()) region = configuredRegion;
  if (region.empty()) {
    if (standardBase) {
      const ParsedUrl parsed = parseUrl(baseUrl);
      const std::string host = parsed.host;
      const size_t firstDot = host.find('.');
      const size_t dash = host.find("bedrock-runtime-");
      if (dash != std::string::npos && firstDot != std::string::npos) {
        const size_t start = dash + std::string("bedrock-runtime-").size();
        const size_t end = host.find('.', start);
        if (end != std::string::npos) region = host.substr(start, end - start);
      }
    }
    if (region.empty()) region = "us-east-1";
  }
  if (baseUrl.empty()) {
    baseUrl = standardEndpoint(region);
  } else if (standardBase && !configuredRegion.empty()) {
    baseUrl = standardEndpoint(region);
  }

  PreparedRequest prepared;
  prepared.url = baseUrl + "/model/" + urlEncodePathSegment(model.id) + "/converse-stream";
  const ParsedUrl parsedUrl = parseUrl(prepared.url);
  const std::string body = buildRequestBody(model, request, provider).dump();
  prepared.body = body;

  setHeader(prepared.headers, "Content-Type", "application/json");
  setHeader(prepared.headers, "Accept", "application/vnd.amazon.eventstream");
  setHeader(prepared.headers, "Host", parsedUrl.host);
  {
    const ClientIdentity identity = parseClientIdentity(request.identity);
    setHeader(prepared.headers, "user-agent", bedrockUserAgent(&identity));
  }

  std::vector<std::pair<std::string, std::string>> customHeaders;
  appendProviderHeaders(provider, request, customHeaders, &model);
  for (const auto& header : customHeaders) {
    const std::string lower = toLowerAscii(header.first);
    if (lower == "authorization" || lower == "host" || lower.rfind("x-amz-", 0) == 0) continue;
    setHeader(prepared.headers, header.first, header.second);
  }

  const bool skipAuth = bedrockEnv("AWS_BEDROCK_SKIP_AUTH") == "1";
  std::string bearerToken = provider.apiKey;
  if (bearerToken.empty()) bearerToken = bedrockEnv("AWS_BEARER_TOKEN_BEDROCK");
  if (!skipAuth && !bearerToken.empty()) {
    prepared.headers.emplace_back("Authorization", "Bearer " + bearerToken);
    return prepared;
  }
  if (skipAuth) {
    AwsCredentials dummy;
    dummy.accessKeyId = "dummy-access-key";
    dummy.secretAccessKey = "dummy-secret-key";
    prepared.headers = signAwsRequest("POST", prepared.url, prepared.headers, prepared.body,
                                      dummy, region, "bedrock");
    return prepared;
  }
  addSigV4(provider, prepared, region);
  return prepared;
}

bool BedrockConverseStreamAdapter::usesPreferredStrictTools(
    const Model& model, const StreamRequest& request) const {
  if (request.disablePreferredStrictTools || haveStrictToolsBeenRejected(request.sessionId)) {
    return false;
  }
  if (!modelCompatBool(model, "supportsStrictMode", false)) return false;
  for (const auto& tool : request.tools) {
    if (!prefersJsonSchemaStrictSampling(tool)) continue;
    StrictToolResolution strict = resolveJsonSchemaStrictSampling(tool, true);
    if (strict.error.empty() && strict.strict) return true;
  }
  return false;
}

bool BedrockConverseStreamAdapter::strictToolFallbackReason(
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

Json BedrockConverseStreamAdapter::httpErrorDiagnostic(const HttpResult& result) const {
  Json details = Json::object();
  if (result.status > 0) details.set("status", static_cast<int64_t>(result.status));
  auto header = [&](const char* name) {
    const std::string wanted = toLowerAscii(name);
    for (const auto& item : result.headers) {
      if (toLowerAscii(item.first) == wanted) return item.second;
    }
    return std::string();
  };
  std::string errorCode;
  std::string bodyType;
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty() && parsed.isObject()) {
      bodyType = parsed.stringOr("__type", parsed.stringOr("code"));
    }
  }
  if (!bodyType.empty()) {
    const size_t colon = bodyType.find(':');
    if (colon != std::string::npos) bodyType.resize(colon);
  }
  const std::string headerType = header("x-amzn-errortype");
  errorCode = !bodyType.empty() ? bodyType : headerType;
  if (!errorCode.empty() && errorCode.size() <= 200 &&
      errorCode.size() >= 9 && errorCode.compare(errorCode.size() - 9, 9, "Exception") == 0) {
    details.set("errorCode", errorCode);
  }
  std::string requestId = header("x-amzn-requestid");
  if (requestId.empty()) requestId = header("x-amz-request-id");
  if (!requestId.empty() && requestId.size() <= 200) details.set("requestId", requestId);
  if (details.asObject().empty()) return Json();
  Json diagnostic = Json::object();
  diagnostic.set("type", "bedrock_response_failure");
  diagnostic.set("timestamp", static_cast<int64_t>(
                                  std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count()));
  diagnostic.set("details", std::move(details));
  return diagnostic;
}

std::unique_ptr<StreamDecoder> BedrockConverseStreamAdapter::createDecoder(
    const Model& model) const {
  return std::make_unique<BedrockStreamDecoder>(model);
}

std::string BedrockConverseStreamAdapter::formatHttpError(const HttpResult& result) const {
  std::string detail;
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty() && parsed.isObject()) {
      if (const Json* error = parsed.find("error")) {
        if (error->isObject()) {
          detail = error->stringOr("message");
          if (detail.empty()) detail = error->dump();
        } else if (error->isString()) {
          detail = error->asString();
        }
      }
      if (detail.empty()) detail = parsed.stringOr("message", parsed.stringOr("Message"));
      if (detail.empty()) detail = parsed.stringOr("__type");
    }
    if (detail.empty()) detail = result.body.substr(0, 2000);
  }
  std::string message = "HTTP " + std::to_string(result.status);
  if (!detail.empty()) message += ": " + detail;
  return message;
}

}  // namespace pi::ai
