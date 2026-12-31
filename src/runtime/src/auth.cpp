#include "pi/runtime/auth.hpp"

#include "pi/ai/config_value.hpp"

#include "pi/ai/cloudflare.hpp"
#include "pi/ai/google_vertex_auth.hpp"
#include "pi/ai/llama_cpp.hpp"
#include "pi/ai/http.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/oauth.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>

#include <reproc++/reproc.hpp>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace pi::runtime {

using pi::ai::Credential;

namespace {

namespace fs = std::filesystem;

int64_t systemNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string envValue(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string stripBom(const std::string& value) {
  if (value.size() >= 3 && static_cast<unsigned char>(value[0]) == 0xEF &&
      static_cast<unsigned char>(value[1]) == 0xBB &&
      static_cast<unsigned char>(value[2]) == 0xBF) {
    return value.substr(3);
  }
  return value;
}

bool readTextFile(const fs::path& path, std::string* out, bool* missing, std::string* error) {
  if (missing) *missing = false;
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    if (ec) {
      if (error) *error = "cannot access " + path.string() + ": " + ec.message();
      return false;
    }
    if (missing) *missing = true;
    return true;
  }
  if (!fs::is_regular_file(path, ec) || ec) {
    if (error) *error = "not a regular file: " + path.string();
    return false;
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    if (error) *error = "cannot open " + path.string();
    return false;
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  *out = stripBom(buffer.str());
  return true;
}

bool parseAuthJson(const std::string& text, const fs::path& path, Json* out, std::string* error) {
  std::string trimmed = text;
  size_t begin = 0;
  while (begin < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[begin]))) ++begin;
  if (begin == trimmed.size()) {
    *out = Json::object();
    return true;
  }
  std::string parseError;
  Json parsed = Json::parse(trimmed, &parseError);
  if (!parseError.empty()) {
    if (error) *error = "Failed to read " + path.string() + ": " + parseError;
    return false;
  }
  if (!parsed.isObject()) {
    if (error) *error = "Invalid " + path.string() + ": expected an object";
    return false;
  }
  *out = std::move(parsed);
  return true;
}

bool readAuthObject(const fs::path& path, Json* out, bool* missing, std::string* error) {
  std::string text;
  if (!readTextFile(path, &text, missing, error)) return false;
  if (missing && *missing) {
    *out = Json::object();
    return true;
  }
  return parseAuthJson(text, path, out, error);
}

void setPrivateFilePermissions(const fs::path& path) {
#ifdef _WIN32
  (void)path;
#else
  std::error_code ec;
  fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write,
                  fs::perm_options::replace, ec);
#endif
}

bool writeAuthObject(const fs::path& path, const Json& root, std::string* error) {
  std::error_code ec;
  const fs::path parent = path.parent_path();
  if (!parent.empty()) {
    fs::create_directories(parent, ec);
    if (ec) {
      if (error) *error = "cannot create directory " + parent.string() + ": " + ec.message();
      return false;
    }
  }
  const std::string data = root.dump() + "\n";
  const fs::path tempPath = path.string() + ".tmp." + std::to_string(static_cast<long long>(
#ifdef _WIN32
      _getpid()
#else
      getpid()
#endif
      ));
  {
    std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
    if (!stream) {
      if (error) *error = "cannot write " + path.string();
      return false;
    }
    stream.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!stream) {
      if (error) *error = "failed writing " + path.string();
      return false;
    }
  }
  setPrivateFilePermissions(tempPath);
  fs::rename(tempPath, path, ec);
  if (ec) {
    // Windows does not replace existing files atomically.
    std::error_code removeEc;
    fs::remove(path, removeEc);
    ec.clear();
    fs::rename(tempPath, path, ec);
    if (ec) {
      std::error_code ignored;
      fs::remove(tempPath, ignored);
      if (error) *error = "cannot replace " + path.string() + ": " + ec.message();
      return false;
    }
  }
  setPrivateFilePermissions(path);
  return true;
}

class FileLock {
 public:
  explicit FileLock(fs::path lockPath) : lockPath_(std::move(lockPath)) {}
  ~FileLock() { release(); }

