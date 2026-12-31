#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pi/ai/http.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/sse.hpp"
#include "pi/ai/types.hpp"

namespace pi::ai {

struct StreamRequest {
  std::vector<ChatMessage> messages;
  std::vector<ToolDefinition> tools;
  // Additional system prompt prepended to any system message in messages.
  std::string systemPrompt;
  // 0 => use model.maxTokens.
  int64_t maxTokens = 0;
  std::optional<double> temperature;
  // Optional reasoning/thinking effort ("minimal" | "low" | "medium" | "high" | "xhigh" | "max").
  std::string reasoningEffort;
  std::string sessionId;
  std::vector<std::pair<std::string, std::string>> extraHeaders;
  // Optional thinking token budgets per level (minimal/low/medium/high).
  std::map<std::string, int64_t> thinkingBudgets;
  // Arbitrary OpenAI-compatible sampling parameters merged into request body
  // after named fields (e.g. top_p, top_k, repetition_penalty).
  Json samplingParams;
  // "short" | "long" | "none" (empty uses provider default).
  std::string cacheRetention;
  // Provider metadata object (e.g. Anthropic metadata.user_id).
  Json metadata;
  // Per-request timeout in milliseconds (0 uses HTTP default).
  int64_t timeoutMs = 0;
  // Optional tool choice: "auto" | "none" | "required" | "any" or a tool name.
  std::string toolChoice;
  // "sse" | "websocket" | "websocket-cached" | "auto" (empty treated as sse
  // for direct library callers; runtime config passes its default "auto").
  std::string transport = "sse";
  // WebSocket connect timeout in milliseconds (0 uses connect default).
  int64_t websocketConnectTimeoutMs = 0;
  // Reserved for continuation-capable providers; pi-cpp is stateless.
  bool disableContinuation = false;
  // ClientIdentity JSON (User-Agent + optional provider attribution); null
  // means pi-ai defaults.
  Json identity;
  // Provider-level HTTP retry policy (pi-ai retryProviderRequest semantics).
  // -1 means "use caller/runtime default"; 0 disables retries.
  int maxRetries = -1;
  // Maximum accepted server Retry-After delay in ms (<=0 disables the cap;
  // -1 uses the 60s default).
  int64_t maxRetryDelayMs = -1;
  // Internal retry state: send strict:"prefer" tools non-strict after Claude
  // rejected them or could not enforce their schema in this session.
  bool disablePreferredStrictTools = false;
  // Per-request Azure OpenAI endpoint options (AzureEndpointOptions upstream).
  std::string azureBaseUrl;
  std::string azureResourceName;
  std::string azureApiVersion;
  std::string azureDeploymentName;
  // Enables provider-side request rewrite diagnostics for pi-messages
  // (`?debug=1` query parameter, upstream StreamOptions.debug).
  bool debug = false;
  // Request-level payload hook (upstream StreamOptions.onPayload). Receives
  // the assembled provider payload and model; returning a value replaces the
  // serialized request body, returning nullopt leaves it unchanged.
  std::function<std::optional<Json>(const Json&, const Model&)> onPayload;
};

struct StreamEvent {
  enum class Type {
    Start,
    TextStart,
    TextDelta,
    TextEnd,
    ThinkingStart,
    ThinkingDelta,
    ThinkingEnd,
    ToolCallStart,
    ToolCallDelta,
    ToolCallEnd,
    Done,
    Error,
  };
  Type type = Type::Start;
  int contentIndex = -1;
  std::string delta;    // for *_delta events
  std::string content;  // final text/thinking for *_end events
  const ContentBlock* toolCall = nullptr;  // for ToolCallStart/Delta/End
  // Current partial AssistantMessage. Valid during the callback and until the
  // next event is emitted; for Done/Error this is the final message.
  const AssistantMessage* partial = nullptr;
  StopReason reason = StopReason::Pending;  // Done / Error
};

using StreamEventSink = std::function<void(const StreamEvent&)>;

// Consumes provider SSE events and produces pi-style AssistantMessage events.
class StreamDecoder {
 public:
  virtual ~StreamDecoder() = default;
  // True for providers whose HTTP response body is not SSE (e.g. AWS eventstream).
  virtual bool rawTransport() const { return false; }
  virtual void onSse(const SseEvent& event, const StreamEventSink& sink) = 0;
  // Called instead of onSse when rawTransport() is true.
  virtual void onBytes(const char* data, size_t size, const StreamEventSink& sink) {
    (void)data;
    (void)size;
    (void)sink;
  }
  // Called after the HTTP stream ends. Emits Done or Error exactly once.
  virtual void finish(const StreamEventSink& sink) = 0;
  // Fail before/after streaming with a transport or provider error.
  virtual void failWith(const std::string& error, StopReason reason) = 0;
  // Abort the stream. The message ends with `StopReason::Aborted` and the
  // open content blocks are still closed, so the caller sees the same closing
  // events as a finished response (upstream closes them on abort too).
  virtual void abortWith(const std::string& error) { failWith(error, StopReason::Aborted); }
  virtual const AssistantMessage& message() const = 0;
  virtual bool finished() const = 0;
  virtual bool failed() const = 0;
  virtual const std::string& error() const = 0;
  // Attach a redacted diagnostic to the assistant message (fallback/recovery).
  virtual void appendDiagnostic(const Json& diagnostic) { (void)diagnostic; }
};

class ProtocolAdapter {
 public:
  virtual ~ProtocolAdapter() = default;
  virtual std::string apiType() const = 0;
  // Build the complete HTTP request (url, headers including auth, SSE body).
  virtual PreparedRequest buildRequest(const ProviderConfig& provider, const Model& model,
                                       const StreamRequest& request) const = 0;
  virtual std::unique_ptr<StreamDecoder> createDecoder(const Model& model) const = 0;
  // Request-aware decoder factory (default falls back to createDecoder). Used by
  // adapters whose response decoding depends on the sent request (e.g. Anthropic
  // OAuth Claude Code tool-name normalization).
  virtual std::unique_ptr<StreamDecoder> createDecoderForRequest(
      const ProviderConfig& provider, const Model& model,
      const StreamRequest& request) const {
    (void)provider;
    (void)request;
    return createDecoder(model);
  }
  // Convert an HTTP error response into a readable provider error.
  virtual std::string formatHttpError(const HttpResult& result) const;
  // Provider-specific final errors (e.g. Google AI Ultra allowance 429) must
  // not go through the generic HTTP retry loop.
  virtual bool shouldSkipHttpRetry(const HttpResult& result, const std::string& formattedError) const {
    (void)result;
    (void)formattedError;
    return false;
  }
  // Optional redacted diagnostic attached to the assistant message when the
  // provider returns an HTTP error (e.g. Bedrock status/errorCode/requestId).
  virtual Json httpErrorDiagnostic(const HttpResult& result) const {
    (void)result;
    return Json();
  }
  // True when the current request is sending at least one strict:"prefer" tool
  // in strict mode (used for fallback diagnostics).
  virtual bool usesPreferredStrictTools(const Model& model, const StreamRequest& request) const {
    (void)model;
    (void)request;
    return false;
  }
  // Returns true when a provider error rejected the request's strict tools so
  // the caller should retry with preferred strict tools sent non-strict.
  virtual bool strictToolFallbackReason(const Model& model, const StreamRequest& request,
                                        long status, const std::string& formattedError,
                                        const std::vector<std::pair<std::string, std::string>>& headers,
                                        std::string* reason) const {
    (void)model;
    (void)request;
    (void)status;
    (void)formattedError;
    (void)headers;
    (void)reason;
    return false;
  }
};

// Factory for "openai-completions" (includes Azure via authScheme),
// "anthropic-messages", "google-generative-ai", "google-vertex", and
// "openai-responses", and "bedrock-converse-stream". Returns nullptr for unsupported api types.
std::unique_ptr<ProtocolAdapter> createProtocolAdapter(const std::string& apiType);

// Shared helpers used by adapters.
void appendAuthHeaders(const ProviderConfig& provider, const std::string& apiKey,
                       std::vector<std::pair<std::string, std::string>>& headers);
void appendProviderHeaders(const ProviderConfig& provider, const StreamRequest& request,
                           std::vector<std::pair<std::string, std::string>>& headers,
                           const Model* model = nullptr);
std::string trimTrailingSlash(std::string value);

// Maps a provider finish/stop reason string to pi's StopReason.
StopReason mapOpenAiFinishReason(const std::string& raw, std::string* errorMessage);
StopReason mapAnthropicStopReason(const std::string& raw, std::string* errorMessage);

}  // namespace pi::ai
