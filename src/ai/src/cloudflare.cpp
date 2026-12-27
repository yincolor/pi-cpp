#include "pi/ai/cloudflare.hpp"

#include <cstdlib>

namespace pi::ai {

bool isCloudflareProvider(const std::string& providerId) {
  return providerId == "cloudflare-workers-ai" || providerId == "cloudflare-ai-gateway";
}

std::string resolveCloudflareBaseUrl(const std::string& baseUrl,
                                     const ProviderConfig& provider) {
  if (baseUrl.find('{') == std::string::npos) return baseUrl;
  std::string resolved = baseUrl;
  for (const char* name : {"CLOUDFLARE_ACCOUNT_ID", "CLOUDFLARE_GATEWAY_ID"}) {
    const std::string placeholder = std::string("{") + name + "}";
    if (resolved.find(placeholder) == std::string::npos) continue;
    std::string value;
    auto found = provider.env.find(name);
    if (found != provider.env.end()) value = found->second;
    if (value.empty()) {
      const char* ambient = std::getenv(name);
      if (ambient) value = ambient;
    }
    if (value.empty()) continue;
    size_t position = 0;
    while ((position = resolved.find(placeholder, position)) != std::string::npos) {
      resolved.replace(position, placeholder.size(), value);
      position += value.size();
    }
  }
  return resolved;
}

}  // namespace pi::ai
