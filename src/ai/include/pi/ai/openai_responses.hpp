#pragma once

#include "pi/ai/adapter.hpp"

namespace pi::ai {

// OpenAI Responses API ("openai-responses", POST /responses streaming).
class OpenAiResponsesAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "openai-responses"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::unique_ptr<StreamDecoder> createDecoderForRequest(
      const ProviderConfig& provider, const Model& model,
      const StreamRequest& request) const override;
};

// Azure OpenAI Responses API ("azure-openai-responses").
// Reuses OpenAI Responses message/tool conversion with Azure endpoint resolution,
// api-key header, deployment mapping and api-version query.
class AzureOpenAiResponsesAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "azure-openai-responses"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::unique_ptr<StreamDecoder> createDecoderForRequest(
      const ProviderConfig& provider, const Model& model,
      const StreamRequest& request) const override;
  std::string formatHttpError(const HttpResult& result) const override;
};

// OpenAI Codex Responses API ("openai-codex-responses", ChatGPT backend).
// Uses SSE to <base>/codex/responses with JWT-derived chatgpt-account-id.
class OpenAiCodexResponsesAdapter final : public ProtocolAdapter {
 public:
  std::string apiType() const override { return "openai-codex-responses"; }
  PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                               const StreamRequest& request) const override;
  std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const override;
  std::unique_ptr<StreamDecoder> createDecoderForRequest(
      const ProviderConfig& provider, const Model& model,
      const StreamRequest& request) const override;
};

}  // namespace pi::ai
