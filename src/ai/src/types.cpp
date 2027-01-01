#include "pi/ai/types.hpp"

#include "pi/ai/config_value.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace pi::ai {

std::string toString(StopReason reason) {
  switch (reason) {
    case StopReason::Pending:
      return "pending";
    case StopReason::Stop:
      return "stop";
    case StopReason::Length:
      return "length";
    case StopReason::ToolUse:
      return "toolUse";
    case StopReason::Error:
      return "error";
    case StopReason::Aborted:
      return "aborted";
    case StopReason::Deferred:
      return "deferred";
  }
  return "pending";
}

StopReason stopReasonFromString(std::string_view value) {
  if (value == "stop") return StopReason::Stop;
  if (value == "length") return StopReason::Length;
  if (value == "toolUse" || value == "tool_use") return StopReason::ToolUse;
  if (value == "error") return StopReason::Error;
  if (value == "aborted") return StopReason::Aborted;
  if (value == "deferred") return StopReason::Deferred;
  return StopReason::Pending;
}

Cost calculateCost(const Model& model, const Usage& usage) {
  Cost cost;
  const int64_t longWrite = usage.cacheWrite1h.value_or(0);
  const int64_t shortWrite = std::max<int64_t>(0, usage.cacheWrite - longWrite);
  const double imageTokens = model.cost.imageOutput
                                 ? static_cast<double>(
                                       std::min<int64_t>(usage.output, usage.imageOutput.value_or(usage.output)))
                                 : 0.0;
  const double textTokens = static_cast<double>(usage.output) - imageTokens;
  cost.input = (model.cost.input / 1000000.0) * static_cast<double>(usage.input);
  cost.output =
      (model.cost.output * textTokens + model.cost.imageOutput.value_or(0.0) * imageTokens) / 1000000.0;
  cost.cacheRead = (model.cost.cacheRead / 1000000.0) * static_cast<double>(usage.cacheRead);
  cost.cacheWrite =
      (model.cost.cacheWrite * static_cast<double>(shortWrite) +
       model.cost.input * 2.0 * static_cast<double>(longWrite)) /
      1000000.0;
  cost.total = cost.input + cost.output + cost.cacheRead + cost.cacheWrite;
  cost.totalFromProvider = false;
  return cost;
}

void applyCost(const Model& model, Usage& usage) {
  usage.cost = calculateCost(model, usage);
}

Json usageToJson(const Usage& usage) {
  Json cost = Json::object();
  cost.set("input", usage.cost.input);
  cost.set("output", usage.cost.output);
  cost.set("cacheRead", usage.cost.cacheRead);
  cost.set("cacheWrite", usage.cost.cacheWrite);
  cost.set("total", usage.cost.total);
  cost.set("totalFromProvider", usage.cost.totalFromProvider);

  Json json = Json::object();
  json.set("input", usage.input);
  json.set("output", usage.output);
  json.set("cacheRead", usage.cacheRead);
  json.set("cacheWrite", usage.cacheWrite);
  if (usage.cacheWrite1h) json.set("cacheWrite1h", *usage.cacheWrite1h);
  if (usage.reasoning) json.set("reasoning", *usage.reasoning);
  if (usage.imageOutput) json.set("imageOutput", *usage.imageOutput);
  json.set("totalTokens", usage.totalTokens);
  json.set("cost", cost);
  return json;
}

