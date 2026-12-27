#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/ai/types.hpp"

namespace pi::ai {

// Options for one image-generation request. If apiKey is empty, the provider's
// environment variable (apiKeyEnvVar) is used.
struct ImagesOptions {
  std::string apiKey;
  std::vector<std::pair<std::string, std::string>> headers;
  std::optional<std::string> aspectRatio;
  std::optional<std::string> size;
  std::optional<std::string> sessionId;
  Json metadata = Json::object();
  long timeoutMs = 60000;
  std::function<bool()> isCancelled;
};

// Result of one image-generation call (mirrors pi's AssistantImages). Failures
// are returned with stopReason Error/Aborted instead of throwing.
struct AssistantImages {
  std::string api;
  std::string provider;
  std::string model;
  std::vector<ContentBlock> output;
  std::optional<std::string> responseId;
  std::optional<Usage> usage;
  StopReason stopReason = StopReason::Stop;
  std::optional<std::string> errorMessage;
  int64_t timestamp = 0;
};

// Image-generation API ids:
//   openrouter-chat-images  POST {baseUrl}/chat/completions with modalities
//   openrouter-images       POST {baseUrl}/images
//   pi-image                POST {baseUrl}/image (pi canonical protocol)
AssistantImages generateImages(const Model& model, const std::vector<ContentBlock>& input,
                               const ImagesOptions& options = ImagesOptions());

Json assistantImagesToJson(const AssistantImages& images);

}  // namespace pi::ai
