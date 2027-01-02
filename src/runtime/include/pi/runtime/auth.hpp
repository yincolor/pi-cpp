#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/types.hpp"

namespace pi::runtime {

using pi::ai::Json;

// ---------------------------------------------------------------------------
// auth.json credential store (pi-compatible, cross-process locked)
// ---------------------------------------------------------------------------

class AuthStore {
 public:
  // Writes go to writePath. Reads check writePath first, then fallbackReadPath
  // (when non-empty) without modifying the fallback.
  explicit AuthStore(std::filesystem::path writePath,
                     std::filesystem::path fallbackReadPath = {});

  const std::filesystem::path& writePath() const { return writePath_; }
  const std::filesystem::path& fallbackReadPath() const { return fallbackReadPath_; }

  // Reads one provider entry. Returns false only on storage/parse error;
  // out is nullopt when no entry exists.
  bool readCredential(const std::string& provider, std::optional<Json>* out,
                      std::string* error) const;

  // Lists all provider ids present in auth.json (write + fallback).
  bool listProviders(std::vector<std::string>* out, std::string* error) const;

  using Transform = std::function<std::optional<Json>(const std::optional<Json>& current)>;

  // Serialized read-modify-write on writePath. Returning nullopt leaves the
  // entry unchanged. `result` receives the post-operation stored entry (or
  // nullopt if none).
  bool modifyCredential(const std::string& provider, const Transform& transform,
                        std::optional<Json>* result, std::string* error) const;

  // Removes a provider entry from writePath; absent entry is success.
  bool removeCredential(const std::string& provider, std::string* error) const;

 private:
  std::filesystem::path writePath_;
  std::filesystem::path fallbackReadPath_;
};

// Resolve pi config values: `!command` (10s timeout, cached), `$VAR` / `${VAR}`
// templates with `$$`/`$!` escapes, or literals. Returns false when a command
// fails/prints empty or a referenced environment variable is missing.
bool resolveConfigValue(const std::string& config,
                        const std::map<std::string, std::string>& envOverride,
                        std::string* out, bool* wasCommand = nullptr);

// ---------------------------------------------------------------------------
// Provider OAuth flows
// ---------------------------------------------------------------------------

struct AuthSelectOption {
  std::string id;
  std::string label;
  std::string description;
};

struct OAuthPrompt {
  enum class Type { Text, Secret, Select, ManualCode };
  Type type = Type::Text;
  std::string message;
  std::string placeholder;
  std::vector<AuthSelectOption> options;
  std::string defaultOption;
};

struct OAuthInfoLink {
  std::string url;
  std::string label;
};

struct OAuthNotify {
  enum class Type { Info, AuthUrl, DeviceCode, Progress };
  Type type = Type::Info;
  std::string message;
  std::string url;
  std::string instructions;
  std::string userCode;
  std::string verificationUri;
  // `verificationUri` with the code filled in, for a link or a QR code, when
  // the provider names one (upstream AuthEvent 1.12; currently Radius).
  std::string verificationUriComplete;
  std::vector<OAuthInfoLink> links;
  bool openBrowserOnConfirm = true;
  bool copyCodeOnConfirm = true;
  int intervalSeconds = 0;
  int expiresInSeconds = 0;
};

struct OAuthLoginInteraction {
  bool noBrowser = false;
  // Provider base URL from models.json / builtin config, when known.
  // Used by flows whose OAuth endpoints live on a configurable gateway (Radius).
  std::string providerBaseUrl;
  // `isCancelled` allows a competing step (e.g. the browser callback) to
  // abort a blocking prompt cleanly.
  std::function<bool(const OAuthPrompt& prompt, const std::function<bool()>& isCancelled,
                     std::string* value, std::string* error)>
      prompt;
  std::function<void(const OAuthNotify& event)> notify;
  std::function<bool()> isCancelled;
  std::string agentName = "Pi";
  std::function<std::string()> getDeviceId;
};

struct OAuthFlow {
  std::string providerId;
  // Returns a complete auth.json credential object (type=oauth) on success.
  std::function<bool(const OAuthLoginInteraction& interaction, Json* credential,
                     std::string* error)>
      login;
  // Refresh an expiring credential; returns a replacement credential JSON.
  std::function<bool(const Json& current, Json* updated, std::string* error)> refresh;
  // Optional context-aware refresh (receives configured provider baseUrl, when known).
  std::function<bool(const Json& current, const std::string& configuredBaseUrl,
                     Json* updated, std::string* error)>
      refreshWithBaseUrl;
  // Derive request auth (apiKey/headers/baseUrl) from the stored credential.
  std::function<void(const Json& credential, pi::ai::ProviderConfig* provider)> applyAuth;
  // Optional context-aware auth application; returning false invalidates the credential.
  std::function<bool(const Json& credential, const std::string& configuredBaseUrl,
                     pi::ai::ProviderConfig* provider, std::string* error)>
      applyAuthWithBaseUrl;
};

class OAuthFlowRegistry {
 public:
  void registerFlow(OAuthFlow flow);
  const OAuthFlow* find(const std::string& providerId) const;
  std::vector<std::string> providerIds() const;

 private:
  std::map<std::string, OAuthFlow> flows_;
};

// Registry populated by built-in provider flows (Phase 4B). Empty in 4A.
OAuthFlowRegistry& builtinOAuthFlows();

// Resolves the Radius gateway origin: PI_CPP_OAUTH_RADIUS_GATEWAY, then the
// configured provider base URL, then the default gateway.
std::string resolveRadiusGatewayUrl(const std::string& configuredBaseUrl = {});

// ---------------------------------------------------------------------------
// Credential resolution
// ---------------------------------------------------------------------------

enum class CredentialStatus { Ready, NotReady, Invalid };
enum class CredentialType { ApiKey, OAuth };

struct ResolveOptions {
  bool allowRefresh = true;
  // Require the credential to remain valid for at least this long. Used by
  // `auth print-bearer-token` (default 30 minutes).
  int64_t minExpiryMs = 0;
  bool providerKnown = true;
  // Fallback API key from models.json / caller config.
  std::string configuredApiKey;
  // Configured provider base URL from models.json / builtin config, when known.
  std::string configuredBaseUrl;
  std::string configuredApiKeySource = "models.json";
  // Override current time for tests.
  int64_t nowMs = 0;
};

struct ResolvedCredential {
  CredentialStatus status = CredentialStatus::NotReady;
  CredentialType type = CredentialType::ApiKey;
  std::string provider;
  std::string value;  // API key or OAuth bearer token
  std::string source;
  std::map<std::string, std::string> env;
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<std::string> suppressedHeaders;
  std::string baseUrl;
  std::string reason;  // provider_not_found | credentials_not_configured | credential_not_available | invalid_state
  std::string error;
  bool hasStoredCredential = false;
  bool storedIsOAuth = false;
  bool isCommand = false;
  // Optional provider auth scheme override (e.g. "entra" for Azure AD tokens).
  std::string authScheme;
};

ResolvedCredential resolveProviderCredential(const std::string& providerId,
                                             const AuthStore& store,
                                             const OAuthFlowRegistry& flows,
                                             const ResolveOptions& options = ResolveOptions());

std::string credentialStatusString(CredentialStatus status);
std::string credentialTypeString(CredentialType type);

}  // namespace pi::runtime