namespace {

Json arrayOfStrings(const std::vector<std::string>& values) {
  Json out = Json::array();
  for (const auto& value : values) out.push(std::string(value));
  return out;
}

Model parseModel(const Json& entry, const std::string& providerId,
                 const std::string& defaultApi, const std::string& defaultBaseUrl) {
  Model model;
  model.id = entry.stringOr("id");
  model.name = entry.stringOr("name", model.id);
  model.type = entry.stringOr("type", "chat");
  model.api = entry.stringOr("api", defaultApi);
  model.provider = entry.stringOr("provider", providerId);
  if (model.provider.empty()) model.provider = providerId;
  model.baseUrl = entry.stringOr("baseUrl", defaultBaseUrl);
  model.reasoning = entry.boolOr("reasoning", false);
  model.contextWindow = entry.intOr("contextWindow", 128000);
  model.maxTokens = entry.intOr("maxTokens", 16384);
  if (const Json* input = entry.find("input"); input && input->isArray()) {
    model.input.clear();
    for (const auto& item : input->asArray()) {
      if (item.isString()) model.input.push_back(item.asString());
    }
    if (model.input.empty()) model.input.push_back("text");
  }
  if (const Json* output = entry.find("output"); output && output->isArray()) {
    model.output.clear();
    for (const auto& item : output->asArray()) {
      if (item.isString()) model.output.push_back(item.asString());
    }
    if (model.output.empty()) model.output.push_back(model.type == "image" ? "image" : "text");
  } else if (model.type == "image") {
    model.output = {"image"};
  }
  if (const Json* headers = entry.find("headers"); headers && headers->isObject()) {
    for (const auto& kv : headers->asObject()) {
      if (kv.second.isString()) model.headers.emplace_back(kv.first, kv.second.asString());
    }
  }
  if (const Json* cost = entry.find("cost"); cost && cost->isObject()) {
    model.cost.input = cost->doubleOr("input", 0.0);
    model.cost.output = cost->doubleOr("output", 0.0);
    model.cost.cacheRead = cost->doubleOr("cacheRead", 0.0);
    model.cost.cacheWrite = cost->doubleOr("cacheWrite", 0.0);
    if (const Json* imageOutput = cost->find("imageOutput");
        imageOutput && imageOutput->isNumber()) {
      model.cost.imageOutput = imageOutput->asDouble();
    }
  }
  Json raw = Json::object();
  if (entry.isObject()) {
    for (const auto& kv : entry.asObject()) {
      const std::string& key = kv.first;
      if (key == "id" || key == "name" || key == "api" || key == "provider" ||
          key == "type" || key == "reasoning" || key == "contextWindow" ||
          key == "maxTokens" || key == "input") {
        continue;
      }
      if (key == "cost") {
        if (kv.second.isObject()) {
          Json extra = Json::object();
          for (const auto& costKv : kv.second.asObject()) {
            if (costKv.first == "input" || costKv.first == "output" ||
                costKv.first == "cacheRead" || costKv.first == "cacheWrite" ||
                costKv.first == "imageOutput") {
              continue;
            }
            extra.set(costKv.first, costKv.second);
          }
          if (!extra.asObject().empty()) raw.set("cost", std::move(extra));
        }
        continue;
      }
      raw.set(key, kv.second);
    }
  }
  if (!raw.has("baseUrl") && !model.baseUrl.empty()) raw.set("baseUrl", Json(model.baseUrl));
  if (!raw.has("output") && model.type == "image") {
    raw.set("output", arrayOfStrings(model.output));
  }
  model.raw = std::move(raw);
  model.rawCompact = true;
  return model;
}

std::string defaultAuthScheme(const std::string& id, const std::string& api) {
  if (id == "azure") return "api-key";
  if (api == "anthropic-messages") return "x-api-key";
  return "bearer";
}

void parseHeadersInto(const Json& entry, std::vector<std::pair<std::string, std::string>>* target,
                      bool replace) {
  if (!entry.isObject()) return;
  if (replace) target->clear();
  for (const auto& kv : entry.asObject()) {
    if (!kv.second.isString()) continue;
    bool replaced = false;
    for (auto& existing : *target) {
      if (existing.first == kv.first) {
        existing.second = kv.second.asString();
        replaced = true;
        break;
      }
    }
    if (!replaced) target->emplace_back(kv.first, kv.second.asString());
  }
}

const Model* findDefaultsModel(const std::vector<Model>& models, const std::string& type,
                               const std::string& modelId, const std::string& api) {
  const Model* sameType = nullptr;
  for (const auto& model : models) {
    if (model.type != type) continue;
    if (!sameType) sameType = &model;
    if (model.id == modelId) return &model;
  }
  if (!api.empty()) {
    for (const auto& model : models) {
      if (model.type == type && model.api == api) return &model;
    }
  }
  if (type == "chat") {
    for (const auto& model : models) {
      if (model.type == type && model.api == "openai-completions") return &model;
    }
  }
  return sameType;
}

Json deepMergeJson(const Json& base, const Json& overlay) {
  if (!base.isObject() || !overlay.isObject()) return overlay;
  Json out = base;
  for (const auto& kv : overlay.asObject()) {
    const Json* existing = out.find(kv.first);
    if (existing && existing->isObject() && kv.second.isObject()) {
      out.set(kv.first, deepMergeJson(*existing, kv.second));
    } else {
      out.set(kv.first, kv.second);
    }
  }
  return out;
}

Json mergeProviderCompat(const Json& modelCompat, const Json& providerCompat) {
  if (!providerCompat.isObject()) return modelCompat;
  if (!modelCompat.isObject()) return providerCompat;
  return deepMergeJson(modelCompat, providerCompat);
}

}  // namespace

