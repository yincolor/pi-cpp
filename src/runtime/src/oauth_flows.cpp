#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cctype>
#include <limits>
#include <optional>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "pi/ai/http.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/p256.hpp"
#include "pi/ai/sha256.hpp"
#include "pi/runtime/auth.hpp"

namespace pi::runtime {

namespace {

using pi::ai::Credential;
using pi::ai::HttpClient;
using pi::ai::HttpOptions;
using pi::ai::HttpResult;
using pi::ai::Json;
using pi::ai::OAuthCallbackOptions;
using pi::ai::OAuthCallbackServer;
using pi::ai::OAuthDevicePollOptions;
using pi::ai::OAuthDevicePollResult;
using pi::ai::OAuthTokenRequestOptions;
using pi::ai::OAuthTokens;
using pi::ai::PkcePair;
using pi::ai::PreparedRequest;

constexpr const char* kOpenAIChatGPTAuthorizeUrl = "https://auth.openai.com/api/accounts/authorize";
constexpr const char* kOpenAIChatGPTTokenUrl = "https://auth.openai.com/api/accounts/oauth/token";
constexpr const char* kOpenAIChatGPTClientId = "dynamic_agent_client";
constexpr const char* kOpenAIChatGPTResource = "https://api.openai.com/v1";
constexpr const char* kOpenAIChatGPTDirectScope = "chatgpt.tokens.use.direct";
constexpr const char* kOpenAIChatGPTScope =
    "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct";
constexpr int64_t kOpenAIChatGPTExpiryMarginMs = 3 * 60 * 1000;

constexpr const char* kOpenAICodexClientId = "app_EMoamEEZ73f0CkXaXp7hrann";
constexpr const char* kOpenAICodexAuthorizeUrl = "https://auth.openai.com/oauth/authorize";
constexpr const char* kOpenAICodexTokenUrl = "https://auth.openai.com/oauth/token";
constexpr const char* kOpenAICodexDeviceUserCodeUrl =
    "https://auth.openai.com/api/accounts/deviceauth/usercode";
constexpr const char* kOpenAICodexDeviceTokenUrl =
    "https://auth.openai.com/api/accounts/deviceauth/token";
constexpr const char* kOpenAICodexDeviceVerificationUri = "https://auth.openai.com/codex/device";
constexpr const char* kOpenAICodexDeviceRedirectUri = "https://auth.openai.com/deviceauth/callback";
constexpr const char* kOpenAICodexScope = "openid profile email offline_access";
constexpr const char* kOpenAICodexAuthClaim = "https://api.openai.com/auth";
constexpr int kOpenAICodexDeviceTimeoutSeconds = 15 * 60;
constexpr int kDefaultCallbackPort = 1455;
constexpr const char* kCallbackPath = "/auth/callback";

std::string envValue(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string envOr(const char* name, const char* fallback) {
  const std::string value = envValue(name);
  return value.empty() ? std::string(fallback) : value;
}

int callbackPort() {
  const std::string configured = envValue("PI_CPP_OAUTH_CALLBACK_PORT");
  if (!configured.empty()) {
    try {
      const int port = std::stoi(configured);
      if (port > 0 && port <= 65535) return port;
    } catch (...) {
    }
  }
  return kDefaultCallbackPort;
}

std::string trim(std::string value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string randomHex(size_t bytes) {
  static const char* digits = "0123456789abcdef";
  std::random_device device;
  std::string out;
  out.reserve(bytes * 2);
  for (size_t i = 0; i < bytes; ++i) {
    const unsigned int value = device() & 0xffu;
    out.push_back(digits[value >> 4]);
    out.push_back(digits[value & 0x0f]);
  }
  return out;
}

std::string redirectUriFor(const std::string& host, int port) {
  return "http://" + host + ":" + std::to_string(port) + kCallbackPath;
}

struct JsonPostResult {
  long status = 0;
  std::string error;
  std::string body;
  Json json = Json::object();
  bool hasJson = false;
};

JsonPostResult postJson(const std::string& url, const Json& payload, int timeoutMs) {
  JsonPostResult out;
  PreparedRequest request;
  request.url = url;
  request.headers.emplace_back("Content-Type", "application/json");
  request.headers.emplace_back("Accept", "application/json");
  request.body = payload.dump();
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 15000);
  HttpResult result = client.post(request, options);
  out.status = result.status;
  out.error = result.error;
  out.body = result.body;
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty()) {
      out.json = std::move(parsed);
      out.hasJson = true;
    }
  }
  return out;
}

bool requestProviderToken(const std::string& tokenUrl,
                          const std::vector<std::pair<std::string, std::string>>& form,
                          int64_t expiryMarginMs, const std::string& providerLabel,
                          OAuthTokens* tokens, std::string* error,
                          const std::function<bool()>& isCancelled) {
  OAuthTokenRequestOptions options;
  options.tokenUrl = tokenUrl;
  options.form = form;
  options.expiryMarginMs = expiryMarginMs;
  options.isCancelled = isCancelled;
  std::string tokenError;
  if (!pi::ai::requestOAuthToken(options, tokens, &tokenError)) {
    if (error) *error = providerLabel + ": " + tokenError;
    return false;
  }
  return true;
}

std::vector<std::string> splitScopes(const std::string& scope) {
  std::vector<std::string> scopes;
  std::string current;
  for (char c : scope) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!current.empty()) {
        scopes.push_back(current);
        current.clear();
      }
    } else {
      current.push_back(c);
    }
  }
  if (!current.empty()) scopes.push_back(current);
  return scopes;
}

bool hasDirectScope(const std::string& scope) {
  for (const auto& item : splitScopes(scope)) {
    if (item == kOpenAIChatGPTDirectScope) return true;
  }
  return false;
}

Json scopeArray(const std::vector<std::string>& scopes) {
  Json array = Json::array();
  for (const auto& scope : scopes) array.push(Json(scope));
  return array;
}

std::string decodeJwtAccountId(const std::string& accessToken) {
  const size_t first = accessToken.find('.');
  if (first == std::string::npos) return {};
  const size_t second = accessToken.find('.', first + 1);
  if (second == std::string::npos) return {};
  const std::string payloadPart = accessToken.substr(first + 1, second - first - 1);
  std::vector<uint8_t> bytes;
  if (!pi::ai::base64UrlDecode(payloadPart, &bytes)) return {};
  std::string payloadText(bytes.begin(), bytes.end());
  std::string parseError;
  Json payload = Json::parse(payloadText, &parseError);
  if (!parseError.empty() || !payload.isObject()) return {};
  const Json* auth = payload.find(kOpenAICodexAuthClaim);
  if (!auth || !auth->isObject()) return {};
  const Json* accountId = auth->find("chatgpt_account_id");
  if (!accountId || !accountId->isString() || accountId->asString().empty()) return {};
  return accountId->asString();
}

struct ExternalLoginResult {
  bool ok = false;
  bool callback = false;
  std::string code;
  std::map<std::string, std::string> params;
  std::string error;
};

using ManualParser = std::function<bool(const std::string&, std::map<std::string, std::string>*,
                                        std::string*)>;

ExternalLoginResult raceCallbackAndManual(const OAuthLoginInteraction& interaction,
                                          OAuthCallbackServer* server,
                                          const std::string& message,
                                          const std::string& placeholder,
                                          const ManualParser& parseManual) {
  OAuthPrompt prompt;
  prompt.type = OAuthPrompt::Type::ManualCode;
  prompt.message = message;
  prompt.placeholder = placeholder;

  auto externalCancelled = [&]() {
    return interaction.isCancelled && interaction.isCancelled();
  };

  if (!server) {
    ExternalLoginResult result;
    std::string input;
    std::string promptError;
    if (!interaction.prompt(prompt, externalCancelled, &input, &promptError)) {
      result.error = promptError.empty() ? "Login cancelled" : promptError;
      return result;
    }
    result.ok = parseManual(input, &result.params, &result.error);
    if (result.ok) {
      const auto codeIt = result.params.find("code");
      if (codeIt != result.params.end()) result.code = codeIt->second;
    }
    return result;
  }

  struct RaceState {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    ExternalLoginResult result;
  } state;
  std::atomic<bool> cancelPrompt{false};

  auto complete = [&](ExternalLoginResult result) {
    {
      std::lock_guard<std::mutex> lock(state.mutex);
      if (state.done) return;
      state.done = true;
      state.result = std::move(result);
    }
    cancelPrompt.store(true);
    server->cancel();
    state.cv.notify_all();
  };

  std::thread callbackThread([&]() {
    ExternalLoginResult result;
    std::string code;
    std::string callbackError;
    if (server->waitForCode(&code, &callbackError)) {
      result.ok = true;
      result.callback = true;
      result.code = code;
      result.params = server->callbackParams();
    } else {
      result.error = callbackError.empty() ? "Login cancelled" : callbackError;
    }
    complete(std::move(result));
  });

  std::thread promptThread([&]() {
    ExternalLoginResult result;
    std::string input;
    std::string promptError;
    if (!interaction.prompt(
            prompt, [&]() { return cancelPrompt.load() || externalCancelled(); }, &input,
            &promptError)) {
      result.error = promptError.empty() ? "Login cancelled" : promptError;
    } else {
      result.ok = parseManual(input, &result.params, &result.error);
      if (result.ok) {
        const auto codeIt = result.params.find("code");
        if (codeIt != result.params.end()) result.code = codeIt->second;
      }
    }
    complete(std::move(result));
  });

  ExternalLoginResult finalResult;
  {
    std::unique_lock<std::mutex> lock(state.mutex);
    state.cv.wait(lock, [&]() { return state.done; });
    finalResult = state.result;
  }
  cancelPrompt.store(true);
  server->cancel();
  promptThread.join();
  callbackThread.join();
  return finalResult;
}

// ---------------------------------------------------------------------------
// OpenAI (ChatGPT subscription) — provider "openai"
// ---------------------------------------------------------------------------

