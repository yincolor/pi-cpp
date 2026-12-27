#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::ai {

// ---------------------------------------------------------------------------
// Credentials (pi auth.json compatible)
// ---------------------------------------------------------------------------

struct Credential {
  // "api_key" or "oauth"
  std::string type;
  // api_key fields
  std::string key;
  std::map<std::string, std::string> env;
  // oauth fields. `expires` is an absolute Unix timestamp in milliseconds
  // (already reduced by the provider's expiry margin, matching pi).
  std::string access;
  std::string refresh;
  int64_t expires = 0;
  // Provider-specific or unknown fields preserved across reads/writes.
  Json extra = Json::object();

  bool isApiKey() const { return type == "api_key" || type == "api-key"; }
  bool isOAuth() const { return type == "oauth"; }
  bool isExpired(int64_t nowMs, int64_t marginMs = 0) const;

  static std::optional<Credential> fromJson(const Json& json, std::string* error = nullptr);
  Json toJson() const;
};

// Base64url / PKCE helpers (RFC 7636 S256).
std::string base64UrlEncode(const uint8_t* data, size_t size);
std::string base64UrlEncode(const std::string& data);
bool base64UrlDecode(const std::string& input, std::vector<uint8_t>* out);
std::string randomBase64Url(size_t bytes);
std::string randomUuidV4();
struct PkcePair {
  std::string verifier;
  std::string challenge;
};
PkcePair generatePkce();
std::string formUrlEncode(const std::vector<std::pair<std::string, std::string>>& values);

// ---------------------------------------------------------------------------
// Token endpoint helpers
// ---------------------------------------------------------------------------

struct OAuthTokens {
  std::string access;
  std::string refresh;
  int64_t expiresAt = 0;  // Unix ms, already reduced by expiryMarginMs
  Json raw = Json::object();
};

struct OAuthTokenRequestOptions {
  std::string tokenUrl;
  std::vector<std::pair<std::string, std::string>> form;
  std::vector<std::pair<std::string, std::string>> headers;
  int64_t expiryMarginMs = 3 * 60 * 1000;
  long timeoutMs = 30000;
  std::function<bool()> isCancelled;
};

// POST application/x-www-form-urlencoded to a token endpoint and parse the
// standard access_token/refresh_token/expires_in response.
bool requestOAuthToken(const OAuthTokenRequestOptions& options, OAuthTokens* out,
                       std::string* error);

// Convenience wrapper around requestOAuthToken for refresh_token grants.
// The caller supplies provider-specific extra form fields via `extraForm`.
bool refreshOAuthToken(const std::string& tokenUrl, const std::string& refreshToken,
                       const std::string& clientId, const std::string& clientSecret,
                       const std::vector<std::pair<std::string, std::string>>& extraForm,
                       int64_t expiryMarginMs, OAuthTokens* out, std::string* error,
                       const std::function<bool()>& isCancelled = {});

// ---------------------------------------------------------------------------
// Loopback callback server
// ---------------------------------------------------------------------------

struct OAuthCallbackOptions {
  std::string providerName = "OAuth";
  std::string host = "127.0.0.1";
  int port = 0;  // 0 picks a free port
  std::string path = "/callback";
  std::string redirectHost;  // defaults to host
  std::string state;         // optional expected state
  int timeoutMs = 300000;
};

class OAuthCallbackServer {
 public:
  explicit OAuthCallbackServer(OAuthCallbackOptions options);
  ~OAuthCallbackServer();
  OAuthCallbackServer(const OAuthCallbackServer&) = delete;
  OAuthCallbackServer& operator=(const OAuthCallbackServer&) = delete;

  // Bind the loopback listener. redirectUri() is available after success.
  bool start(std::string* error);
  std::string redirectUri() const;

  // Block until the browser redirect arrives, an error is reported, the
  // timeout expires, or cancel() is called.
  bool waitForCode(std::string* code, std::string* error);

  // All query parameters from the successful callback (code, state, and any
  // extra parameters such as an issued client_id).
  std::map<std::string, std::string> callbackParams() const;

  // Stop waiting/listening from any thread.
  void cancel();
  void close();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Parse query parameters from a full redirect URL pasted by the user.
bool oauthRedirectParams(const std::string& address,
                         std::map<std::string, std::string>* params,
                         std::string* error);

// Extract the authorization code from a full redirect URL pasted by the user.
// Validates state (when non-empty) and provider error parameters.
bool authorizationCodeFromRedirect(const std::string& address, const std::string& providerName,
                                   const std::string& expectedState, std::string* code,
                                   std::string* error);

// ---------------------------------------------------------------------------
// Device code polling (RFC 8628)
// ---------------------------------------------------------------------------

struct OAuthDevicePollResult {
  enum class Status { Pending, SlowDown, Failed, Complete };
  Status status = Status::Pending;
  std::string value;  // Complete
  std::string error;  // Failed
  std::optional<int> intervalSeconds;  // SlowDown override
};

struct OAuthDevicePollOptions {
  int intervalMs = 5000;
  int expiresInMs = 300000;
  bool waitBeforeFirstPoll = false;
  std::function<bool()> isCancelled;
};

// Polls until Complete/Failed/timeout/cancel. Returns true with outValue on
// Complete; false with error otherwise.
bool pollOAuthDeviceCode(const std::function<OAuthDevicePollResult()>& poll,
                         const OAuthDevicePollOptions& options, std::string* outValue,
                         std::string* error);

}  // namespace pi::ai
