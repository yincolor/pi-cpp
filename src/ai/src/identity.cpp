#include "pi/ai/identity.hpp"

#include <algorithm>
#include <cctype>

namespace pi::ai {

namespace {

std::string toLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string capitalized(const std::string& name) {
  if (name.empty()) return name;
  std::string out = name;
  out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
  return out;
}

std::string nodePlatform() {
#if defined(_WIN32)
  return "win32";
#elif defined(__APPLE__)
  return "darwin";
#else
  return "linux";
#endif
}

std::string nodeArch() {
#if defined(__x86_64__) || defined(_M_X64)
  return "x64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  return "arm64";
#elif defined(__i386__) || defined(_M_IX86)
  return "ia32";
#else
  return "unknown";
#endif
}

bool hostMatches(const std::string& baseUrl, const std::string& expectedHost) {
  std::string normalized = baseUrl;
  auto lower = [](std::string& value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  };
  lower(normalized);
  const size_t scheme = normalized.find("://");
  if (scheme == std::string::npos) return false;
  const size_t start = scheme + 3;
  const size_t end = normalized.find_first_of("/?#", start);
  std::string hostPort = normalized.substr(start, end == std::string::npos ? std::string::npos : end - start);
  const size_t at = hostPort.rfind('@');
  if (at != std::string::npos) hostPort = hostPort.substr(at + 1);
  const size_t colon = hostPort.find(':');
  if (colon != std::string::npos) hostPort = hostPort.substr(0, colon);
  return hostPort == expectedHost;
}

bool isFirstParty(const std::string& baseUrl) {
  std::string normalized = baseUrl;
  std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const size_t scheme = normalized.find("://");
  if (scheme == std::string::npos) return false;
  const size_t start = scheme + 3;
  const size_t end = normalized.find_first_of("/?#", start);
  std::string hostPort = normalized.substr(start, end == std::string::npos ? std::string::npos : end - start);
  const size_t colon = hostPort.find(':');
  if (colon != std::string::npos) hostPort = hostPort.substr(0, colon);
  return hostPort == "pi.dev" ||
         (hostPort.size() > 7 && hostPort.substr(hostPort.size() - 7) == ".pi.dev");
}

bool isOpenRouter(const std::string& providerId, const std::string& baseUrl) {
  return providerId == "openrouter" ||
         toLower(baseUrl).find("openrouter.ai") != std::string::npos;
}

bool isNvidiaNim(const std::string& providerId, const std::string& baseUrl) {
  return providerId == "nvidia" || hostMatches(baseUrl, "integrate.api.nvidia.com");
}

bool isOpenCode(const std::string& providerId, const std::string& baseUrl) {
  return providerId == "opencode" || providerId == "opencode-go" ||
         hostMatches(baseUrl, "opencode.ai");
}

void setHeader(std::vector<std::pair<std::string, std::string>>& headers,
               const std::string& name, const std::string& value) {
  const std::string lower = toLower(name);
  for (auto& existing : headers) {
    if (toLower(existing.first) == lower) {
      existing.second = value;
      return;
    }
  }
  headers.emplace_back(name, value);
}

}  // namespace

ClientIdentity parseClientIdentity(const Json& json) {
  ClientIdentity out;
  if (!json.isObject()) return out;
  if (const Json* userAgent = json.find("userAgent"); userAgent) {
    if (userAgent->isString()) {
      const std::string mode = userAgent->asString();
      if (mode == "detailed" || mode == "short") {
        out.userAgentCustom = false;
        out.userAgentMode = mode;
      }
    } else if (userAgent->isObject()) {
      if (const Json* custom = userAgent->find("custom"); custom && custom->isString()) {
        out.userAgentCustom = true;
        out.customUserAgent = custom->asString();
      }
    }
  }
  if (const Json* attribution = json.find("attribution"); attribution) {
    out.attributionPresent = true;
    if (attribution->isNull()) {
      out.attributionEnabled = false;
    } else if (attribution->isObject()) {
      out.attributionEnabled = true;
      out.attribution.name = attribution->stringOr("name");
      out.attribution.url = attribution->stringOr("url");
      if (const Json* categories = attribution->find("categories");
          categories && categories->isArray()) {
        out.attribution.categoriesPresent = true;
        for (const auto& item : categories->asArray()) {
          if (item.isString()) out.attribution.categories.push_back(item.asString());
        }
      }
    }
  }
  if (const Json* version = json.find("version"); version && version->isString()) {
    out.hasVersion = true;
    out.version = version->asString();
  }
  if (const Json* client = json.find("client"); client && client->isString()) {
    out.hasClient = true;
    out.client = client->asString();
  }
  return out;
}

ClientIdentity mergeClientIdentity(const ClientIdentity& base, const ClientIdentity& overrideValue) {
  ClientIdentity merged = base;
  if (overrideValue.userAgentCustom || overrideValue.userAgentMode != "detailed") {
    merged.userAgentCustom = overrideValue.userAgentCustom;
    merged.userAgentMode = overrideValue.userAgentMode;
    merged.customUserAgent = overrideValue.customUserAgent;
  }
  if (overrideValue.attributionPresent) {
    merged.attributionPresent = true;
    merged.attributionEnabled = overrideValue.attributionEnabled;
    merged.attribution = overrideValue.attribution;
  }
  if (overrideValue.hasVersion) {
    merged.hasVersion = true;
    merged.version = overrideValue.version;
  }
  if (overrideValue.hasClient) {
    merged.hasClient = true;
    merged.client = overrideValue.client;
  }
  return merged;
}

const char* identityVersion(const ClientIdentity* identity) {
  if (identity && identity->hasVersion) return identity->version.c_str();
  return kPiCppVersion;
}

std::string formatUserAgent(const ClientIdentity* identity, const std::string& clientOverride) {
  const std::string client = clientOverride == "\x01"
                                 ? (identity && identity->hasClient ? identity->client : std::string())
                                 : clientOverride;
  if (identity && identity->userAgentCustom) return identity->customUserAgent;
  const std::string mode = identity ? identity->userAgentMode : std::string("detailed");
  const std::string suffix = client.empty() ? "" : (" " + client);
  if (mode == "short") return "pi-cpp" + suffix;
  const std::string product = std::string("pi-cpp/") + identityVersion(identity);
  return product + " (" + nodePlatform() + "; pi-cpp; " + nodeArch() + ")" + suffix;
}

std::vector<std::pair<std::string, std::string>> attributionHeaders(
    const std::string& providerId, const std::string& baseUrl, const ClientIdentity* identity) {
  std::vector<std::pair<std::string, std::string>> out;
  if (!identity || !identity->attributionEnabled) return out;
  const ClientAttribution& attribution = identity->attribution;
  if (isOpenRouter(providerId, baseUrl)) {
    out.emplace_back("HTTP-Referer", attribution.url);
    out.emplace_back("X-OpenRouter-Title", attribution.name);
    if (attribution.categoriesPresent && !attribution.categories.empty()) {
      std::string joined;
      for (size_t i = 0; i < attribution.categories.size(); ++i) {
        if (i > 0) joined.push_back(',');
        joined += attribution.categories[i];
      }
      out.emplace_back("X-OpenRouter-Categories", joined);
    }
    return out;
  }
  if (isNvidiaNim(providerId, baseUrl)) {
    out.emplace_back("X-BILLING-INVOKE-ORIGIN", capitalized(attribution.name));
    return out;
  }
  if (isOpenCode(providerId, baseUrl)) {
    out.emplace_back("x-opencode-client", attribution.name);
  }
  return out;
}

std::vector<std::pair<std::string, std::string>> identityHeaders(
    const std::string& providerId, const std::string& baseUrl, const ClientIdentity* identity,
    const std::string& clientOverride) {
  std::string client = clientOverride;
  if (client == "\x01") {
    client = isFirstParty(baseUrl)
                 ? (identity && identity->hasClient ? identity->client : std::string("pi-ai"))
                 : std::string();
  }
  std::vector<std::pair<std::string, std::string>> headers;
  headers.emplace_back("User-Agent", formatUserAgent(identity, client));
  auto attribution = attributionHeaders(providerId, baseUrl, identity);
  headers.insert(headers.end(), attribution.begin(), attribution.end());
  return headers;
}

void appendIdentityHeaders(std::vector<std::pair<std::string, std::string>>& headers,
                           const ProviderConfig& provider, const Model& model,
                           const Json& identityJson, const std::string& sessionId) {
  const ClientIdentity identity = parseClientIdentity(identityJson);
  const std::string baseUrl = !model.baseUrl.empty() ? model.baseUrl : provider.baseUrl;
  const std::string providerId = !model.provider.empty() ? model.provider : provider.id;
  auto entries = identityHeaders(providerId, baseUrl, &identity);
  for (const auto& entry : entries) setHeader(headers, entry.first, entry.second);
  if (!sessionId.empty() && isOpenCode(providerId, baseUrl)) {
    setHeader(headers, "x-opencode-session", sessionId);
  }
}

std::string bedrockUserAgent(const ClientIdentity* identity) {
  if (identity && identity->userAgentCustom) return identity->customUserAgent;
  if (identity && identity->userAgentMode == "short") return "pi-cpp";
  return std::string("pi-cpp/") + identityVersion(identity);
}

}  // namespace pi::ai