bool parseChatGPTManualInput(const std::string& redirectUri, const std::string& expectedState,
                             const std::string& input, std::map<std::string, std::string>* params,
                             std::string* error) {
  std::string trimmed = trim(input);
  const size_t query = trimmed.find('?');
  std::string base = query == std::string::npos ? trimmed : trimmed.substr(0, query);
  if (base != redirectUri) {
    if (error) *error = "The pasted callback URL must start with " + redirectUri;
    return false;
  }
  std::map<std::string, std::string> parsed;
  if (!pi::ai::oauthRedirectParams(trimmed, &parsed, error)) return false;
  const auto errorIt = parsed.find("error");
  if (errorIt != parsed.end() && !errorIt->second.empty()) {
    if (error) *error = "ChatGPT authorization failed: " + errorIt->second;
    return false;
  }
  const auto codeIt = parsed.find("code");
  if (codeIt == parsed.end() || codeIt->second.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  const auto stateIt = parsed.find("state");
  if (stateIt == parsed.end() || stateIt->second.empty()) {
    if (error) *error = "Missing OAuth state";
    return false;
  }
  if (stateIt->second != expectedState) {
    if (error) *error = "OAuth state mismatch";
    return false;
  }
  const auto clientIt = parsed.find("client_id");
  if (clientIt == parsed.end() || trim(clientIt->second).empty()) {
    if (error) *error = "OpenAI OAuth registration callback did not contain an issued client ID";
    return false;
  }
  *params = std::move(parsed);
  return true;
}

bool parseChatGPTTokenResponse(const OAuthTokens& tokens, bool requireIdToken,
                               const std::string& clientId, Json baseCredential,
                               Json* credential, std::string* error) {
  if (!tokens.raw.isObject()) {
    if (error) *error = "OpenAI OAuth token response must be an object";
    return false;
  }
  const std::string refresh = tokens.raw.stringOr("refresh_token");
  if (trim(refresh).empty()) {
    if (error) *error = "OpenAI OAuth token response has invalid refresh_token";
    return false;
  }
  if (requireIdToken) {
    const std::string idToken = tokens.raw.stringOr("id_token");
    if (trim(idToken).empty()) {
      if (error) *error = "OpenAI OAuth token response did not contain an ID token";
      return false;
    }
  }
  const std::string scope = tokens.raw.stringOr("scope");
  if (trim(scope).empty()) {
    if (error) *error = "OpenAI OAuth token response has invalid scope";
    return false;
  }
  if (!hasDirectScope(scope)) {
    if (error) *error = "OpenAI OAuth grant did not include " + std::string(kOpenAIChatGPTDirectScope);
    return false;
  }
  const std::vector<std::string> scopes = splitScopes(scope);
  Json updated = baseCredential.isObject() ? baseCredential : Json::object();
  updated.set("type", "oauth");
  updated.set("access", tokens.access);
  updated.set("refresh", refresh);
  updated.set("expires", tokens.expiresAt);
  updated.set("clientId", clientId);
  updated.set("scopes", scopeArray(scopes));
  *credential = std::move(updated);
  return true;
}

bool loginOpenAIChatGPT(const OAuthLoginInteraction& interaction, Json* credential,
                        std::string* error) {
  const std::string deviceId =
      interaction.getDeviceId ? interaction.getDeviceId() : std::string();
  if (deviceId.empty()) {
    if (error) *error = "Sign in with ChatGPT requires a device ID (UUID) for this installation";
    return false;
  }
  std::string loweredDeviceId = deviceId;
  std::transform(loweredDeviceId.begin(), loweredDeviceId.end(), loweredDeviceId.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const std::string hostId = "urn:uuid:" + loweredDeviceId;

  const PkcePair pkce = pi::ai::generatePkce();
  const std::string state = pi::ai::randomBase64Url(32);
  const std::string nonce = pi::ai::randomBase64Url(32);
  const int port = callbackPort();
  const std::string redirectUri = redirectUriFor("127.0.0.1", port);
  const std::string testTokenUrl = envValue("PI_CPP_OAUTH_OPENAI_TOKEN_URL");
  const std::string tokenUrl =
      testTokenUrl.empty() ? std::string(kOpenAIChatGPTTokenUrl) : testTokenUrl;
  const std::string testAuthorizeUrl = envValue("PI_CPP_OAUTH_OPENAI_AUTHORIZE_URL");
  const std::string authorizeUrl =
      testAuthorizeUrl.empty() ? std::string(kOpenAIChatGPTAuthorizeUrl) : testAuthorizeUrl;

  OAuthCallbackOptions callbackOptions;
  callbackOptions.providerName = "ChatGPT";
  callbackOptions.host = envOr("PI_OAUTH_CALLBACK_HOST", "127.0.0.1");
  callbackOptions.port = port;
  callbackOptions.path = kCallbackPath;
  callbackOptions.redirectHost = "127.0.0.1";
  callbackOptions.state = state;
  callbackOptions.timeoutMs = 300000;
  OAuthCallbackServer callback(callbackOptions);
  std::string startError;
  if (!callback.start(&startError)) {
    if (error) {
      *error = "Port " + std::to_string(port) +
               " is in use, probably by an unfinished login in another pi session or by the "
               "Codex CLI. Cancel that login and try again.";
    }
    return false;
  }

  std::vector<std::pair<std::string, std::string>> authorizeParams = {
      {"client_id", kOpenAIChatGPTClientId},
      {"agent_name_hint", interaction.agentName.empty() ? "Pi" : interaction.agentName},
      {"ext_agent_host_id", hostId},
      {"response_type", "code"},
      {"redirect_uri", redirectUri},
      {"resource", kOpenAIChatGPTResource},
      {"scope", kOpenAIChatGPTScope},
      {"state", state},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
      {"nonce", nonce},
  };
  const std::string authorizeFullUrl =
      authorizeUrl + "?" + pi::ai::formUrlEncode(authorizeParams);

  OAuthNotify authUrlEvent;
  authUrlEvent.type = OAuthNotify::Type::AuthUrl;
  authUrlEvent.url = authorizeFullUrl;
  authUrlEvent.instructions =
      "Complete sign-in in your browser. If the callback does not complete, paste the final "
      "redirect URL here.";
  if (interaction.notify) interaction.notify(authUrlEvent);

  auto manualParser = [&](const std::string& input, std::map<std::string, std::string>* params,
                          std::string* parseError) {
    return parseChatGPTManualInput(redirectUri, state, input, params, parseError);
  };
  ExternalLoginResult loginResult = raceCallbackAndManual(
      interaction, &callback,
      "Complete login in your browser, or paste the final redirect URL here:", redirectUri,
      manualParser);
  if (!loginResult.ok) {
    if (error) *error = loginResult.error;
    return false;
  }
  const auto clientIt = loginResult.params.find("client_id");
  const std::string issuedClientId =
      clientIt == loginResult.params.end() ? std::string() : trim(clientIt->second);
  if (issuedClientId.empty()) {
    if (error) *error = "OpenAI OAuth registration callback did not contain an issued client ID";
    return false;
  }

  OAuthNotify progress;
  progress.type = OAuthNotify::Type::Progress;
  progress.message = "Exchanging authorization code for tokens...";
  if (interaction.notify) interaction.notify(progress);

  OAuthTokens tokens;
  const std::vector<std::pair<std::string, std::string>> exchangeForm = {
      {"grant_type", "authorization_code"},
      {"client_id", issuedClientId},
      {"code", loginResult.code},
      {"code_verifier", pkce.verifier},
      {"redirect_uri", redirectUri},
      {"resource", kOpenAIChatGPTResource},
  };
  if (!requestProviderToken(tokenUrl, exchangeForm, kOpenAIChatGPTExpiryMarginMs,
                            "OpenAI OAuth token request failed", &tokens, error, {})) {
    return false;
  }
  return parseChatGPTTokenResponse(tokens, true, issuedClientId, Json::object(), credential, error);
}

bool refreshOpenAIChatGPT(const Json& current, Json* updated, std::string* error) {
  std::string parseError;
  auto credential = Credential::fromJson(current, &parseError);
  if (!credential || !credential->isOAuth()) {
    if (error) *error = "Stored OpenAI OAuth credential is invalid";
    return false;
  }
  const Json* clientNode = current.find("clientId");
  const std::string clientId =
      clientNode && clientNode->isString() ? trim(clientNode->asString()) : std::string();
  if (clientId.empty()) {
    if (error) {
      *error =
          "Stored OpenAI OAuth credential does not contain an issued client ID; reconnect ChatGPT";
    }
    return false;
  }
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_OPENAI_TOKEN_URL", kOpenAIChatGPTTokenUrl);
  OAuthTokens tokens;
  const std::vector<std::pair<std::string, std::string>> refreshForm = {
      {"grant_type", "refresh_token"},
      {"client_id", clientId},
      {"refresh_token", credential->refresh},
      {"resource", kOpenAIChatGPTResource},
  };
  if (!requestProviderToken(tokenUrl, refreshForm, kOpenAIChatGPTExpiryMarginMs,
                            "OpenAI OAuth token request failed", &tokens, error, {})) {
    return false;
  }
  return parseChatGPTTokenResponse(tokens, false, clientId, current, updated, error);
}

void applyOpenAIChatGPTAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (access && access->isString()) provider->apiKey = access->asString();
}

// ---------------------------------------------------------------------------
// OpenAI Codex (ChatGPT Plus/Pro) — provider "openai-codex"
// ---------------------------------------------------------------------------

bool parseCodexManualInput(const std::string& expectedState, const std::string& input,
                           std::map<std::string, std::string>* params, std::string* error) {
  const std::string value = trim(input);
  if (value.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  std::map<std::string, std::string> parsed;
  if (value.find("://") != std::string::npos) {
    if (!pi::ai::oauthRedirectParams(value, &parsed, error)) return false;
  } else if (value.find('#') != std::string::npos) {
    const size_t hash = value.find('#');
    parsed["code"] = value.substr(0, hash);
    parsed["state"] = value.substr(hash + 1);
  } else if (value.find("code=") != std::string::npos) {
    if (!pi::ai::oauthRedirectParams("http://localhost/?" + value, &parsed, error)) return false;
  } else {
    parsed["code"] = value;
  }
  const auto errorIt = parsed.find("error");
  if (errorIt != parsed.end() && !errorIt->second.empty()) {
    if (error) *error = "OpenAI authorization failed: " + errorIt->second;
    return false;
  }
  const auto stateIt = parsed.find("state");
  if (stateIt != parsed.end() && !stateIt->second.empty() && stateIt->second != expectedState) {
    if (error) *error = "State mismatch";
    return false;
  }
  const auto codeIt = parsed.find("code");
  if (codeIt == parsed.end() || trim(codeIt->second).empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  parsed["code"] = trim(codeIt->second);
  *params = std::move(parsed);
  return true;
}

bool parseCodexTokenResponse(const OAuthTokens& tokens, Json baseCredential, Json* credential,
                             std::string* error) {
  const std::string refresh = tokens.raw.stringOr("refresh_token");
  if (trim(refresh).empty()) {
    if (error) *error = "OpenAI Codex token response missing fields: refresh_token";
    return false;
  }
  const std::string accountId = decodeJwtAccountId(tokens.access);
  if (accountId.empty()) {
    if (error) *error = "Failed to extract accountId from token";
    return false;
  }
  Json updated = baseCredential.isObject() ? baseCredential : Json::object();
  updated.set("type", "oauth");
  updated.set("access", tokens.access);
  updated.set("refresh", refresh);
  updated.set("expires", tokens.expiresAt);
  updated.set("accountId", accountId);
  *credential = std::move(updated);
  return true;
}

bool exchangeCodexCode(const std::string& tokenUrl, const std::string& code,
                       const std::string& verifier, const std::string& redirectUri,
                       const std::function<bool()>& isCancelled, Json* credential,
                       std::string* error) {
  OAuthTokens tokens;
  const std::vector<std::pair<std::string, std::string>> form = {
      {"grant_type", "authorization_code"},
      {"client_id", kOpenAICodexClientId},
      {"code", code},
      {"code_verifier", verifier},
      {"redirect_uri", redirectUri},
  };
  if (!requestProviderToken(tokenUrl, form, 0, "OpenAI Codex token exchange failed", &tokens,
                            error, isCancelled)) {
    return false;
  }
  return parseCodexTokenResponse(tokens, Json::object(), credential, error);
}

bool loginOpenAICodexDeviceCode(const OAuthLoginInteraction& interaction, Json* credential,
                                std::string* error) {
  const std::string userCodeUrl =
      envOr("PI_CPP_OAUTH_OPENAI_CODEX_DEVICE_USERCODE_URL", kOpenAICodexDeviceUserCodeUrl);
  const std::string deviceTokenUrl =
      envOr("PI_CPP_OAUTH_OPENAI_CODEX_DEVICE_TOKEN_URL", kOpenAICodexDeviceTokenUrl);
  const std::string tokenUrl =
      envOr("PI_CPP_OAUTH_OPENAI_CODEX_TOKEN_URL", kOpenAICodexTokenUrl);

  Json body = Json::object();
  body.set("client_id", kOpenAICodexClientId);
  JsonPostResult start = postJson(userCodeUrl, body, 30000);
  if (start.status == 404) {
    if (error) {
      *error =
          "OpenAI Codex device code login is not enabled for this server. Use browser login or "
          "verify the server URL.";
    }
    return false;
  }
  if (start.status < 200 || start.status >= 300 || !start.hasJson || !start.json.isObject()) {
    if (error) {
      *error = "OpenAI Codex device code request failed with status " +
               std::to_string(start.status) + (start.body.empty() ? "" : ": " + trim(start.body));
    }
    return false;
  }
  const std::string deviceAuthId = start.json.stringOr("device_auth_id");
  const std::string userCode = start.json.stringOr("user_code");
  int intervalSeconds = -1;
  if (const Json* interval = start.json.find("interval")) {
    if (interval->isNumber()) intervalSeconds = static_cast<int>(interval->asDouble());
    else if (interval->isString()) {
      try {
        intervalSeconds = std::stoi(trim(interval->asString()));
      } catch (...) {
        intervalSeconds = -1;
      }
    }
  }
  if (deviceAuthId.empty() || userCode.empty() || intervalSeconds < 0) {
    if (error) *error = "Invalid OpenAI Codex device code response: " + trim(start.body);
    return false;
  }

  OAuthNotify deviceEvent;
  deviceEvent.type = OAuthNotify::Type::DeviceCode;
  deviceEvent.userCode = userCode;
  deviceEvent.verificationUri = kOpenAICodexDeviceVerificationUri;
  deviceEvent.intervalSeconds = intervalSeconds;
  deviceEvent.expiresInSeconds = kOpenAICodexDeviceTimeoutSeconds;
  deviceEvent.openBrowserOnConfirm = true;
  deviceEvent.copyCodeOnConfirm = true;
  if (interaction.notify) interaction.notify(deviceEvent);

  OAuthDevicePollOptions pollOptions;
  pollOptions.intervalMs = std::max(1, intervalSeconds) * 1000;
  pollOptions.expiresInMs = kOpenAICodexDeviceTimeoutSeconds * 1000;
  pollOptions.waitBeforeFirstPoll = false;
  pollOptions.isCancelled = interaction.isCancelled;
  std::string polledValue;
  std::string pollError;
  const bool polled = pi::ai::pollOAuthDeviceCode(
      [&]() -> OAuthDevicePollResult {
        OAuthDevicePollResult result;
        Json pollBody = Json::object();
        pollBody.set("device_auth_id", deviceAuthId);
        pollBody.set("user_code", userCode);
        JsonPostResult response = postJson(deviceTokenUrl, pollBody, 30000);
        if (response.status >= 200 && response.status < 300) {
          if (!response.hasJson || !response.json.isObject()) {
            result.status = OAuthDevicePollResult::Status::Failed;
            result.error = "Invalid OpenAI Codex device auth token response: " + trim(response.body);
            return result;
          }
          const std::string authCode = response.json.stringOr("authorization_code");
          const std::string verifier = response.json.stringOr("code_verifier");
          if (authCode.empty() || verifier.empty()) {
            result.status = OAuthDevicePollResult::Status::Failed;
            result.error = "Invalid OpenAI Codex device auth token response: " + trim(response.body);
            return result;
          }
          Json value = Json::object();
          value.set("authorization_code", authCode);
          value.set("code_verifier", verifier);
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = value.dump();
          return result;
        }
        if (response.status == 403 || response.status == 404) {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        std::string errorCode;
        if (response.hasJson && response.json.isObject()) {
          if (const Json* errorValue = response.json.find("error")) {
            if (errorValue->isObject()) errorCode = errorValue->stringOr("code");
            else if (errorValue->isString()) errorCode = errorValue->asString();
          }
        }
        if (errorCode == "deviceauth_authorization_pending") {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        if (errorCode == "slow_down") {
          result.status = OAuthDevicePollResult::Status::SlowDown;
          return result;
        }
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = "OpenAI Codex device auth failed with status " +
                       std::to_string(response.status) +
                       (response.body.empty() ? "" : ": " + trim(response.body));
        return result;
      },
      pollOptions, &polledValue, &pollError);
  if (!polled) {
    if (error) *error = pollError.empty() ? "Device flow failed" : pollError;
    return false;
  }
  std::string parseError;
  Json polledJson = Json::parse(polledValue, &parseError);
  if (!parseError.empty() || !polledJson.isObject()) {
    if (error) *error = "Invalid OpenAI Codex device auth token response";
    return false;
  }
  return exchangeCodexCode(
      tokenUrl, polledJson.stringOr("authorization_code"),
      polledJson.stringOr("code_verifier"), kOpenAICodexDeviceRedirectUri,
      interaction.isCancelled, credential, error);
}

bool loginOpenAICodex(const OAuthLoginInteraction& interaction, bool noBrowser, Json* credential,
                      std::string* error) {
  OAuthPrompt methodPrompt;
  methodPrompt.type = OAuthPrompt::Type::Select;
  methodPrompt.message = "Select OpenAI Codex login method:";
  methodPrompt.options = {
      {"browser", "Browser login (default)", ""},
      {"device_code", "Device code login (headless)", ""},
  };
  methodPrompt.defaultOption = "browser";
  std::string method;
  if (!interaction.prompt(methodPrompt,
                          [&]() { return interaction.isCancelled && interaction.isCancelled(); },
                          &method, error)) {
    if (error && error->empty()) *error = "Login cancelled";
    return false;
  }
  if (method == "device_code") return loginOpenAICodexDeviceCode(interaction, credential, error);
  if (method != "browser") {
    if (error) *error = "Unknown OpenAI Codex login method: " + method;
    return false;
  }

  const PkcePair pkce = pi::ai::generatePkce();
  const std::string state = randomHex(16);
  const int port = callbackPort();
  const std::string redirectUri = redirectUriFor("localhost", port);
  const std::string authorizeUrl =
      envOr("PI_CPP_OAUTH_OPENAI_CODEX_AUTHORIZE_URL", kOpenAICodexAuthorizeUrl);
  const std::string tokenUrl =
      envOr("PI_CPP_OAUTH_OPENAI_CODEX_TOKEN_URL", kOpenAICodexTokenUrl);

  OAuthCallbackOptions callbackOptions;
  callbackOptions.providerName = "OpenAI";
  callbackOptions.host = envOr("PI_OAUTH_CALLBACK_HOST", "127.0.0.1");
  callbackOptions.port = port;
  callbackOptions.path = kCallbackPath;
  callbackOptions.redirectHost = "localhost";
  callbackOptions.state = state;
  callbackOptions.timeoutMs = 300000;
  OAuthCallbackServer callbackServer(callbackOptions);
  std::string startError;
  const bool hasCallback = callbackServer.start(&startError);
  OAuthCallbackServer* callback = hasCallback ? &callbackServer : nullptr;

  std::vector<std::pair<std::string, std::string>> authorizeParams = {
      {"response_type", "code"},
      {"client_id", kOpenAICodexClientId},
      {"redirect_uri", redirectUri},
      {"scope", kOpenAICodexScope},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
      {"state", state},
      {"id_token_add_organizations", "true"},
      {"codex_cli_simplified_flow", "true"},
      {"originator", "pi"},
  };
  const std::string authorizeFullUrl =
      authorizeUrl + "?" + pi::ai::formUrlEncode(authorizeParams);
  OAuthNotify authUrlEvent;
  authUrlEvent.type = OAuthNotify::Type::AuthUrl;
  authUrlEvent.url = authorizeFullUrl;
  authUrlEvent.instructions = "A browser window should open. Complete login to finish.";
  if (interaction.notify) interaction.notify(authUrlEvent);
  (void)noBrowser;

  auto manualParser = [&](const std::string& input, std::map<std::string, std::string>* params,
                          std::string* parseError) {
    return parseCodexManualInput(state, input, params, parseError);
  };
  ExternalLoginResult loginResult = raceCallbackAndManual(
      interaction, callback,
      "Complete login in your browser, or paste the authorization code / redirect URL here:",
      redirectUri, manualParser);
  if (!loginResult.ok) {
    if (error) *error = loginResult.error;
    return false;
  }
  return exchangeCodexCode(tokenUrl, loginResult.code, pkce.verifier, redirectUri,
                           interaction.isCancelled, credential, error);
}

bool refreshOpenAICodex(const Json& current, Json* updated, std::string* error) {
  std::string parseError;
  auto credential = Credential::fromJson(current, &parseError);
  if (!credential || !credential->isOAuth()) {
    if (error) *error = "Stored OpenAI Codex OAuth credential is invalid";
    return false;
  }
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_OPENAI_CODEX_TOKEN_URL", kOpenAICodexTokenUrl);
  OAuthTokens tokens;
  const std::vector<std::pair<std::string, std::string>> form = {
      {"grant_type", "refresh_token"},
      {"refresh_token", credential->refresh},
      {"client_id", kOpenAICodexClientId},
  };
  if (!requestProviderToken(tokenUrl, form, 0, "OpenAI Codex token refresh failed", &tokens,
                            error, {})) {
    return false;
  }
  return parseCodexTokenResponse(tokens, current, updated, error);
}

void applyOpenAICodexAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (access && access->isString()) provider->apiKey = access->asString();
  const Json* accountId = credential.find("accountId");
  if (accountId && accountId->isString() && !accountId->asString().empty()) {
    for (auto& header : provider->headers) {
      if (header.first == "chatgpt-account-id") {
        header.second = accountId->asString();
        return;
      }
    }
    provider->headers.emplace_back("chatgpt-account-id", accountId->asString());
  }
}


// ---------------------------------------------------------------------------
// Anthropic (Claude Pro/Max) — provider "anthropic"
// ---------------------------------------------------------------------------

constexpr const char* kAnthropicClientId = "9d1c250a-e61b-44d9-88ed-5944d1962f5e";
constexpr const char* kAnthropicAuthorizeUrl = "https://claude.ai/oauth/authorize";
constexpr const char* kAnthropicTokenUrl = "https://platform.claude.com/v1/oauth/token";
constexpr const char* kAnthropicCopyCodeRedirectUri =
    "https://platform.claude.com/oauth/code/callback";
constexpr const char* kAnthropicScope =
    "org:create_api_key user:profile user:inference user:sessions:claude_code user:mcp_servers "
    "user:file_upload";
constexpr int kAnthropicCallbackPort = 53692;
constexpr int64_t kAnthropicExpiryMarginMs = 5 * 60 * 1000;

int64_t currentTimeMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

bool parseAnthropicInput(const std::string& input, std::string* code, std::string* state) {
  const std::string value = trim(input);
  if (value.empty()) {
    return true;
  }
  if (value.find("://") != std::string::npos) {
    std::map<std::string, std::string> params;
    std::string ignored;
    if (pi::ai::oauthRedirectParams(value, &params, &ignored)) {
      const auto codeIt = params.find("code");
      if (codeIt != params.end()) *code = codeIt->second;
      const auto stateIt = params.find("state");
      if (stateIt != params.end()) *state = stateIt->second;
      return true;
    }
    return true;
  }
  const size_t hash = value.find('#');
  if (hash != std::string::npos) {
    *code = value.substr(0, hash);
    *state = value.substr(hash + 1);
    return true;
  }
  if (value.find("code=") != std::string::npos) {
    std::map<std::string, std::string> params;
    std::string ignored;
    if (pi::ai::oauthRedirectParams("http://localhost/?" + value, &params, &ignored)) {
      const auto codeIt = params.find("code");
      if (codeIt != params.end()) *code = codeIt->second;
      const auto stateIt = params.find("state");
      if (stateIt != params.end()) *state = stateIt->second;
      return true;
    }
    return true;
  }
  *code = value;
  return true;
}

bool parseAnthropicTokenResponse(const JsonPostResult& response, Json baseCredential,
                                 Json* credential, std::string* error) {
  if (!response.error.empty()) {
    if (error) {
      *error = "Anthropic token request failed. url=" + response.body +
               "; details=" + response.error;
    }
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) {
      *error = "HTTP request failed. status=" + std::to_string(response.status) +
               "; body=" + response.body;
    }
    return false;
  }
  if (!response.hasJson || !response.json.isObject()) {
    if (error) *error = "Token exchange returned invalid JSON. body=" + response.body;
    return false;
  }
  const std::string access = response.json.stringOr("access_token");
  const std::string refresh = response.json.stringOr("refresh_token");
  const Json* expiresIn = response.json.find("expires_in");
  if (trim(access).empty() || trim(refresh).empty() || !expiresIn || !expiresIn->isNumber() ||
      expiresIn->asDouble() <= 0) {
    if (error) *error = "Anthropic token response missing required fields. body=" + response.body;
    return false;
  }
  Json updated = baseCredential.isObject() ? baseCredential : Json::object();
  updated.set("type", "oauth");
  updated.set("access", access);
  updated.set("refresh", refresh);
  updated.set("expires", currentTimeMs() +
                             static_cast<int64_t>(expiresIn->asDouble() * 1000.0) -
                             kAnthropicExpiryMarginMs);
  *credential = std::move(updated);
  return true;
}

bool exchangeAnthropicCode(const std::string& tokenUrl, const std::string& code,
                           const std::string& state, const std::string& verifier,
                           const std::string& redirectUri, Json* credential, std::string* error) {
  Json payload = Json::object();
  payload.set("grant_type", "authorization_code");
  payload.set("client_id", kAnthropicClientId);
  payload.set("code", code);
  payload.set("state", state);
  payload.set("redirect_uri", redirectUri);
  payload.set("code_verifier", verifier);
  JsonPostResult response = postJson(tokenUrl, payload, 30000);
  return parseAnthropicTokenResponse(response, Json::object(), credential, error);
}

bool loginAnthropicCopyCode(const OAuthLoginInteraction& interaction, const std::string& authorizeUrl,
                            const std::string& tokenUrl, Json* credential, std::string* error) {
  const PkcePair pkce = pi::ai::generatePkce();
  const std::string verifier = pkce.verifier;
  std::vector<std::pair<std::string, std::string>> params = {
      {"code", "true"},
      {"client_id", kAnthropicClientId},
      {"response_type", "code"},
      {"redirect_uri", kAnthropicCopyCodeRedirectUri},
      {"scope", kAnthropicScope},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
      {"state", verifier},
  };
  OAuthNotify authUrlEvent;
  authUrlEvent.type = OAuthNotify::Type::AuthUrl;
  authUrlEvent.url = authorizeUrl + "?" + pi::ai::formUrlEncode(params);
  authUrlEvent.instructions =
      "Complete login in your browser, then copy the code Anthropic shows and paste it here.";
  if (interaction.notify) interaction.notify(authUrlEvent);

  OAuthPrompt prompt;
  prompt.type = OAuthPrompt::Type::ManualCode;
  prompt.message = "Paste the code Anthropic shows after you sign in:";
  prompt.placeholder = "code#state";
  std::string input;
  if (!interaction.prompt(prompt,
                          [&]() { return interaction.isCancelled && interaction.isCancelled(); },
                          &input, error)) {
    if (error && error->empty()) *error = "Login cancelled";
    return false;
  }
  std::string code;
  std::string state;
  parseAnthropicInput(input, &code, &state);
  if (!state.empty() && state != verifier) {
    if (error) *error = "OAuth state mismatch";
    return false;
  }
  if (code.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  OAuthNotify progress;
  progress.type = OAuthNotify::Type::Progress;
  progress.message = "Exchanging authorization code for tokens...";
  if (interaction.notify) interaction.notify(progress);
  return exchangeAnthropicCode(tokenUrl, code, state.empty() ? verifier : state, verifier,
                               kAnthropicCopyCodeRedirectUri, credential, error);
}

bool loginAnthropicBrowser(const OAuthLoginInteraction& interaction, const std::string& authorizeUrl,
                           const std::string& tokenUrl, Json* credential, std::string* error) {
  const PkcePair pkce = pi::ai::generatePkce();
  const std::string verifier = pkce.verifier;
  int preferredPort = kAnthropicCallbackPort;
  const std::string portEnv = envValue("PI_CPP_OAUTH_ANTHROPIC_CALLBACK_PORT");
  if (!portEnv.empty()) {
    try {
      const int parsed = std::stoi(portEnv);
      if (parsed >= 0 && parsed <= 65535) preferredPort = parsed;
    } catch (...) {
    }
  }
  OAuthCallbackOptions callbackOptions;
  callbackOptions.providerName = "Anthropic";
  callbackOptions.host = envOr("PI_OAUTH_CALLBACK_HOST", "127.0.0.1");
  callbackOptions.port = preferredPort;
  callbackOptions.path = "/callback";
  callbackOptions.redirectHost = "localhost";
  callbackOptions.state = verifier;
  callbackOptions.timeoutMs = 300000;
  OAuthCallbackServer callbackServer(callbackOptions);
  std::string callbackError;
  bool started = callbackServer.start(&callbackError);
  if (!started && preferredPort != 0) {
    callbackOptions.port = 0;
    started = callbackServer.start(&callbackError);
  }
  OAuthCallbackServer* callback = started ? &callbackServer : nullptr;
  const std::string redirectUri =
      callback ? callback->redirectUri()
               : "http://localhost:" + std::to_string(preferredPort) + "/callback";

  std::vector<std::pair<std::string, std::string>> params = {
      {"code", "true"},
      {"client_id", kAnthropicClientId},
      {"response_type", "code"},
      {"redirect_uri", redirectUri},
      {"scope", kAnthropicScope},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
      {"state", verifier},
  };
  OAuthNotify authUrlEvent;
  authUrlEvent.type = OAuthNotify::Type::AuthUrl;
  authUrlEvent.url = authorizeUrl + "?" + pi::ai::formUrlEncode(params);
  authUrlEvent.instructions =
      "Complete login in your browser. If the browser is on another machine, paste the final "
      "redirect URL here.";
  if (interaction.notify) interaction.notify(authUrlEvent);

  auto manualParser = [&](const std::string& input, std::map<std::string, std::string>* parsed,
                          std::string* parseError) {
    std::string code;
    std::string state;
    parseAnthropicInput(input, &code, &state);
    if (code.empty()) {
      if (parseError) *parseError = "Missing authorization code";
      return false;
    }
    parsed->clear();
    (*parsed)["code"] = code;
    if (!state.empty()) (*parsed)["state"] = state;
    return true;
  };
  ExternalLoginResult result = raceCallbackAndManual(
      interaction, callback,
      "Complete login in your browser, or paste the authorization code / redirect URL here:",
      redirectUri, manualParser);
  if (!result.ok) {
    if (error) *error = result.error;
    return false;
  }
  std::string code = result.code;
  std::string state = verifier;
  if (!result.callback) {
    const auto stateIt = result.params.find("state");
    if (stateIt != result.params.end() && !stateIt->second.empty()) {
      if (stateIt->second != verifier) {
        if (error) *error = "OAuth state mismatch";
        return false;
      }
      state = stateIt->second;
    }
    const auto codeIt = result.params.find("code");
    code = codeIt == result.params.end() ? std::string() : codeIt->second;
    if (code.empty()) {
      if (error) *error = "Missing authorization code";
      return false;
    }
  }
  OAuthNotify progress;
  progress.type = OAuthNotify::Type::Progress;
  progress.message = "Exchanging authorization code for tokens...";
  if (interaction.notify) interaction.notify(progress);
  return exchangeAnthropicCode(tokenUrl, code, state, verifier, redirectUri, credential, error);
}

bool loginAnthropic(const OAuthLoginInteraction& interaction, Json* credential, std::string* error) {
  const std::string authorizeUrl =
      envOr("PI_CPP_OAUTH_ANTHROPIC_AUTHORIZE_URL", kAnthropicAuthorizeUrl);
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_ANTHROPIC_TOKEN_URL", kAnthropicTokenUrl);
  OAuthPrompt methodPrompt;
  methodPrompt.type = OAuthPrompt::Type::Select;
  methodPrompt.message = "Select Anthropic login method:";
  methodPrompt.options = {
      {"browser", "Browser login (default)", ""},
      {"copy_code", "Copy code login (headless)", ""},
  };
  methodPrompt.defaultOption = "browser";
  std::string method;
  if (!interaction.prompt(methodPrompt,
                          [&]() { return interaction.isCancelled && interaction.isCancelled(); },
                          &method, error)) {
    if (error && error->empty()) *error = "Login cancelled";
    return false;
  }
  if (method == "copy_code") {
    return loginAnthropicCopyCode(interaction, authorizeUrl, tokenUrl, credential, error);
  }
  if (method != "browser") {
    if (error) *error = "Unknown Anthropic login method: " + method;
    return false;
  }
  return loginAnthropicBrowser(interaction, authorizeUrl, tokenUrl, credential, error);
}

bool refreshAnthropic(const Json& current, Json* updated, std::string* error) {
  std::string parseError;
  auto credential = Credential::fromJson(current, &parseError);
  if (!credential || !credential->isOAuth()) {
    if (error) *error = "Stored Anthropic OAuth credential is invalid";
    return false;
  }
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_ANTHROPIC_TOKEN_URL", kAnthropicTokenUrl);
  Json payload = Json::object();
  payload.set("grant_type", "refresh_token");
  payload.set("client_id", kAnthropicClientId);
  payload.set("refresh_token", credential->refresh);
  JsonPostResult response = postJson(tokenUrl, payload, 30000);
  return parseAnthropicTokenResponse(response, current, updated, error);
}

void applyAnthropicAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (access && access->isString()) provider->apiKey = access->asString();
}

// ---------------------------------------------------------------------------
// GitHub Copilot — provider "github-copilot"
// ---------------------------------------------------------------------------

constexpr const char* kGitHubCopilotClientId = "Iv1.b507a08c87ecfe98";
constexpr const char* kGitHubCopilotApiVersion = "2026-06-01";

const std::vector<std::pair<std::string, std::string>>& copilotHeaders() {
  static const std::vector<std::pair<std::string, std::string>> headers = {
      {"User-Agent", "GitHubCopilotChat/0.35.0"},
      {"Editor-Version", "vscode/1.107.0"},
      {"Editor-Plugin-Version", "copilot-chat/0.35.0"},
      {"Copilot-Integration-Id", "vscode-chat"},
  };
  return headers;
}

struct GitHubUrls {
  std::string deviceCode;
  std::string accessToken;
  std::string copilotToken;
};

GitHubUrls githubUrls(const std::string& domain) {
  GitHubUrls urls;
  urls.deviceCode = envOr("PI_CPP_OAUTH_GITHUB_DEVICE_CODE_URL",
                          ("https://" + domain + "/login/device/code").c_str());
  urls.accessToken = envOr("PI_CPP_OAUTH_GITHUB_ACCESS_TOKEN_URL",
                           ("https://" + domain + "/login/oauth/access_token").c_str());
  urls.copilotToken = envOr("PI_CPP_OAUTH_GITHUB_COPILOT_TOKEN_URL",
                            ("https://api." + domain + "/copilot_internal/v2/token").c_str());
  return urls;
}

bool normalizeGitHubDomain(const std::string& input, std::string* domain, std::string* error) {
  const std::string trimmed = trim(input);
  if (trimmed.empty()) {
    domain->clear();
    return true;
  }
  std::string value = trimmed;
  const size_t schemePos = value.find("://");
  if (schemePos == std::string::npos) value = "https://" + value;
  const size_t schemeEnd = value.find("://") + 3;
  size_t hostEnd = value.find_first_of("/?#", schemeEnd);
  std::string authority = hostEnd == std::string::npos ? value.substr(schemeEnd)
                                                        : value.substr(schemeEnd, hostEnd - schemeEnd);
  const size_t at = authority.rfind('@');
  if (at != std::string::npos) authority = authority.substr(at + 1);
  if (!authority.empty() && authority[0] != '[') {
    const size_t colon = authority.find(':');
    if (colon != std::string::npos) authority = authority.substr(0, colon);
  }
  if (authority.empty()) {
    if (error) *error = "Invalid GitHub Enterprise URL/domain";
    return false;
  }
  for (unsigned char c : authority) {
    if (!(std::isalnum(c) || c == '.' || c == '-' || c == '_' || c == ':' || c == '[' || c == ']')) {
      if (error) *error = "Invalid GitHub Enterprise URL/domain";
      return false;
    }
  }
  std::transform(authority.begin(), authority.end(), authority.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  *domain = authority;
  return true;
}

std::string copilotBaseUrlFromToken(const std::string& token,
                                    const std::string& enterpriseDomain) {
  const std::string marker = "proxy-ep=";
  const size_t pos = token.find(marker);
  if (pos != std::string::npos) {
    const size_t start = pos + marker.size();
    const size_t semi = token.find(';', start);
    std::string proxyHost =
        semi == std::string::npos ? token.substr(start) : token.substr(start, semi - start);
    if (!proxyHost.empty()) {
      if (proxyHost.rfind("proxy.", 0) == 0) {
        proxyHost = "api." + proxyHost.substr(6);
      }
      return "https://" + proxyHost;
    }
  }
  if (!enterpriseDomain.empty()) return "https://copilot-api." + enterpriseDomain;
  return "https://api.individual.githubcopilot.com";
}

std::string copilotModelsBaseUrl(const std::string& copilotToken,
                                 const std::string& enterpriseDomain) {
  const std::string overrideUrl = envValue("PI_CPP_OAUTH_GITHUB_MODELS_BASE_URL");
  if (!overrideUrl.empty()) {
    std::string trimmed = overrideUrl;
    while (!trimmed.empty() && trimmed.back() == '/') trimmed.pop_back();
    return trimmed;
  }
  return copilotBaseUrlFromToken(copilotToken, enterpriseDomain);
}

JsonPostResult githubPostForm(const std::string& url,
                              const std::vector<std::pair<std::string, std::string>>& form,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              int timeoutMs, const std::function<bool()>& isCancelled) {
  JsonPostResult out;
  PreparedRequest request;
  request.url = url;
  request.headers = headers;
  if (request.headers.empty()) {
    request.headers.emplace_back("Accept", "application/json");
  }
  bool hasContentType = false;
  for (const auto& header : request.headers) {
    std::string lower = header.first;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "content-type") hasContentType = true;
  }
  if (!hasContentType) request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
  request.body = pi::ai::formUrlEncode(form);
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 15000);
  options.isCancelled = isCancelled;
  HttpResult result = client.post(request, options);
  out.status = result.status;
  out.error = result.error;
  out.body = result.body;
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty()) {
      out.json = std::move(parsed);
      out.hasJson = true;
    }
  }
  return out;
}