Json mergeJsonObjects(const Json& base, const Json& overlay) {
  return deepMergeJson(base, overlay);
}

Model modelFromJsonEntry(const Json& entry, const std::string& providerId,
                         const std::string& defaultApi,
                         const std::string& defaultBaseUrl) {
  return parseModel(entry, providerId, defaultApi, defaultBaseUrl);
}

Json modelToFullJson(const Model& model) {
  if (!model.rawCompact && model.raw.isObject()) {
    Json out = model.raw;
    auto ensure = [&](const char* key, Json value) {
      if (!out.has(key)) out.set(key, std::move(value));
    };
    ensure("id", Json(model.id));
    ensure("name", Json(model.name.empty() ? model.id : model.name));
    ensure("api", Json(model.api));
    if (!out.has("baseUrl") && !model.baseUrl.empty()) out.set("baseUrl", Json(model.baseUrl));
    ensure("provider", Json(model.provider));
    ensure("reasoning", Json(model.reasoning));
    ensure("input", arrayOfStrings(model.input));
    if (!out.has("cost")) {
      Json cost = Json::object();
      cost.set("input", model.cost.input);
      cost.set("output", model.cost.output);
      cost.set("cacheRead", model.cost.cacheRead);
      cost.set("cacheWrite", model.cost.cacheWrite);
      if (model.cost.imageOutput) cost.set("imageOutput", *model.cost.imageOutput);
      out.set("cost", std::move(cost));
    }
    ensure("contextWindow", Json(model.contextWindow));
    ensure("maxTokens", Json(model.maxTokens));
    ensure("type", Json(model.type.empty() ? "chat" : model.type));
    return out;
  }
  Json out = Json::object();
  out.set("id", Json(model.id));
  out.set("name", Json(model.name.empty() ? model.id : model.name));
  out.set("api", Json(model.api));
  out.set("provider", Json(model.provider));
  if (!model.baseUrl.empty()) out.set("baseUrl", Json(model.baseUrl));
  out.set("input", arrayOfStrings(model.input));
  Json cost = Json::object();
  cost.set("input", model.cost.input);
  cost.set("output", model.cost.output);
  cost.set("cacheRead", model.cost.cacheRead);
  cost.set("cacheWrite", model.cost.cacheWrite);
  if (model.cost.imageOutput) cost.set("imageOutput", *model.cost.imageOutput);
  if (model.raw.isObject()) {
    if (const Json* extraCost = model.raw.find("cost"); extraCost && extraCost->isObject()) {
      for (const auto& kv : extraCost->asObject()) {
        if (!cost.has(kv.first)) cost.set(kv.first, kv.second);
      }
    }
  }
  out.set("cost", std::move(cost));
  out.set("type", Json(model.type.empty() ? "chat" : model.type));
  out.set("contextWindow", Json(model.contextWindow));
  out.set("reasoning", Json(model.reasoning));
  out.set("maxTokens", Json(model.maxTokens));
  if (model.raw.isObject()) {
    for (const auto& kv : model.raw.asObject()) {
      if (kv.first == "cost" || kv.first == "baseUrl") continue;
      out.set(kv.first, kv.second);
    }
  }
  if (!out.has("baseUrl") && !model.baseUrl.empty()) out.set("baseUrl", Json(model.baseUrl));
  return out;
}

ProviderConfig copyProviderMetadata(const ProviderConfig& provider) {
  ProviderConfig out;
  out.id = provider.id;
  out.name = provider.name;
  out.baseUrl = provider.baseUrl;
  out.api = provider.api;
  out.apiKey = provider.apiKey;
  out.apiKeyUncached = provider.apiKeyUncached;
  out.authScheme = provider.authScheme;
  out.headers = provider.headers;
  out.env = provider.env;
  out.suppressedHeaders = provider.suppressedHeaders;
  out.builtin = provider.builtin;
  out.available = provider.available;
  return out;
}

