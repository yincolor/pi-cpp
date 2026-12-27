#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "pi/ai/types.hpp"

namespace pi::ai {

// Normalize a llama.cpp router server URL: http/https only, strip trailing
// slashes and a trailing /v1. Throws std::runtime_error on invalid input.
std::string normalizeLlamaServerUrl(const std::string& value);
std::string llamaInferenceUrl(const std::string& serverUrl);

struct LlamaModelInfo {
  std::string id;
  std::string status;
  bool failed = false;
  std::vector<std::string> statusArgs;
  std::vector<std::string> inputModalities;
  std::vector<std::string> outputModalities;
  int64_t contextLength = 0;
  int64_t metaNCtx = 0;
  int64_t metaNCtxTrain = 0;
};

struct LlamaServerProps {
  bool modelsAutoload = false;
  bool hasModelsAutoload = false;
  std::string chatTemplate;
  std::vector<std::string> reasoningEffortLevels;
};

struct LlamaCatalog {
  std::vector<LlamaModelInfo> models;
};

// GET <serverUrl>/models; parses the router catalog. Timeout is in ms.
bool fetchLlamaCatalog(const std::string& serverUrl, const std::string& apiKey,
                       LlamaCatalog* out, std::string* error, int timeoutMs = 3000);

// GET <serverUrl>/props[?model=...&autoload=false].
bool fetchLlamaProps(const std::string& serverUrl, const std::string& apiKey,
                     const std::string& modelId, LlamaServerProps* out, std::string* error,
                     int timeoutMs = 3000);

// Build the llama.cpp provider with selectable chat models from a fetched
// catalog. Loaded/sleeping models have their /props queried for thinking
// support. Returns an empty model list if none are selectable; on network
// failure of /props the model falls back to non-reasoning.
ProviderConfig buildLlamaProvider(const std::string& serverUrl, const std::string& apiKey,
                                  const LlamaCatalog& catalog, std::string* error,
                                  int timeoutMs = 3000);

}  // namespace pi::ai
