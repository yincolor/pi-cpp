#include "pi/ai/llama_cpp.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <stdexcept>

#include "pi/ai/http.hpp"
#include "pi/ai/oauth.hpp"

namespace pi::ai {

namespace {

std::string trim(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool contains(const std::vector<std::string>& values, const std::string& needle) {
  return std::find(values.begin(), values.end(), needle) != values.end();
}

std::vector<std::string> stringArray(const Json* value) {
  std::vector<std::string> result;
  if (!value || !value->isArray()) return result;
  for (const auto& item : value->asArray()) {
    if (item.isString()) result.push_back(item.asString());
  }
  return result;
}

std::string errorMessageFromBody(const std::string& body, long status) {
  std::string parseError;
  Json parsed = Json::parse(body, &parseError);
  if (parseError.empty() && parsed.isObject()) {
    if (const Json* error = parsed.find("error"); error && error->isObject()) {
      const std::string message = error->stringOr("message");
      if (!message.empty()) return message;
    }
    const std::string message = parsed.stringOr("message");
    if (!message.empty()) return message;
  }
  return "llama.cpp returned HTTP " + std::to_string(status);
}

bool httpGetJson(const std::string& serverUrl, const std::string& path, const std::string& apiKey,
                 int timeoutMs, Json* out, std::string* error) {
  PreparedRequest request;
  request.url = serverUrl + path;
  request.headers.emplace_back("Accept", "application/json");
  if (!apiKey.empty()) request.headers.emplace_back("Authorization", "Bearer " + apiKey);
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 5000);
  HttpResult result = client.get(request, options);
  if (!result.error.empty()) {
    if (error) {
      *error = "Could not reach llama.cpp server at " + serverUrl + ": " + result.error;
    }
    return false;
  }
  if (result.status < 200 || result.status >= 300) {
    if (error) *error = errorMessageFromBody(result.body, result.status);
    return false;
  }
  std::string parseError;
  Json parsed = Json::parse(result.body, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) {
      *error = "llama.cpp returned an invalid model catalog";
    }
    return false;
  }
  if (out) *out = std::move(parsed);
  return true;
}

bool fetchLlamaCatalogInternal(const std::string& normalizedUrl, const std::string& apiKey,
                               LlamaCatalog* out, std::string* error, int timeoutMs) {
  Json payload;
  if (!httpGetJson(normalizedUrl, "/models", apiKey, timeoutMs, &payload, error)) return false;
  const Json* data = payload.find("data");
  if (!data || !data->isArray()) {
    if (error) *error = "llama.cpp returned an invalid model catalog";
    return false;
  }
  LlamaCatalog catalog;
  for (const auto& entry : data->asArray()) {
    if (!entry.isObject()) {
      if (error) *error = "Server is not running in llama.cpp router mode";
      return false;
    }
    const Json* id = entry.find("id");
    const Json* status = entry.find("status");
    if (!id || !id->isString() || !status || !status->isObject()) {
      if (error) *error = "Server is not running in llama.cpp router mode";
      return false;
    }
    const Json* statusValue = status->find("value");
    if (!statusValue || !statusValue->isString()) {
      if (error) *error = "Server is not running in llama.cpp router mode";
      return false;
    }
    LlamaModelInfo info;
    info.id = id->asString();
    info.status = statusValue->asString();
    if (const Json* failed = status->find("failed"); failed && failed->isBool()) {
      info.failed = failed->asBool();
    }
    info.statusArgs = stringArray(status->find("args"));
    if (const Json* architecture = entry.find("architecture"); architecture && architecture->isObject()) {
      info.inputModalities = stringArray(architecture->find("input_modalities"));
      info.outputModalities = stringArray(architecture->find("output_modalities"));
    }
    if (const Json* contextLength = entry.find("context_length");
        contextLength && contextLength->isNumber()) {
      info.contextLength = static_cast<int64_t>(contextLength->asDouble());
    }
    if (const Json* meta = entry.find("meta"); meta && meta->isObject()) {
      if (const Json* nctx = meta->find("n_ctx"); nctx && nctx->isNumber()) {
        info.metaNCtx = static_cast<int64_t>(nctx->asDouble());
      }
      if (const Json* ntrain = meta->find("n_ctx_train"); ntrain && ntrain->isNumber()) {
        info.metaNCtxTrain = static_cast<int64_t>(ntrain->asDouble());
      }
    }
    catalog.models.push_back(std::move(info));
  }
  if (out) *out = std::move(catalog);
  return true;
}

int64_t configuredContextWindow(const LlamaModelInfo& model) {
  for (size_t i = 0; i + 1 < model.statusArgs.size(); ++i) {
    const std::string& flag = model.statusArgs[i];
    if (flag != "--ctx-size" && flag != "-c" && flag != "-ctx") continue;
    try {
      size_t processed = 0;
      long long value = std::stoll(model.statusArgs[i + 1], &processed);
      if (processed == model.statusArgs[i + 1].size() && value > 0) return value;
    } catch (...) {
    }
  }
  return 0;
}

int64_t contextWindowOf(const LlamaModelInfo& model) {
  if (model.metaNCtx > 0) return model.metaNCtx;
  const int64_t configured = configuredContextWindow(model);
  if (configured > 0) return configured;
  const int64_t training = model.metaNCtxTrain > 0 ? model.metaNCtxTrain : model.contextLength;
  return training > 0 ? training : 128000;
}

bool isDecisionModel(const LlamaModelInfo& model) {
  return contains(model.outputModalities, "decisions");
}

bool isChatModel(const LlamaModelInfo& model) {
  return !isDecisionModel(model) || contains(model.outputModalities, "text");
}

bool modelIsSelectable(const LlamaModelInfo& model, bool routerAutoload) {
  if (model.status == "loaded" || model.status == "sleeping") return true;
  return routerAutoload && model.status == "unloaded" && !model.failed;
}

bool fetchLlamaPropsInternal(const std::string& normalizedUrl, const std::string& apiKey,
                             const std::string& modelId, LlamaServerProps* out, std::string* error,
                             int timeoutMs) {
  std::string path = "/props";
  if (!modelId.empty()) {
    path += "?" + formUrlEncode({{"model", modelId}, {"autoload", "false"}});
  }
  Json payload;
  if (!httpGetJson(normalizedUrl, path, apiKey, timeoutMs, &payload, error)) return false;
  LlamaServerProps props;
  if (const Json* autoload = payload.find("models_autoload"); autoload && autoload->isBool()) {
    props.hasModelsAutoload = true;
    props.modelsAutoload = autoload->asBool();
  }
  if (const Json* chatTemplate = payload.find("chat_template"); chatTemplate && chatTemplate->isString()) {
    props.chatTemplate = chatTemplate->asString();
  }
  if (const Json* caps = payload.find("chat_template_caps"); caps && caps->isObject()) {
    props.reasoningEffortLevels = stringArray(caps->find("reasoning_effort_levels"));
  }
  if (out) *out = std::move(props);
  return true;
}

struct LlamaThinking {
  bool reasoning = false;
  Json thinkingLevelMap;
  std::string thinkingFormat;
  Json chatTemplateKwargs;
};

LlamaThinking makeThinkingFromProps(const LlamaServerProps& props) {
  LlamaThinking thinking;
  static const char* kEffortLevels[] = {"minimal", "low", "medium", "high", "xhigh", "max"};
  bool hasEffort = false;
  for (const char* level : kEffortLevels) {
    if (contains(props.reasoningEffortLevels, level)) hasEffort = true;
  }
  if (hasEffort) {
    thinking.reasoning = true;
    Json map = Json::object();
    if (contains(props.reasoningEffortLevels, "none")) map.set("off", "none");
    for (const char* level : kEffortLevels) {
      if (contains(props.reasoningEffortLevels, level)) map.set(level, level);
      else map.set(level, nullptr);
    }
    thinking.thinkingLevelMap = std::move(map);
    thinking.thinkingFormat = "chat-template";
    Json kwargs = Json::object();
    Json enabled = Json::object();
    enabled.set("$var", "thinking.enabled");
    Json effort = Json::object();
    effort.set("$var", "thinking.effort");
    kwargs.set("enable_thinking", std::move(enabled));
    kwargs.set("reasoning_effort", std::move(effort));
    thinking.chatTemplateKwargs = std::move(kwargs);
    return thinking;
  }
  if (props.chatTemplate.find("enable_thinking") != std::string::npos) {
    thinking.reasoning = true;
    Json map = Json::object();
    map.set("off", "off");
    map.set("minimal", nullptr);
    map.set("low", nullptr);
    map.set("medium", "medium");
    map.set("high", nullptr);
    map.set("xhigh", nullptr);
    thinking.thinkingLevelMap = std::move(map);
    thinking.thinkingFormat = "qwen-chat-template";
    return thinking;
  }
  return thinking;
}

}  // namespace

