#pragma once

#include <string>
#include <utility>
#include <vector>

#include "pi/agent/types.hpp"
#include "pi/ai/classifier.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/types.hpp"

namespace pi::runtime::detail {

struct ResolvedMediaModel {
  const pi::ai::Model* model = nullptr;
  const pi::ai::ProviderConfig* provider = nullptr;
};

// Resolve an image/classifier model by optional provider/model arguments.
// Supports "provider/id" in modelArg when providerArg is empty. When both are
// empty, selects the first non-disabled model of the requested type.
bool resolveMediaModel(const pi::ai::ModelRegistry& registry,
                       const std::vector<std::string>& disabledProviders,
                       const std::string& type, const std::string& providerArg,
                       const std::string& modelArg, ResolvedMediaModel* out,
                       std::string* error);

bool hasMediaModel(const pi::ai::ModelRegistry& registry,
                   const std::vector<std::string>& disabledProviders,
                   const std::string& type);

// Parse [{type:"text",text}|{type:"image",data,mimeType}, ...].
bool parseMediaInputBlocks(const pi::ai::Json& input,
                           std::vector<pi::ai::ContentBlock>* out,
                           std::string* error);

// Parse a ClassifierContext JSON object: {state, images?, questions}.
bool parseClassifierContextJson(const pi::ai::Json& value,
                                pi::ai::ClassifierContext* out, std::string* error);

std::vector<std::pair<std::string, std::string>> mediaProviderHeaders(
    const pi::ai::ProviderConfig& provider);

pi::agent::ToolPtr createGenerateImagesTool(pi::ai::ModelRegistry registry,
                                            std::vector<std::string> disabledProviders,
                                            std::string defaultSessionId = {});
pi::agent::ToolPtr createClassifyTool(pi::ai::ModelRegistry registry,
                                      std::vector<std::string> disabledProviders,
                                      std::string defaultSessionId = {});

}  // namespace pi::runtime::detail
