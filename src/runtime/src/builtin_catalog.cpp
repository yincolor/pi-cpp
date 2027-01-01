#include "builtin_catalog.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string_view>

namespace pi::runtime::detail {

namespace {

#include "builtin_catalog_data.inc"

struct CatalogData {
  int64_t generatedAtMs = 0;
  std::vector<pi::ai::ProviderConfig> providers;
  std::map<std::string, std::string> defaults;
};

int64_t parseIso8601Ms(const std::string& text) {
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour,
                  &minute, &second) != 6) {
    return 0;
  }
  int millis = 0;
  const std::size_t dot = text.find('.');
  if (dot != std::string::npos) {
    int digits = 0;
    for (std::size_t i = dot + 1; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) {
      if (digits < 3) {
        millis = millis * 10 + (text[i] - '0');
        ++digits;
      }
    }
    while (digits < 3) {
      millis *= 10;
      ++digits;
    }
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

void parseProviderEntry(const std::string& id, const pi::ai::Json& entry, CatalogData& data) {
  if (!entry.isObject()) return;
  pi::ai::ProviderConfig provider;
  provider.id = id;
  provider.name = entry.stringOr("name", id);
  provider.baseUrl = entry.stringOr("baseUrl");
  provider.builtin = true;
  provider.available = false;
  provider.authScheme = defaultAuthScheme(id, "");
  const std::string defaultModel = entry.stringOr("defaultModel");
  if (!defaultModel.empty()) data.defaults[id] = defaultModel;
  if (const pi::ai::Json* models = entry.find("models"); models && models->isArray()) {
    for (const auto& modelEntry : models->asArray()) {
      if (!modelEntry.isObject()) continue;
      pi::ai::Model model = pi::ai::modelFromJsonEntry(
          modelEntry, id, provider.api, provider.baseUrl);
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

void skipJsonWhitespace(const char*& p, const char* end) {
  while (p < end) {
    const char c = *p;
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      ++p;
    } else {
      break;
    }
  }
}

bool scanJsonString(const char*& p, const char* end, std::string* out) {
  if (p >= end || *p != '"') return false;
  ++p;
  while (p < end) {
    const char c = *p++;
    if (c == '"') return true;
    if (c == '\\') {
      if (p >= end) return false;
      const char esc = *p++;
      if (!out) {
        if (esc == 'u') {
          if (p + 4 > end) return false;
          p += 4;
        }
        continue;
      }
      switch (esc) {
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        case '/': out->push_back('/'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case 'n': out->push_back('\n'); break;
        case 'r': out->push_back('\r'); break;
        case 't': out->push_back('\t'); break;
        case 'u': {
          if (p + 4 > end) return false;
          unsigned codepoint = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = p[i];
            codepoint <<= 4;
            if (h >= '0' && h <= '9') codepoint |= static_cast<unsigned>(h - '0');
            else if (h >= 'a' && h <= 'f') codepoint |= static_cast<unsigned>(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') codepoint |= static_cast<unsigned>(h - 'A' + 10);
            else return false;
          }
          p += 4;
          if (codepoint < 0x80) {
            out->push_back(static_cast<char>(codepoint));
          } else if (codepoint < 0x800) {
            out->push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
            out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
          } else {
            out->push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
            out->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
          }
          break;
        }
        default: out->push_back(esc); break;
      }
    } else if (out) {
      out->push_back(c);
    }
  }
  return false;
}

bool scanJsonValue(const char*& p, const char* end) {
  if (p >= end) return false;
  const char c = *p;
  if (c == '"') return scanJsonString(p, end, nullptr);
  if (c == '{') {
    ++p;
    skipJsonWhitespace(p, end);
    if (p < end && *p == '}') {
      ++p;
      return true;
    }
    while (p < end) {
      skipJsonWhitespace(p, end);
      if (!scanJsonString(p, end, nullptr)) return false;
      skipJsonWhitespace(p, end);
      if (p >= end || *p != ':') return false;
      ++p;
      skipJsonWhitespace(p, end);
      if (!scanJsonValue(p, end)) return false;
      skipJsonWhitespace(p, end);
      if (p >= end) return false;
      if (*p == ',') {
        ++p;
        continue;
      }
      if (*p == '}') {
        ++p;
        return true;
      }
      return false;
    }
    return false;
  }
  if (c == '[') {
    ++p;
    skipJsonWhitespace(p, end);
    if (p < end && *p == ']') {
      ++p;
      return true;
    }
    while (p < end) {
      skipJsonWhitespace(p, end);
      if (!scanJsonValue(p, end)) return false;
      skipJsonWhitespace(p, end);
      if (p >= end) return false;
      if (*p == ',') {
        ++p;
        continue;
      }
      if (*p == ']') {
        ++p;
        return true;
      }
      return false;
    }
    return false;
  }
  const char* start = p;
  while (p < end) {
    const char ch = *p;
    if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\n' || ch == '\r' ||
        ch == '\t') {
      break;
    }
    ++p;
  }
  return p > start;
}

bool parseCatalogProviders(const char*& p, const char* end, CatalogData& data) {
  skipJsonWhitespace(p, end);
  if (p >= end || *p != '{') return false;
  ++p;
  skipJsonWhitespace(p, end);
  if (p < end && *p == '}') {
    ++p;
    return true;
  }
  while (p < end) {
    skipJsonWhitespace(p, end);
    std::string id;
    if (!scanJsonString(p, end, &id)) return false;
    skipJsonWhitespace(p, end);
    if (p >= end || *p != ':') return false;
    ++p;
    skipJsonWhitespace(p, end);
    const char* valueStart = p;
    if (!scanJsonValue(p, end)) return false;
    const size_t valueSize = static_cast<size_t>(p - valueStart);
    if (valueSize > 0) {
      std::string parseError;
      const pi::ai::Json entry =
          pi::ai::Json::parse(std::string_view(valueStart, valueSize), &parseError);
      if (parseError.empty() && entry.isObject()) {
        parseProviderEntry(id, entry, data);
      }
    }
    skipJsonWhitespace(p, end);
    if (p >= end) return false;
    if (*p == ',') {
      ++p;
      continue;
    }
    if (*p == '}') {
      ++p;
      return true;
    }
    return false;
  }
  return false;
}

CatalogData loadCatalog() {
  CatalogData data;
  const char* begin = kBuiltinCatalogJson;
  const char* const end = begin + sizeof(kBuiltinCatalogJson) - 1;
  const char* p = begin;
  skipJsonWhitespace(p, end);
  if (p >= end || *p != '{') return CatalogData{};
  ++p;
  skipJsonWhitespace(p, end);
  if (p < end && *p == '}') return data;
  std::string generatedAt;
  bool sawProviders = false;
  bool ok = false;
  while (p < end) {
    skipJsonWhitespace(p, end);
    std::string key;
    if (!scanJsonString(p, end, &key)) break;
    skipJsonWhitespace(p, end);
    if (p >= end || *p != ':') break;
    ++p;
    skipJsonWhitespace(p, end);
    if (key == "providers") {
      if (!parseCatalogProviders(p, end, data)) break;
      sawProviders = true;
    } else {
      const char* valueStart = p;
      if (!scanJsonValue(p, end)) break;
      const size_t valueSize = static_cast<size_t>(p - valueStart);
      if (key == "generatedAt" && valueSize > 0) {
        std::string parseError;
        const pi::ai::Json value =
            pi::ai::Json::parse(std::string_view(valueStart, valueSize), &parseError);
        if (parseError.empty() && value.isString()) generatedAt = value.asString();
      }
    }
    skipJsonWhitespace(p, end);
    if (p >= end) break;
    if (*p == ',') {
      ++p;
      continue;
    }
    if (*p == '}') {
      ok = true;
      break;
    }
    break;
  }
  if (!ok || !sawProviders) return CatalogData{};
  data.generatedAtMs = parseIso8601Ms(generatedAt);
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

const std::vector<std::shared_ptr<const pi::ai::ProviderConfig>>&
builtinCatalogSharedProviders() {
  const auto& providers = catalog().providers;
  static const std::vector<std::shared_ptr<const pi::ai::ProviderConfig>> shared = [&] {
    std::vector<std::shared_ptr<const pi::ai::ProviderConfig>> out;
    out.reserve(providers.size());
    for (const auto& provider : providers) {
      out.emplace_back(&provider, [](const pi::ai::ProviderConfig*) {});
    }
    return out;
  }();
  return shared;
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

const pi::ai::Json& builtinCatalogSnapshot() {
  static const pi::ai::Json snapshot = [] {
    const CatalogData& data = catalog();
    pi::ai::Json root = pi::ai::Json::object();
    root.set("generatedAtMs", data.generatedAtMs);
    pi::ai::Json providers = pi::ai::Json::object();
    for (const auto& provider : data.providers) {
      pi::ai::Json entry = pi::ai::Json::object();
      entry.set("name", provider.name);
      entry.set("baseUrl", provider.baseUrl);
      const auto defaultIt = data.defaults.find(provider.id);
      if (defaultIt != data.defaults.end()) entry.set("defaultModel", defaultIt->second);
      pi::ai::Json models = pi::ai::Json::array();
      for (const auto& model : provider.models) {
        pi::ai::Json item = pi::ai::modelToFullJson(model);
        if (item.stringOr("provider").empty()) {
          item.set("provider", provider.id);
        }
        if (item.stringOr("baseUrl").empty() && !provider.baseUrl.empty()) {
          item.set("baseUrl", provider.baseUrl);
        }
        models.push(std::move(item));
      }
      entry.set("models", std::move(models));
      providers.set(provider.id, std::move(entry));
    }
    root.set("providers", std::move(providers));
    return root;
  }();
  return snapshot;
}

}  // namespace pi::runtime::detail