std::string normalizeLlamaServerUrl(const std::string& value) {
  const std::string input = trim(value);
  const size_t schemeEnd = input.find("://");
  if (schemeEnd == std::string::npos) {
    throw std::runtime_error("Server URL must use http or https");
  }
  std::string scheme = input.substr(0, schemeEnd);
  std::transform(scheme.begin(), scheme.end(), scheme.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (scheme != "http" && scheme != "https") {
    throw std::runtime_error("Server URL must use http or https");
  }
  size_t authorityStart = schemeEnd + 3;
  size_t authorityEnd = input.find_first_of("/?#", authorityStart);
  if (authorityEnd == std::string::npos) authorityEnd = input.size();
  std::string authority = input.substr(authorityStart, authorityEnd - authorityStart);
  if (authority.empty() || authority.find('@') != std::string::npos) {
    throw std::runtime_error("Invalid server URL");
  }
  std::string path;
  if (authorityEnd < input.size() && input[authorityEnd] == '/') {
    size_t pathEnd = input.find_first_of("?#", authorityEnd);
    path = input.substr(authorityEnd, pathEnd == std::string::npos ? std::string::npos
                                                                    : pathEnd - authorityEnd);
  }
  while (!path.empty() && path.back() == '/') path.pop_back();
  if (path.size() >= 3 && path.compare(path.size() - 3, 3, "/v1") == 0) {
    path.resize(path.size() - 3);
  }
  while (!path.empty() && path.back() == '/') path.pop_back();
  return scheme + "://" + authority + path;
}

std::string llamaInferenceUrl(const std::string& serverUrl) {
  return normalizeLlamaServerUrl(serverUrl) + "/v1";
}

bool fetchLlamaCatalog(const std::string& serverUrl, const std::string& apiKey,
                       LlamaCatalog* out, std::string* error, int timeoutMs) {
  std::string normalized;
  try {
    normalized = normalizeLlamaServerUrl(serverUrl);
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return false;
  }
  return fetchLlamaCatalogInternal(normalized, apiKey, out, error, timeoutMs);
}

bool fetchLlamaProps(const std::string& serverUrl, const std::string& apiKey,
                     const std::string& modelId, LlamaServerProps* out, std::string* error,
                     int timeoutMs) {
  std::string normalized;
  try {
    normalized = normalizeLlamaServerUrl(serverUrl);
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return false;
  }
  return fetchLlamaPropsInternal(normalized, apiKey, modelId, out, error, timeoutMs);
}

ProviderConfig buildLlamaProvider(const std::string& serverUrl, const std::string& apiKey,
                                  const LlamaCatalog& catalog, std::string* error,
                                  int timeoutMs) {
  std::string normalized;
  try {
    normalized = normalizeLlamaServerUrl(serverUrl);
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return ProviderConfig();
  }
  bool routerAutoload = false;
  bool hasUnloaded = false;
  for (const auto& model : catalog.models) {
    if (model.status == "unloaded") {
      hasUnloaded = true;
      break;
    }
  }
  if (hasUnloaded) {
    LlamaServerProps props;
    std::string propsError;
    if (fetchLlamaPropsInternal(normalized, apiKey, "", &props, &propsError, timeoutMs)) {
      routerAutoload = props.hasModelsAutoload && props.modelsAutoload;
    }
  }
  ProviderConfig provider;
  provider.id = "llama.cpp";
  provider.name = "llama.cpp";
  provider.api = "openai-completions";
  provider.baseUrl = llamaInferenceUrl(normalized);
  provider.authScheme = "bearer";
  provider.apiKey = apiKey;
  provider.env["LLAMA_BASE_URL"] = normalized;
  for (const auto& info : catalog.models) {
    if (!modelIsSelectable(info, routerAutoload) || !isChatModel(info)) continue;
    LlamaServerProps props;
    if (info.status == "loaded" || info.status == "sleeping") {
      std::string propsError;
      if (!fetchLlamaPropsInternal(normalized, apiKey, info.id, &props, &propsError, timeoutMs)) {
        props = LlamaServerProps();
      }
    }
    const LlamaThinking thinking = makeThinkingFromProps(props);
    const bool reasoning = thinking.reasoning;
    const int64_t contextWindow = contextWindowOf(info);
    Json compat = Json::object();
    compat.set("supportsStore", false);
    compat.set("supportsUsageInStreaming", true);
    compat.set("supportsStrictMode", false);
    compat.set("maxTokensField", "max_tokens");
    compat.set("supportsReasoningEffort", false);
    if (!thinking.thinkingFormat.empty()) compat.set("thinkingFormat", thinking.thinkingFormat);
    if (!thinking.chatTemplateKwargs.isNull() && thinking.chatTemplateKwargs.isObject() &&
        !thinking.chatTemplateKwargs.asObject().empty()) {
      compat.set("chatTemplateKwargs", thinking.chatTemplateKwargs);
    }

    Json raw = Json::object();
    raw.set("id", info.id);
    raw.set("name", info.id);
    raw.set("api", "openai-completions");
    raw.set("provider", "llama.cpp");
    raw.set("baseUrl", provider.baseUrl);
    raw.set("reasoning", reasoning);
    raw.set("contextWindow", contextWindow);
    raw.set("maxTokens", contextWindow);
    raw.set("cost", Json::object({{"input", 0}, {"output", 0}, {"cacheRead", 0}, {"cacheWrite", 0}}));
    Json input = Json::array();
    input.push(Json("text"));
    if (contains(info.inputModalities, "image")) input.push(Json("image"));
    raw.set("input", std::move(input));
    if (!thinking.thinkingLevelMap.isNull()) raw.set("thinkingLevelMap", thinking.thinkingLevelMap);
    raw.set("compat", compat);

    Model model;
    model.id = info.id;
    model.name = info.id;
    model.api = "openai-completions";
    model.provider = "llama.cpp";
    model.baseUrl = provider.baseUrl;
    model.reasoning = reasoning;
    model.contextWindow = contextWindow;
    model.maxTokens = contextWindow;
    model.raw = std::move(raw);
    provider.models.push_back(std::move(model));
  }
  if (error) error->clear();
  return provider;
}

}  // namespace pi::ai
