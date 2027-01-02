#include "model_refresh.hpp"
#include "config.hpp"
#include "builtin_catalog.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <vector>

#include "pi/ai/http.hpp"
#include "pi/ai/identity.hpp"
#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

namespace {

using pi::ai::Json;
namespace fs = std::filesystem;

std::string getenvString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string homeDir() {
  std::string home = getenvString("HOME");
  if (home.empty()) home = getenvString("USERPROFILE");
  return home;
}

fs::path defaultAgentDir() {
  std::string override = getenvString("PI_CPP_AGENT_DIR");
  if (!override.empty()) return fs::path(override);
#ifdef _WIN32
  std::string appData = getenvString("APPDATA");
  if (!appData.empty()) return fs::path(appData) / "pi-cpp";
#else
  std::string xdg = getenvString("XDG_CONFIG_HOME");
  if (!xdg.empty()) return fs::path(xdg) / "pi-cpp";
  std::string home = homeDir();
  if (!home.empty()) return fs::path(home) / ".config" / "pi-cpp";
#endif
  return fs::path("pi-cpp");
}

int64_t nowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string urlEncode(const std::string& value) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : value) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 15]);
    }
  }
  return out;
}

int64_t parseHttpDateMs(const std::string& text) {
  int year = 0, day = 0, hour = 0, minute = 0, second = 0;
  char month[8] = {0};
  char weekday[8] = {0};
  if (std::sscanf(text.c_str(), "%3s, %d %3s %d %d:%d:%d", weekday, &day, month, &year,
                  &hour, &minute, &second) < 7) {
    return 0;
  }
  static const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int mon = 1;
  for (int i = 0; i < 12; ++i) {
    if (std::string(month) == months[i]) {
      mon = i + 1;
      break;
    }
  }
  const int y = year - (mon <= 2 ? 1 : 0);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153u * static_cast<unsigned>(mon + (mon > 2 ? -3 : 9)) + 2u) / 5u +
                       static_cast<unsigned>(day) - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  const int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
  return (days * 86400 + hour * 3600 + minute * 60 + second) * 1000;
}

std::string headerValue(const std::vector<std::pair<std::string, std::string>>& headers,
                        const std::string& lowerName) {
  for (const auto& header : headers) {
    if (lowerAscii(header.first) == lowerName) return header.second;
  }
  return {};
}

Json readStore(const fs::path& path, std::string* error) {
  std::error_code ec;
  if (!fs::exists(path, ec) || ec) return Json::object();
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot read " + path.string();
    return Json::object();
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  std::string parseError;
  Json parsed = Json::parse(buffer.str(), &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) *error = "invalid " + path.string() + ": " + parseError;
    return Json::object();
  }
  return parsed;
}

bool writeStore(const fs::path& path, const Json& store, std::string* error) {
  std::error_code ec;
  const fs::path dir = path.parent_path();
  if (!dir.empty()) fs::create_directories(dir, ec);
  const fs::path temp = path.string() + ".tmp." + std::to_string(nowMs());
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot write " + temp.string();
      return false;
    }
    out << store.dump() << "\n";
    if (!out.good()) {
      if (error) *error = "cannot write " + temp.string();
      return false;
    }
  }
  fs::rename(temp, path, ec);
  if (ec) {
    std::error_code removeEc;
    fs::remove(path, removeEc);
    fs::rename(temp, path, ec);
  }
  if (ec) {
    std::error_code removeEc;
    fs::remove(temp, removeEc);
    if (error) *error = "cannot replace " + path.string() + ": " + ec.message();
    return false;
  }
  return true;
}

Json parseCatalog(const std::string& providerId, const Json& value, bool* ok) {
  *ok = false;
  std::vector<const Json*> entries;
  if (value.isArray()) {
    for (const auto& item : value.asArray()) entries.push_back(&item);
  } else if (value.isObject()) {
    if (const Json* models = value.find("models"); models && models->isArray()) {
      for (const auto& item : models->asArray()) entries.push_back(&item);
    } else {
      for (const auto& kv : value.asObject()) entries.push_back(&kv.second);
    }
  } else {
    return Json::array();
  }
  Json out = Json::array();
  for (const Json* item : entries) {
    if (!item || !item->isObject()) continue;
    const std::string id = item->stringOr("id");
    if (id.empty()) continue;
    const std::string type = item->stringOr("type", "");
    if (!type.empty() && type != "chat" && type != "image" && type != "classifier") continue;
    Json entry = *item;
    entry.set("provider", providerId);
    out.push(std::move(entry));
  }
  *ok = true;
  return out;
}