  bool acquire(std::string* error) {
    std::error_code ec;
    const fs::path parent = lockPath_.parent_path();
    if (!parent.empty()) {
      fs::create_directories(parent, ec);
      if (ec) {
        if (error) *error = "cannot create directory " + parent.string() + ": " + ec.message();
        return false;
      }
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (true) {
      std::error_code createEc;
      if (fs::create_directory(lockPath_, createEc)) {
        locked_ = true;
        return true;
      }
      if (createEc) {
        if (error) *error = "cannot acquire auth lock " + lockPath_.string() + ": " +
                            createEc.message();
        return false;
      }
      // Directory exists: check for stale lock (30s), matching proper-lockfile default.
      std::error_code timeEc;
      auto mtime = fs::last_write_time(lockPath_, timeEc);
      if (!timeEc) {
        const auto age = fs::file_time_type::clock::now() - mtime;
        if (age > std::chrono::seconds(30)) {
          std::error_code removeEc;
          fs::remove_all(lockPath_, removeEc);
          continue;
        }
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (error) *error = "timed out waiting for auth lock " + lockPath_.string();
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
  }

  void release() {
    if (!locked_) return;
    std::error_code ec;
    fs::remove_all(lockPath_, ec);
    locked_ = false;
  }

 private:
  fs::path lockPath_;
  bool locked_ = false;
};

fs::path lockPathFor(const fs::path& path) { return fs::path(path.string() + ".lock"); }

std::string trimWhitespace(std::string value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string lookupEnv(const std::string& name,
                      const std::map<std::string, std::string>& envOverride) {
  auto found = envOverride.find(name);
  if (found != envOverride.end() && !found->second.empty()) return found->second;
  return envValue(name.c_str());
}

struct BedrockChainInfo {
  bool available = false;
  std::string source;
};

BedrockChainInfo detectBedrockChain(const std::map<std::string, std::string>& envOverride) {
  BedrockChainInfo info;
  if (!lookupEnv("AWS_BEARER_TOKEN_BEDROCK", envOverride).empty()) {
    info.available = true;
    info.source = "AWS_BEARER_TOKEN_BEDROCK";
    return info;
  }
  if (!lookupEnv("AWS_PROFILE", envOverride).empty()) {
    info.available = true;
    info.source = "AWS_PROFILE";
    return info;
  }
  if (!lookupEnv("AWS_ACCESS_KEY_ID", envOverride).empty() &&
      !lookupEnv("AWS_SECRET_ACCESS_KEY", envOverride).empty()) {
    info.available = true;
    info.source = "AWS access keys";
    return info;
  }
  if (!lookupEnv("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI", envOverride).empty() ||
      !lookupEnv("AWS_CONTAINER_CREDENTIALS_FULL_URI", envOverride).empty()) {
    info.available = true;
    info.source = "ECS task role";
    return info;
  }
  if (!lookupEnv("AWS_WEB_IDENTITY_TOKEN_FILE", envOverride).empty()) {
    info.available = true;
    info.source = "web identity token";
    return info;
  }
  return info;
}

std::string envApiKeyForProvider(const std::string& providerId) {
  if (providerId == "anthropic") {
    for (const char* name : {"ANTHROPIC_API_KEY", "ANTHROPIC_OAUTH_TOKEN", "ANTHROPIC_AUTH_TOKEN"}) {
      std::string value = envValue(name);
      if (!value.empty()) return value;
    }
  }
  if (providerId == "github-copilot") {
    std::string value = envValue("COPILOT_GITHUB_TOKEN");
    if (!value.empty()) return value;
  }
  const std::string name = pi::ai::apiKeyEnvVar(providerId);
  return envValue(name.c_str());
}

std::string resolveCloudflareField(const std::string& name,
                                   const std::optional<Credential>& credential,
                                   bool useCredential) {
  std::string raw;
  if (useCredential && credential) {
    if (name == "CLOUDFLARE_API_KEY") {
      raw = credential->key;
    } else {
      auto found = credential->env.find(name);
      if (found != credential->env.end()) raw = found->second;
    }
  }
  if (raw.empty()) raw = envValue(name.c_str());
  if (raw.empty()) return {};
  std::string resolved;
  bool wasCommand = false;
  if (resolveConfigValue(raw, credential ? credential->env
                                        : std::map<std::string, std::string>{},
                         &resolved, &wasCommand) &&
      !resolved.empty()) {
    return resolved;
  }
  return raw;
}

// Populates Cloudflare auth (Workers AI / AI Gateway). Returns true when all
// required fields are available and `out` is Ready.
bool fillCloudflareCredential(const std::string& providerId, bool stored,
                              const std::optional<Credential>& credential,
                              ResolvedCredential* out) {
  const bool gateway = providerId == "cloudflare-ai-gateway";
  const bool useCredential = credential.has_value();
  const std::string apiKey =
      resolveCloudflareField("CLOUDFLARE_API_KEY", credential, useCredential);
  const std::string accountId =
      resolveCloudflareField("CLOUDFLARE_ACCOUNT_ID", credential, useCredential);
  const std::string gatewayId =
      gateway ? resolveCloudflareField("CLOUDFLARE_GATEWAY_ID", credential, useCredential)
              : std::string();
  if (apiKey.empty() || accountId.empty() || (gateway && gatewayId.empty())) {
    out->status = CredentialStatus::NotReady;
    out->reason = "credentials_not_configured";
    return false;
  }
  out->status = CredentialStatus::Ready;
  out->type = CredentialType::ApiKey;
  out->value = apiKey;
  out->source = stored ? "stored credential" : "CLOUDFLARE_API_KEY";
  out->env["CLOUDFLARE_ACCOUNT_ID"] = accountId;
  if (gateway) out->env["CLOUDFLARE_GATEWAY_ID"] = gatewayId;
  if (gateway) {
    out->headers.emplace_back("cf-aig-authorization", "Bearer " + apiKey);
    out->suppressedHeaders = {"authorization", "x-api-key"};
  }
  return true;
}

bool fillAzureCredential(bool stored, const std::optional<Credential>& credential,
                         const ResolveOptions& options, ResolvedCredential* out) {
  (void)options;
  auto envLookup = [&](const char* name) -> std::string {
    if (credential) {
      auto found = credential->env.find(name);
      if (found != credential->env.end() && !found->second.empty()) return found->second;
    }
    return envValue(name);
  };
  auto readyBearer = [&](const std::string& token, const std::string& source) {
    out->status = CredentialStatus::Ready;
    out->type = CredentialType::ApiKey;
    out->value = token;
    out->source = source;
    out->authScheme = "entra";
    if (credential) out->env = credential->env;
    return true;
  };
  auto readyApiKey = [&](const std::string& key, const std::string& source) {
    out->status = CredentialStatus::Ready;
    out->type = CredentialType::ApiKey;
    out->value = key;
    out->source = source;
    if (credential) out->env = credential->env;
    return true;
  };
  if (credential && !credential->key.empty()) {
    std::string resolved;
    bool wasCommand = false;
    if (!resolveConfigValue(credential->key, credential->env, &resolved, &wasCommand) ||
        resolved.empty()) {
      out->status = CredentialStatus::Invalid;
      out->reason = "invalid_state";
      out->error = "stored key did not resolve";
      return false;
    }
    return readyApiKey(resolved, stored ? "stored credential" : "models.json");
  }
  for (const char* name : {"AZURE_OPENAI_AD_TOKEN", "AZURE_AD_TOKEN", "AZURE_ACCESS_TOKEN"}) {
    const std::string token = envLookup(name);
    if (!token.empty()) return readyBearer(token, stored ? std::string("stored credential")
                                                          : std::string(name));
  }
  const std::string apiKey = envLookup("AZURE_OPENAI_API_KEY");
  if (!apiKey.empty()) return readyApiKey(apiKey, stored ? "stored credential"
                                                         : "AZURE_OPENAI_API_KEY");
  auto postToken = [&](const std::string& url, const std::vector<std::pair<std::string, std::string>>& form,
                       const std::vector<std::pair<std::string, std::string>>& headers,
                       std::string* tokenOut, std::string* errorOut) -> bool {
    pi::ai::PreparedRequest request;
    request.url = url;
    request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
    request.headers.emplace_back("Accept", "application/json");
    for (const auto& header : headers) request.headers.push_back(header);
    request.body = pi::ai::formUrlEncode(form);
    pi::ai::HttpClient client;
    pi::ai::HttpOptions httpOptions;
    httpOptions.timeoutMs = 15000;
    httpOptions.connectTimeoutMs = 5000;
    pi::ai::HttpResult result = client.post(request, httpOptions);
    if (!result.error.empty()) {
      if (errorOut) *errorOut = result.error;
      return false;
    }
    if (result.status < 200 || result.status >= 300) {
      if (errorOut) *errorOut = "HTTP " + std::to_string(result.status) + ": " + result.body;
      return false;
    }
    std::string parseError;
    pi::ai::Json parsed = pi::ai::Json::parse(result.body, &parseError);
    if (!parseError.empty() || !parsed.isObject()) {
      if (errorOut) *errorOut = "invalid token response";
      return false;
    }
    const pi::ai::Json* token = parsed.find("access_token");
    if (!token || !token->isString() || token->asString().empty()) {
      if (errorOut) *errorOut = "token response missing access_token";
      return false;
    }
    *tokenOut = token->asString();
    return true;
  };
  const std::string tenant = envLookup("AZURE_TENANT_ID");
  const std::string clientId = envLookup("AZURE_CLIENT_ID");
  const std::string clientSecret = envLookup("AZURE_CLIENT_SECRET");
  if (!tenant.empty() && !clientId.empty() && !clientSecret.empty()) {
    std::string authority = envLookup("AZURE_AUTHORITY_HOST");
    if (authority.empty()) authority = "https://login.microsoftonline.com";
    while (!authority.empty() && authority.back() == '/') authority.pop_back();
    std::string token;
    std::string error;
    if (postToken(authority + "/" + tenant + "/oauth2/v2.0/token",
                  {{"client_id", clientId},
                   {"client_secret", clientSecret},
                   {"grant_type", "client_credentials"},
                   {"scope", "https://cognitiveservices.azure.com/.default"}},
                  {}, &token, &error)) {
      return readyBearer(token, stored ? std::string("stored credential")
                                        : std::string("Azure client credentials"));
    }
    out->status = CredentialStatus::Invalid;
    out->reason = "invalid_state";
    out->error = "Azure Entra token request failed: " + error;
    return false;
  }
  const std::string identityEndpoint = envLookup("IDENTITY_ENDPOINT");
  const std::string msiEndpoint = envLookup("MSI_ENDPOINT");
  const std::string imdsOverride = envLookup("AZURE_OPENAI_IMDS_ENDPOINT");
  if (!identityEndpoint.empty() || !msiEndpoint.empty() || !imdsOverride.empty()) {
    const std::string resource = "https%3A%2F%2Fcognitiveservices.azure.com";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<std::pair<std::string, std::string>> form;
    const std::string managedClientId = envLookup("AZURE_OPENAI_MANAGED_IDENTITY_CLIENT_ID");
    if (!managedClientId.empty()) form.emplace_back("client_id", managedClientId);
    if (!identityEndpoint.empty()) {
      url = identityEndpoint + "?api-version=2019-08-01&resource=" + resource;
      for (const auto& item : form) url += "&" + pi::ai::formUrlEncode({item});
      const std::string header = envLookup("IDENTITY_HEADER");
      if (!header.empty()) headers.emplace_back("X-IDENTITY-HEADER", header);
      headers.emplace_back("Metadata", "true");
    } else if (!msiEndpoint.empty()) {
      url = msiEndpoint + "?api-version=2017-09-01&resource=" + resource;
      for (const auto& item : form) url += "&" + pi::ai::formUrlEncode({item});
      headers.emplace_back("Metadata", "true");
    } else {
      std::string endpoint = imdsOverride;
      while (!endpoint.empty() && endpoint.back() == '/') endpoint.pop_back();
      url = endpoint + "/metadata/identity/oauth2/token?api-version=2018-02-01&resource=" + resource;
      for (const auto& item : form) url += "&" + pi::ai::formUrlEncode({item});
      headers.emplace_back("Metadata", "true");
    }
    pi::ai::PreparedRequest request;
    request.url = url;
    request.headers.emplace_back("Accept", "application/json");
    for (const auto& header : headers) request.headers.push_back(header);
    pi::ai::HttpClient client;
    pi::ai::HttpOptions httpOptions;
    httpOptions.timeoutMs = 3000;
    httpOptions.connectTimeoutMs = 2000;
    pi::ai::HttpResult result = client.get(request, httpOptions);
    if (!result.error.empty()) {
      out->status = CredentialStatus::Invalid;
      out->reason = "invalid_state";
      out->error = "Azure managed identity request failed: " + result.error;
      return false;
    }
    if (result.status < 200 || result.status >= 300) {
      out->status = CredentialStatus::Invalid;
      out->reason = "invalid_state";
      out->error = "Azure managed identity request failed: HTTP " +
                   std::to_string(result.status);
      return false;
    }
    std::string parseError;
    pi::ai::Json parsed = pi::ai::Json::parse(result.body, &parseError);
    const pi::ai::Json* token = parsed.isObject() ? parsed.find("access_token") : nullptr;
    if (!parseError.empty() || !token || !token->isString() || token->asString().empty()) {
      out->status = CredentialStatus::Invalid;
      out->reason = "invalid_state";
      out->error = "Azure managed identity response missing access_token";
      return false;
    }
    return readyBearer(token->asString(), stored ? std::string("stored credential")
                                                  : std::string("Azure managed identity"));
  }
  out->status = CredentialStatus::NotReady;
  out->reason = "credentials_not_configured";
  return false;
}

bool fillVertexCredential(bool stored, const std::optional<Credential>& credential,
                          ResolvedCredential* out) {
  auto envLookup = [&](const char* name) -> std::string {
    if (credential) {
      auto found = credential->env.find(name);
      if (found != credential->env.end() && !found->second.empty()) return found->second;
    }
    return envValue(name);
  };
  std::string key;
  bool keyFromCredential = false;
  if (credential && !credential->key.empty()) {
    std::string resolved;
    bool wasCommand = false;
    if (!resolveConfigValue(credential->key, credential->env, &resolved, &wasCommand) ||
        resolved.empty()) {
      out->status = CredentialStatus::Invalid;
      out->reason = "invalid_state";
      out->error = "stored key did not resolve";
      return false;
    }
    key = resolved;
    keyFromCredential = true;
  } else {
    key = envValue("GOOGLE_CLOUD_API_KEY");
  }
  if (!key.empty()) {
    out->status = CredentialStatus::Ready;
    out->type = CredentialType::ApiKey;
    out->value = key;
    out->source = keyFromCredential ? "stored credential" : "GOOGLE_CLOUD_API_KEY";
    if (credential) out->env = credential->env;
    return true;
  }
  std::map<std::string, std::string> env = credential ? credential->env
                                                       : std::map<std::string, std::string>{};
  std::string adcPath;
  const bool hasCredentials = pi::ai::hasGoogleVertexAdcCredentials(env, &adcPath);
  std::string project = envLookup("GOOGLE_CLOUD_PROJECT");
  if (project.empty()) project = envLookup("GCLOUD_PROJECT");
  const std::string location = envLookup("GOOGLE_CLOUD_LOCATION");
  if (hasCredentials && !project.empty() && !location.empty()) {
    out->status = CredentialStatus::Ready;
    out->type = CredentialType::ApiKey;
    out->value = "gcp-vertex-credentials";
    out->source = stored ? "stored credential" : "gcloud application default credentials";
    out->env = env;
    out->env["GOOGLE_APPLICATION_CREDENTIALS"] = adcPath;
    out->env["GOOGLE_CLOUD_PROJECT"] = project;
    out->env["GOOGLE_CLOUD_LOCATION"] = location;
    return true;
  }
  out->status = CredentialStatus::NotReady;
  out->reason = "credentials_not_configured";
  return false;
}

bool fillLlamaCredential(bool stored, const std::optional<Credential>& credential,
                         ResolvedCredential* out) {
  std::string serverUrl;
  if (credential && credential->env.count("LLAMA_BASE_URL")) {
    serverUrl = trimWhitespace(credential->env.at("LLAMA_BASE_URL"));
  }
  if (serverUrl.empty()) serverUrl = trimWhitespace(envValue("LLAMA_BASE_URL"));
  if (serverUrl.empty()) {
    out->status = CredentialStatus::NotReady;
    out->reason = "credentials_not_configured";
    return false;
  }
  std::string normalized;
  try {
    normalized = pi::ai::normalizeLlamaServerUrl(serverUrl);
  } catch (const std::exception& exception) {
    out->status = CredentialStatus::Invalid;
    out->reason = "invalid_state";
    out->error = exception.what();
    return false;
  }
  std::string apiKey;
  if (credential && !credential->key.empty()) {
    std::string value;
    bool wasCommand = false;
    if (!resolveConfigValue(credential->key, credential->env, &value, &wasCommand) ||
        value.empty()) {
      out->status = CredentialStatus::Invalid;
      out->reason = "invalid_state";
      out->error = "stored key did not resolve";
      return false;
    }
    apiKey = value;
  } else {
    apiKey = envValue("LLAMA_API_KEY");
    if (apiKey.empty()) apiKey = "local";
  }
  out->status = CredentialStatus::Ready;
  out->type = CredentialType::ApiKey;
  out->value = apiKey;
  out->source = stored ? "stored credential" : "LLAMA_BASE_URL";
  out->baseUrl = pi::ai::llamaInferenceUrl(normalized);
  if (credential) out->env = credential->env;
  out->env["LLAMA_BASE_URL"] = normalized;
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// AuthStore
// ---------------------------------------------------------------------------

AuthStore::AuthStore(std::filesystem::path writePath,
                     std::filesystem::path fallbackReadPath)
    : writePath_(std::move(writePath)), fallbackReadPath_(std::move(fallbackReadPath)) {}

bool AuthStore::readCredential(const std::string& provider, std::optional<Json>* out,
                               std::string* error) const {
  if (out) out->reset();
  auto readFrom = [&](const fs::path& path, bool* missing) -> bool {
    Json root;
    if (!readAuthObject(path, &root, missing, error)) return false;
    if (missing && *missing) return true;
    if (const Json* value = root.find(provider)) {
      if (out) *out = *value;
      return true;
    }
    return true;
  };
  bool missing = false;
  if (!readFrom(writePath_, &missing)) return false;
  if (out && out->has_value()) return true;
  if (!fallbackReadPath_.empty() &&
      fallbackReadPath_.lexically_normal() != writePath_.lexically_normal()) {
    bool fallbackMissing = false;
    if (!readFrom(fallbackReadPath_, &fallbackMissing)) return false;
  }
  return true;
}

bool AuthStore::listProviders(std::vector<std::string>* out, std::string* error) const {
  std::set<std::string> providers;
  auto readFrom = [&](const fs::path& path) -> bool {
    Json root;
    bool missing = false;
    if (!readAuthObject(path, &root, &missing, error)) return false;
    if (missing) return true;
    for (const auto& kv : root.asObject()) providers.insert(kv.first);
    return true;
  };
  if (!readFrom(writePath_)) return false;
  if (!fallbackReadPath_.empty() &&
      fallbackReadPath_.lexically_normal() != writePath_.lexically_normal()) {
    if (!readFrom(fallbackReadPath_)) return false;
  }
  if (out) out->assign(providers.begin(), providers.end());
  return true;
}

bool AuthStore::modifyCredential(const std::string& provider, const Transform& transform,
                                 std::optional<Json>* result, std::string* error) const {
  if (result) result->reset();
  FileLock lock(lockPathFor(writePath_));
  if (!lock.acquire(error)) return false;
  Json root;
  bool missing = false;
  if (!readAuthObject(writePath_, &root, &missing, error)) return false;
  std::optional<Json> current;
  if (const Json* existing = root.find(provider)) current = *existing;
  std::optional<Json> next;
  try {
    next = transform(current);
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return false;
  }
  if (next.has_value()) {
    root.set(provider, *next);
    if (!writeAuthObject(writePath_, root, error)) return false;
    if (result) *result = next;
  } else {
    if (result) *result = current;
  }
  return true;
}

bool AuthStore::removeCredential(const std::string& provider, std::string* error) const {
  FileLock lock(lockPathFor(writePath_));
  if (!lock.acquire(error)) return false;
  Json root;
  bool missing = false;
  if (!readAuthObject(writePath_, &root, &missing, error)) return false;
  if (missing || !root.has(provider)) return true;
  root.erase(provider);
  return writeAuthObject(writePath_, root, error);
}

// ---------------------------------------------------------------------------
// Config value resolution
// ---------------------------------------------------------------------------

bool resolveConfigValue(const std::string& config,
                        const std::map<std::string, std::string>& envOverride,
                        std::string* out, bool* wasCommand) {
  return pi::ai::resolveConfigValue(config, envOverride, out, wasCommand, nullptr, true);
}

// ---------------------------------------------------------------------------
// OAuth flow registry
// ---------------------------------------------------------------------------

void OAuthFlowRegistry::registerFlow(OAuthFlow flow) {
  if (flow.providerId.empty()) return;
  flows_[flow.providerId] = std::move(flow);
}

const OAuthFlow* OAuthFlowRegistry::find(const std::string& providerId) const {
  auto found = flows_.find(providerId);
  return found == flows_.end() ? nullptr : &found->second;
}

std::vector<std::string> OAuthFlowRegistry::providerIds() const {
  std::vector<std::string> ids;
  for (const auto& kv : flows_) ids.push_back(kv.first);
  return ids;
}

void registerBuiltinProviderOAuthFlows(OAuthFlowRegistry& registry);

OAuthFlowRegistry& builtinOAuthFlows() {
  static OAuthFlowRegistry registry = []() {
    OAuthFlowRegistry built;
    registerBuiltinProviderOAuthFlows(built);
    return built;
  }();
  return registry;
}

// ---------------------------------------------------------------------------
// Credential resolution
// ---------------------------------------------------------------------------

std::string credentialStatusString(CredentialStatus status) {
  switch (status) {
    case CredentialStatus::Ready: return "ready";
    case CredentialStatus::NotReady: return "not_ready";
    case CredentialStatus::Invalid: return "invalid";
  }
  return "invalid";
}

std::string credentialTypeString(CredentialType type) {
  return type == CredentialType::OAuth ? "oauth" : "api_key";
}

ResolvedCredential resolveProviderCredential(const std::string& providerId,
                                             const AuthStore& store,
                                             const OAuthFlowRegistry& flows,
                                             const ResolveOptions& options) {
  ResolvedCredential out;
  out.provider = providerId;
  if (!options.providerKnown) {
    out.status = CredentialStatus::NotReady;
    out.reason = "provider_not_found";
    return out;
  }

  std::optional<Json> raw;
  std::string readError;
  if (!store.readCredential(providerId, &raw, &readError)) {
    out.status = CredentialStatus::Invalid;
    out.reason = "invalid_state";
    out.error = readError;
    return out;
  }

  const int64_t now = options.nowMs > 0 ? options.nowMs : systemNowMs();

  if (providerId == "amazon-bedrock") {
    if (raw.has_value()) {
      out.hasStoredCredential = true;
      std::string parseError;
      auto credential = Credential::fromJson(*raw, &parseError);
      if (!credential) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = "Invalid auth.json credential for provider \"amazon-bedrock\": " +
                    (parseError.empty() ? "invalid entry" : parseError);
        return out;
      }
      if (credential->isApiKey()) {
        out.type = CredentialType::ApiKey;
        out.source = "stored credential";
        out.env = credential->env;
        if (!credential->key.empty()) {
          std::string resolvedValue;
          if (!resolveConfigValue(credential->key, credential->env, &resolvedValue, nullptr) ||
              resolvedValue.empty()) {
            out.status = CredentialStatus::Invalid;
            out.reason = "invalid_state";
            out.error = "stored key did not resolve";
            return out;
          }
          out.status = CredentialStatus::Ready;
          out.value = resolvedValue;
          return out;
        }
        BedrockChainInfo chain = detectBedrockChain(credential->env);
        if (chain.available) {
          out.status = CredentialStatus::Ready;
          out.value.clear();
          if (credential->env.count("AWS_PROFILE")) out.source = "stored credential";
          else out.source = chain.source;
          return out;
        }
        out.status = CredentialStatus::NotReady;
        out.reason = "credentials_not_configured";
        return out;
      }
    } else {
      BedrockChainInfo chain = detectBedrockChain({});
      if (chain.available) {
        out.status = CredentialStatus::Ready;
        out.type = CredentialType::ApiKey;
        out.source = chain.source;
        return out;
      }
    }
  }

  if (raw.has_value()) {
    out.hasStoredCredential = true;
    std::string parseError;
    auto credential = Credential::fromJson(*raw, &parseError);
    if (!credential) {
      out.status = CredentialStatus::Invalid;
      out.reason = "invalid_state";
      out.error = "Invalid auth.json credential for provider \"" + providerId + "\": " +
                  (parseError.empty() ? "invalid entry" : parseError);
      return out;
    }
    if (credential->isApiKey()) {
      out.type = CredentialType::ApiKey;
      out.source = "stored credential";
      out.env = credential->env;
      if (providerId == "google-vertex") {
        fillVertexCredential(true, credential, &out);
        return out;
      }
      if (providerId == "llama.cpp") {
        fillLlamaCredential(true, credential, &out);
        return out;
      }
      if (providerId == "azure") {
        if (fillAzureCredential(true, credential, options, &out) ||
            out.status == CredentialStatus::Invalid) {
          return out;
        }
      }
      if (pi::ai::isCloudflareProvider(providerId)) {
        if (credential->key.empty()) {
          out.status = CredentialStatus::NotReady;
          out.reason = "credentials_not_configured";
          return out;
        }
        std::string value;
        bool wasCommand = false;
        if (!resolveConfigValue(credential->key, credential->env, &value, &wasCommand)) {
          out.status = CredentialStatus::Invalid;
          out.reason = "invalid_state";
          out.error = "stored key did not resolve";
          return out;
        }
        // Temporarily use the resolved key by passing a shallow copy.
        Credential resolvedCredential = *credential;
        resolvedCredential.key = value;
        fillCloudflareCredential(providerId, true, resolvedCredential, &out);
        return out;
      }
      if (credential->key.empty()) {
        out.status = CredentialStatus::NotReady;
        out.reason = "credentials_not_configured";
        return out;
      }
      std::string value;
      bool wasCommand = false;
      if (!resolveConfigValue(credential->key, credential->env, &value, &wasCommand)) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = "stored key did not resolve";
        return out;
      }
      out.status = CredentialStatus::Ready;
      out.value = value;
      return out;
    }

    out.type = CredentialType::OAuth;
    out.storedIsOAuth = true;
    out.source = "OAuth";
    const OAuthFlow* flow = flows.find(providerId);
    const int64_t minimumValidityMs =
        std::max<int64_t>(5 * 60 * 1000, options.minExpiryMs);
    const bool expired = credential->expires <= now;
    const bool insufficient = credential->expires <= now + minimumValidityMs;
    Json currentJson = *raw;

    if (insufficient && options.allowRefresh) {
      if (!flow || (!flow->refresh && !flow->refreshWithBaseUrl)) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = expired ? "OAuth credentials expired; sign in again"
                            : "OAuth token does not have enough remaining validity";
        return out;
      }
      std::string refreshError;
      std::string modifyError;
      Json refreshedJson;
      bool refreshed = false;
      std::optional<Json> stored;
      const Json originalJson = *raw;
      const bool modified = store.modifyCredential(
          providerId,
          [&](const std::optional<Json>& current) -> std::optional<Json> {
            std::optional<Json> base =
                current.has_value() ? current : std::optional<Json>(originalJson);
            if (!base.has_value()) return std::nullopt;
            auto baseCredential = Credential::fromJson(*base, &refreshError);
            if (!baseCredential || !baseCredential->isOAuth()) {
              if (refreshError.empty()) refreshError = "stored OAuth credential is invalid";
              return std::nullopt;
            }
            if (baseCredential->expires > now + minimumValidityMs) {
              refreshedJson = *base;
              refreshed = true;
              return std::nullopt;
            }
            Json updated;
            const bool refreshOk =
                flow->refreshWithBaseUrl
                    ? flow->refreshWithBaseUrl(*base, options.configuredBaseUrl, &updated,
                                               &refreshError)
                    : flow->refresh(*base, &updated, &refreshError);
            if (!refreshOk) return std::nullopt;
            std::string updatedError;
            auto updatedCredential = Credential::fromJson(updated, &updatedError);
            if (!updatedCredential || !updatedCredential->isOAuth()) {
              refreshError = updatedError.empty() ? "OAuth refresh returned an invalid credential"
                                                  : updatedError;
              return std::nullopt;
            }
            refreshedJson = updated;
            refreshed = true;
            return updated;
          },
          &stored, &modifyError);
      if (!modified) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = modifyError.empty() ? "failed to update auth.json" : modifyError;
        return out;
      }
      if (!refreshed) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = refreshError.empty() ? "OAuth token refresh failed" : refreshError;
        return out;
      }
      currentJson = refreshedJson;
      auto updatedCredential = Credential::fromJson(currentJson, &parseError);
      if (!updatedCredential || !updatedCredential->isOAuth()) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = "OAuth refresh returned an invalid credential";
        return out;
      }
      credential = *updatedCredential;
    }

