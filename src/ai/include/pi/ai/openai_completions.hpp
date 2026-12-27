#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

class OpenAiCompletionsAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "openai-completions"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::unique_ptr<StreamDecoder> createDecoderForRequest(
      const ProviderConfig& provider, const Model& model,
      const StreamRequest& request) const override;
};

}  // namespace pi::ai