ProviderConfig providerFromJson(const std::string& id, const Json& entry) {
  ProviderConfig provider;
  provider.id = id;
  provider.name = entry.stringOr("name", id);
  provider.baseUrl = entry.stringOr("baseUrl");
  provider.api = entry.stringOr("api");
  provider.apiKey = entry.stringOr("apiKey");
  provider.authScheme = entry.stringOr("authScheme", "");
  if (provider.authScheme.empty()) provider.authScheme = defaultAuthScheme(id, provider.api);
  if (entry.has("authHeader")) {
    provider.authScheme = entry.boolOr("authHeader", false) ? "bearer" : "api-key";
  }
  if (const Json* headers = entry.find("headers"); headers && headers->isObject()) {
    parseHeadersInto(*headers, &provider.headers, true);
  }
  return provider;
}

bool ModelRegistry::loadFromJsonString(std::string_view text, std::string* error) {
  Json root;
  std::string parseError;
  root = Json::parse(text, &parseError);
  if (!parseError.empty()) {
    if (error) *error = parseError;
    return false;
  }
  if (!root.isObject()) {
    if (error) *error = "models.json root must be an object";
    return false;
  }
  const Json* providers = root.find("providers");
  if (!providers || !providers->isObject()) {
    if (error) *error = "models.json missing providers object";
    return false;
  }
  for (const auto& kv : providers->asObject()) {
    if (!kv.second.isObject()) continue;
    applyModelsJsonProvider(kv.first, kv.second, true);
  }
  return true;
}

bool ModelRegistry::loadFromFile(const std::string& path, std::string* error) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    if (error) *error = "cannot open " + path;
    return false;
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return loadFromJsonString(buffer.str(), error);
}

