#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

// Google Gemini API ("google-generative-ai", REST generateContent SSE).
class GoogleGenerativeAiAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "google-generative-ai"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
};

// Google Vertex AI ("google-vertex", REST generateContent SSE with API key auth).
class GoogleVertexAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "google-vertex"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
};

}  // namespace pi::ai