Json modelsToRawArray(const pi::ai::ProviderConfig& provider) {
  Json out = Json::array();
  for (const auto& model : provider.models) {
    if (model.raw.isObject()) out.push(model.raw);
    else {
      Json raw = Json::object();
      raw.set("id", model.id);
      raw.set("name", model.name);
      raw.set("type", model.type);
      raw.set("provider", model.provider);
      raw.set("api", model.api);
      raw.set("baseUrl", model.baseUrl);
      raw.set("reasoning", model.reasoning);
      raw.set("contextWindow", model.contextWindow);
      raw.set("maxTokens", model.maxTokens);
      Json cost = Json::object();
      cost.set("input", model.cost.input);
      cost.set("output", model.cost.output);
      cost.set("cacheRead", model.cost.cacheRead);
      cost.set("cacheWrite", model.cost.cacheWrite);
      raw.set("cost", std::move(cost));
      out.push(std::move(raw));
    }
  }
  return out;
}

void mergeCatalogEntries(const Json& baseline, const Json& overlay, Json* out) {
  Json merged = Json::array();
  std::map<std::string, size_t> indexByKey;
  auto keyOf = [](const Json& entry) {
    return entry.stringOr("type", "chat") + std::string("\0", 1) + entry.stringOr("id");
  };
  for (const auto& entry : baseline.asArray()) {
    if (!entry.isObject()) continue;
    const std::string key = keyOf(entry);
    indexByKey[key] = merged.asArray().size();
    merged.push(entry);
  }
  auto& array = merged.asArray();
  for (const auto& entry : overlay.asArray()) {
    if (!entry.isObject()) continue;
    const std::string key = keyOf(entry);
    auto it = indexByKey.find(key);
    if (it != indexByKey.end()) {
      array[it->second] = entry;
    } else {
      indexByKey[key] = array.size();
      merged.push(entry);
    }
  }
  *out = std::move(merged);
}

double openRouterPerMillion(const Json* value, double fallback) {
  if (!value) return fallback;
  double parsed = -1.0;
  if (value->isNumber()) parsed = value->asDouble();
  else if (value->isString()) {
    char* end = nullptr;
    const std::string text = value->asString();
    const double number = std::strtod(text.c_str(), &end);
    if (end && end != text.c_str() && std::isfinite(number)) parsed = number;
  }
  if (!(parsed >= 0.0)) return fallback;
  return std::round(parsed * 1e12) / 1e6;
}

Json openRouterCost(const Json* pricing, bool imageModel) {
  const Json* prompt = nullptr;
  const Json* completion = nullptr;
  const Json* cacheRead = nullptr;
  const Json* cacheWrite = nullptr;
  const Json* overrides = nullptr;
  const Json* imageOutput = nullptr;
  if (pricing && pricing->isObject()) {
    prompt = pricing->find("prompt");
    completion = pricing->find("completion");
    cacheRead = pricing->find("input_cache_read");
    cacheWrite = pricing->find("input_cache_write");
    overrides = pricing->find("overrides");
    imageOutput = pricing->find("image_output");
  }
  const double input = openRouterPerMillion(prompt, 0.0);
  const double output = openRouterPerMillion(completion, 0.0);
  const double read = openRouterPerMillion(cacheRead, 0.0);
  const double write = openRouterPerMillion(cacheWrite, 0.0);
  Json cost = Json::object();
  cost.set("input", input);
  cost.set("output", output);
  cost.set("cacheRead", read);
  cost.set("cacheWrite", write);
  if (imageModel && imageOutput) {
    cost.set("imageOutput", openRouterPerMillion(imageOutput, output));
  }
  if (overrides && overrides->isArray()) {
    Json tiers = Json::array();
    for (const auto& overrideValue : overrides->asArray()) {
      if (!overrideValue.isObject()) continue;
      const Json* minPrompt = overrideValue.find("min_prompt_tokens");
      if (!minPrompt || !minPrompt->isNumber()) continue;
      if (overrideValue.has("utc_start") || overrideValue.has("utc_end") ||
          overrideValue.has("utc_days")) {
        continue;
      }
      Json tier = Json::object();
      tier.set("inputTokensAbove", minPrompt->asInt());
      tier.set("input", openRouterPerMillion(overrideValue.find("prompt"), input));
      tier.set("output", openRouterPerMillion(overrideValue.find("completion"), output));
      tier.set("cacheRead", openRouterPerMillion(overrideValue.find("input_cache_read"), read));
      tier.set("cacheWrite", openRouterPerMillion(overrideValue.find("input_cache_write"), write));
      tiers.push(std::move(tier));
    }
    if (!tiers.asArray().empty()) cost.set("tiers", std::move(tiers));
  }
  return cost;
}