void ModelRegistry::applyModelsJsonProvider(const std::string& id, const Json& entry,
                                            bool markConfigured) {
  if (!entry.isObject()) return;
  bool existed = hasProvider(id);
  ProviderConfig provider = existed ? *findProvider(id) : providerFromJson(id, entry);
  if (existed) {
    if (const Json* value = entry.find("name"); value && value->isString()) {
      provider.name = value->asString();
    }
    if (const Json* value = entry.find("apiKey"); value && value->isString()) {
      provider.apiKey = value->asString();
    }
    if (const Json* value = entry.find("authScheme"); value && value->isString()) {
      provider.authScheme = value->asString();
    }
    if (entry.has("authHeader")) {
      provider.authScheme = entry.boolOr("authHeader", false) ? "bearer" : "api-key";
    }
  }
  const bool hasBaseUrl = entry.has("baseUrl") && entry.find("baseUrl")->isString();
  if (hasBaseUrl) provider.baseUrl = entry.stringOr("baseUrl");
  if (const Json* value = entry.find("api"); value && value->isString()) {
    provider.api = value->asString();
  }
  if (const Json* headers = entry.find("headers"); headers && headers->isObject()) {
    parseHeadersInto(*headers, &provider.headers, true);
  }
  const bool radiusOAuth = entry.stringOr("oauth") == "radius";
  Json providerCompat = Json();
  if (const Json* compat = entry.find("compat"); compat && compat->isObject()) {
    providerCompat = *compat;
  }
  if (provider.api.empty()) {
    for (const auto& model : provider.models) {
      if (!model.api.empty()) {
        provider.api = model.api;
        break;
      }
    }
  }

  // Apply provider baseUrl/compat to existing catalog models.
  if (hasBaseUrl && !radiusOAuth) {
    for (auto& model : provider.models) {
      model.baseUrl = provider.baseUrl;
      Json raw = model.rawCompact ? modelToFullJson(model) : model.raw;
      raw.set("baseUrl", provider.baseUrl);
      model = parseModel(raw, id, provider.api, provider.baseUrl);
    }
  }
  if (providerCompat.isObject()) {
    for (auto& model : provider.models) {
      Json raw = model.rawCompact ? modelToFullJson(model) : model.raw;
      const Json* existing = raw.find("compat");
      raw.set("compat", mergeProviderCompat(existing ? *existing : Json(), providerCompat));
      model = parseModel(raw, id, provider.api, provider.baseUrl);
    }
  }

  std::vector<Model> models = provider.models;
  if (const Json* definitions = entry.find("models"); definitions && definitions->isArray()) {
    for (const auto& rawDef : definitions->asArray()) {
      if (!rawDef.isObject()) continue;
      const std::string modelId = rawDef.stringOr("id");
      if (modelId.empty()) continue;
      const std::string type = rawDef.stringOr("type", "chat");
      const std::string requestedApi = rawDef.stringOr("api");
      const Model* defaults = findDefaultsModel(
          models, type, modelId, !requestedApi.empty() ? requestedApi : provider.api);
      std::string api = !requestedApi.empty()
                            ? requestedApi
                            : (type == "chat" ? provider.api
                                              : (defaults && defaults->api == provider.api ? "" : ""));
      if (api.empty() && defaults) api = defaults->api;
      if (api.empty() && defaults) api = defaults->api;
      std::string baseUrl = rawDef.stringOr("baseUrl");
      if (baseUrl.empty()) baseUrl = provider.baseUrl;
      if (baseUrl.empty() && defaults) baseUrl = defaults->baseUrl;
      Json def = rawDef;
      def.set("id", modelId);
      def.set("name", rawDef.stringOr("name", modelId));
      def.set("type", type);
      def.set("provider", id);
      if (!api.empty()) def.set("api", api);
      if (!baseUrl.empty()) def.set("baseUrl", baseUrl);
      if (!def.has("reasoning")) def.set("reasoning", false);
      if (!def.has("input")) {
        Json input = Json::array();
        input.push(std::string("text"));
        def.set("input", std::move(input));
      }
      if (!def.has("output") && type == "image") {
        Json output = Json::array();
        output.push(std::string("image"));
        def.set("output", std::move(output));
      }
      if (!def.has("cost")) {
        Json cost = Json::object();
        cost.set("input", 0.0);
        cost.set("output", 0.0);
        cost.set("cacheRead", 0.0);
        cost.set("cacheWrite", 0.0);
        def.set("cost", std::move(cost));
      }
      if (!def.has("contextWindow")) def.set("contextWindow", static_cast<int64_t>(128000));
      if (!def.has("maxTokens") && type != "image") {
        def.set("maxTokens", static_cast<int64_t>(16384));
      }
      if (providerCompat.isObject()) {
        const Json* existing = def.find("compat");
        def.set("compat", mergeProviderCompat(existing ? *existing : Json(), providerCompat));
      }
      Model model = parseModel(def, id, provider.api, provider.baseUrl);
      bool replaced = false;
      for (auto& existing : models) {
        if (existing.type == model.type && existing.id == model.id) {
          existing = std::move(model);
          replaced = true;
          break;
        }
      }
      if (!replaced) models.push_back(std::move(model));
    }
  }

  // Apply per-type modelOverrides maps (last layer).
  auto overrideMap = [&](const std::string& type) -> const Json* {
    const char* key = type == "image" ? "imageModelOverrides"
                      : type == "classifier" ? "classifierModelOverrides"
                                             : "modelOverrides";
    const Json* map = entry.find(key);
    return map && map->isObject() ? map : nullptr;
  };
  for (auto& model : models) {
    const Json* map = overrideMap(model.type);
    if (!map) continue;
    const Json* overrideEntry = map->find(model.id);
    if (!overrideEntry || !overrideEntry->isObject()) continue;
    Json merged = model.rawCompact ? modelToFullJson(model) : model.raw;
    for (const auto& kv : overrideEntry->asObject()) {
      if (kv.first == "cost" || kv.first == "inputLimits" || kv.first == "compat" ||
          kv.first == "thinkingLevelMap" || kv.first == "promptCache" ||
          kv.first == "samplingParams" || kv.first == "samplingParamsByThinkingLevel" ||
          kv.first == "headers") {
        const Json* existing = merged.find(kv.first);
        if (existing && existing->isObject() && kv.second.isObject()) {
          merged.set(kv.first, deepMergeJson(*existing, kv.second));
        } else {
          merged.set(kv.first, kv.second);
        }
      } else {
        merged.set(kv.first, kv.second);
      }
    }
    model = parseModel(merged, id, provider.api, provider.baseUrl);
  }

  provider.models = std::move(models);
  if (provider.api.empty() && !provider.models.empty()) {
    provider.api = provider.models.front().api;
  }
  if (markConfigured) {
    if (!provider.builtin) provider.available = true;
    else if (entry.has("apiKey") && !entry.stringOr("apiKey").empty()) provider.available = true;
  }
  addProvider(std::move(provider));
}

void ModelRegistry::addProvider(ProviderConfig provider) {
  addSharedProvider(std::make_shared<const ProviderConfig>(std::move(provider)));
}