    out.value = credential->access;
    if (flow && (flow->applyAuth || flow->applyAuthWithBaseUrl)) {
      pi::ai::ProviderConfig derived;
      derived.id = providerId;
      std::string applyError;
      bool applyOk = true;
      if (flow->applyAuthWithBaseUrl) {
        applyOk = flow->applyAuthWithBaseUrl(currentJson, options.configuredBaseUrl,
                                             &derived, &applyError);
      } else {
        flow->applyAuth(currentJson, &derived);
      }
      if (!applyOk) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = applyError.empty() ? "OAuth credential could not be applied" : applyError;
        return out;
      }
      if (!derived.apiKey.empty()) out.value = derived.apiKey;
      out.headers = derived.headers;
      out.baseUrl = derived.baseUrl;
    }
    out.status = CredentialStatus::Ready;
    return out;
  }

  // No stored credential: environment, then configured models.json key.
  if (providerId == "google-vertex") {
    fillVertexCredential(false, std::nullopt, &out);
    if (out.status == CredentialStatus::Ready || out.status == CredentialStatus::Invalid) {
      return out;
    }
    if (!options.configuredApiKey.empty()) {
      if (pi::ai::isCommandConfigValue(options.configuredApiKey)) {
        out.status = CredentialStatus::Ready;
        out.type = CredentialType::ApiKey;
        out.value = options.configuredApiKey;
        out.source = options.configuredApiKeySource;
        out.isCommand = true;
        return out;
      }
      std::string value;
      bool wasCommand = false;
      if (!resolveConfigValue(options.configuredApiKey, {}, &value, &wasCommand) ||
          value.empty()) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = "configured API key did not resolve";
        return out;
      }
      out.status = CredentialStatus::Ready;
      out.type = CredentialType::ApiKey;
      out.value = value;
      out.source = options.configuredApiKeySource;
      return out;
    }
    return out;
  }
  if (providerId == "llama.cpp") {
    fillLlamaCredential(false, std::nullopt, &out);
    return out;
  }
  if (pi::ai::isCloudflareProvider(providerId)) {
    const std::string envKey = envValue("CLOUDFLARE_API_KEY");
    if (!envKey.empty()) {
      fillCloudflareCredential(providerId, false, std::nullopt, &out);
      return out;
    }
    if (!options.configuredApiKey.empty()) {
      std::string value;
      bool wasCommand = false;
      if (!resolveConfigValue(options.configuredApiKey, {}, &value, &wasCommand) || value.empty()) {
        out.status = CredentialStatus::Invalid;
        out.reason = "invalid_state";
        out.error = "configured API key did not resolve";
        return out;
      }
      Credential configuredCredential;
      configuredCredential.type = "api_key";
      configuredCredential.key = value;
      fillCloudflareCredential(providerId, false, configuredCredential, &out);
      out.source = options.configuredApiKeySource;
      return out;
    }
    out.status = CredentialStatus::NotReady;
    out.reason = "credentials_not_configured";
    return out;
  }
  if (providerId == "azure") {
    if (fillAzureCredential(false, std::nullopt, options, &out) ||
        out.status == CredentialStatus::Invalid) {
      return out;
    }
  }
  const std::string envKey = envApiKeyForProvider(providerId);
  if (!envKey.empty()) {
    out.status = CredentialStatus::Ready;
    out.type = CredentialType::ApiKey;
    out.value = envKey;
    out.source = pi::ai::apiKeyEnvVar(providerId);
    if (out.source.empty()) out.source = "environment";
    return out;
  }
  if (!options.configuredApiKey.empty()) {
    if (pi::ai::isCommandConfigValue(options.configuredApiKey)) {
      // models.json !command values are resolved at request time (uncached);
      // readiness checks treat them as configured without executing them.
      out.status = CredentialStatus::Ready;
      out.type = CredentialType::ApiKey;
      out.value = options.configuredApiKey;
      out.source = options.configuredApiKeySource;
      out.isCommand = true;
      return out;
    }
    std::string value;
    bool wasCommand = false;
    if (!resolveConfigValue(options.configuredApiKey, {}, &value, &wasCommand) || value.empty()) {
      out.status = CredentialStatus::Invalid;
      out.reason = "invalid_state";
      out.error = "configured API key did not resolve";
      return out;
    }
    out.status = CredentialStatus::Ready;
    out.type = CredentialType::ApiKey;
    out.value = value;
    out.source = options.configuredApiKeySource;
    return out;
  }

  out.status = CredentialStatus::NotReady;
  out.reason = "credentials_not_configured";
  return out;
}

}  // namespace pi::runtime