JsonPostResult githubGetJson(const std::string& url,
                             const std::vector<std::pair<std::string, std::string>>& headers,
                             int timeoutMs, const std::function<bool()>& isCancelled) {
  JsonPostResult out;
  PreparedRequest request;
  request.url = url;
  request.headers = headers;
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 15000);
  options.isCancelled = isCancelled;
  HttpResult result = client.get(request, options);
  out.status = result.status;
  out.error = result.error;
  out.body = result.body;
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty()) {
      out.json = std::move(parsed);
      out.hasJson = true;
    }
  }
  return out;
}

bool isTrustedHttpUrl(const std::string& url) {
  std::string lower = url;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (lower.rfind("https://", 0) != 0 && lower.rfind("http://", 0) != 0) return false;
  return url.find_first_of("\r\n") == std::string::npos;
}

Json stringArrayJson(const std::vector<std::string>& values) {
  Json array = Json::array();
  for (const auto& value : values) array.push(Json(value));
  return array;
}

bool fetchCopilotModels(const std::string& copilotToken, const std::string& enterpriseDomain,
                        bool allowRetry, std::vector<std::string>* availableModelIds,
                        std::vector<std::string>* classifierModelIds,
                        std::vector<std::string>* policyModelIds, std::string* error,
                        const std::function<bool()>& isCancelled) {
  const std::string baseUrl = copilotModelsBaseUrl(copilotToken, enterpriseDomain);
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Accept", "application/json"},
      {"Authorization", "Bearer " + copilotToken},
      {"X-GitHub-Api-Version", kGitHubCopilotApiVersion},
  };
  for (const auto& header : copilotHeaders()) headers.push_back(header);

  JsonPostResult response;
  for (int attempt = 0; attempt < (allowRetry ? 3 : 1); ++attempt) {
    response = githubGetJson(baseUrl + "/models", headers, 5000, isCancelled);
    if (response.error.empty() && response.status != 429) break;
    if (attempt >= 2 || !allowRetry) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(500 * (1 << attempt)));
  }
  if (!response.error.empty()) {
    if (error) *error = "Copilot models request failed: " + response.error;
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) {
      *error = "Copilot models request failed: " + std::to_string(response.status) + " " +
               trim(response.body);
    }
    return false;
  }
  if (!response.hasJson || !response.json.isObject()) {
    if (error) *error = "Invalid Copilot models response";
    return false;
  }
  const Json* data = response.json.find("data");
  if (!data || !data->isArray()) {
    if (error) *error = "Invalid Copilot models response";
    return false;
  }
  struct ModelInfo {
    std::string id;
    std::string type;
    bool pickerEnabled = false;
    std::string policyState;
  };
  std::vector<ModelInfo> accountModels;
  for (const auto& item : data->asArray()) {
    if (!item.isObject()) continue;
    const std::string id = item.stringOr("id");
    if (id.empty()) continue;
    const Json* capabilities = item.find("capabilities");
    if (capabilities && capabilities->isObject()) {
      const Json* supports = capabilities->find("supports");
      if (supports && supports->isObject()) {
        const Json* toolCalls = supports->find("tool_calls");
        if (toolCalls && toolCalls->isBool() && !toolCalls->asBool()) continue;
      }
    }
    ModelInfo info;
    info.id = id;
    if (capabilities && capabilities->isObject()) info.type = capabilities->stringOr("type");
    const Json* picker = item.find("model_picker_enabled");
    info.pickerEnabled = picker && picker->isBool() && picker->asBool();
    const Json* policy = item.find("policy");
    if (policy && policy->isObject()) info.policyState = policy->stringOr("state");
    accountModels.push_back(std::move(info));
  }
  std::vector<std::string> pickerIds;
  std::vector<std::string> classifiers;
  for (const auto& model : accountModels) {
    if (model.type == "decisions" && model.policyState != "disabled") {
      classifiers.push_back(model.id);
    }
    if (model.pickerEnabled && model.policyState != "disabled") pickerIds.push_back(model.id);
  }
  const bool allowPolicyFallback =
      baseUrl == "https://api.individual.githubcopilot.com";
  const bool usePolicyFallback = allowPolicyFallback && pickerIds.empty();
  std::vector<std::string> available;
  if (!pickerIds.empty() || !allowPolicyFallback) {
    available = pickerIds;
  } else {
    for (const auto& model : accountModels) {
      if (model.policyState == "enabled") available.push_back(model.id);
    }
  }
  std::vector<std::string> policies;
  for (const auto& model : accountModels) {
    if (model.policyState != "unconfigured") continue;
    if (!(model.pickerEnabled || usePolicyFallback)) continue;
    policies.push_back(model.id);
  }
  if (availableModelIds) *availableModelIds = std::move(available);
  if (classifierModelIds) *classifierModelIds = std::move(classifiers);
  if (policyModelIds) *policyModelIds = std::move(policies);
  return true;
}

bool refreshGitHubCopilotAccessToken(const std::string& refreshToken,
                                     const std::string& enterpriseDomain,
                                     const std::function<bool()>& isCancelled,
                                     Json* credential, std::string* error) {
  const std::string domain = enterpriseDomain.empty() ? "github.com" : enterpriseDomain;
  const GitHubUrls urls = githubUrls(domain);
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Accept", "application/json"},
      {"Authorization", "Bearer " + refreshToken},
  };
  for (const auto& header : copilotHeaders()) headers.push_back(header);
  JsonPostResult response = githubGetJson(urls.copilotToken, headers, 30000, isCancelled);
  if (!response.error.empty()) {
    if (error) *error = "Copilot token request failed: " + response.error;
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) {
      *error = "Copilot token request failed: " + std::to_string(response.status) + " " +
               trim(response.body);
    }
    return false;
  }
  if (!response.hasJson || !response.json.isObject()) {
    if (error) *error = "Invalid Copilot token response";
    return false;
  }
  const std::string copilotToken = response.json.stringOr("token");
  const Json* expiresAt = response.json.find("expires_at");
  if (copilotToken.empty() || !expiresAt || !expiresAt->isNumber()) {
    if (error) *error = "Invalid Copilot token response fields";
    return false;
  }
  Json out = Json::object();
  out.set("type", "oauth");
  out.set("refresh", refreshToken);
  out.set("access", copilotToken);
  out.set("expires", static_cast<int64_t>(expiresAt->asDouble() * 1000.0) - 5 * 60 * 1000);
  if (!enterpriseDomain.empty()) out.set("enterpriseUrl", enterpriseDomain);
  *credential = std::move(out);
  return true;
}

bool refreshGitHubCopilot(const Json& current, Json* updated, std::string* error) {
  std::string parseError;
  auto credential = Credential::fromJson(current, &parseError);
  if (!credential || !credential->isOAuth()) {
    if (error) *error = "Stored GitHub Copilot OAuth credential is invalid";
    return false;
  }
  std::string enterpriseDomain;
  const Json* enterprise = current.find("enterpriseUrl");
  if (enterprise && enterprise->isString() && !enterprise->asString().empty()) {
    std::string domainError;
    if (!normalizeGitHubDomain(enterprise->asString(), &enterpriseDomain, &domainError)) {
      if (error) *error = domainError;
      return false;
    }
  }
  Json refreshed;
  if (!refreshGitHubCopilotAccessToken(credential->refresh, enterpriseDomain, {},
                                       &refreshed, error)) {
    return false;
  }
  std::vector<std::string> available;
  std::vector<std::string> classifiers;
  std::vector<std::string> policies;
  if (!fetchCopilotModels(refreshed.stringOr("access"), enterpriseDomain, false, &available,
                          &classifiers, &policies, error, {})) {
    return false;
  }
  refreshed.set("availableModelIds", stringArrayJson(available));
  refreshed.set("availableClassifierModelIds", stringArrayJson(classifiers));
  *updated = std::move(refreshed);
  return true;
}