void ModelRegistry::addSharedProvider(std::shared_ptr<const ProviderConfig> provider) {
  if (!provider) return;
  for (auto& existing : providers_) {
    if (existing && existing->id == provider->id) {
      existing = std::move(provider);
      return;
    }
  }
  providers_.push_back(std::move(provider));
}

bool ModelRegistry::hasProvider(const std::string& id) const {
  return findProvider(id) != nullptr;
}

const ProviderConfig* ModelRegistry::findProvider(const std::string& id) const {
  for (const auto& provider : providers_) {
    if (provider && provider->id == id) return provider.get();
  }
  return nullptr;
}

const ProviderConfig* ModelRegistry::findProviderForModel(const std::string& modelId) const {
  for (const auto& provider : providers_) {
    if (!provider) continue;
    for (const auto& model : provider->models) {
      if (model.id == modelId) return provider.get();
    }
  }
  return nullptr;
}

const Model* ModelRegistry::findModel(const std::string& providerId, const std::string& modelId,
                                      const std::string& type) const {
  return findModelOfType(providerId, modelId, type);
}

const Model* ModelRegistry::findModelOfType(const std::string& providerId, const std::string& modelId,
                                            const std::string& type) const {
  const ProviderConfig* provider = findProvider(providerId);
  if (!provider) return nullptr;
  for (const auto& model : provider->models) {
    if (model.id == modelId && model.type == type) return &model;
  }
  return nullptr;
}

std::vector<const Model*> ModelRegistry::modelsForProvider(const std::string& providerId) const {
  std::vector<const Model*> result;
  const ProviderConfig* provider = findProvider(providerId);
  if (!provider) return result;
  for (const auto& model : provider->models) {
    result.push_back(&model);
  }
  return result;
}

std::vector<const Model*> ModelRegistry::chatModels() const {
  std::vector<const Model*> result;
  for (const auto& provider : providers_) {
    if (!provider) continue;
    for (const auto& model : provider->models) {
      if (model.type == "chat") result.push_back(&model);
    }
  }
  return result;
}

std::vector<const Model*> ModelRegistry::allModels() const {
  std::vector<const Model*> result;
  for (const auto& provider : providers_) {
    if (!provider) continue;
    for (const auto& model : provider->models) {
      result.push_back(&model);
    }
  }
  return result;
}

std::vector<std::string> ModelRegistry::providerIds() const {
  std::vector<std::string> ids;
  for (const auto& provider : providers_) {
    if (provider) ids.push_back(provider->id);
  }
  return ids;
}

std::string ModelRegistry::resolveEnvTemplate(const std::string& value) {
  std::string result;
  result.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    char c = value[i];
    if (c == '$' && i + 1 < value.size()) {
      char next = value[i + 1];
      if (next == '$') {
        result.push_back('$');
        ++i;
        continue;
      }
      if (next == '{') {
        size_t end = value.find('}', i + 2);
        if (end != std::string::npos) {
          std::string name = value.substr(i + 2, end - (i + 2));
          const char* env = std::getenv(name.c_str());
          if (env) result += env;
          i = end;
          continue;
        }
      }
      size_t start = i + 1;
      size_t end = start;
      while (end < value.size() &&
             (std::isalnum(static_cast<unsigned char>(value[end])) || value[end] == '_')) {
        ++end;
      }
      if (end > start) {
        std::string name = value.substr(start, end - start);
        const char* env = std::getenv(name.c_str());
        if (env) result += env;
        i = end - 1;
        continue;
      }
    }
    result.push_back(c);
  }
  return result;
}

bool modelCompatBool(const Model& model, std::string_view key, bool fallback) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* value = compat->find(std::string(key)); value && value->isBool()) {
      return value->asBool();
    }
  }
  return fallback;
}

std::string modelCompatString(const Model& model, std::string_view key,
                              const std::string& fallback) {
  if (const Json* compat = model.raw.find("compat"); compat && compat->isObject()) {
    if (const Json* value = compat->find(std::string(key)); value && value->isString()) {
      return value->asString();
    }
  }
  return fallback;
}

bool isHeaderSuppressed(const ProviderConfig& provider, std::string_view name) {
  std::string lower(name);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  for (const auto& suppressed : provider.suppressedHeaders) {
    if (suppressed == lower) return true;
  }
  return false;
}

