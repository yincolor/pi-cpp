#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

// Google AI Ultra Interactions API ("google-interactions").
// Stateless POST <baseUrl>/interactions:createPerUserQuota with OAuth bearer
// auth supplied via provider/request headers, and SSE step events.
class GoogleInteractionsAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "google-interactions"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::string formatHttpError(const HttpResult& result) const override;
  bool shouldSkipHttpRetry(const HttpResult& result, const std::string& formattedError) const override;

 private:
  mutable std::string modelId_;
};

}  // namespace pi::ai
