#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::ai {

enum class StopReason { Pending, Stop, Length, ToolUse, Error, Aborted, Deferred };
std::string toString(StopReason reason);
StopReason stopReasonFromString(std::string_view value);

struct Cost {
  double input = 0.0;
  double output = 0.0;
  double cacheRead = 0.0;
  double cacheWrite = 0.0;
  double total = 0.0;
  bool totalFromProvider = false;
};

struct Usage {
  int64_t input = 0;
  int64_t output = 0;
  int64_t cacheRead = 0;
  int64_t cacheWrite = 0;
  std::optional<int64_t> cacheWrite1h;
  std::optional<int64_t> reasoning;
  std::optional<int64_t> imageOutput;
  int64_t totalTokens = 0;
  Cost cost;
};

struct ModelCost {
  double input = 0.0;
  double output = 0.0;
  double cacheRead = 0.0;
  double cacheWrite = 0.0;
  std::optional<double> imageOutput;
};

struct Model {
  std::string id;
  std::string name;
  // "chat" (default), "image", or "classifier"
  std::string type = "chat";
  std::string api;       // protocol adapter API id
  std::string provider;  // provider id
  std::string baseUrl;   // optional override over provider baseUrl
  bool reasoning = false;
  int64_t contextWindow = 128000;
  int64_t maxTokens = 16384;
  std::vector<std::string> input = {"text"};
  std::vector<std::string> output = {"text"};
  std::vector<std::pair<std::string, std::string>> headers;
  ModelCost cost;
  // Compatibility extensions not represented by typed fields (compat,
  // thinkingLevelMap, promptCache, inputLimits, samplingParams, headers,
  // non-standard cost fields, unknown keys). When rawCompact is true, raw is
  // this compact form and modelToFullJson() reconstructs the full model JSON.
  Json raw;
  bool rawCompact = false;
};

// Auth header scheme. "bearer" => Authorization: Bearer <key>;
// "api-key" => api-key: <key> (Azure OpenAI).
struct ProviderConfig {
  std::string id;
  std::string name;
  std::string baseUrl;
  std::string api;
  std::string apiKey;
  // When true, apiKey is a models.json !command that must be resolved per
  // request without process caching.
  bool apiKeyUncached = false;
  std::string authScheme = "bearer";
  std::vector<std::pair<std::string, std::string>> headers;
  // Provider-level environment (e.g. Cloudflare account/gateway ids resolved
  // from auth.json credential env or ambient variables).
  std::map<std::string, std::string> env;
  // Lowercase header names whose adapter-generated default auth headers must
  // be omitted (e.g. Cloudflare AI Gateway uses cf-aig-authorization instead
  // of Authorization/x-api-key).
  std::vector<std::string> suppressedHeaders;
  std::vector<Model> models;
  // True for providers from the shipped pi-ai catalog. Built-ins are only
  // available when credentials are configured (or models.json configures them).
  bool builtin = false;
  bool available = true;
};

enum class ContentType { Text, Thinking, ToolCall, Image };

struct ContentBlock {
  ContentType type = ContentType::Text;

  // Text / Thinking
  std::string text;
  std::string thinkingSignature;
  bool redacted = false;

  // Image
  std::string imageData;  // base64
  std::string mimeType;

  // ToolCall
  std::string toolCallId;
  std::string toolName;
  Json arguments = Json::object();
  std::string argumentsError;

  static ContentBlock makeText(std::string value) {
    ContentBlock block;
    block.type = ContentType::Text;
    block.text = std::move(value);
    return block;
  }
  static ContentBlock makeThinking(std::string value, std::string signature = "") {
    ContentBlock block;
    block.type = ContentType::Thinking;
    block.text = std::move(value);
    block.thinkingSignature = std::move(signature);
    return block;
  }
  static ContentBlock makeToolCall(std::string id, std::string name, Json args) {
    ContentBlock block;
    block.type = ContentType::ToolCall;
    block.toolCallId = std::move(id);
    block.toolName = std::move(name);
    block.arguments = std::move(args);
    return block;
  }
  static ContentBlock makeImage(std::string data, std::string mime) {
    ContentBlock block;
    block.type = ContentType::Image;
    block.imageData = std::move(data);
    block.mimeType = std::move(mime);
    return block;
  }
};

struct ToolDefinition {
  std::string name;
  std::string description;
  Json parameters = Json::object();
  // Optional pi constrainedSampling configuration (e.g. {type:"json_schema", strict:"prefer"}).
  Json constrainedSampling;
};