bool enableCopilotModel(const std::string& copilotToken, const std::string& modelId,
                        const std::string& enterpriseDomain,
                        const std::function<bool()>& isCancelled, std::string* error) {
  const std::string baseUrl = copilotModelsBaseUrl(copilotToken, enterpriseDomain);
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/json"},
      {"Accept", "application/json"},
      {"Authorization", "Bearer " + copilotToken},
      {"openai-intent", "chat-policy"},
      {"x-interaction-type", "chat-policy"},
  };
  for (const auto& header : copilotHeaders()) headers.push_back(header);
  Json body = Json::object();
  body.set("state", "enabled");
  PreparedRequest request;
  request.url = baseUrl + "/models/" + modelId + "/policy";
  request.headers = headers;
  request.body = body.dump();
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = 5000;
  options.isCancelled = isCancelled;
  HttpResult result = client.post(request, options);
  if (!result.error.empty()) {
    if (error) *error = result.error;
    return false;
  }
  if (result.status == 429) {
    if (error) *error = "429 rate limited enabling model " + modelId;
    return false;
  }
  if (result.status < 200 || result.status >= 300) {
    if (error) *error = "failed to enable model " + modelId + ": HTTP " +
                        std::to_string(result.status);
    return false;
  }
  return true;
}

bool loginGitHubCopilot(const OAuthLoginInteraction& interaction, Json* credential,
                        std::string* error) {
  OAuthPrompt domainPrompt;
  domainPrompt.type = OAuthPrompt::Type::Text;
  domainPrompt.message = "GitHub Enterprise URL/domain (blank for github.com)";
  domainPrompt.placeholder = "company.ghe.com";
  std::string domainInput;
  if (!interaction.prompt(domainPrompt,
                          [&]() { return interaction.isCancelled && interaction.isCancelled(); },
                          &domainInput, error)) {
    if (error && error->empty()) *error = "Login cancelled";
    return false;
  }
  if (interaction.isCancelled && interaction.isCancelled()) {
    if (error) *error = "Login cancelled";
    return false;
  }
  if (!trim(domainInput).empty()) {
    std::string domain;
    std::string domainError;
    if (!normalizeGitHubDomain(domainInput, &domain, &domainError)) {
      if (error) *error = domainError;
      return false;
    }
  }
  const std::string trimmedInput = trim(domainInput);
  std::string enterpriseDomain;
  if (!trimmedInput.empty() &&
      !normalizeGitHubDomain(domainInput, &enterpriseDomain, error)) {
    return false;
  }
  const std::string domain = enterpriseDomain.empty() ? "github.com" : enterpriseDomain;
  const GitHubUrls urls = githubUrls(domain);

  std::vector<std::pair<std::string, std::string>> deviceHeaders = {
      {"Accept", "application/json"},
      {"Content-Type", "application/x-www-form-urlencoded"},
      {"User-Agent", "GitHubCopilotChat/0.35.0"},
  };
  const std::vector<std::pair<std::string, std::string>> deviceForm = {
      {"client_id", kGitHubCopilotClientId},
      {"scope", "read:user"},
  };
  JsonPostResult deviceResponse =
      githubPostForm(urls.deviceCode, deviceForm, deviceHeaders, 30000,
                     interaction.isCancelled);
  if (!deviceResponse.error.empty()) {
    if (error) *error = "Device code request failed: " + deviceResponse.error;
    return false;
  }
  if (deviceResponse.status < 200 || deviceResponse.status >= 300) {
    if (error) {
      *error = "Device code request failed: " + std::to_string(deviceResponse.status) + " " +
               trim(deviceResponse.body);
    }
    return false;
  }
  if (!deviceResponse.hasJson || !deviceResponse.json.isObject()) {
    if (error) *error = "Invalid device code response";
    return false;
  }
  const std::string deviceCode = deviceResponse.json.stringOr("device_code");
  const std::string userCode = deviceResponse.json.stringOr("user_code");
  const std::string verificationUri = deviceResponse.json.stringOr("verification_uri");
  int intervalSeconds = 5;
  if (const Json* interval = deviceResponse.json.find("interval"); interval && interval->isNumber()) {
    intervalSeconds = static_cast<int>(interval->asDouble());
  } else if (interval) {
    if (error) *error = "Invalid device code response fields";
    return false;
  }
  const Json* expiresIn = deviceResponse.json.find("expires_in");
  if (deviceCode.empty() || userCode.empty() || verificationUri.empty() || !expiresIn ||
      !expiresIn->isNumber()) {
    if (error) *error = "Invalid device code response fields";
    return false;
  }
  if (!isTrustedHttpUrl(verificationUri)) {
    if (error) *error = "Untrusted verification_uri in device code response";
    return false;
  }
  const int expiresInSeconds = static_cast<int>(expiresIn->asDouble());

  OAuthNotify deviceEvent;
  deviceEvent.type = OAuthNotify::Type::DeviceCode;
  deviceEvent.userCode = userCode;
  deviceEvent.verificationUri = verificationUri;
  deviceEvent.intervalSeconds = intervalSeconds;
  deviceEvent.expiresInSeconds = expiresInSeconds;
  deviceEvent.openBrowserOnConfirm = true;
  deviceEvent.copyCodeOnConfirm = true;
  if (interaction.notify) interaction.notify(deviceEvent);

  OAuthDevicePollOptions pollOptions;
  pollOptions.intervalMs = std::max(1, intervalSeconds) * 1000;
  pollOptions.expiresInMs = expiresInSeconds * 1000;
  pollOptions.waitBeforeFirstPoll = true;
  pollOptions.isCancelled = interaction.isCancelled;
  std::string githubAccessToken;
  const bool polled = pi::ai::pollOAuthDeviceCode(
      [&]() -> OAuthDevicePollResult {
        OAuthDevicePollResult result;
        const std::vector<std::pair<std::string, std::string>> pollForm = {
            {"client_id", kGitHubCopilotClientId},
            {"device_code", deviceCode},
            {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
        };
        JsonPostResult response =
            githubPostForm(urls.accessToken, pollForm, deviceHeaders, 30000,
                           interaction.isCancelled);
        if (!response.error.empty()) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = response.error;
          return result;
        }
        if (response.status == 429 || response.status == 503) {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        if (!response.hasJson || !response.json.isObject()) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Invalid device token response";
          return result;
        }
        const std::string token = response.json.stringOr("access_token");
        if (!token.empty()) {
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = token;
          return result;
        }
        const std::string errorCode = response.json.stringOr("error");
        if (!errorCode.empty()) {
          if (errorCode == "authorization_pending") {
            result.status = OAuthDevicePollResult::Status::Pending;
            return result;
          }
          if (errorCode == "slow_down") {
            result.status = OAuthDevicePollResult::Status::SlowDown;
            if (const Json* interval = response.json.find("interval");
                interval && interval->isNumber()) {
              result.intervalSeconds = static_cast<int>(interval->asDouble());
            }
            return result;
          }
          const std::string description = response.json.stringOr("error_description");
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Device flow failed: " + errorCode +
                         (description.empty() ? "" : ": " + description);
          return result;
        }
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = "Invalid device token response";
        return result;
      },
      pollOptions, &githubAccessToken, error);
  if (!polled) {
    if (error && error->empty()) *error = "Device flow failed";
    return false;
  }

  Json credentials;
  if (!refreshGitHubCopilotAccessToken(githubAccessToken, enterpriseDomain,
                                       interaction.isCancelled, &credentials, error)) {
    return false;
  }
  std::vector<std::string> available;
  std::vector<std::string> classifiers;
  std::vector<std::string> policies;
  if (!fetchCopilotModels(credentials.stringOr("access"), enterpriseDomain, true, &available,
                          &classifiers, &policies, error, interaction.isCancelled)) {
    return false;
  }
  std::vector<std::string> enabledModelIds;
  if (!policies.empty()) {
    OAuthNotify progress;
    progress.type = OAuthNotify::Type::Progress;
    progress.message = "Enabling models...";
    if (interaction.notify) interaction.notify(progress);
    for (const auto& modelId : policies) {
      std::string enableError;
      if (enableCopilotModel(credentials.stringOr("access"), modelId, enterpriseDomain,
                             interaction.isCancelled, &enableError)) {
        enabledModelIds.push_back(modelId);
      } else if (interaction.isCancelled && interaction.isCancelled()) {
        if (error) *error = "Login cancelled";
        return false;
      } else {
        // Best effort: stop the batch on rate limiting, otherwise ignore.
        if (enableError.find("429") != std::string::npos) break;
      }
    }
  }
  for (const auto& id : enabledModelIds) {
    if (std::find(available.begin(), available.end(), id) == available.end()) {
      available.push_back(id);
    }
  }
  credentials.set("availableModelIds", stringArrayJson(available));
  credentials.set("availableClassifierModelIds", stringArrayJson(classifiers));
  *credential = std::move(credentials);
  return true;
}

void applyGitHubCopilotAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (!access || !access->isString()) return;
  provider->apiKey = access->asString();
  std::string enterpriseDomain;
  const Json* enterprise = credential.find("enterpriseUrl");
  if (enterprise && enterprise->isString() && !enterprise->asString().empty()) {
    std::string domainError;
    normalizeGitHubDomain(enterprise->asString(), &enterpriseDomain, &domainError);
  }
  provider->baseUrl = copilotBaseUrlFromToken(provider->apiKey, enterpriseDomain);
}


// ---------------------------------------------------------------------------
// Google AI Ultra plan — provider "google-ai-ultra" (DPoP + ES256)
// ---------------------------------------------------------------------------

constexpr const char* kGoogleAuthorizeUrl = "https://accounts.google.com/o/oauth2/v2/auth";
constexpr const char* kGoogleTokenUrl = "https://oauth2.googleapis.com/token";
constexpr const char* kGoogleQuotaScope =
    "https://www.googleapis.com/auth/generative-language.peruserquota";
constexpr const char* kGoogleScopes =
    "openid email profile https://www.googleapis.com/auth/generative-language.peruserquota";
constexpr const char* kGoogleCallbackPath = "/oauth2callback";
constexpr const char* kGoogleUnpaidServicesUrl =
    "https://ai.google.dev/gemini-api/terms#unpaid-services";
constexpr const char* kGoogleSignInAgain =
    "Your Google AI Ultra plan sign-in is no longer valid. Please sign in again.";
constexpr int kGoogleCallbackTimeoutMs = 10 * 60 * 1000;

bool googleClient(std::string* clientId, std::string* clientSecret, std::string* error) {
  *clientId = envValue("PI_CPP_GOOGLE_AI_ULTRA_CLIENT_ID");
  *clientSecret = envValue("PI_CPP_GOOGLE_AI_ULTRA_CLIENT_SECRET");
  if (trim(*clientId).empty() || trim(*clientSecret).empty()) {
    if (error) {
      *error =
          "Google AI Ultra OAuth client is not configured. Set "
          "PI_CPP_GOOGLE_AI_ULTRA_CLIENT_ID and PI_CPP_GOOGLE_AI_ULTRA_CLIENT_SECRET.";
    }
    return false;
  }
  return true;
}

bool jsonToDpopKey(const Json& jwk, pi::ai::P256KeyPair* key, std::string* error) {
  if (!jwk.isObject()) {
    if (error) *error = "DPoP key must be an object";
    return false;
  }
  const std::string kty = jwk.stringOr("kty");
  const std::string crv = jwk.stringOr("crv");
  const std::string x = jwk.stringOr("x");
  const std::string y = jwk.stringOr("y");
  const std::string d = jwk.stringOr("d");
  if (kty != "EC" || crv != "P-256" || x.empty() || y.empty() || d.empty()) {
    if (error) *error = "DPoP key is missing required P-256 fields";
    return false;
  }
  auto decodeField = [&](const std::string& value, std::array<uint8_t, 32>* out) {
    std::vector<uint8_t> bytes;
    if (!pi::ai::base64UrlDecode(value, &bytes) || bytes.size() != 32) return false;
    std::copy(bytes.begin(), bytes.end(), out->begin());
    return true;
  };
  if (!decodeField(x, &key->x) || !decodeField(y, &key->y) ||
      !decodeField(d, &key->privateKey)) {
    if (error) *error = "DPoP key contains invalid P-256 fields";
    return false;
  }
  return true;
}

Json dpopKeyToJson(const pi::ai::P256KeyPair& key) {
  Json jwk = Json::object();
  jwk.set("kty", "EC");
  jwk.set("crv", "P-256");
  jwk.set("x", pi::ai::base64UrlEncode(key.x.data(), key.x.size()));
  jwk.set("y", pi::ai::base64UrlEncode(key.y.data(), key.y.size()));
  jwk.set("d", pi::ai::base64UrlEncode(key.privateKey.data(), key.privateKey.size()));
  return jwk;
}

bool createDpopProof(const pi::ai::P256KeyPair& key, const std::string& jti,
                     const std::optional<std::string>& nonce,
                     const std::optional<int64_t>& iatOverride, const std::string& tokenUrl,
                     std::string* proof, std::string* error) {
  Json header = Json::object();
  header.set("typ", "dpop+jwt");
  header.set("alg", "ES256");
  Json publicJwk = Json::object();
  publicJwk.set("kty", "EC");
  publicJwk.set("crv", "P-256");
  publicJwk.set("x", pi::ai::base64UrlEncode(key.x.data(), key.x.size()));
  publicJwk.set("y", pi::ai::base64UrlEncode(key.y.data(), key.y.size()));
  header.set("jwk", std::move(publicJwk));

  const int64_t nowSeconds = currentTimeMs() / 1000;
  Json payload = Json::object();
  payload.set("jti", jti);
  if (nonce && !nonce->empty()) payload.set("nonce", *nonce);
  payload.set("htm", "POST");
  payload.set("htu", tokenUrl);
  payload.set("iat", iatOverride ? *iatOverride : nowSeconds);

  const std::string headerJson = header.dump();
  const std::string payloadJson = payload.dump();
  const std::string headerEncoded = pi::ai::base64UrlEncode(headerJson);
  const std::string payloadEncoded = pi::ai::base64UrlEncode(payloadJson);
  const std::string signingInput = headerEncoded + "." + payloadEncoded;
  std::array<uint8_t, 64> signature{};
  std::string signError;
  if (!pi::ai::p256Sign(key.privateKey,
                        reinterpret_cast<const uint8_t*>(signingInput.data()),
                        signingInput.size(), &signature, &signError)) {
    if (error) *error = "Failed to create DPoP proof: " + signError;
    return false;
  }
  *proof = signingInput + "." +
           pi::ai::base64UrlEncode(signature.data(), signature.size());
  return true;
}

int64_t daysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2 ? 1 : 0;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const unsigned doy = (153 * (month + (month > 2 ? static_cast<unsigned>(-3) : 9)) + 2) / 5 +
                       day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

std::optional<int64_t> parseHttpDateSeconds(const std::string& header) {
  // IMF-fixdate: "Wed, 25 Nov 2026 12:00:00 GMT"
  std::string text = trim(header);
  const size_t comma = text.find(',');
  if (comma == std::string::npos) return std::nullopt;
  text = trim(text.substr(comma + 1));
  int day = 0;
  int year = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  char monthName[16] = {0};
  char zone[16] = {0};
  if (std::sscanf(text.c_str(), "%d %15s %d %d:%d:%d %15s", &day, monthName, &year, &hour,
                  &minute, &second, zone) != 7) {
    return std::nullopt;
  }
  static const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int month = 0;
  for (int i = 0; i < 12; ++i) {
    if (std::strcmp(monthName, months[i]) == 0) {
      month = i + 1;
      break;
    }
  }
  if (month == 0) return std::nullopt;
  const int64_t days = daysFromCivil(year, static_cast<unsigned>(month),
                                     static_cast<unsigned>(day));
  return days * 86400 + hour * 3600 + minute * 60 + second;
}

struct GoogleTokenResponse {
  long status = 0;
  Json body = Json::object();
  std::string text;
  std::string nonce;
  std::optional<int64_t> serverTime;
  std::string transportError;

  std::string errorCode() const { return body.isObject() ? body.stringOr("error") : std::string(); }
  std::string errorDescription() const {
    return body.isObject() ? body.stringOr("error_description") : std::string();
  }
};

GoogleTokenResponse googlePostToken(const std::string& clientId, const std::string& clientSecret,
                                    const std::vector<std::pair<std::string, std::string>>& params,
                                    const std::string& dpopProof, const std::string& tokenUrl,
                                    const std::function<bool()>& isCancelled) {
  GoogleTokenResponse out;
  std::vector<std::pair<std::string, std::string>> form = params;
  form.emplace_back("client_id", clientId);
  form.emplace_back("client_secret", clientSecret);
  PreparedRequest request;
  request.url = tokenUrl;
  request.headers = {
      {"Content-Type", "application/x-www-form-urlencoded"},
      {"Accept", "application/json"},
      {"DPoP", dpopProof},
  };
  request.body = pi::ai::formUrlEncode(form);
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = 30000;
  options.connectTimeoutMs = 15000;
  options.isCancelled = isCancelled;
  HttpResult result = client.post(request, options);
  out.status = result.status;
  out.transportError = result.error;
  out.text = result.body;
  for (const auto& header : result.headers) {
    if (header.first == "dpop-nonce") out.nonce = header.second;
    if (header.first == "date") {
      const auto parsed = parseHttpDateSeconds(header.second);
      if (parsed) out.serverTime = *parsed;
    }
  }
  std::string parseError;
  Json parsed = Json::parse(result.body, &parseError);
  if (parseError.empty() && parsed.isObject()) {
    out.body = std::move(parsed);
  } else {
    out.body = Json::object();
    out.body.set("error", "HTTP " + std::to_string(result.status));
    out.body.set("error_description", result.body);
  }
  return out;
}

std::string describeGoogleTokenError(const std::string& prefix,
                                     const GoogleTokenResponse& response) {
  std::string message = prefix + ": " + std::to_string(response.status);
  const std::string code = response.errorCode();
  const std::string description = response.errorDescription();
  if (!code.empty()) message += " " + code;
  if (!description.empty()) message += " " + description;
  return trim(message);
}

