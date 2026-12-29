#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

// pi's own message protocol, spoken by the Radius gateway and by any backend
// implementing it (models.json providers with `"api": "pi-messages"`): a single
// POST of `{model, context, options}` to `<baseUrl>/messages`, answered with an
// SSE stream of serialized assistant-message events and a terminal done/error.
class PiMessagesAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "pi-messages"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::string formatHttpError(const HttpResult& result) const override;
};

}  // namespace pi::ai
