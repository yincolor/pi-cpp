#pragma once

#include <string>

#include "pi/ai/types.hpp"

namespace pi::ai {

inline constexpr const char* kCloudflareWorkersAiBaseUrl =
    "https://api.cloudflare.com/client/v4/accounts/{CLOUDFLARE_ACCOUNT_ID}/ai/v1";
inline constexpr const char* kCloudflareWorkersAiRestBaseUrl =
    "https://api.cloudflare.com/client/v4/accounts/{CLOUDFLARE_ACCOUNT_ID}/ai";
inline constexpr const char* kCloudflareAiGatewayCompatBaseUrl =
    "https://gateway.ai.cloudflare.com/v1/{CLOUDFLARE_ACCOUNT_ID}/{CLOUDFLARE_GATEWAY_ID}/compat";
inline constexpr const char* kCloudflareAiGatewayOpenAiBaseUrl =
    "https://gateway.ai.cloudflare.com/v1/{CLOUDFLARE_ACCOUNT_ID}/{CLOUDFLARE_GATEWAY_ID}/openai";
inline constexpr const char* kCloudflareAiGatewayAnthropicBaseUrl =
    "https://gateway.ai.cloudflare.com/v1/{CLOUDFLARE_ACCOUNT_ID}/{CLOUDFLARE_GATEWAY_ID}/anthropic";

bool isCloudflareProvider(const std::string& providerId);

// Materialize `{CLOUDFLARE_ACCOUNT_ID}` / `{CLOUDFLARE_GATEWAY_ID}` in model
// base URLs from provider.env (auth credential env), falling back to ambient
// environment variables. Unknown placeholders are preserved.
std::string resolveCloudflareBaseUrl(const std::string& baseUrl,
                                     const ProviderConfig& provider);

}  // namespace pi::ai
