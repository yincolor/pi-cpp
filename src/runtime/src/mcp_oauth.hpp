#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

using pi::ai::Json;

// Per-server OAuth settings from mcp.json's `oauth` object.
struct McpOAuthSettings {
  std::string clientId;
  std::string clientSecret;  // already resolved from env/!command
  std::optional<int> callbackPort;
  std::string callbackUrl;
  std::string scope;
  std::string clientName;
  std::string clientRegistration = "auto";  // auto | dcr | cimd
  std::string authServerMetadataUrl;
};

struct McpOAuthChallenge {
  std::string resourceMetadataUrl;
  std::string scope;
  std::string error;
  std::string errorDescription;
};

Json mcpOAuthServerNamespace(const std::string& serverName);
std::string mcpOAuthStoreKey(const std::string& serverName, const std::string& serverUrl);
std::string normalizeMcpServerUrl(const std::string& serverUrl);
McpOAuthChallenge parseMcpWwwAuthenticate(const std::string& header);

// Reads/writes <agent-dir>/mcp-auth.json. The write path is used for changes and
// the fallback path is read-only when no entry exists in the write path.
class McpOAuthStore {
 public:
  McpOAuthStore() = default;
  McpOAuthStore(std::filesystem::path writePath, std::filesystem::path fallbackReadPath = {});

  std::filesystem::path writePath() const { return writePath_; }
  bool readState(const std::string& serverName, const std::string& serverUrl,
                 std::optional<Json>* state, std::string* error) const;
  bool modifyState(const std::string& serverName, const std::string& serverUrl,
                   const std::function<std::optional<Json>(const std::optional<Json>&)>& transform,
                   std::optional<Json>* result, std::string* error) const;
  bool removeState(const std::string& serverName, const std::string& serverUrl,
                   bool* removed, std::string* error) const;

 private:
  std::filesystem::path writePath_;
  std::filesystem::path fallbackReadPath_;
};

// Returns a valid access token, proactively refreshing when it expires soon.
// Fails with an authorization-required message when no token/sign-in exists.
bool mcpOAuthAccessToken(const McpOAuthStore& store, const std::string& serverName,
                         const std::string& serverUrl, const McpOAuthSettings& settings,
                         int64_t timeoutMs, std::string* token, std::string* error);

// Refresh after a 401. Returns the new token; when another process already
// replaced staleToken, returns the current token without refreshing.
bool mcpOAuthRefreshAfterUnauthorized(const McpOAuthStore& store, const std::string& serverName,
                                      const std::string& serverUrl,
                                      const McpOAuthSettings& settings,
                                      const std::string& staleToken, const McpOAuthChallenge& challenge,
                                      int64_t timeoutMs, std::string* token, std::string* error);

struct McpOAuthSignInOptions {
  bool noBrowser = false;
  int timeoutMs = 300000;
  bool stdinIsTty = false;
  std::function<void(const std::string&)> log;
  std::function<void(const std::string&)> openBrowser;
  // Reads a pasted callback URL from the user; returns false on EOF/cancel.
  std::function<bool(const std::function<bool()>& isCancelled, std::string* line, std::string* error)>
      promptRedirectUrl;
  // Challenge that asked for this sign-in (for example insufficient_scope
  // step-up). Its scope is combined with the scopes granted so far, and its
  // resource_metadata URL is used for discovery.
  McpOAuthChallenge challenge;
};

// Runs discovery, dynamic client registration (or configured client), the PKCE
// browser flow with a loopback callback or pasted redirect URL, and saves tokens.
bool mcpOAuthSignIn(const McpOAuthStore& store, const std::string& serverName,
                    const std::string& serverUrl, const McpOAuthSettings& settings,
                    const McpOAuthSignInOptions& options, std::string* error);

}  // namespace pi::runtime::detail