Json personalizeOpenRouterModels(const Json& catalog, const Json& body) {
  std::map<std::string, const Json*> allowed;
  const Json* data = body.isObject() ? body.find("data") : nullptr;
  if (!data || !data->isArray()) return catalog;
  for (const auto& entry : data->asArray()) {
    if (!entry.isObject()) continue;
    const std::string id = entry.stringOr("id");
    if (!id.empty()) allowed[id] = &entry;
  }
  Json out = Json::array();
  for (const auto& model : catalog.asArray()) {
    if (!model.isObject()) continue;
    const std::string type = model.stringOr("type", "chat");
    if (type != "chat") {
      out.push(model);
      continue;
    }
    const std::string id = model.stringOr("id");
    auto it = allowed.find(id);
    if (it == allowed.end()) continue;
    Json updated = model;
    const Json& remote = *it->second;
    int64_t contextWindow = model.intOr("contextWindow", 128000);
    int64_t maxTokens = model.intOr("maxTokens", 16384);
    if (const Json* top = remote.find("top_provider"); top && top->isObject()) {
      const Json* ctx = top->find("context_length");
      if (ctx && ctx->isNumber() && ctx->asInt() > 0) contextWindow = ctx->asInt();
      const Json* maxOut = top->find("max_completion_tokens");
      if (maxOut && maxOut->isNumber() && maxOut->asInt() > 0) maxTokens = maxOut->asInt();
    }
    if (contextWindow == model.intOr("contextWindow", 128000)) {
      const Json* ctx = remote.find("context_length");
      if (ctx && ctx->isNumber() && ctx->asInt() > 0) contextWindow = ctx->asInt();
    }
    updated.set("contextWindow", contextWindow);
    updated.set("maxTokens", maxTokens);
    if (const Json* pricing = remote.find("pricing"); pricing && pricing->isObject()) {
      const bool chatImageModel = model.stringOr("api").rfind("openrouter-chat-images", 0) == 0;
      updated.set("cost", openRouterCost(pricing, chatImageModel));
    }
    out.push(std::move(updated));
  }
  return out;
}

}  // namespace

