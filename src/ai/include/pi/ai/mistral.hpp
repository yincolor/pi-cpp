#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

class MistralConversationsAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "mistral-conversations"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::string formatHttpError(const HttpResult& result) const override;
};

}  // namespace pi::ai
