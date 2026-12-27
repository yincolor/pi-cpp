#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

class AnthropicMessagesAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "anthropic-messages"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::unique_ptr<StreamDecoder> createDecoderForRequest(
      const ProviderConfig& provider, const Model& model,
      const StreamRequest& request) const override;
  bool usesPreferredStrictTools(const Model& model, const StreamRequest& request) const override;
  bool strictToolFallbackReason(const Model& model, const StreamRequest& request,
                                long status, const std::string& formattedError,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                std::string* reason) const override;
};

}  // namespace pi::ai