bool verifyGoogleIdToken(const std::string& idToken, const std::string& expectedNonce,
                         const std::string& clientId, std::string* error) {
  if (trim(idToken).empty()) {
    if (error) *error = "Google sign-in returned no ID token";
    return false;
  }
  const size_t first = idToken.find('.');
  if (first == std::string::npos) {
    if (error) *error = "Google sign-in returned an ID token that failed validation";
    return false;
  }
  const size_t second = idToken.find('.', first + 1);
  if (second == std::string::npos) {
    if (error) *error = "Google sign-in returned an ID token that failed validation";
    return false;
  }
  std::vector<uint8_t> decoded;
  if (!pi::ai::base64UrlDecode(idToken.substr(first + 1, second - first - 1), &decoded)) {
    if (error) *error = "Google sign-in returned an ID token that failed validation";
    return false;
  }
  std::string parseError;
  Json claims = Json::parse(std::string(decoded.begin(), decoded.end()), &parseError);
  if (!parseError.empty() || !claims.isObject()) {
    if (error) *error = "Google sign-in returned an ID token that failed validation";
    return false;
  }
  const std::string issuer = claims.stringOr("iss");
  const bool issuerOk = issuer == "https://accounts.google.com" || issuer == "accounts.google.com";
  const std::string audience = claims.stringOr("aud");
  const std::string nonce = claims.stringOr("nonce");
  const Json* exp = claims.find("exp");
  const bool notExpired = exp && exp->isNumber() &&
                          exp->asDouble() * 1000.0 > static_cast<double>(currentTimeMs() - 60000);
  if (!issuerOk || audience != clientId || nonce != expectedNonce || !notExpired) {
    if (error) *error = "Google sign-in returned an ID token that failed validation";
    return false;
  }
  return true;
}

bool exchangeGoogleCode(const std::string& clientId, const std::string& clientSecret,
                        const std::string& tokenUrl, const std::string& code,
                        const std::string& verifier, const std::string& nonce,
                        const std::string& redirectUri, const pi::ai::P256KeyPair& dpopKey,
                        const std::function<bool()>& isCancelled, Json* credential,
                        std::string* error) {
  const auto digest = pi::ai::sha256(reinterpret_cast<const uint8_t*>(code.data()), code.size());
  const std::string jti = pi::ai::base64UrlEncode(digest.data(), digest.size());
  std::string proof;
  if (!createDpopProof(dpopKey, jti, std::nullopt, std::nullopt, tokenUrl, &proof, error)) {
    return false;
  }
  const std::vector<std::pair<std::string, std::string>> params = {
      {"grant_type", "authorization_code"},
      {"code", code},
      {"code_verifier", verifier},
      {"redirect_uri", redirectUri},
  };
  GoogleTokenResponse response =
      googlePostToken(clientId, clientSecret, params, proof, tokenUrl, isCancelled);
  if (!response.transportError.empty()) {
    if (error) *error = "Google sign-in request failed: " + response.transportError;
    return false;
  }
  const std::string access = response.body.isObject() ? response.body.stringOr("access_token") : "";
  const std::string refresh = response.body.isObject() ? response.body.stringOr("refresh_token") : "";
  if (response.status != 200 || access.empty() || refresh.empty()) {
    if (error) *error = describeGoogleTokenError("Google sign-in failed", response);
    return false;
  }
  const std::string scope = response.body.stringOr("scope");
  bool hasScope = false;
  for (const auto& part : splitScopes(scope)) {
    if (part == kGoogleQuotaScope) {
      hasScope = true;
      break;
    }
  }
  if (!hasScope) {
    if (error) *error = "Google did not grant access to the Google AI Ultra plan. Try signing in again.";
    return false;
  }
  std::string idError;
  if (!verifyGoogleIdToken(response.body.stringOr("id_token"), nonce, clientId, &idError)) {
    if (error) *error = idError;
    return false;
  }
  int64_t expiresIn = 3599;
  if (const Json* node = response.body.find("expires_in"); node && node->isNumber()) {
    expiresIn = static_cast<int64_t>(node->asDouble());
  }
  Json out = Json::object();
  out.set("type", "oauth");
  out.set("access", access);
  out.set("refresh", refresh);
  out.set("expires", currentTimeMs() + expiresIn * 1000);
  out.set("dpopKey", dpopKeyToJson(dpopKey));
  *credential = std::move(out);
  return true;
}

bool loginGoogleAiUltra(const OAuthLoginInteraction& interaction, Json* credential,
                        std::string* error) {
  std::string clientId;
  std::string clientSecret;
  if (!googleClient(&clientId, &clientSecret, error)) return false;
  const std::string authorizeUrl =
      envOr("PI_CPP_OAUTH_GOOGLE_AUTHORIZE_URL", kGoogleAuthorizeUrl);
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_GOOGLE_TOKEN_URL", kGoogleTokenUrl);

  const PkcePair pkce = pi::ai::generatePkce();
  const std::string state = pi::ai::randomBase64Url(32);
  const std::string nonce = pi::ai::randomBase64Url(32);
  pi::ai::P256KeyPair dpopKey;
  std::string keyError;
  if (!pi::ai::generateP256KeyPair(&dpopKey, &keyError)) {
    if (error) *error = "Failed to create DPoP key: " + keyError;
    return false;
  }

  OAuthCallbackOptions callbackOptions;
  callbackOptions.providerName = "Google AI Ultra plan";
  callbackOptions.host = "127.0.0.1";
  callbackOptions.port = 0;
  callbackOptions.path = kGoogleCallbackPath;
  callbackOptions.state = state;
  callbackOptions.timeoutMs = kGoogleCallbackTimeoutMs;
  OAuthCallbackServer callback(callbackOptions);
  if (!callback.start(error)) return false;
  const std::string redirectUri = callback.redirectUri();

  std::vector<std::pair<std::string, std::string>> params = {
      {"client_id", clientId},
      {"redirect_uri", redirectUri},
      {"response_type", "code"},
      {"scope", kGoogleScopes},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
      {"state", state},
      {"nonce", nonce},
  };
  OAuthNotify authUrlEvent;
  authUrlEvent.type = OAuthNotify::Type::AuthUrl;
  authUrlEvent.url = authorizeUrl + "?" + pi::ai::formUrlEncode(params);
  if (interaction.notify) interaction.notify(authUrlEvent);

  OAuthNotify info;
  info.type = OAuthNotify::Type::Info;
  info.message =
      "Requests on the Google AI Ultra plan follow Google's Unpaid Services terms: Google may log "
      "and review prompts and responses.";
  info.links = {{kGoogleUnpaidServicesUrl, "Unpaid Services terms"}};
  if (interaction.notify) interaction.notify(info);

  auto manualParser = [&](const std::string& input, std::map<std::string, std::string>* parsed,
                          std::string* parseError) {
    // Upstream 1.12 shares `authorizationCodeFromRedirect` across flows: the
    // state check and provider-error text are identical to Radius and others.
    std::string code;
    if (!pi::ai::authorizationCodeFromRedirect(input, "Google AI Ultra plan", state, &code,
                                               parseError)) {
      return false;
    }
    std::map<std::string, std::string> values;
    values["code"] = code;
    if (!state.empty()) values["state"] = state;
    *parsed = std::move(values);
    return true;
  };
  ExternalLoginResult result = raceCallbackAndManual(
      interaction, &callback,
      "Continue with Google in your browser. If the browser is on another machine, paste the final "
      "URL from its address bar here:",
      redirectUri, manualParser);
  if (!result.ok) {
    if (error) *error = result.error;
    return false;
  }
  OAuthNotify progress;
  progress.type = OAuthNotify::Type::Progress;
  progress.message = "Finishing sign-in...";
  if (interaction.notify) interaction.notify(progress);

  std::string code = result.code;
  if (!result.callback) {
    const auto codeIt = result.params.find("code");
    code = codeIt == result.params.end() ? std::string() : codeIt->second;
  }
  if (code.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  return exchangeGoogleCode(clientId, clientSecret, tokenUrl, code, pkce.verifier, nonce,
                            redirectUri, dpopKey, interaction.isCancelled, credential, error);
}

bool refreshGoogleAiUltra(const Json& current, Json* updated, std::string* error) {
  std::string clientId;
  std::string clientSecret;
  if (!googleClient(&clientId, &clientSecret, error)) return false;
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_GOOGLE_TOKEN_URL", kGoogleTokenUrl);
  std::string parseError;
  auto credential = Credential::fromJson(current, &parseError);
  if (!credential || !credential->isOAuth()) {
    if (error) *error = "Stored Google AI Ultra OAuth credential is invalid";
    return false;
  }
  pi::ai::P256KeyPair dpopKey;
  const Json* keyJson = current.find("dpopKey");
  if (!keyJson || !jsonToDpopKey(*keyJson, &dpopKey, nullptr)) {
    if (error) *error = kGoogleSignInAgain;
    return false;
  }
  std::optional<std::string> proofNonce;
  if (const Json* existingNonce = current.find("dpopNonce");
      existingNonce && existingNonce->isString() && !existingNonce->asString().empty()) {
    proofNonce = existingNonce->asString();
  }
  std::optional<int64_t> proofIat;
  auto postRefresh = [&]() {
    const std::string proof = [&]() {
      std::string created;
      std::string proofError;
      createDpopProof(dpopKey, pi::ai::randomBase64Url(24), proofNonce, proofIat, tokenUrl,
                      &created, &proofError);
      return created;
    }();
    const std::vector<std::pair<std::string, std::string>> params = {
        {"grant_type", "refresh_token"},
        {"refresh_token", credential->refresh},
    };
    return googlePostToken(clientId, clientSecret, params, proof, tokenUrl, {});
  };
  GoogleTokenResponse response = postRefresh();
  for (int retry = 0; retry < 2; ++retry) {
    if (!response.transportError.empty()) break;
    if (response.errorCode() == "use_dpop_nonce" && !response.nonce.empty() &&
        (!proofNonce || *proofNonce != response.nonce)) {
      proofNonce = response.nonce;
    } else if (response.errorCode() == "invalid_dpop_proof" && !proofIat &&
               response.serverTime) {
      proofIat = *response.serverTime;
    } else {
      break;
    }
    response = postRefresh();
  }
  if (!response.transportError.empty()) {
    if (error) *error = "Google token refresh request failed: " + response.transportError;
    return false;
  }
  const std::string access = response.body.isObject() ? response.body.stringOr("access_token") : "";
  if (response.status != 200 || access.empty()) {
    if (response.errorCode() == "invalid_grant" ||
        response.errorCode() == "unauthorized_client") {
      if (error) *error = kGoogleSignInAgain;
      return false;
    }
    if (error) *error = describeGoogleTokenError("Google token refresh failed", response);
    return false;
  }
  int64_t expiresIn = 3599;
  if (const Json* node = response.body.find("expires_in"); node && node->isNumber()) {
    expiresIn = static_cast<int64_t>(node->asDouble());
  }
  Json out = current;
  out.set("access", access);
  out.set("expires", currentTimeMs() + expiresIn * 1000);
  std::string dpopNonce = response.nonce.empty()
                              ? (proofNonce ? *proofNonce : std::string())
                              : response.nonce;
  if (!dpopNonce.empty()) out.set("dpopNonce", dpopNonce);
  *updated = std::move(out);
  return true;
}

void applyGoogleAiUltraAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (!access || !access->isString()) return;
  const std::string bearer = "Bearer " + access->asString();
  for (auto& header : provider->headers) {
    if (header.first == "Authorization") {
      header.second = bearer;
      return;
    }
  }
  provider->headers.emplace_back("Authorization", bearer);
}

// ---------------------------------------------------------------------------
// Shared helpers for OpenRouter / Kimi / Meta / xAI / Radius OAuth flows
// ---------------------------------------------------------------------------

bool hasHeaderNamed(const std::vector<std::pair<std::string, std::string>>& headers,
                    const std::string& name) {
  std::string lowerName = name;
  std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  for (const auto& header : headers) {
    std::string item = header.first;
    std::transform(item.begin(), item.end(), item.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (item == lowerName) return true;
  }
  return false;
}

JsonPostResult parseJsonPostResult(const HttpResult& result) {
  JsonPostResult out;
  out.status = result.status;
  out.error = result.error;
  out.body = result.body;
  if (!result.body.empty()) {
    std::string parseError;
    Json parsed = Json::parse(result.body, &parseError);
    if (parseError.empty()) {
      out.json = std::move(parsed);
      out.hasJson = true;
    }
  }
  return out;
}

JsonPostResult postFormRequest(
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& form,
    const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs,
    const std::function<bool()>& isCancelled) {
  PreparedRequest request;
  request.url = url;
  request.headers = headers;
  if (!hasHeaderNamed(request.headers, "Accept")) {
    request.headers.emplace_back("Accept", "application/json");
  }
  if (!hasHeaderNamed(request.headers, "Content-Type")) {
    request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
  }
  request.body = pi::ai::formUrlEncode(form);
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 15000);
  options.isCancelled = isCancelled;
  return parseJsonPostResult(client.post(request, options));
}

JsonPostResult postJsonRequest(
    const std::string& url, const Json& payload,
    const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs,
    const std::function<bool()>& isCancelled) {
  PreparedRequest request;
  request.url = url;
  request.headers = headers;
  if (!hasHeaderNamed(request.headers, "Accept")) {
    request.headers.emplace_back("Accept", "application/json");
  }
  if (!hasHeaderNamed(request.headers, "Content-Type")) {
    request.headers.emplace_back("Content-Type", "application/json");
  }
  request.body = payload.dump();
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 15000);
  options.isCancelled = isCancelled;
  return parseJsonPostResult(client.post(request, options));
}

JsonPostResult getJsonRequest(
    const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs,
    const std::function<bool()>& isCancelled) {
  PreparedRequest request;
  request.url = url;
  request.headers = headers;
  if (!hasHeaderNamed(request.headers, "Accept")) {
    request.headers.emplace_back("Accept", "application/json");
  }
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min(timeoutMs, 15000);
  options.isCancelled = isCancelled;
  return parseJsonPostResult(client.get(request, options));
}

bool jsonPositiveNumber(const Json& object, const char* key, double* out) {
  if (!object.isObject()) return false;
  const Json* value = object.find(key);
  if (!value || !value->isNumber()) return false;
  const double number = value->asDouble();
  if (!std::isfinite(number) || number <= 0) return false;
  if (out) *out = number;
  return true;
}

bool trustedHttpUrlValue(const std::string& raw, bool requireHttps, std::string* out,
                         std::string* error,
                         const std::string& errorMessage = "Untrusted verification URI") {
  const std::string value = trim(raw);
  std::string lower = value;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const bool isHttps = lower.rfind("https://", 0) == 0;
  const bool isHttp = lower.rfind("http://", 0) == 0;
  if ((!isHttps && (requireHttps || !isHttp)) || value.find_first_of("\r\n\t ") != std::string::npos) {
    if (error) *error = errorMessage;
    return false;
  }
  const size_t schemeEnd = value.find("://") + 3;
  if (schemeEnd >= value.size()) {
    if (error) *error = errorMessage;
    return false;
  }
  const size_t slash = value.find_first_of("/?#", schemeEnd);
  const std::string host = slash == std::string::npos ? value.substr(schemeEnd)
                                                       : value.substr(schemeEnd, slash - schemeEnd);
  if (host.empty()) {
    if (error) *error = errorMessage;
    return false;
  }
  if (out) *out = value;
  return true;
}

// ---------------------------------------------------------------------------
// OpenRouter OAuth (PKCE, permanent user-controlled API key)
// ---------------------------------------------------------------------------

constexpr const char* kOpenRouterAuthorizeUrl = "https://openrouter.ai/auth";
constexpr const char* kOpenRouterTokenUrl = "https://openrouter.ai/api/v1/auth/keys";
constexpr int64_t kMaxSafeInteger = 9007199254740991LL;

std::string openRouterErrorDetail(const Json& body) {
  if (!body.isObject()) return {};
  if (const Json* value = body.find("error_description"); value && value->isString() &&
                                                              !value->asString().empty()) {
    return value->asString();
  }
  if (const Json* value = body.find("message"); value && value->isString() &&
                                                    !value->asString().empty()) {
    return value->asString();
  }
  if (const Json* value = body.find("error"); value) {
    if (value->isString() && !value->asString().empty()) return value->asString();
    if (value->isObject()) {
      const Json* message = value->find("message");
      if (message && message->isString() && !message->asString().empty()) {
        return message->asString();
      }
    }
  }
  return {};
}

bool exchangeOpenRouterCode(const std::string& code, const std::string& verifier,
                            const std::function<bool()>& isCancelled, Json* credential,
                            std::string* error) {
  if (isCancelled && isCancelled()) {
    if (error) *error = "Login cancelled";
    return false;
  }
  const std::string tokenUrl =
      envOr("PI_CPP_OAUTH_OPENROUTER_TOKEN_URL", kOpenRouterTokenUrl);
  Json payload = Json::object({{"code", code},
                               {"code_verifier", verifier},
                               {"code_challenge_method", "S256"}});
  JsonPostResult response =
      postJsonRequest(tokenUrl, payload,
                      {{"Accept", "application/json"},
                       {"Content-Type", "application/json"}},
                      30000, isCancelled);
  if (!response.error.empty()) {
    if (isCancelled && isCancelled()) {
      if (error) *error = "Login cancelled";
    } else if (error) {
      *error = "OpenRouter OAuth key exchange failed: " + response.error;
    }
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    const Json body = response.hasJson ? response.json : Json();
    const std::string detail = openRouterErrorDetail(body);
    if (error) {
      *error = "OpenRouter OAuth key exchange failed (HTTP " +
               std::to_string(response.status) + ")" + (detail.empty() ? "" : ": " + detail);
    }
    return false;
  }
  if (!response.hasJson) {
    if (error) *error = "OpenRouter OAuth returned invalid JSON";
    return false;
  }
  const Json& body = response.json;
  const std::string key = body.isObject() ? body.stringOr("key") : std::string();
  if (key.empty()) {
    if (error) *error = "OpenRouter OAuth response carries no \"key\"";
    return false;
  }
  Json out = Json::object();
  out.set("type", "oauth");
  out.set("access", key);
  out.set("refresh", "");
  out.set("expires", kMaxSafeInteger);
  if (credential) *credential = std::move(out);
  return true;
}