ModelCatalogRefreshResult refreshModelCatalogs(const std::string& agentDirIn,
                                               const std::string& cwdIn,
                                               int timeoutMs) {
  ModelCatalogRefreshResult result;
  const fs::path agentDir = agentDirIn.empty() ? defaultAgentDir() : fs::path(agentDirIn);
  CliOptions options;
  options.mode = "rpc";
  options.agentDir = agentDir.string();
  options.cwd = cwdIn;
  options.noSession = true;
  std::string configError;
  RuntimeConfig config = loadConfig(options, &configError);
  if (!configError.empty()) {
    result.error = configError;
    return result;
  }

  const fs::path storePath = agentDir / "models-store.json";
  std::string storeError;
  Json store = readStore(storePath, &storeError);
  if (!storeError.empty()) {
    result.error = storeError;
    return result;
  }

  std::string baseUrl = getenvString("PI_CATALOG_BASE_URL");
  if (baseUrl.empty()) baseUrl = getenvString("PI_MODEL_CATALOG_BASE_URL");
  if (baseUrl.empty()) baseUrl = "https://pi.dev";
  while (!baseUrl.empty() && baseUrl.back() == '/') baseUrl.pop_back();

  const bool offline = !getenvString("PI_OFFLINE").empty();
  const int64_t perAttemptTimeout = std::max(1000, std::min(timeoutMs, 4000));
  const std::string userAgent = pi::ai::formatUserAgent(nullptr);
  int changed = 0;

  for (const auto& provider : builtinCatalogProviders()) {
    const pi::ai::ProviderConfig* current = config.registry.findProvider(provider.id);
    if (!current || !current->builtin || !current->available) continue;

    const std::string& providerId = provider.id;
    Json storedEntry = Json::object();
    bool hasStored = false;
    if (const Json* existing = store.find(providerId); existing && existing->isObject()) {
      storedEntry = *existing;
      hasStored = true;
    }
    if (offline) continue;

    const std::string url = baseUrl + "/api/models/providers/" + urlEncode(providerId) +
                            "?types=chat,image,classifier";
    if (providerId == "openrouter") {
      pi::ai::PreparedRequest catalogRequest;
      catalogRequest.url = url;
      catalogRequest.headers.emplace_back("accept", "application/json");
      catalogRequest.headers.emplace_back("User-Agent", userAgent);
      pi::ai::HttpOptions catalogOptions;
      catalogOptions.connectTimeoutMs = static_cast<long>(perAttemptTimeout);
      catalogOptions.timeoutMs = static_cast<long>(perAttemptTimeout);
      pi::ai::HttpClient catalogClient;
      pi::ai::HttpResult catalogResponse = catalogClient.get(catalogRequest, catalogOptions);
      if (!catalogResponse.error.empty() && catalogResponse.status == 0) {
        result.errors[providerId] = catalogResponse.error;
        continue;
      }
      Json remoteRaw = Json::array();
      int64_t lastModified = 0;
      if (catalogResponse.status >= 200 && catalogResponse.status < 300) {
        std::string parseError;
        Json body = Json::parse(catalogResponse.body, &parseError);
        bool ok = false;
        if (parseError.empty()) remoteRaw = parseCatalog(providerId, body, &ok);
        if (!ok) {
          result.errors[providerId] =
              "Invalid model catalog for provider \"openrouter\"";
          continue;
        }
        lastModified = parseHttpDateMs(headerValue(catalogResponse.headers, "last-modified"));
      } else if (catalogResponse.status != 404 && catalogResponse.status != 501) {
        result.errors[providerId] = "Model catalog request failed for openrouter: " +
                                    std::to_string(catalogResponse.status);
        continue;
      }
      const pi::ai::ProviderConfig* builtinOpenRouter =
          findBuiltinCatalogProvider("openrouter");
      Json baseline = builtinOpenRouter ? modelsToRawArray(*builtinOpenRouter) : Json::array();
      if (builtinCatalogGeneratedAtMs() == 0 || lastModified > builtinCatalogGeneratedAtMs()) {
        Json merged;
        mergeCatalogEntries(baseline, remoteRaw, &merged);
        baseline = std::move(merged);
      }
      Json personalized = baseline;
      if (!current->apiKey.empty()) {
        std::string providerBase = current->baseUrl;
        if (providerBase.empty()) providerBase = "https://openrouter.ai/api/v1";
        while (!providerBase.empty() && providerBase.back() == '/') providerBase.pop_back();
        pi::ai::PreparedRequest userRequest;
        userRequest.url = providerBase + "/models/user";
        userRequest.headers.emplace_back("accept", "application/json");
        userRequest.headers.emplace_back("authorization", "Bearer " + current->apiKey);
        userRequest.headers.emplace_back("User-Agent", userAgent);
        pi::ai::HttpOptions userOptions;
        userOptions.connectTimeoutMs = 15000;
        userOptions.timeoutMs = 15000;
        pi::ai::HttpClient userClient;
        pi::ai::HttpResult userResponse = userClient.get(userRequest, userOptions);
        if (userResponse.status == 401 || userResponse.status == 403 ||
            userResponse.status == 404) {
          // Keep the merged catalog unchanged for proxies / keys without /models/user.
        } else if (!userResponse.error.empty() || userResponse.status < 200 ||
                   userResponse.status >= 300) {
          result.errors[providerId] =
              userResponse.error.empty()
                  ? "OpenRouter model list request failed: " + std::to_string(userResponse.status)
                  : userResponse.error;
          continue;
        } else {
          std::string parseError;
          Json body = Json::parse(userResponse.body, &parseError);
          const Json* data = body.isObject() ? body.find("data") : nullptr;
          if (!parseError.empty() || !data || !data->isArray()) {
            result.errors[providerId] = "Invalid OpenRouter model list response";
            continue;
          }
          personalized = personalizeOpenRouterModels(baseline, body);
        }
      }
      Json entry = Json::object();
      entry.set("models", std::move(personalized));
      entry.set("checkedAt", nowMs());
      store.set(providerId, entry);
      ++changed;
      ++result.refreshed;
      continue;
    }
    pi::ai::PreparedRequest request;
    request.url = url;
    request.headers.emplace_back("accept", "application/json");
    request.headers.emplace_back("User-Agent", userAgent);
    const std::string etag = storedEntry.stringOr("etag");
    const bool hasCachedModels = [&]() {
      const Json* models = storedEntry.find("models");
      return models && models->isArray() && !models->asArray().empty();
    }();
    if (hasStored && hasCachedModels && !etag.empty()) {
      request.headers.emplace_back("If-None-Match", etag);
    }
    pi::ai::HttpOptions httpOptions;
    httpOptions.connectTimeoutMs = static_cast<long>(perAttemptTimeout);
    httpOptions.timeoutMs = static_cast<long>(perAttemptTimeout);
    pi::ai::HttpClient client;
    pi::ai::HttpResult response = client.get(request, httpOptions);
    const int64_t checkedAt = nowMs();

    auto persistEntry = [&](const Json& entry) {
      store.set(providerId, entry);
      ++changed;
    };

    if (!response.error.empty() && response.status == 0) {
      // Preserve the previous catalog, update checkedAt like pi's transient failure path.
      Json next = hasStored ? storedEntry : Json::object();
      if (!next.has("models")) next.set("models", Json::array());
      next.set("checkedAt", checkedAt);
      persistEntry(next);
      result.errors[providerId] = response.error;
      continue;
    }
    if (response.status == 304 && hasStored) {
      Json next = storedEntry;
      next.set("checkedAt", checkedAt);
      persistEntry(next);
      ++result.refreshed;
      continue;
    }
    if (response.status == 404 || response.status == 501) {
      Json next = hasStored ? storedEntry : Json::object();
      next.set("models", Json::array());
      next.set("checkedAt", checkedAt);
      next.set("lastModified", 0);
      if (next.has("etag")) next.erase("etag");
      persistEntry(next);
      continue;
    }
    if (response.status < 200 || response.status >= 300) {
      Json next = hasStored ? storedEntry : Json::object();
      if (!next.has("models")) next.set("models", Json::array());
      next.set("checkedAt", checkedAt);
      persistEntry(next);
      result.errors[providerId] =
          "Model catalog request failed for " + providerId + ": " + std::to_string(response.status);
      continue;
    }
    std::string parseError;
    Json body = Json::parse(response.body, &parseError);
    if (!parseError.empty()) {
      result.errors[providerId] = "Invalid model catalog for provider \"" + providerId + "\"";
      continue;
    }
    bool catalogOk = false;
    Json models = parseCatalog(providerId, body, &catalogOk);
    if (!catalogOk) {
      result.errors[providerId] = "Invalid model catalog for provider \"" + providerId + "\"";
      continue;
    }
    Json entry = Json::object();
    entry.set("models", models);
    entry.set("lastModified",
              parseHttpDateMs(headerValue(response.headers, "last-modified")));
    entry.set("checkedAt", checkedAt);
    const std::string newEtag = headerValue(response.headers, "etag");
    if (!newEtag.empty()) entry.set("etag", newEtag);
    persistEntry(entry);
    ++result.refreshed;
  }

  if (changed > 0) {
    std::string writeError;
    if (!writeStore(storePath, store, &writeError)) {
      result.error = writeError;
      return result;
    }
  }
  if (!result.errors.empty()) {
    std::string combined = "Could not refresh model catalogs: ";
    bool first = true;
    for (const auto& kv : result.errors) {
      if (!first) combined += "; ";
      first = false;
      combined += kv.first + ": " + kv.second;
    }
    result.error = combined;
    return result;
  }
  result.ok = true;
  return result;
}

}  // namespace pi::runtime::detail
