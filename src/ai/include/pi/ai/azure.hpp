#pragma once

#include <string>

#include "pi/ai/types.hpp"

namespace pi::ai {

// Azure OpenAI endpoint resolution (mirrors pi api/azure-openai-config.ts).
struct StreamRequest;

std::string normalizeAzureBaseUrl(const std::string& baseUrl);
std::string resolveAzureBaseUrl(const Model& model, const ProviderConfig& provider,
                                const StreamRequest* request = nullptr);
std::string resolveAzureDeploymentName(const Model& model);
std::string resolveAzureDeploymentName(const Model& model, const ProviderConfig& provider,
                                       const StreamRequest* request = nullptr);
std::string resolveAzureApiVersion(const ProviderConfig& provider,
                                   const StreamRequest* request = nullptr);
std::string resolveAzureApiVersion();
std::string buildAzureResponsesUrl(const Model& model, const ProviderConfig& provider,
                                   const StreamRequest* request = nullptr);

}  // namespace pi::ai