bool parseOpenRouterAuthorizationInput(const std::string& input,
                                       std::map<std::string, std::string>* params,
                                       std::string* error) {
  const std::string value = trim(input);
  if (value.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  std::map<std::string, std::string> parsed;
  if (value.find("://") != std::string::npos) {
    if (!pi::ai::oauthRedirectParams(value, &parsed, error)) return false;
  } else if (value.find("code=") != std::string::npos) {
    const std::string query = value.substr(value.find("code="));
    if (!pi::ai::oauthRedirectParams("http://localhost/?" + query, &parsed, error)) return false;
  } else {
    parsed["code"] = value;
    if (params) *params = std::move(parsed);
    return true;
  }
  const auto errorIt = parsed.find("error");
  if (errorIt != parsed.end() && !errorIt->second.empty()) {
    if (error) *error = "OpenRouter authorization failed: " + errorIt->second;
    return false;
  }
  const auto codeIt = parsed.find("code");
  if (codeIt == parsed.end() || codeIt->second.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  if (params) *params = std::move(parsed);
  return true;
}

bool loginOpenRouter(const OAuthLoginInteraction& interaction, Json* credential,
                     std::string* error) {
  const PkcePair pkce = pi::ai::generatePkce();
  const std::string callbackPath = "/oauth/callback/" + pi::ai::randomUuidV4();
  OAuthCallbackOptions callbackOptions;
  callbackOptions.providerName = "OpenRouter";
  callbackOptions.host = envOr("PI_OAUTH_CALLBACK_HOST", "127.0.0.1");
  callbackOptions.port = 0;
  callbackOptions.path = callbackPath;
  callbackOptions.timeoutMs = 300000;
  OAuthCallbackServer callback(callbackOptions);
  std::string startError;
  if (!callback.start(&startError)) {
    if (error) *error = startError.empty() ? "Could not start OpenRouter OAuth callback server"
                                           : startError;
    return false;
  }
  const std::string redirectUri = callback.redirectUri();
  const std::string authorizeBase =
      envOr("PI_CPP_OAUTH_OPENROUTER_AUTHORIZE_URL", kOpenRouterAuthorizeUrl);
  std::vector<std::pair<std::string, std::string>> params = {
      {"callback_url", redirectUri},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
  };
  const std::string authorizeUrl = authorizeBase + "?" + pi::ai::formUrlEncode(params);

  if (interaction.notify) {
    OAuthNotify progress;
    progress.type = OAuthNotify::Type::Progress;
    progress.message = "Listening for OpenRouter OAuth callback on " + redirectUri;
    interaction.notify(progress);
    OAuthNotify authUrl;
    authUrl.type = OAuthNotify::Type::AuthUrl;
    authUrl.url = authorizeUrl;
    authUrl.instructions =
        "Complete sign-in in your browser. If the browser is on another machine, paste the final "
        "redirect URL here.";
    interaction.notify(authUrl);
  }

  auto manualParser = [&](const std::string& input, std::map<std::string, std::string>* parsed,
                          std::string* parseError) {
    return parseOpenRouterAuthorizationInput(input, parsed, parseError);
  };
  ExternalLoginResult result = raceCallbackAndManual(
      interaction, &callback,
      "Complete sign-in in your browser, or paste the authorization code / redirect URL here:",
      redirectUri, manualParser);
  callback.close();
  if (!result.ok) {
    if (error) *error = result.error.empty() ? "Missing authorization code" : result.error;
    return false;
  }
  std::string code = result.code;
  if (code.empty()) {
    const auto codeIt = result.params.find("code");
    if (codeIt != result.params.end()) code = codeIt->second;
  }
  if (code.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  if (interaction.notify) {
    OAuthNotify progress;
    progress.type = OAuthNotify::Type::Progress;
    progress.message = "Exchanging authorization code for an API key...";
    interaction.notify(progress);
  }
  return exchangeOpenRouterCode(code, pkce.verifier, interaction.isCancelled, credential,
                                error);
}

bool refreshOpenRouter(const Json& current, Json* updated, std::string* error) {
  if (!current.isObject()) {
    if (error) *error = "Stored OpenRouter OAuth credential is invalid";
    return false;
  }
  if (updated) *updated = current;
  return true;
}

void applyOpenRouterAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (access && access->isString()) provider->apiKey = access->asString();
}

// ---------------------------------------------------------------------------
// Kimi Code (subscription) OAuth — device authorization grant
// ---------------------------------------------------------------------------

constexpr const char* kKimiCodingClientId = "17e5f671-d194-4dfb-9706-5516cb48c098";
constexpr const char* kKimiCodingDefaultOAuthHost = "https://auth.kimi.com";

std::string kimiOAuthHost() {
  std::string host = envValue("PI_CPP_OAUTH_KIMI_HOST");
  if (host.empty()) host = envValue("KIMI_CODE_OAUTH_HOST");
  if (host.empty()) host = envValue("KIMI_OAUTH_HOST");
  if (host.empty()) host = kKimiCodingDefaultOAuthHost;
  while (!host.empty() && host.back() == '/') host.pop_back();
  return host;
}

bool parseKimiTokenResponse(const Json& json, const std::string& operation,
                            Json* credential, std::string* error) {
  const Json& body = json.isObject() ? json : Json();
  const std::string access = body.stringOr("access_token");
  const std::string refresh = body.stringOr("refresh_token");
  double expiresIn = 0;
  if (access.empty() || refresh.empty() || !jsonPositiveNumber(body, "expires_in", &expiresIn)) {
    if (error) {
      *error = "Kimi Code token " + operation + " response missing fields: " +
               (json.isNull() ? std::string("null") : json.dump());
    }
    return false;
  }
  if (credential) {
    Json out = Json::object();
    out.set("type", "oauth");
    out.set("access", access);
    out.set("refresh", refresh);
    out.set("expires",
            currentTimeMs() + static_cast<int64_t>(expiresIn * 1000.0));
    *credential = std::move(out);
  }
  return true;
}

bool loginKimiCoding(const OAuthLoginInteraction& interaction, Json* credential,
                     std::string* error) {
  const std::string host = kimiOAuthHost();
  JsonPostResult authResponse =
      postFormRequest(host + "/api/oauth/device_authorization",
                      {{"client_id", kKimiCodingClientId}}, {}, 30000,
                      interaction.isCancelled);
  if (!authResponse.error.empty()) {
    if (error) *error = "Kimi Code device authorization request failed: " + authResponse.error;
    return false;
  }
  if (authResponse.status < 200 || authResponse.status >= 300) {
    const std::string body = trim(authResponse.body);
    if (error) {
      *error = "Kimi Code device authorization failed with status " +
               std::to_string(authResponse.status) + (body.empty() ? "" : ": " + body);
    }
    return false;
  }
  const Json deviceJson = authResponse.hasJson ? authResponse.json : Json();
  const std::string deviceCode = deviceJson.isObject() ? deviceJson.stringOr("device_code")
                                                       : std::string();
  const std::string userCode = deviceJson.isObject() ? deviceJson.stringOr("user_code")
                                                     : std::string();
  std::string verificationUri;
  std::string verificationUriComplete;
  std::string urlError;
  const bool hasVerificationUri =
      deviceJson.isObject() && deviceJson.find("verification_uri") &&
      deviceJson.find("verification_uri")->isString() &&
      trustedHttpUrlValue(deviceJson.find("verification_uri")->asString(), false,
                          &verificationUri, &urlError);
  const bool hasComplete =
      deviceJson.isObject() && deviceJson.find("verification_uri_complete") &&
      deviceJson.find("verification_uri_complete")->isString() &&
      trustedHttpUrlValue(deviceJson.find("verification_uri_complete")->asString(), false,
                          &verificationUriComplete, &urlError);
  if (deviceCode.empty() || userCode.empty() || !hasVerificationUri || !hasComplete) {
    if (error) {
      *error = "Invalid Kimi Code device authorization response: " +
               (authResponse.hasJson ? deviceJson.dump() : std::string("null"));
    }
    return false;
  }
  double intervalSeconds = 5;
  double expiresInSeconds = 900;
  double parsedNumber = 0;
  if (jsonPositiveNumber(deviceJson, "interval", &parsedNumber)) intervalSeconds = parsedNumber;
  parsedNumber = 0;
  if (jsonPositiveNumber(deviceJson, "expires_in", &parsedNumber)) {
    expiresInSeconds = parsedNumber;
  }
  OAuthNotify deviceEvent;
  deviceEvent.type = OAuthNotify::Type::DeviceCode;
  deviceEvent.userCode = userCode;
  deviceEvent.verificationUri = verificationUriComplete;
  deviceEvent.intervalSeconds = static_cast<int>(intervalSeconds);
  deviceEvent.expiresInSeconds = static_cast<int>(expiresInSeconds);
  if (interaction.notify) interaction.notify(deviceEvent);

  pi::ai::OAuthDevicePollOptions pollOptions;
  pollOptions.intervalMs =
      std::max(1000, static_cast<int>(intervalSeconds * 1000.0));
  pollOptions.expiresInMs = static_cast<int>(expiresInSeconds * 1000.0);
  pollOptions.waitBeforeFirstPoll = true;
  pollOptions.isCancelled = interaction.isCancelled;
  std::string polledValue;
  std::string pollError;
  const bool polled = pi::ai::pollOAuthDeviceCode(
      [&]() -> OAuthDevicePollResult {
        OAuthDevicePollResult result;
        JsonPostResult response =
            postFormRequest(host + "/api/oauth/token",
                            {{"client_id", kKimiCodingClientId},
                             {"device_code", deviceCode},
                             {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}},
                            {}, 30000, interaction.isCancelled);
        if (!response.error.empty()) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Kimi Code device token request failed: " + response.error;
          return result;
        }
        if (response.status >= 500) {
          const std::string body = trim(response.body);
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Kimi Code device token request failed with status " +
                         std::to_string(response.status) + (body.empty() ? "" : ": " + body);
          return result;
        }
        const Json body = response.hasJson ? response.json : Json();
        if (response.status >= 200 && response.status < 300 && body.isObject() &&
            body.stringOr("access_token").size() > 0) {
          Json parsedCredential;
          std::string parseError;
          if (!parseKimiTokenResponse(body, "poll", &parsedCredential, &parseError)) {
            result.status = OAuthDevicePollResult::Status::Failed;
            result.error = parseError;
            return result;
          }
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = parsedCredential.dump();
          return result;
        }
        const std::string oauthError = body.isObject() ? body.stringOr("error") : std::string();
        const std::string description =
            body.isObject() ? body.stringOr("error_description") : std::string();
        if (oauthError == "authorization_pending") {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        if (oauthError == "slow_down") {
          result.status = OAuthDevicePollResult::Status::SlowDown;
          if (const Json* interval = body.find("interval"); interval && interval->isNumber() &&
                                                            interval->asDouble() > 0) {
            result.intervalSeconds = static_cast<int>(interval->asDouble());
          }
          return result;
        }
        if (oauthError == "expired_token") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Kimi Code device authorization expired. Please restart login.";
          return result;
        }
        if (oauthError == "access_denied") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Kimi Code login was denied.";
          return result;
        }
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = "Kimi Code device token request failed (status " +
                       std::to_string(response.status) + ")" +
                       (oauthError.empty() ? "" : ": " + oauthError + description);
        return result;
      },
      pollOptions, &polledValue, &pollError);
  if (!polled) {
    if (interaction.isCancelled && interaction.isCancelled()) {
      if (error) *error = "Login cancelled";
    } else if (error) {
      *error = pollError;
    }
    return false;
  }
  std::string parseError;
  Json parsed = Json::parse(polledValue, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) *error = "Kimi Code token poll returned an invalid credential";
    return false;
  }
  if (credential) *credential = std::move(parsed);
  return true;
}

bool refreshKimiCoding(const Json& current, Json* updated, std::string* error) {
  const std::string refreshToken = current.isObject() ? current.stringOr("refresh") : std::string();
  if (refreshToken.empty()) {
    if (error) *error = "Stored Kimi Code credential is missing refresh token";
    return false;
  }
  const std::string host = kimiOAuthHost();
  std::string lastError;
  for (int attempt = 0; attempt <= 3; ++attempt) {
    if (attempt > 0) {
      const int delayMs = 1000 * (1 << (attempt - 1));
      std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
    }
    JsonPostResult response =
        postFormRequest(host + "/api/oauth/token",
                        {{"client_id", kKimiCodingClientId},
                         {"grant_type", "refresh_token"},
                         {"refresh_token", refreshToken}},
                        {}, 30000, {});
    if (!response.error.empty()) {
      lastError = "Kimi Code token refresh request failed: " + response.error;
      continue;
    }
    const Json body = response.hasJson ? response.json : Json();
    if (response.status >= 200 && response.status < 300) {
      if (!body.isObject()) {
        if (error) {
          *error = "Kimi Code token refresh failed with status " +
                   std::to_string(response.status) + ": " +
                   (response.hasJson ? body.dump() : std::string("null"));
        }
        return false;
      }
      return parseKimiTokenResponse(body, "refresh", updated, error);
    }
    const std::string oauthError = body.isObject() ? body.stringOr("error") : std::string();
    const std::string description =
        body.isObject() ? body.stringOr("error_description") : std::string();
    if (response.status == 401 || response.status == 403 || oauthError == "invalid_grant") {
      if (error) {
        *error = "Kimi Code token refresh unauthorized (status " +
                 std::to_string(response.status) + ")" +
                 (description.empty() ? "" : ": " + description);
      }
      return false;
    }
    if ((response.status == 429 || response.status >= 500) && attempt < 3) {
      lastError = "Kimi Code token refresh failed with status " +
                  std::to_string(response.status);
      continue;
    }
    if (error) {
      *error = "Kimi Code token refresh failed with status " +
               std::to_string(response.status) + ": " +
               (response.hasJson ? body.dump() : std::string("null"));
    }
    return false;
  }
  if (error) *error = lastError.empty() ? "Kimi Code token refresh failed" : lastError;
  return false;
}

void applyKimiCodingAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (!access || !access->isString()) return;
  const std::string bearer = "Bearer " + access->asString();
  for (auto& header : provider->headers) {
    if (header.first == "Authorization") {
      header.second = bearer;
      return;
    }
  }
  provider->headers.emplace_back("Authorization", bearer);
}

// ---------------------------------------------------------------------------
// Meta (Muse subscription) OAuth — device grant + API key mint
// ---------------------------------------------------------------------------

constexpr const char* kMetaClientId = "1031625952748946";
constexpr const char* kMetaDeviceAuthorizationUrl =
    "https://auth.meta.com/oidc/device/authorization/";
constexpr const char* kMetaDeviceTokenUrl = "https://auth.meta.com/oidc/device/token/";
constexpr const char* kMetaApiKeyMintUrl = "https://api.meta.ai/muse-code/key";
constexpr int64_t kMetaApiKeyLifetimeMs = 24LL * 60 * 60 * 1000;

std::string metaErrorDetail(const Json& json) {
  if (!json.isObject()) return {};
  for (const char* key : {"error_description", "detail", "message", "error"}) {
    const Json* value = json.find(key);
    if (value && value->isString()) {
      const std::string text = trim(value->asString());
      if (!text.empty()) return ": " + text;
    }
  }
  return {};
}

bool mintMetaApiKey(const std::string& identityToken,
                    const std::function<bool()>& isCancelled, Json* credential,
                    std::string* error) {
  if (isCancelled && isCancelled()) {
    if (error) *error = "Login cancelled";
    return false;
  }
  const std::string mintUrl = envOr("PI_CPP_OAUTH_META_KEY_URL", kMetaApiKeyMintUrl);
  const std::vector<std::pair<std::string, std::string>> headers = {
      {"Accept", "application/json"},
      {"Authorization", "Bearer " + identityToken},
      {"Content-Type", "application/json"},
      {"x-api-version", "1.0.0"},
  };
  JsonPostResult response =
      postJsonRequest(mintUrl, Json::object(), headers, 30000, isCancelled);
  if (!response.error.empty()) {
    if (isCancelled && isCancelled()) {
      if (error) *error = "Login cancelled";
    } else if (error) {
      *error = "Meta API key mint request failed: " + response.error;
    }
    return false;
  }
  const Json body = response.hasJson ? response.json : Json();
  if (response.status == 401 || response.status == 403) {
    if (error) {
      *error = "Meta session expired (status " + std::to_string(response.status) +
               "). Run `/login meta` to sign in again." + metaErrorDetail(body);
    }
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) {
      *error = "Meta API key mint failed with status " + std::to_string(response.status) +
               metaErrorDetail(body);
    }
    return false;
  }
  const std::string apiKey = body.isObject() ? body.stringOr("api_key") : std::string();
  if (apiKey.empty()) {
    std::string actionUrl;
    const Json* action = body.isObject() ? body.find("action_url") : nullptr;
    if (action && action->isString()) {
      std::string ignored;
      trustedHttpUrlValue(action->asString(), false, &actionUrl, &ignored);
    }
    if (error) {
      *error = std::string("Meta did not issue an API key.") +
               (actionUrl.empty() ? "" : " Complete setup at " + actionUrl);
    }
    return false;
  }
  Json out = Json::object();
  out.set("type", "oauth");
  out.set("refresh", identityToken);
  out.set("access", apiKey);
  out.set("expires", currentTimeMs() + kMetaApiKeyLifetimeMs);
  if (credential) *credential = std::move(out);
  return true;
}