std::string apiKeyEnvVar(const std::string& provider) {
  static const std::pair<const char*, const char*> kMap[] = {
      {"anthropic", "ANTHROPIC_API_KEY"},
      {"ant-ling", "ANT_LING_API_KEY"},
      {"openai", "OPENAI_API_KEY"},
      {"google", "GEMINI_API_KEY"},
      {"google-vertex", "GOOGLE_CLOUD_API_KEY"},
      {"github-copilot", "COPILOT_GITHUB_TOKEN"},
      {"cloudflare-workers-ai", "CLOUDFLARE_API_KEY"},
      {"cloudflare-ai-gateway", "CLOUDFLARE_API_KEY"},
      {"azure", "AZURE_OPENAI_API_KEY"},
      {"deepseek", "DEEPSEEK_API_KEY"},
      {"groq", "GROQ_API_KEY"},
      {"cerebras", "CEREBRAS_API_KEY"},
      {"xai", "XAI_API_KEY"},
      {"openrouter", "OPENROUTER_API_KEY"},
      {"vercel-ai-gateway", "AI_GATEWAY_API_KEY"},
      {"cloudflare-ai-gateway", "CLOUDFLARE_API_KEY"},
      {"cloudflare-workers-ai", "CLOUDFLARE_API_KEY"},
      {"zai", "ZAI_API_KEY"},
      {"zai-coding-cn", "ZAI_CODING_CN_API_KEY"},
      {"mistral", "MISTRAL_API_KEY"},
      {"minimax", "MINIMAX_API_KEY"},
      {"minimax-cn", "MINIMAX_CN_API_KEY"},
      {"moonshotai", "MOONSHOT_API_KEY"},
      {"moonshotai-cn", "MOONSHOT_API_KEY"},
      {"huggingface", "HF_TOKEN"},
      {"fireworks", "FIREWORKS_API_KEY"},
      {"together", "TOGETHER_API_KEY"},
      {"baseten", "BASETEN_API_KEY"},
      {"opencode", "OPENCODE_API_KEY"},
      {"opencode-go", "OPENCODE_API_KEY"},
      {"kimi-coding", "KIMI_API_KEY"},
      {"meta", "META_API_KEY"},
      {"nvidia", "NVIDIA_API_KEY"},
      {"radius", "RADIUS_API_KEY"},
      {"typesafe", "TYPESAFE_API_KEY"},
      {"qwen-token-plan", "QWEN_TOKEN_PLAN_TEAM_API_KEY"},
      {"qwen-token-plan-cn", "QWEN_TOKEN_PLAN_TEAM_CN_API_KEY"},
      {"qwen-token-plan-individual", "QWEN_TOKEN_PLAN_INDIVIDUAL_API_KEY"},
      {"qwen-token-plan-individual-cn", "QWEN_TOKEN_PLAN_INDIVIDUAL_CN_API_KEY"},
      {"xiaomi", "XIAOMI_API_KEY"},
      {"xiaomi-token-plan-cn", "XIAOMI_TOKEN_PLAN_CN_API_KEY"},
      {"xiaomi-token-plan-ams", "XIAOMI_TOKEN_PLAN_AMS_API_KEY"},
      {"xiaomi-token-plan-sgp", "XIAOMI_TOKEN_PLAN_SGP_API_KEY"},
  };
  for (const auto& entry : kMap) {
    if (provider == entry.first) return entry.second;
  }
  std::string upper = provider;
  std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
    return (c == '-') ? '_' : static_cast<char>(std::toupper(c));
  });
  return upper + "_API_KEY";
}

std::string resolveApiKey(const ProviderConfig& provider) {
  if (!provider.apiKey.empty()) {
    std::string value;
    std::string error;
    if (!resolveConfigValue(provider.apiKey, provider.env, &value, nullptr, &error,
                            !provider.apiKeyUncached)) {
      throw std::runtime_error("Failed to resolve API key for provider \"" + provider.id +
                               "\": " + (error.empty() ? "unknown error" : error));
    }
    if (value.empty()) {
      throw std::runtime_error("Failed to resolve API key for provider \"" + provider.id +
                               "\": empty value");
    }
    return value;
  }
  const std::string envName = apiKeyEnvVar(provider.id);
  const char* value = std::getenv(envName.c_str());
  return value ? std::string(value) : std::string();
}

}  // namespace pi::ai
