#include "pi/ai/adapter.hpp"

#include <algorithm>
#include <cctype>
#include <memory>
#include <stdexcept>

#include "pi/ai/anthropic_messages.hpp"
#include "pi/ai/bedrock.hpp"
#include "pi/ai/config_value.hpp"
#include "pi/ai/google.hpp"
#include "pi/ai/google_interactions.hpp"
#include "pi/ai/mistral.hpp"
#include "pi/ai/openai_completions.hpp"
#include "pi/ai/openai_responses.hpp"
#include "pi/ai/pi_messages.hpp"

namespace pi::ai {

namespace {

std::string toLowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

}  // namespace

std::string trimTrailingSlash(std::string value) {
  while (!value.empty() && value.back() == '/') {
    value.pop_back();
  }
  return value;
}

void appendAuthHeaders(const ProviderConfig& provider, const std::string& apiKey,
                       std::vector<std::pair<std::string, std::string>>& headers) {
  if (apiKey.empty()) return;
  if (provider.authScheme == "api-key") {
    if (isHeaderSuppressed(provider, "api-key")) return;
    headers.emplace_back("api-key", apiKey);
  } else {
    if (isHeaderSuppressed(provider, "authorization")) return;
    headers.emplace_back("Authorization", "Bearer " + apiKey);
  }
}

void appendProviderHeaders(const ProviderConfig& provider, const StreamRequest& request,
                           std::vector<std::pair<std::string, std::string>>& headers,
                           const Model* model) {
  auto setHeader = [&](const std::string& name, const std::string& value) {
    const std::string lower = toLowerAscii(name);
    for (auto& existing : headers) {
      if (toLowerAscii(existing.first) == lower) {
        existing.second = value;
        return;
      }
    }
    headers.emplace_back(name, value);
  };
  auto resolveHeaderValue = [&](const std::string& name, const std::string& raw) {
    std::string value;
    std::string error;
    // models.json header values are resolved at request time and are not cached.
    if (!resolveConfigValue(raw, provider.env, &value, nullptr, &error, false)) {
      throw std::runtime_error("Failed to resolve header \"" + name + "\": " +
                               (error.empty() ? "unknown error" : error));
    }
    return value;
  };
  auto removeHeader = [&](const std::string& name) {
    const std::string lower = toLowerAscii(name);
    headers.erase(std::remove_if(headers.begin(), headers.end(),
                                 [&](const auto& existing) {
                                   return toLowerAscii(existing.first) == lower;
                                 }),
                  headers.end());
  };
  for (const auto& header : provider.headers) {
    setHeader(header.first, resolveHeaderValue(header.first, header.second));
  }
  if (model) {
    // Model-level headers may contain null values to suppress an existing
    // default/identity/auth header (matching upstream ProviderHeaders).
    const Json* rawHeaders =
        model->raw.isObject() ? model->raw.find("headers") : nullptr;
    if (rawHeaders && rawHeaders->isObject()) {
      for (const auto& kv : rawHeaders->asObject()) {
        if (kv.second.isNull()) {
          removeHeader(kv.first);
        } else if (kv.second.isString()) {
          setHeader(kv.first, resolveHeaderValue(kv.first, kv.second.asString()));
        }
      }
      for (const auto& header : model->headers) {
        bool present = false;
        const std::string lower = toLowerAscii(header.first);
        for (const auto& kv : rawHeaders->asObject()) {
          if (toLowerAscii(kv.first) == lower) {
            present = true;
            break;
          }
        }
        if (!present) {
          setHeader(header.first, resolveHeaderValue(header.first, header.second));
        }
      }
    } else {
      for (const auto& header : model->headers) {
        setHeader(header.first, resolveHeaderValue(header.first, header.second));
      }
    }
  }
  for (const auto& header : request.extraHeaders) {
    setHeader(header.first, header.second);
  }
}

StopReason mapOpenAiFinishReason(const std::string& raw, std::string* errorMessage) {
  if (raw.empty()) return StopReason::Stop;
  if (raw == "stop" || raw == "end") return StopReason::Stop;
  if (raw == "length") return StopReason::Length;
  if (raw == "function_call" || raw == "tool_calls") return StopReason::ToolUse;
  if (raw == "content_filter" || raw == "network_error") {
    if (errorMessage) *errorMessage = "Provider finish_reason: " + raw;
    return StopReason::Error;
  }
  if (errorMessage) *errorMessage = "Provider finish_reason: " + raw;
  return StopReason::Error;
}

StopReason mapAnthropicStopReason(const std::string& raw, std::string* errorMessage) {
  if (raw == "end_turn") return StopReason::Stop;
  if (raw == "max_tokens") return StopReason::Length;
  if (raw == "tool_use") return StopReason::ToolUse;
  if (raw == "pause_turn" || raw == "stop_sequence") return StopReason::Stop;
  if (raw == "refusal") {
    if (errorMessage) *errorMessage = "The model refused to complete the request";
    return StopReason::Error;
  }
  if (raw == "sensitive") {
    if (errorMessage) *errorMessage = "Provider stopped with: sensitive";
    return StopReason::Error;
  }
  if (raw == "schema_enforcement_failed") {
    if (errorMessage) {
      *errorMessage =
          "Claude's output did not match a strict schema (schema_enforcement_failed); the request can be sent again";
    }
    return StopReason::Error;
  }
  if (errorMessage) *errorMessage = "Unhandled stop reason: " + raw;
  return StopReason::Error;
}

namespace {

std::string truncateProviderBody(const std::string& body) {
  constexpr size_t kMaxProviderErrorBodyChars = 4000;
  if (body.size() <= kMaxProviderErrorBodyChars) return body;
  return body.substr(0, kMaxProviderErrorBodyChars) + "... [truncated " +
         std::to_string(body.size() - kMaxProviderErrorBodyChars) + " chars]";
}

}  // namespace

std::string ProtocolAdapter::formatHttpError(const HttpResult& result) const {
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
      if (detail.empty()) detail = parsed.stringOr("message");
      if (detail.empty()) {
        // Cloudflare Workers AI / AI Gateway envelope: {success:false, errors:[...]}.
        if (const Json* errors = parsed.find("errors"); errors && errors->isArray()) {
          for (const auto& error : errors->asArray()) {
            if (!error.isObject()) continue;
            const std::string text = error.stringOr("message");
            if (text.empty()) continue;
            if (!detail.empty()) detail += "; ";
            detail += text;
          }
        }
      }
    }
    if (detail.empty()) detail = truncateProviderBody(result.body);
    else detail = truncateProviderBody(detail);
  }
  std::string message = "HTTP " + std::to_string(result.status);
  if (!detail.empty()) message += ": " + detail;
  return message;
}