bool loginMeta(const OAuthLoginInteraction& interaction, Json* credential,
               std::string* error) {
  const std::string authUrl = envOr("PI_CPP_OAUTH_META_DEVICE_AUTHORIZATION_URL",
                                    kMetaDeviceAuthorizationUrl);
  const std::string tokenUrl =
      envOr("PI_CPP_OAUTH_META_DEVICE_TOKEN_URL", kMetaDeviceTokenUrl);
  JsonPostResult authResponse =
      postFormRequest(authUrl, {{"client_id", kMetaClientId}}, {}, 30000,
                      interaction.isCancelled);
  if (!authResponse.error.empty()) {
    if (error) *error = "Meta device authorization request failed: " + authResponse.error;
    return false;
  }
  const Json authJson = authResponse.hasJson ? authResponse.json : Json();
  if (authResponse.status < 200 || authResponse.status >= 300) {
    if (error) {
      *error = "Meta device authorization failed with status " +
               std::to_string(authResponse.status) + metaErrorDetail(authJson);
    }
    return false;
  }
  const std::string deviceCode =
      authJson.isObject() ? authJson.stringOr("device_code") : std::string();
  const std::string userCode =
      authJson.isObject() ? authJson.stringOr("user_code") : std::string();
  std::string verificationUri;
  if (authJson.isObject()) {
    std::string ignored;
    if (const Json* complete = authJson.find("verification_uri_complete");
        complete && complete->isString()) {
      trustedHttpUrlValue(complete->asString(), false, &verificationUri, &ignored);
    }
    if (verificationUri.empty()) {
      if (const Json* uri = authJson.find("verification_uri"); uri && uri->isString()) {
        trustedHttpUrlValue(uri->asString(), false, &verificationUri, &ignored);
      }
    }
  }
  if (deviceCode.empty() || userCode.empty() || verificationUri.empty()) {
    if (error) {
      *error = "Invalid Meta device authorization response: " +
               (authResponse.hasJson ? authJson.dump() : std::string("null"));
    }
    return false;
  }
  double intervalSeconds = 0;
  double expiresInSeconds = 0;
  jsonPositiveNumber(authJson, "interval", &intervalSeconds);
  jsonPositiveNumber(authJson, "expires_in", &expiresInSeconds);
  OAuthNotify deviceEvent;
  deviceEvent.type = OAuthNotify::Type::DeviceCode;
  deviceEvent.userCode = userCode;
  deviceEvent.verificationUri = verificationUri;
  deviceEvent.intervalSeconds = static_cast<int>(intervalSeconds);
  deviceEvent.expiresInSeconds = static_cast<int>(expiresInSeconds);
  if (interaction.notify) interaction.notify(deviceEvent);

  pi::ai::OAuthDevicePollOptions pollOptions;
  pollOptions.intervalMs =
      intervalSeconds > 0 ? std::max(1000, static_cast<int>(intervalSeconds * 1000.0)) : 5000;
  pollOptions.expiresInMs =
      expiresInSeconds > 0 ? static_cast<int>(expiresInSeconds * 1000.0) : 900 * 1000;
  pollOptions.waitBeforeFirstPoll = true;
  pollOptions.isCancelled = interaction.isCancelled;
  std::string identityToken;
  std::string pollError;
  const bool polled = pi::ai::pollOAuthDeviceCode(
      [&]() -> OAuthDevicePollResult {
        OAuthDevicePollResult result;
        JsonPostResult response =
            postFormRequest(tokenUrl,
                            {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                             {"device_code", deviceCode},
                             {"client_id", kMetaClientId}},
                            {}, 30000, interaction.isCancelled);
        if (!response.error.empty()) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Meta device token request failed: " + response.error;
          return result;
        }
        const Json body = response.hasJson ? response.json : Json();
        if (response.status >= 200 && response.status < 300 && body.isObject() &&
            !body.stringOr("access_token").empty()) {
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = body.stringOr("access_token");
          return result;
        }
        const std::string oauthError = body.isObject() ? body.stringOr("error") : std::string();
        if (oauthError == "authorization_pending") {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        if (oauthError == "slow_down") {
          result.status = OAuthDevicePollResult::Status::SlowDown;
          if (const Json* interval = body.find("interval"); interval && interval->isNumber() &&
                                                            interval->asDouble() > 0) {
            result.intervalSeconds = static_cast<int>(interval->asDouble());
          }
          return result;
        }
        if (oauthError == "access_denied") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Meta login was denied.";
          return result;
        }
        if (oauthError == "expired_token") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Meta device authorization expired. Please restart login.";
          return result;
        }
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = "Meta device token request failed with status " +
                       std::to_string(response.status) + metaErrorDetail(body);
        return result;
      },
      pollOptions, &identityToken, &pollError);
  if (!polled) {
    if (interaction.isCancelled && interaction.isCancelled()) {
      if (error) *error = "Login cancelled";
    } else if (error) {
      *error = pollError;
    }
    return false;
  }
  if (interaction.notify) {
    OAuthNotify progress;
    progress.type = OAuthNotify::Type::Progress;
    progress.message = "Enabling Meta Model API access...";
    interaction.notify(progress);
  }
  if (!mintMetaApiKey(identityToken, interaction.isCancelled, credential, error)) {
    if (interaction.isCancelled && interaction.isCancelled() && error) {
      *error = "Login cancelled";
    }
    return false;
  }
  return true;
}

bool refreshMeta(const Json& current, Json* updated, std::string* error) {
  const std::string identityToken = current.isObject() ? current.stringOr("refresh") : std::string();
  if (identityToken.empty()) {
    if (error) *error = "Stored Meta OAuth credential is missing identity token";
    return false;
  }
  return mintMetaApiKey(identityToken, {}, updated, error);
}

void applyMetaAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (access && access->isString()) provider->apiKey = access->asString();
}

// ---------------------------------------------------------------------------
// xAI OAuth — device authorization grant
// ---------------------------------------------------------------------------

constexpr const char* kXaiClientId = "b1a00492-073a-47ea-816f-4c329264a828";
constexpr const char* kXaiScope = "openid profile email offline_access grok-cli:access api:access";
constexpr const char* kXaiDeviceCodeUrl = "https://auth.x.ai/oauth2/device/code";
constexpr const char* kXaiTokenUrl = "https://auth.x.ai/oauth2/token";
constexpr int64_t kXaiRefreshSkewMs = 5 * 60 * 1000;
constexpr double kXaiDefaultLifetimeSeconds = 3600;

bool xaiRequiredString(const Json& body, const char* field, std::string* out,
                       std::string* error) {
  const Json* value = body.isObject() ? body.find(field) : nullptr;
  if (!value || !value->isString() || value->asString().empty()) {
    if (error) *error = std::string("Invalid xAI OAuth response field: ") + field;
    return false;
  }
  if (out) *out = value->asString();
  return true;
}

bool xaiValidateVerificationUri(const std::string& raw, std::string* out,
                                std::string* error) {
  return trustedHttpUrlValue(raw, true, out, error,
                             "Untrusted verification URI in xAI OAuth response");
}

std::string xaiRequestFailureMessage(const std::string& action, const JsonPostResult& response) {
  const Json body = response.hasJson && response.json.isObject() ? response.json : Json();
  const std::string oauthError = body.isObject() ? body.stringOr("error") : std::string();
  const std::string description =
      body.isObject() ? body.stringOr("error_description") : std::string();
  std::string detail;
  if (!oauthError.empty()) detail += oauthError;
  if (!description.empty()) {
    if (!detail.empty()) detail += ": ";
    detail += description;
  }
  return "xAI OAuth " + action + " failed (HTTP " + std::to_string(response.status) + ")" +
         (detail.empty() ? "" : ": " + detail);
}

bool xaiCredentialsFromTokenResponse(const Json& json, const std::string& previousRefreshToken,
                                     Json* credential, std::string* error) {
  const Json& body = json.isObject() ? json : Json();
  std::string access;
  if (!xaiRequiredString(body, "access_token", &access, error)) return false;
  std::string refresh;
  const Json* refreshField = body.isObject() ? body.find("refresh_token") : nullptr;
  if (!refreshField && !previousRefreshToken.empty()) {
    refresh = previousRefreshToken;
  } else if (!xaiRequiredString(body, "refresh_token", &refresh, error)) {
    return false;
  }
  double expiresInSeconds = kXaiDefaultLifetimeSeconds;
  const Json* expiresField = body.isObject() ? body.find("expires_in") : nullptr;
  if (expiresField) {
    if (!jsonPositiveNumber(body, "expires_in", &expiresInSeconds)) {
      if (error) *error = "Invalid xAI OAuth response field: expires_in";
      return false;
    }
  }
  if (credential) {
    Json out = Json::object();
    out.set("type", "oauth");
    out.set("access", access);
    out.set("refresh", refresh);
    out.set("expires", currentTimeMs() +
                           static_cast<int64_t>(expiresInSeconds * 1000.0) - kXaiRefreshSkewMs);
    *credential = std::move(out);
  }
  return true;
}

bool loginXai(const OAuthLoginInteraction& interaction, Json* credential,
              std::string* error) {
  const std::string deviceUrl =
      envOr("PI_CPP_OAUTH_XAI_DEVICE_CODE_URL", kXaiDeviceCodeUrl);
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_XAI_TOKEN_URL", kXaiTokenUrl);
  JsonPostResult deviceResponse =
      postFormRequest(deviceUrl,
                      {{"client_id", kXaiClientId},
                       {"scope", kXaiScope},
                       {"referrer", "pi"}},
                      {}, 30000, interaction.isCancelled);
  if (!deviceResponse.error.empty()) {
    if (error) *error = "xAI OAuth device authorization request failed: " + deviceResponse.error;
    return false;
  }
  if (!deviceResponse.hasJson) {
    if (error) {
      *error = "xAI OAuth returned invalid JSON (HTTP " +
               std::to_string(deviceResponse.status) + ")";
    }
    return false;
  }
  const Json deviceJson = deviceResponse.json.isObject() ? deviceResponse.json : Json();
  if (deviceResponse.status < 200 || deviceResponse.status >= 300) {
    if (error) *error = xaiRequestFailureMessage("device authorization", deviceResponse);
    return false;
  }
  std::string deviceCode;
  std::string userCode;
  std::string verificationUri;
  if (!xaiRequiredString(deviceJson, "device_code", &deviceCode, error) ||
      !xaiRequiredString(deviceJson, "user_code", &userCode, error) ||
      !xaiRequiredString(deviceJson, "verification_uri", &verificationUri, error)) {
    return false;
  }
  if (!xaiValidateVerificationUri(verificationUri, &verificationUri, error)) return false;
  std::string verificationUriComplete;
  const Json* completeField = deviceJson.find("verification_uri_complete");
  if (completeField && completeField->isString() && !completeField->asString().empty()) {
    if (!xaiValidateVerificationUri(completeField->asString(), &verificationUriComplete, error)) {
      return false;
    }
  }
  double intervalSeconds = 0;
  double expiresInSeconds = 0;
  jsonPositiveNumber(deviceJson, "interval", &intervalSeconds);
  if (!jsonPositiveNumber(deviceJson, "expires_in", &expiresInSeconds)) {
    if (error) *error = "Invalid xAI OAuth response field: expires_in";
    return false;
  }
  OAuthNotify deviceEvent;
  deviceEvent.type = OAuthNotify::Type::DeviceCode;
  deviceEvent.userCode = userCode;
  deviceEvent.verificationUri =
      verificationUriComplete.empty() ? verificationUri : verificationUriComplete;
  deviceEvent.intervalSeconds = static_cast<int>(intervalSeconds);
  deviceEvent.expiresInSeconds = static_cast<int>(expiresInSeconds);
  if (interaction.notify) interaction.notify(deviceEvent);

  pi::ai::OAuthDevicePollOptions pollOptions;
  pollOptions.intervalMs =
      intervalSeconds > 0 ? std::max(1000, static_cast<int>(intervalSeconds * 1000.0)) : 5000;
  pollOptions.expiresInMs = static_cast<int>(expiresInSeconds * 1000.0);
  pollOptions.waitBeforeFirstPoll = true;
  pollOptions.isCancelled = interaction.isCancelled;
  std::string polledCredential;
  std::string pollError;
  const bool polled = pi::ai::pollOAuthDeviceCode(
      [&]() -> OAuthDevicePollResult {
        OAuthDevicePollResult result;
        JsonPostResult response =
            postFormRequest(tokenUrl,
                            {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                             {"client_id", kXaiClientId},
                             {"device_code", deviceCode}},
                            {}, 30000, interaction.isCancelled);
        if (!response.error.empty()) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "xAI OAuth device token request failed: " + response.error;
          return result;
        }
        if (!response.hasJson) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "xAI OAuth returned invalid JSON (HTTP " +
                         std::to_string(response.status) + ")";
          return result;
        }
        const Json body = response.json.isObject() ? response.json : Json();
        if (response.status >= 200 && response.status < 300) {
          Json parsedCredential;
          std::string parseError;
          if (!xaiCredentialsFromTokenResponse(body, {}, &parsedCredential, &parseError)) {
            result.status = OAuthDevicePollResult::Status::Failed;
            result.error = parseError;
            return result;
          }
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = parsedCredential.dump();
          return result;
        }
        const std::string oauthError = body.isObject() ? body.stringOr("error") : std::string();
        if (oauthError == "authorization_pending") {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        if (oauthError == "slow_down") {
          result.status = OAuthDevicePollResult::Status::SlowDown;
          if (const Json* interval = body.find("interval"); interval && interval->isNumber()) {
            result.intervalSeconds = static_cast<int>(interval->asDouble());
          }
          return result;
        }
        if (oauthError == "access_denied" || oauthError == "authorization_denied") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "xAI device authorization was denied";
          return result;
        }
        if (oauthError == "expired_token") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "xAI device code expired";
          return result;
        }
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = xaiRequestFailureMessage("device token polling", response);
        return result;
      },
      pollOptions, &polledCredential, &pollError);
  if (!polled) {
    if (interaction.isCancelled && interaction.isCancelled()) {
      if (error) *error = "Login cancelled";
    } else if (error) {
      *error = pollError;
    }
    return false;
  }
  std::string parseError;
  Json parsed = Json::parse(polledCredential, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) *error = "xAI OAuth device polling returned an invalid credential";
    return false;
  }
  if (credential) *credential = std::move(parsed);
  return true;
}

bool refreshXai(const Json& current, Json* updated, std::string* error) {
  const std::string refreshToken = current.isObject() ? current.stringOr("refresh") : std::string();
  if (refreshToken.empty()) {
    if (error) *error = "Stored xAI OAuth credential is missing refresh token";
    return false;
  }
  const std::string tokenUrl = envOr("PI_CPP_OAUTH_XAI_TOKEN_URL", kXaiTokenUrl);
  JsonPostResult response =
      postFormRequest(tokenUrl,
                      {{"grant_type", "refresh_token"},
                       {"client_id", kXaiClientId},
                       {"refresh_token", refreshToken}},
                      {}, 30000, {});
  if (!response.error.empty()) {
    if (error) *error = "xAI OAuth token refresh request failed: " + response.error;
    return false;
  }
  if (!response.hasJson) {
    if (error) {
      *error = "xAI OAuth returned invalid JSON (HTTP " +
               std::to_string(response.status) + ")";
    }
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) *error = xaiRequestFailureMessage("token refresh", response);
    return false;
  }
  return xaiCredentialsFromTokenResponse(response.json, refreshToken, updated, error);
}

void applyXaiAuth(const Json& credential, pi::ai::ProviderConfig* provider) {
  if (!provider) return;
  const Json* access = credential.find("access");
  if (access && access->isString()) provider->apiKey = access->asString();
}

// ---------------------------------------------------------------------------
// Radius gateway OAuth — browser PKCE or device code
// ---------------------------------------------------------------------------

constexpr const char* kRadiusDefaultGateway = "https://radius.pi.dev";
constexpr const char* kRadiusCallbackPath = "/oauth/callback";
constexpr int kRadiusCallbackPort = 1456;
constexpr int64_t kRadiusTokenExpirySkewMs = 60 * 1000;
constexpr const char* kRadiusClientId = "pi-gateway";
constexpr const char* kRadiusScope = "gateway offline_access";
constexpr const char* kRadiusDeviceCodeGrantType =
    "urn:ietf:params:oauth:grant-type:device_code";

std::string radiusNormalizeGatewayUrl(std::string value) {
  value = trim(value);
  if (value.empty()) value = kRadiusDefaultGateway;
  std::string lower = value;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (lower.rfind("http://", 0) != 0 && lower.rfind("https://", 0) != 0) {
    value = "https://" + value;
  }
  while (!value.empty() && value.back() == '/') value.pop_back();
  return value;
}

std::string radiusGatewayOrigin(const std::string& gateway) {
  std::string value = radiusNormalizeGatewayUrl(gateway);
  const size_t schemeEnd = value.find("://");
  if (schemeEnd == std::string::npos) return value;
  std::string scheme = value.substr(0, schemeEnd);
  std::transform(scheme.begin(), scheme.end(), scheme.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const size_t authorityStart = schemeEnd + 3;
  const size_t authorityEnd = value.find_first_of("/?#", authorityStart);
  std::string authority = authorityEnd == std::string::npos
                              ? value.substr(authorityStart)
                              : value.substr(authorityStart, authorityEnd - authorityStart);
  const size_t at = authority.rfind('@');
  if (at != std::string::npos) authority = authority.substr(at + 1);
  std::string host = authority;
  std::string port;
  if (!authority.empty() && authority[0] == '[') {
    const size_t close = authority.find(']');
    if (close != std::string::npos) {
      host = authority.substr(0, close + 1);
      if (close + 1 < authority.size() && authority[close + 1] == ':') {
        port = authority.substr(close + 2);
      }
    }
  } else {
    const size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
      host = authority.substr(0, colon);
      port = authority.substr(colon + 1);
    }
  }
  std::transform(host.begin(), host.end(), host.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if ((scheme == "http" && port == "80") || (scheme == "https" && port == "443")) port.clear();
  return scheme + "://" + host + (port.empty() ? "" : ":" + port);
}

std::string radiusResolveGateway(const std::string& configuredBaseUrl) {
  const std::string envGateway = envValue("PI_CPP_OAUTH_RADIUS_GATEWAY");
  if (!envGateway.empty()) return radiusNormalizeGatewayUrl(envGateway);
  if (!trim(configuredBaseUrl).empty()) return radiusNormalizeGatewayUrl(configuredBaseUrl);
  return std::string(kRadiusDefaultGateway);
}

bool radiusAssertCredentialGateway(const Json& credential, const std::string& gateway,
                                   std::string* error) {
  const std::string origin = radiusGatewayOrigin(gateway);
  if (credential.isObject()) {
    const Json* issuerField = credential.find("gateway");
    if (issuerField && issuerField->isString() && issuerField->asString() != origin) {
      if (error) {
        *error = "This Radius sign-in is from " + issuerField->asString() + ", not " + origin +
                 ". Sign in to Radius again.";
      }
      return false;
    }
  }
  return true;
}

struct RadiusOAuthErrorInfo {
  std::string oauthError;
  std::string description;
  std::string detail() const {
    if (!oauthError.empty()) {
      return description.empty() ? oauthError : oauthError + ": " + description;
    }
    return description;
  }
};

RadiusOAuthErrorInfo radiusErrorInfo(const JsonPostResult& response) {
  RadiusOAuthErrorInfo info;
  if (response.hasJson && response.json.isObject()) {
    const Json& body = response.json;
    if (const Json* value = body.find("error"); value && value->isString()) {
      info.oauthError = value->asString();
    }
    if (const Json* value = body.find("error_description"); value && value->isString()) {
      info.description = value->asString();
    }
  } else if (!response.hasJson) {
    info.description = trim(response.body);
  }
  return info;
}

std::string radiusTokenErrorMessage(const JsonPostResult& response,
                                    const std::string& prefix) {
  RadiusOAuthErrorInfo info = radiusErrorInfo(response);
  std::string detail = info.detail();
  if (detail.empty()) detail = std::to_string(response.status);
  return prefix + ": " + detail;
}

bool radiusParseCredential(const Json& json, const std::string& gateway, Json* credential,
                           std::string* error) {
  const Json& body = json.isObject() ? json : Json();
  const std::string access = body.stringOr("access_token");
  const std::string refresh = body.stringOr("refresh_token");
  double expiresIn = 0;
  if (access.empty() || refresh.empty() || !jsonPositiveNumber(body, "expires_in", &expiresIn)) {
    if (error) *error = "Radius OAuth token response is missing required fields";
    return false;
  }
  Json out = Json::object();
  out.set("type", "oauth");
  out.set("access", access);
  out.set("refresh", refresh);
  out.set("expires", currentTimeMs() +
                         static_cast<int64_t>(expiresIn * 1000.0) - kRadiusTokenExpirySkewMs);
  if (const Json* scope = body.find("scope"); scope && scope->isString()) {
    out.set("scope", scope->asString());
  }
  out.set("gateway", radiusGatewayOrigin(gateway));
  if (credential) *credential = std::move(out);
  return true;
}

bool radiusRequestToken(
    const std::string& gateway,
    const std::vector<std::pair<std::string, std::string>>& form,
    const std::function<bool()>& isCancelled, Json* credential, std::string* error) {
  const std::string url = radiusGatewayOrigin(gateway) + "/v1/oauth/token";
  JsonPostResult response = postFormRequest(url, form, {}, 30000, isCancelled);
  if (!response.error.empty()) {
    if (error) {
      *error = (isCancelled && isCancelled()) ? "Login cancelled"
                                              : "Radius OAuth token request failed: " +
                                                    response.error;
    }
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) *error = radiusTokenErrorMessage(response, "Radius OAuth token request failed");
    return false;
  }
  if (!response.hasJson) {
    if (error) *error = "Radius OAuth token response is invalid JSON";
    return false;
  }
  return radiusParseCredential(response.json, gateway, credential, error);
}

