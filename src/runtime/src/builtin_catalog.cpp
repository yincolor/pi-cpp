#include "builtin_catalog.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace pi::runtime::detail {

namespace {

#include "builtin_catalog_data.inc"

struct CatalogData {
  int64_t generatedAtMs = 0;
  std::vector<pi::ai::ProviderConfig> providers;
  std::map<std::string, std::string> defaults;
};

int64_t parseIso8601Ms(const std::string& text) {
  if (text.size() < 20) return 0;
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, millis = 0;
  if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d.%dZ", &year, &month, &day, &hour,
                  &minute, &second, &millis) < 7) {
    return 0;
  }
  // Days from civil (Howard Hinnant's algorithm), UTC without platform timegm.
  const int y = year - (month <= 2 ? 1 : 0);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153u * static_cast<unsigned>(month + (month > 2 ? -3 : 9)) + 2u) / 5u +
                       static_cast<unsigned>(day) - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  const int64_t days = static_cast<int64_t>(era) * 146097 +
                       static_cast<int64_t>(doe) - 719468;
  const int64_t seconds = days * 86400 + hour * 3600 + minute * 60 + second;
  return seconds * 1000 + millis;
}

std::string defaultAuthScheme(const std::string& id, const std::string& api) {
  if (id == "azure") return "bearer";
  if (api == "anthropic-messages") return "x-api-key";
  return "bearer";
}

CatalogData loadCatalog() {
  CatalogData data;
  std::string parseError;
  pi::ai::Json root = pi::ai::Json::parse(kBuiltinCatalogJson, &parseError);
  if (!parseError.empty() || !root.isObject()) return data;
  data.generatedAtMs = parseIso8601Ms(root.stringOr("generatedAt"));
  const pi::ai::Json* providers = root.find("providers");
  if (!providers || !providers->isObject()) return data;
  for (const auto& kv : providers->asObject()) {
    if (!kv.second.isObject()) continue;
    const std::string id = kv.first;
    pi::ai::ProviderConfig provider;
    provider.id = id;
    provider.name = kv.second.stringOr("name", id);
    provider.baseUrl = kv.second.stringOr("baseUrl");
    provider.builtin = true;
    provider.available = false;
    provider.authScheme = defaultAuthScheme(id, "");
    const std::string defaultModel = kv.second.stringOr("defaultModel");
    if (!defaultModel.empty()) data.defaults[id] = defaultModel;
    if (const pi::ai::Json* models = kv.second.find("models");
        models && models->isArray()) {
      for (const auto& entry : models->asArray()) {
        if (!entry.isObject()) continue;
        pi::ai::Model model = pi::ai::modelFromJsonEntry(
            entry, id, provider.api, provider.baseUrl);
        if (model.id.empty()) continue;
        if (provider.api.empty() && model.type == "chat") provider.api = model.api;
        if (provider.api.empty()) provider.api = model.api;
        if (provider.authScheme.empty()) provider.authScheme = defaultAuthScheme(id, provider.api);
        provider.models.push_back(std::move(model));
      }
    }
    if (provider.authScheme.empty()) provider.authScheme = defaultAuthScheme(id, provider.api);
    if (provider.api.empty() && !provider.models.empty()) provider.api = provider.models.front().api;
    data.providers.push_back(std::move(provider));
  }
  return data;
}

const CatalogData& catalog() {
  static const CatalogData data = loadCatalog();
  return data;
}

}  // namespace

int64_t builtinCatalogGeneratedAtMs() { return catalog().generatedAtMs; }

const std::vector<pi::ai::ProviderConfig>& builtinCatalogProviders() {
  return catalog().providers;
}

const pi::ai::ProviderConfig* findBuiltinCatalogProvider(const std::string& id) {
  for (const auto& provider : catalog().providers) {
    if (provider.id == id) return &provider;
  }
  return nullptr;
}

const std::map<std::string, std::string>& defaultModelPerProvider() {
  return catalog().defaults;
}

}  // namespace pi::runtime::detail