std::unique_ptr<ProtocolAdapter> createProtocolAdapter(const std::string& apiType) {
  if (apiType == "openai-completions") {
    return std::make_unique<OpenAiCompletionsAdapter>();
  }
  if (apiType == "anthropic-messages") {
    return std::make_unique<AnthropicMessagesAdapter>();
  }
  if (apiType == "google-generative-ai") {
    return std::make_unique<GoogleGenerativeAiAdapter>();
  }
  if (apiType == "google-vertex") {
    return std::make_unique<GoogleVertexAdapter>();
  }
  if (apiType == "google-interactions") {
    return std::make_unique<GoogleInteractionsAdapter>();
  }
  if (apiType == "openai-responses") {
    return std::make_unique<OpenAiResponsesAdapter>();
  }
  if (apiType == "openai-codex-responses") {
    return std::make_unique<OpenAiCodexResponsesAdapter>();
  }
  if (apiType == "azure-openai-responses") {
    return std::make_unique<AzureOpenAiResponsesAdapter>();
  }
  if (apiType == "bedrock-converse-stream") {
    return std::make_unique<BedrockConverseStreamAdapter>();
  }
  if (apiType == "mistral-conversations") {
    return std::make_unique<MistralConversationsAdapter>();
  }
  if (apiType == "pi-messages") {
    return std::make_unique<PiMessagesAdapter>();
  }
  return nullptr;
}

}  // namespace pi::ai