bool loadRadiusDiscovery(const std::string& gateway,
                         const std::function<bool()>& isCancelled,
                         std::string* authorizationEndpoint, std::string* error) {
  const std::string url = radiusGatewayOrigin(gateway) + "/v1/oauth";
  JsonPostResult response =
      getJsonRequest(url, {{"Accept", "application/json"}}, 30000, isCancelled);
  if (!response.error.empty()) {
    if (error) {
      *error = "Could not load Radius OAuth config from " + gateway + ": " + response.error;
    }
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    if (error) {
      *error = "Could not load Radius OAuth config from " + gateway + ": " +
               std::to_string(response.status) + " " + response.body;
    }
    return false;
  }
  const Json body = response.hasJson && response.json.isObject() ? response.json : Json();
  const std::string raw = body.isObject() ? body.stringOr("authorizationEndpoint") : std::string();
  std::string parsed;
  if (raw.empty() ||
      !trustedHttpUrlValue(raw, false, &parsed, error,
                           "Invalid Radius OAuth config from " + gateway)) {
    if (error && error->empty()) *error = "Invalid Radius OAuth config from " + gateway;
    return false;
  }
  if (authorizationEndpoint) *authorizationEndpoint = parsed;
  return true;
}

int radiusCallbackPort() {
  const std::string configured = envValue("PI_CPP_OAUTH_RADIUS_CALLBACK_PORT");
  if (!configured.empty()) {
    try {
      const int port = std::stoi(configured);
      if (port > 0 && port <= 65535) return port;
    } catch (...) {
    }
  }
  return kRadiusCallbackPort;
}

bool loginRadiusWithBrowser(const std::string& gateway, const std::string& authorizationEndpoint,
                            const OAuthLoginInteraction& interaction, Json* credential,
                            std::string* error) {
  const PkcePair pkce = pi::ai::generatePkce();
  const std::string state = pi::ai::randomUuidV4();
  auto startServer = [&](int port, std::unique_ptr<OAuthCallbackServer>* out,
                         std::string* startError) -> bool {
    OAuthCallbackOptions callbackOptions;
    callbackOptions.providerName = "Radius";
    callbackOptions.host = "127.0.0.1";
    callbackOptions.port = port;
    callbackOptions.path = kRadiusCallbackPath;
    callbackOptions.state = state;
    callbackOptions.timeoutMs = 300000;
    auto server = std::make_unique<OAuthCallbackServer>(callbackOptions);
    if (!server->start(startError)) return false;
    *out = std::move(server);
    return true;
  };
  std::unique_ptr<OAuthCallbackServer> callback;
  std::string startError;
  const int preferredPort = radiusCallbackPort();
  if (!startServer(preferredPort, &callback, &startError)) {
    if (preferredPort != 0 && startServer(0, &callback, &startError)) {
      // fall back to an ephemeral port
    } else {
      if (error) *error = startError.empty() ? "Could not start Radius OAuth callback server"
                                             : startError;
      return false;
    }
  }
  const std::string redirectUri = callback->redirectUri();
  std::string authorizeBase = authorizationEndpoint;
  const size_t queryPos = authorizeBase.find_first_of("?#");
  if (queryPos != std::string::npos) authorizeBase = authorizeBase.substr(0, queryPos);
  std::vector<std::pair<std::string, std::string>> params = {
      {"response_type", "code"},
      {"client_id", kRadiusClientId},
      {"redirect_uri", redirectUri},
      {"scope", kRadiusScope},
      {"code_challenge", pkce.challenge},
      {"code_challenge_method", "S256"},
      {"handoff", "url"},
      {"state", state},
  };
  const std::string product = envValue("PI_CPP_OAUTH_RADIUS_PRODUCT");
  if (!product.empty()) params.emplace_back("product", product);
  const std::string authorizeUrl = authorizeBase + "?" + pi::ai::formUrlEncode(params);
  if (interaction.notify) {
    OAuthNotify progress;
    progress.type = OAuthNotify::Type::Progress;
    progress.message = "Listening for OAuth callback on " + redirectUri;
    interaction.notify(progress);
    OAuthNotify authUrl;
    authUrl.type = OAuthNotify::Type::AuthUrl;
    authUrl.url = authorizeUrl;
    authUrl.instructions = "Continue in your browser.";
    interaction.notify(authUrl);
  }
  auto manualParser = [&](const std::string& input, std::map<std::string, std::string>* parsed,
                          std::string* parseError) {
    std::string code;
    if (!pi::ai::authorizationCodeFromRedirect(input, "Radius", state, &code, parseError)) {
      return false;
    }
    (*parsed)["code"] = code;
    return true;
  };
  ExternalLoginResult result = raceCallbackAndManual(
      interaction, callback.get(),
      "Continue in your browser. If the browser is on another machine, paste the final address "
      "from its address bar here:",
      redirectUri, manualParser);
  if (!result.ok) {
    callback->close();
    if (error) *error = result.error.empty() ? "Missing authorization code" : result.error;
    return false;
  }
  std::string code = result.code;
  if (code.empty()) {
    const auto codeIt = result.params.find("code");
    if (codeIt != result.params.end()) code = codeIt->second;
  }
  if (code.empty()) {
    callback->close();
    if (error) *error = "Missing authorization code";
    return false;
  }
  if (interaction.notify) {
    OAuthNotify progress;
    progress.type = OAuthNotify::Type::Progress;
    progress.message = "Exchanging authorization code for tokens...";
    interaction.notify(progress);
  }
  std::string exchangeError;
  const bool exchanged = radiusRequestToken(
      gateway,
      {{"grant_type", "authorization_code"},
       {"client_id", kRadiusClientId},
       {"redirect_uri", redirectUri},
       {"code", code},
       {"code_verifier", pkce.verifier}},
      interaction.isCancelled, credential, &exchangeError);
  callback->close();
  if (!exchanged) {
    if (error) *error = exchangeError;
    return false;
  }
  return true;
}

bool loginRadiusWithDeviceCode(const std::string& gateway,
                               const OAuthLoginInteraction& interaction, Json* credential,
                               std::string* error) {
  std::vector<std::pair<std::string, std::string>> form = {
      {"client_id", kRadiusClientId},
      {"scope", kRadiusScope},
  };
  const std::string product = envValue("PI_CPP_OAUTH_RADIUS_PRODUCT");
  if (!product.empty()) form.emplace_back("product", product);
  const std::string deviceUrl = radiusGatewayOrigin(gateway) + "/v1/oauth/device";
  JsonPostResult authResponse =
      postFormRequest(deviceUrl, form, {}, 30000, interaction.isCancelled);
  if (!authResponse.error.empty()) {
    if (error) {
      *error = "Radius OAuth device authorization request failed: " + authResponse.error;
    }
    return false;
  }
  if (authResponse.status < 200 || authResponse.status >= 300) {
    if (error) {
      *error = radiusTokenErrorMessage(authResponse,
                                       "Radius OAuth device authorization failed");
    }
    return false;
  }
  const Json body = authResponse.hasJson && authResponse.json.isObject() ? authResponse.json : Json();
  const std::string deviceCode = body.isObject() ? body.stringOr("device_code") : std::string();
  const std::string userCode = body.isObject() ? body.stringOr("user_code") : std::string();
  const std::string rawVerificationUri =
      body.isObject() ? body.stringOr("verification_uri") : std::string();
  double expiresIn = 0;
  if (deviceCode.empty() || userCode.empty() || rawVerificationUri.empty() ||
      !jsonPositiveNumber(body, "expires_in", &expiresIn)) {
    if (error) *error = "Radius OAuth device authorization response is missing required fields";
    return false;
  }
  std::string verificationUri;
  if (!trustedHttpUrlValue(rawVerificationUri, false, &verificationUri, error,
                           "Untrusted verification_uri in Radius OAuth device authorization response")) {
    return false;
  }
  // Upstream 1.12: `verification_uri_complete` is optional and omitted when it
  // is not a trusted HTTP(S) URL; `verificationUri` stays the plain address.
  std::string verificationUriComplete;
  if (const Json* complete = body.find("verification_uri_complete");
      complete && complete->isString()) {
    std::string ignoredError;
    if (!trustedHttpUrlValue(complete->asString(), false, &verificationUriComplete,
                             &ignoredError)) {
      verificationUriComplete.clear();
    }
  }
  double interval = 0;
  jsonPositiveNumber(body, "interval", &interval);
  OAuthNotify deviceEvent;
  deviceEvent.type = OAuthNotify::Type::DeviceCode;
  deviceEvent.userCode = userCode;
  deviceEvent.verificationUri = verificationUri;
  deviceEvent.verificationUriComplete = verificationUriComplete;
  deviceEvent.intervalSeconds = static_cast<int>(interval);
  deviceEvent.expiresInSeconds = static_cast<int>(expiresIn);
  if (interaction.notify) interaction.notify(deviceEvent);

  const std::string tokenUrl = radiusGatewayOrigin(gateway) + "/v1/oauth/token";
  pi::ai::OAuthDevicePollOptions pollOptions;
  pollOptions.intervalMs =
      interval > 0 ? std::max(1000, static_cast<int>(interval * 1000.0)) : 5000;
  pollOptions.expiresInMs = static_cast<int>(expiresIn * 1000.0);
  pollOptions.waitBeforeFirstPoll = false;
  pollOptions.isCancelled = interaction.isCancelled;
  std::string polledCredential;
  std::string pollError;
  const bool polled = pi::ai::pollOAuthDeviceCode(
      [&]() -> OAuthDevicePollResult {
        OAuthDevicePollResult result;
        JsonPostResult response =
            postFormRequest(tokenUrl,
                            {{"grant_type", kRadiusDeviceCodeGrantType},
                             {"client_id", kRadiusClientId},
                             {"device_code", deviceCode}},
                            {}, 30000, interaction.isCancelled);
        if (!response.error.empty()) {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = (interaction.isCancelled && interaction.isCancelled())
                             ? "Login cancelled"
                             : "Radius OAuth token request failed: " + response.error;
          return result;
        }
        if (response.status >= 200 && response.status < 300) {
          if (!response.hasJson) {
            result.status = OAuthDevicePollResult::Status::Failed;
            result.error = "Radius OAuth token response is invalid JSON";
            return result;
          }
          Json parsedCredential;
          std::string parseError;
          if (!radiusParseCredential(response.json, gateway, &parsedCredential, &parseError)) {
            result.status = OAuthDevicePollResult::Status::Failed;
            result.error = parseError;
            return result;
          }
          result.status = OAuthDevicePollResult::Status::Complete;
          result.value = parsedCredential.dump();
          return result;
        }
        RadiusOAuthErrorInfo info = radiusErrorInfo(response);
        if (info.oauthError == "authorization_pending") {
          result.status = OAuthDevicePollResult::Status::Pending;
          return result;
        }
        if (info.oauthError == "slow_down") {
          result.status = OAuthDevicePollResult::Status::SlowDown;
          if (const Json* intervalValue =
                  response.hasJson && response.json.isObject()
                      ? response.json.find("interval")
                      : nullptr;
              intervalValue && intervalValue->isNumber()) {
            result.intervalSeconds = static_cast<int>(intervalValue->asDouble());
          }
          return result;
        }
        if (info.oauthError == "expired_token") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Device authorization expired.";
          return result;
        }
        if (info.oauthError == "access_denied") {
          result.status = OAuthDevicePollResult::Status::Failed;
          result.error = "Device authorization was denied.";
          return result;
        }
        result.status = OAuthDevicePollResult::Status::Failed;
        result.error = radiusTokenErrorMessage(response, "Radius OAuth token request failed");
        return result;
      },
      pollOptions, &polledCredential, &pollError);
  if (!polled) {
    if (interaction.isCancelled && interaction.isCancelled()) {
      if (error) *error = "Login cancelled";
    } else if (error) {
      *error = pollError;
    }
    return false;
  }
  std::string parseError;
  Json parsed = Json::parse(polledCredential, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) *error = "Radius OAuth device polling returned an invalid credential";
    return false;
  }
  if (credential) *credential = std::move(parsed);
  return true;
}

bool loginRadius(const OAuthLoginInteraction& interaction, Json* credential,
                 std::string* error) {
  const std::string gateway = radiusResolveGateway(interaction.providerBaseUrl);
  OAuthPrompt prompt;
  prompt.type = OAuthPrompt::Type::Select;
  prompt.message = "Sign in to Radius:";
  prompt.options = {
      {"browser", "Sign in with browser (recommended)", ""},
      {"device-code", "Sign in with device code (when signing in from another device)", ""},
  };
  prompt.defaultOption = "browser";
  std::string method;
  std::string promptError;
  if (!interaction.prompt ||
      !interaction.prompt(prompt, interaction.isCancelled, &method, &promptError)) {
    if (error) *error = promptError.empty() ? "Login cancelled" : promptError;
    return false;
  }
  method = trim(method);
  if (method == "device-code") {
    return loginRadiusWithDeviceCode(gateway, interaction, credential, error);
  }
  if (method == "browser") {
    std::string authorizationEndpoint;
    if (!loadRadiusDiscovery(gateway, interaction.isCancelled, &authorizationEndpoint, error)) {
      return false;
    }
    return loginRadiusWithBrowser(gateway, authorizationEndpoint, interaction, credential,
                                  error);
  }
  if (error) *error = "Unknown Radius sign-in method: " + method;
  return false;
}

bool refreshRadiusWithBase(const Json& current, const std::string& configuredBaseUrl,
                           Json* updated, std::string* error) {
  const std::string gateway = radiusResolveGateway(configuredBaseUrl);
  if (!radiusAssertCredentialGateway(current, gateway, error)) return false;
  const std::string refreshToken = current.isObject() ? current.stringOr("refresh") : std::string();
  if (refreshToken.empty()) {
    if (error) *error = "Stored Radius OAuth credential is missing refresh token";
    return false;
  }
  return radiusRequestToken(gateway,
                            {{"grant_type", "refresh_token"},
                             {"client_id", kRadiusClientId},
                             {"refresh_token", refreshToken}},
                            {}, updated, error);
}

bool applyRadiusAuthWithBase(const Json& credential, const std::string& configuredBaseUrl,
                             pi::ai::ProviderConfig* provider, std::string* error) {
  const std::string gateway = radiusResolveGateway(configuredBaseUrl);
  if (!radiusAssertCredentialGateway(credential, gateway, error)) return false;
  const std::string access = credential.isObject() ? credential.stringOr("access") : std::string();
  if (access.empty()) {
    if (error) *error = "Stored Radius OAuth credential is missing access token";
    return false;
  }
  if (provider) provider->apiKey = access;
  return true;
}


}  // namespace

std::string resolveRadiusGatewayUrl(const std::string& configuredBaseUrl) {
  return radiusResolveGateway(configuredBaseUrl);
}

void registerBuiltinProviderOAuthFlows(OAuthFlowRegistry& registry) {
  OAuthFlow chatgpt;
  chatgpt.providerId = "openai";
  chatgpt.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                     std::string* error) {
    return loginOpenAIChatGPT(interaction, credential, error);
  };
  chatgpt.refresh = refreshOpenAIChatGPT;
  chatgpt.applyAuth = applyOpenAIChatGPTAuth;
  registry.registerFlow(std::move(chatgpt));

  OAuthFlow codex;
  codex.providerId = "openai-codex";
  codex.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                   std::string* error) {
    return loginOpenAICodex(interaction, interaction.noBrowser, credential, error);
  };
  codex.refresh = refreshOpenAICodex;
  codex.applyAuth = applyOpenAICodexAuth;
  registry.registerFlow(std::move(codex));

  OAuthFlow anthropic;
  anthropic.providerId = "anthropic";
  anthropic.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                       std::string* error) {
    return loginAnthropic(interaction, credential, error);
  };
  anthropic.refresh = refreshAnthropic;
  anthropic.applyAuth = applyAnthropicAuth;
  registry.registerFlow(std::move(anthropic));

  OAuthFlow copilot;
  copilot.providerId = "github-copilot";
  copilot.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                     std::string* error) {
    return loginGitHubCopilot(interaction, credential, error);
  };
  copilot.refresh = refreshGitHubCopilot;
  copilot.applyAuth = applyGitHubCopilotAuth;
  registry.registerFlow(std::move(copilot));

  OAuthFlow google;
  google.providerId = "google-ai-ultra";
  google.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                    std::string* error) {
    return loginGoogleAiUltra(interaction, credential, error);
  };
  google.refresh = refreshGoogleAiUltra;
  google.applyAuth = applyGoogleAiUltraAuth;
  registry.registerFlow(std::move(google));

  OAuthFlow openrouter;
  openrouter.providerId = "openrouter";
  openrouter.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                        std::string* error) {
    return loginOpenRouter(interaction, credential, error);
  };
  openrouter.refresh = refreshOpenRouter;
  openrouter.applyAuth = applyOpenRouterAuth;
  registry.registerFlow(std::move(openrouter));

  OAuthFlow kimi;
  kimi.providerId = "kimi-coding";
  kimi.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                  std::string* error) {
    return loginKimiCoding(interaction, credential, error);
  };
  kimi.refresh = refreshKimiCoding;
  kimi.applyAuth = applyKimiCodingAuth;
  registry.registerFlow(std::move(kimi));

  OAuthFlow meta;
  meta.providerId = "meta";
  meta.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                  std::string* error) {
    return loginMeta(interaction, credential, error);
  };
  meta.refresh = refreshMeta;
  meta.applyAuth = applyMetaAuth;
  registry.registerFlow(std::move(meta));

  OAuthFlow xai;
  xai.providerId = "xai";
  xai.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                 std::string* error) {
    return loginXai(interaction, credential, error);
  };
  xai.refresh = refreshXai;
  xai.applyAuth = applyXaiAuth;
  registry.registerFlow(std::move(xai));

  OAuthFlow radius;
  radius.providerId = "radius";
  radius.login = [](const OAuthLoginInteraction& interaction, Json* credential,
                    std::string* error) {
    return loginRadius(interaction, credential, error);
  };
  radius.refreshWithBaseUrl = refreshRadiusWithBase;
  radius.applyAuthWithBaseUrl = applyRadiusAuthWithBase;
  registry.registerFlow(std::move(radius));
}

}  // namespace pi::runtime
