#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

// Amazon Bedrock ConverseStream ("bedrock-converse-stream").
// Uses SigV4 (AWS_ACCESS_KEY_ID/AWS_SECRET_ACCESS_KEY/AWS_SESSION_TOKEN) or a
// bearer token (provider apiKey / AWS_BEARER_TOKEN_BEDROCK), and decodes the
// application/vnd.amazon.eventstream binary response.
class BedrockConverseStreamAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "bedrock-converse-stream"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::string formatHttpError(const HttpResult& result) const override;
  Json httpErrorDiagnostic(const HttpResult& result) const override;
  bool usesPreferredStrictTools(const Model& model, const StreamRequest& request) const override;
  bool strictToolFallbackReason(const Model& model, const StreamRequest& request,
                                long status, const std::string& formattedError,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                std::string* reason) const override;
};

}  // namespace pi::ai