struct ChatMessage {
  // "system" | "user" | "assistant" | "toolResult"
  std::string role;
  std::vector<ContentBlock> content;
  std::string toolCallId;  // toolResult
  std::string toolName;    // toolResult
  bool isError = false;    // toolResult
  int64_t timestamp = 0;   // Unix ms
  // Provenance of assistant messages, used by adapters for cross-model
  // thinking/signature replay rules.
  std::string sourceProvider;
  std::string sourceApi;
  std::string sourceModel;
};

struct AssistantMessage {
  std::vector<ContentBlock> content;
  std::string api;
  std::string provider;
  std::string model;
  std::optional<std::string> responseId;
  std::optional<std::string> responseModel;
  Usage usage;
  StopReason stopReason = StopReason::Pending;
  std::optional<std::string> errorMessage;
  std::optional<std::string> rawStopReason;
  std::optional<std::string> thinkingLevel;
  std::optional<int64_t> durationMs;
  // Redacted provider/runtime diagnostics (pi AssistantMessage.diagnostics).
  Json diagnostics;
  int64_t timestamp = 0;
};

// Catalog-derived cost calculation; matches pi's calculateCost semantics for
// the rates supported in Phase 0 (input/output/cacheRead/cacheWrite).
Cost calculateCost(const Model& model, const Usage& usage);
void applyCost(const Model& model, Usage& usage);

// pi-compatible usage JSON shape (field names match AssistantMessage.usage).
Json usageToJson(const Usage& usage);

// Models configuration / registry.
class ModelRegistry {
 public:
  // Parse a pi-compatible models.json string. Returns false and fills error on
  // failure. Supports providers.<id> with baseUrl/api/apiKey/headers/models.
  bool loadFromJsonString(std::string_view text, std::string* error = nullptr);
  bool loadFromFile(const std::string& path, std::string* error = nullptr);

  void addProvider(ProviderConfig provider);
  // Add an immutable shared provider entry. Copies of the registry share the
  // underlying ProviderConfig; mutating APIs replace entries instead of
  // modifying shared objects in place.
  void addSharedProvider(std::shared_ptr<const ProviderConfig> provider);
  // Apply a pi models.json provider entry on top of the current provider:
  // provider defaults, custom model upserts, and modelOverrides*(overrides).
  void applyModelsJsonProvider(const std::string& id, const Json& entry,
                               bool markConfigured = false);
  bool hasProvider(const std::string& id) const;
  const ProviderConfig* findProvider(const std::string& id) const;
  const ProviderConfig* findProviderForModel(const std::string& modelId) const;
  // type defaults to "chat"; use findModelOfType for image/classifier models.
  const Model* findModel(const std::string& provider, const std::string& modelId,
                         const std::string& type = "chat") const;
  const Model* findModelOfType(const std::string& provider, const std::string& modelId,
                               const std::string& type) const;
  std::vector<const Model*> modelsForProvider(const std::string& provider) const;
  std::vector<const Model*> chatModels() const;
  std::vector<const Model*> allModels() const;
  std::vector<std::string> providerIds() const;

  // Resolve "$NAME" / "${NAME}" apiKey / header values from the environment.
  static std::string resolveEnvTemplate(const std::string& value);

 private:
  std::vector<std::shared_ptr<const ProviderConfig>> providers_;
};

// Parse one model/catalog JSON object into the typed Model representation.
Model modelFromJsonEntry(const Json& entry, const std::string& providerId,
                         const std::string& defaultApi = "",
                         const std::string& defaultBaseUrl = "");

// Reconstruct the canonical full model JSON object (typed fields + compact raw
// compatibility extensions + defaults).
Json modelToFullJson(const Model& model);

// Copy provider-level connection/auth metadata without copying the model
// catalog. Used for the active provider runtime snapshot (streaming code does
// not consume provider.models) and to avoid cloning potentially large model
// lists on every registry entry update.
ProviderConfig copyProviderMetadata(const ProviderConfig& provider);
// Recursively merge JSON objects (arrays/scalars replaced by overlay).
Json mergeJsonObjects(const Json& base, const Json& overlay);

bool modelCompatBool(const Model& model, std::string_view key, bool fallback);
std::string modelCompatString(const Model& model, std::string_view key,
                              const std::string& fallback);
bool isHeaderSuppressed(const ProviderConfig& provider, std::string_view name);

// Known API-key environment variable for a provider id (mirrors pi's table).
std::string apiKeyEnvVar(const std::string& provider);
// Resolve a provider's API key from env when config.apiKey is empty.
std::string resolveApiKey(const ProviderConfig& provider);

}  // namespace pi::ai
