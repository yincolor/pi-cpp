#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/http.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/config_value.hpp"
#include "pi/ai/types.hpp"

namespace pi::ai::detail {

inline std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

inline std::string trimText(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

inline void setHeaderCaseInsensitive(std::vector<std::pair<std::string, std::string>>& headers,
                                     const std::string& name, const std::string& value,
                                     bool remove = false) {
  const std::string lower = lowerAscii(name);
  for (auto it = headers.begin(); it != headers.end();) {
    if (lowerAscii(it->first) == lower) {
      it = headers.erase(it);
    } else {
      ++it;
    }
  }
  if (!remove) headers.emplace_back(name, value);
}

inline std::string compactJson(const Json& value) { return value.dump(); }

inline std::string extractErrorDetail(long status, const std::string& body, const Json& parsed,
                                      bool parsedOk) {
  std::string detail;
  if (parsedOk && parsed.isObject()) {
    if (const Json* error = parsed.find("error")) {
      if (error->isObject()) {
        detail = error->stringOr("message");
        if (detail.empty()) {
          if (const Json* code = error->find("code"); code && (code->isString() || code->isNumber())) {
            detail = "Provider error (" + (code->isString() ? code->asString() : std::to_string(code->asInt())) + ")";
          }
        }
        if (detail.empty()) detail = compactJson(*error);
      } else if (error->isString()) {
        detail = error->asString();
      }
    }
    if (detail.empty()) {
      detail = parsed.stringOr("error_description", parsed.stringOr("message"));
    }
  }
  if (detail.empty()) {
    detail = trimText(body.substr(0, std::min<size_t>(body.size(), 2000)));
  }
  std::string message = "HTTP " + std::to_string(status);
  if (!detail.empty()) message += ": " + detail;
  return message;
}

struct JsonPostResult {
  bool ok = false;
  long status = 0;
  std::vector<std::pair<std::string, std::string>> headers;
  Json body = Json::object();
  std::string error;
};

inline JsonPostResult postJsonRequest(const std::string& label, const std::string& url,
                                      const Model& model, const Json& body, const std::string& apiKey,
                                      const std::vector<std::pair<std::string, std::string>>& extraHeaders,
                                      long timeoutMs, const std::function<bool()>& isCancelled,
                                      bool requireApiKey = true) {
  JsonPostResult out;
  if (apiKey.empty() && requireApiKey) {
    out.error = label + " error: No API key for provider: " + model.provider;
    return out;
  }
  PreparedRequest request;
  request.url = url;
  request.body = body.dump();
  request.headers.emplace_back("content-type", "application/json");
  request.headers.emplace_back("accept", "application/json");
  if (!apiKey.empty()) request.headers.emplace_back("authorization", "Bearer " + apiKey);
  for (const auto& header : model.headers) {
    std::string value;
    std::string resolveError;
    if (!resolveConfigValue(header.second, {}, &value, nullptr, &resolveError, false)) {
      out.error = label + " error: Failed to resolve header \"" + header.first + "\": " +
                  (resolveError.empty() ? "unknown error" : resolveError);
      return out;
    }
    setHeaderCaseInsensitive(request.headers, header.first, value);
  }
  for (const auto& header : extraHeaders) setHeaderCaseInsensitive(request.headers, header.first, header.second);
  for (const auto& header : request.headers) {
    if (lowerAscii(header.first) == "authorization" && header.second.empty()) {
      setHeaderCaseInsensitive(request.headers, "authorization", "", true);
      break;
    }
  }

  HttpClient client;
  HttpOptions httpOptions;
  httpOptions.timeoutMs = timeoutMs;
  httpOptions.connectTimeoutMs = std::min<long>(timeoutMs, 15000);
  httpOptions.isCancelled = isCancelled;
  HttpResult result = client.post(request, httpOptions);
  out.status = result.status;
  out.headers = result.headers;
  if (!result.error.empty()) {
    out.error = label + " error: " + (result.error == "aborted" ? "Request aborted" : result.error);
    return out;
  }
  std::string parseError;
  Json parsed = Json::parse(result.body, &parseError);
  const bool parsedOk = parseError.empty() && parsed.isObject();
  if (result.status < 200 || result.status >= 300) {
    out.error = label + " error: " + extractErrorDetail(result.status, result.body, parsed, parsedOk);
    return out;
  }
  if (!parseError.empty() || !parsed.isObject()) {
    out.error = label + " error: " + label + " returned an unexpected response";
    return out;
  }
  out.ok = true;
  out.body = std::move(parsed);
  return out;
}

inline bool truthy(const Json* value) {
  if (!value || value->isNull()) return false;
  if (value->isBool()) return value->asBool();
  if (value->isNumber()) return value->asDouble() != 0.0;
  if (value->isString()) return !value->asString().empty();
  return true;
}

inline double finiteNonNegative(const Json* value) {
  if (!value || !value->isNumber()) return 0.0;
  const double number = value->asDouble();
  return std::isfinite(number) && number >= 0.0 ? number : 0.0;
}

inline int64_t countFrom(const Json* value) {
  const double number = finiteNonNegative(value);
  return static_cast<int64_t>(number);
}

inline bool parseDataUrl(const std::string& url, std::string* mimeType, std::string* data) {
  if (url.rfind("data:", 0) != 0) return false;
  const size_t semicolon = url.find(';', 5);
  if (semicolon == std::string::npos) return false;
  const std::string mime = url.substr(5, semicolon - 5);
  if (mime.empty()) return false;
  const std::string prefix = ";base64,";
  if (url.compare(semicolon, prefix.size(), prefix) != 0) return false;
  const std::string payload = url.substr(semicolon + prefix.size());
  if (payload.empty()) return false;
  if (payload.find_first_of("\r\n") != std::string::npos) return false;
  if (mimeType) *mimeType = mime;
  if (data) *data = payload;
  return true;
}

inline std::optional<Usage> parsePiUsage(const Json* value, const Model& model) {
  if (!value || !value->isObject()) return std::nullopt;
  const bool hasTokens = value->find("input") != nullptr || value->find("output") != nullptr;
  const Json* rawCost = value->find("cost");
  const bool hasProviderCost =
      rawCost && rawCost->isObject() && rawCost->find("total") && rawCost->find("total")->isNumber() &&
      std::isfinite(rawCost->find("total")->asDouble());
  if (!hasTokens && !hasProviderCost) return std::nullopt;
  Usage usage;
  usage.input = countFrom(value->find("input"));
  usage.output = countFrom(value->find("output"));
  usage.cacheRead = countFrom(value->find("cacheRead"));
  usage.cacheWrite = countFrom(value->find("cacheWrite"));
  const Json* totalTokens = value->find("totalTokens");
  if (totalTokens && totalTokens->isNumber() && totalTokens->asDouble() >= 0.0) {
    usage.totalTokens = static_cast<int64_t>(totalTokens->asDouble());
  } else {
    usage.totalTokens = usage.input + usage.output + usage.cacheRead + usage.cacheWrite;
  }
  if (const Json* reasoning = value->find("reasoning");
      reasoning && reasoning->isNumber() && reasoning->asDouble() >= 0.0) {
    usage.reasoning = static_cast<int64_t>(reasoning->asDouble());
  }
  if (const Json* imageOutput = value->find("imageOutput");
      imageOutput && imageOutput->isNumber() && imageOutput->asDouble() >= 0.0) {
    usage.imageOutput = static_cast<int64_t>(imageOutput->asDouble());
  }
  if (hasProviderCost) {
    const Json& cost = *rawCost;
    usage.cost.input = finiteNonNegative(cost.find("input"));
    usage.cost.output = finiteNonNegative(cost.find("output"));
    usage.cost.cacheRead = finiteNonNegative(cost.find("cacheRead"));
    usage.cost.cacheWrite = finiteNonNegative(cost.find("cacheWrite"));
    usage.cost.total = finiteNonNegative(cost.find("total"));
    if (const Json* totalFromProvider = cost.find("totalFromProvider");
        totalFromProvider && totalFromProvider->isBool()) {
      usage.cost.totalFromProvider = totalFromProvider->asBool();
    }
  } else {
    applyCost(model, usage);
  }
  return usage;
}

inline std::optional<Usage> parseClassifierUsage(const Json* value, const Model& model) {
  if (!value || !value->isObject()) return std::nullopt;
  if (!value->has("input_tokens") && !value->has("output_tokens")) return std::nullopt;
  Usage usage;
  const double input = finiteNonNegative(value->find("input_tokens"));
  const double output = finiteNonNegative(value->find("output_tokens"));
  usage.input = static_cast<int64_t>(input > 0.0 ? input : 0.0);
  usage.output = static_cast<int64_t>(output > 0.0 ? output : 0.0);
  usage.totalTokens = usage.input + usage.output;
  applyCost(model, usage);
  return usage;
}

inline std::optional<Usage> parseOpenRouterImageUsage(const Json* value, const Model& model,
                                                      bool allowDirectCostWithoutByok) {
  if (!value || !value->isObject()) return std::nullopt;
  const Json& raw = *value;
  Usage usage;
  const int64_t promptTokens = countFrom(raw.find("prompt_tokens"));
  const Json* promptDetails = raw.find("prompt_tokens_details");
  const int64_t reportedCached = promptDetails && promptDetails->isObject()
                                     ? countFrom(promptDetails->find("cached_tokens"))
                                     : 0;
  const int64_t cacheWrite = promptDetails && promptDetails->isObject()
                                 ? countFrom(promptDetails->find("cache_write_tokens"))
                                 : 0;
  const int64_t cacheRead = cacheWrite > 0 ? std::max<int64_t>(0, reportedCached - cacheWrite) : reportedCached;
  usage.input = std::max<int64_t>(0, promptTokens - cacheRead - cacheWrite);
  usage.output = countFrom(raw.find("completion_tokens"));
  usage.cacheRead = cacheRead;
  usage.cacheWrite = cacheWrite;
  const Json* completionDetails = raw.find("completion_tokens_details");
  if (completionDetails && completionDetails->isObject()) {
    if (value->find("prompt_tokens") != nullptr) {
      usage.reasoning = countFrom(completionDetails->find("reasoning_tokens"));
    }
    const Json* imageTokens = completionDetails->find("image_tokens");
    if (imageTokens && imageTokens->isNumber() && imageTokens->asDouble() >= 0.0) {
      usage.imageOutput = static_cast<int64_t>(imageTokens->asDouble());
    }
  }
  usage.totalTokens = std::max<int64_t>(usage.input + usage.output + usage.cacheRead + usage.cacheWrite,
                                       countFrom(raw.find("total_tokens")));
  applyCost(model, usage);
  const Json* isByok = raw.find("is_byok");
  const Json* providerCost = raw.find("cost");
  if ((!isByok || !isByok->isBool() || !isByok->asBool()) && providerCost && providerCost->isNumber() &&
      std::isfinite(providerCost->asDouble()) && providerCost->asDouble() >= 0.0 &&
      (allowDirectCostWithoutByok || (isByok && isByok->isBool()))) {
    usage.cost.total = providerCost->asDouble();
    usage.cost.totalFromProvider = true;
  }
  return usage;
}

inline Json contentBlockToJson(const ContentBlock& block) {
  Json json = Json::object();
  if (block.type == ContentType::Text) {
    json.set("type", "text");
    json.set("text", block.text);
  } else if (block.type == ContentType::Image) {
    json.set("type", "image");
    json.set("data", block.imageData);
    json.set("mimeType", block.mimeType);
  }
  return json;
}

inline Json usageToJsonOptional(const std::optional<Usage>& usage) {
  if (!usage) return Json();
  return usageToJson(*usage);
}

}  // namespace pi::ai::detail
