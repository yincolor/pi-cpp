#include "pi/ai/google_vertex_auth.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <vector>

#ifdef _WIN32
#include <stdlib.h>
#else
#include <unistd.h>
#endif

#ifdef PI_CPP_HAS_OPENSSL
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#endif

#include "pi/ai/http.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/sha256.hpp"

namespace pi::ai {

namespace {

constexpr const char* kScope = "https://www.googleapis.com/auth/cloud-platform";
constexpr const char* kDefaultTokenUri = "https://oauth2.googleapis.com/token";
constexpr const char* kNoAdcFound =
    "Could not load the default credentials. Browse to "
    "https://cloud.google.com/docs/authentication/getting-started for more information.";
constexpr int64_t kEagerRefreshMs = 5 * 60 * 1000;

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string envLookup(const std::map<std::string, std::string>& env, const char* name) {
  auto found = env.find(name);
  if (found != env.end() && !found->second.empty()) return found->second;
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string stringField(const Json& value, const char* key) {
  const Json* field = value.find(key);
  if (!field || !field->isString()) return {};
  return field->asString();
}

std::string expandHome(const std::string& path) {
  if (path.empty() || path[0] != '~') return path;
  const char* home = std::getenv("HOME");
#ifdef _WIN32
  if (!home || !*home) home = std::getenv("USERPROFILE");
#endif
  if (!home) return path;
  if (path.size() == 1) return home;
  if (path[1] == '/' || path[1] == '\\') return std::string(home) + path.substr(1);
  return path;
}

std::string defaultAdcPath() {
  std::error_code ec;
#ifdef _WIN32
  const char* appData = std::getenv("APPDATA");
  if (appData && *appData) {
    return (std::filesystem::path(appData) / "gcloud" /
            "application_default_credentials.json")
        .string();
  }
  return "~/.config/gcloud/application_default_credentials.json";
#else
  const char* home = std::getenv("HOME");
  if (home && *home) {
    return (std::filesystem::path(home) / ".config" / "gcloud" /
            "application_default_credentials.json")
        .string();
  }
  return "~/.config/gcloud/application_default_credentials.json";
#endif
}

bool fileExists(const std::string& path) {
  std::error_code ec;
  return std::filesystem::is_regular_file(expandHome(path), ec) && !ec;
}

bool onGoogleCloud(const std::map<std::string, std::string>& env) {
  const std::string detection = envLookup(env, "METADATA_SERVER_DETECTION");
  if (detection == "assume-present") return true;
  if (detection == "none") return false;
  if (!envLookup(env, "GCE_METADATA_HOST").empty()) return true;
  for (const char* name : {"CLOUD_RUN_JOB", "FUNCTION_NAME", "K_SERVICE"}) {
    if (!envLookup(env, name).empty()) return true;
  }
#ifdef __linux__
  std::error_code ec;
  if (!std::filesystem::exists("/sys/class/dmi/id/bios_date", ec) || ec) return false;
  std::ifstream vendor("/sys/class/dmi/id/bios_vendor");
  std::string content((std::istreambuf_iterator<char>(vendor)), std::istreambuf_iterator<char>());
  return content.find("Google") != std::string::npos;
#else
  return false;
#endif
}

std::string base64DecodePem(const std::string& pem) {
  std::ostringstream body;
  std::istringstream lines(pem);
  std::string line;
  bool started = false;
  while (std::getline(lines, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
      line.pop_back();
    }
    if (!started) {
      if (line.rfind("-----BEGIN", 0) == 0) started = true;
      continue;
    }
    if (line.rfind("-----END", 0) == 0) break;
    body << line;
  }
  return body.str();
}

bool jwtSignRs256(const std::string& pem, const std::string& signingInput,
                  std::string* signatureOut, std::string* error) {
#ifdef PI_CPP_HAS_OPENSSL
  BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
  if (!bio) {
    if (error) *error = "Failed to sign the service account assertion";
    return false;
  }
  EVP_PKEY* pkey = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  if (!pkey) {
    if (error) *error = "private_key is not a PKCS#8 RSA key";
    return false;
  }
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  bool ok = false;
  if (ctx && EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
      EVP_DigestSignUpdate(ctx, signingInput.data(), signingInput.size()) == 1) {
    size_t signatureLength = 0;
    if (EVP_DigestSignFinal(ctx, nullptr, &signatureLength) == 1 && signatureLength > 0) {
      std::vector<uint8_t> signature(signatureLength);
      if (EVP_DigestSignFinal(ctx, signature.data(), &signatureLength) == 1) {
        *signatureOut =
            base64UrlEncode(signature.data(), signatureLength);
        ok = true;
      }
    }
  }
  if (!ok && error) *error = "Failed to sign the service account assertion";
  if (ctx) EVP_MD_CTX_free(ctx);
  EVP_PKEY_free(pkey);
  return ok;
#else
  (void)pem;
  (void)signingInput;
  (void)signatureOut;
  if (error) *error = "Service account credentials require OpenSSL support in this build";
  return false;
#endif
}

std::string signServiceAccountAssertion(const std::string& email, const std::string& privateKey,
                                        const std::string& audience, int64_t issuedAt,
                                        std::string* error) {
  if (base64DecodePem(privateKey).empty()) {
    if (error) *error = "private_key is not a PEM encoded key";
    return {};
  }
  Json header = Json::object();
  header.set("alg", "RS256");
  Json claims = Json::object();
  claims.set("iss", email);
  claims.set("scope", kScope);
  claims.set("aud", audience);
  claims.set("exp", issuedAt + 3600);
  claims.set("iat", issuedAt);
  const std::string signingInput = base64UrlEncode(header.dump()) + "." + base64UrlEncode(claims.dump());
  std::string signature;
  if (!jwtSignRs256(privateKey, signingInput, &signature, error)) return {};
  return signingInput + "." + signature;
}

bool parseTokenResponse(const HttpResult& result, const std::string& body, std::string* token,
                        int64_t* expiresInSeconds, std::string* error) {
  std::string parseError;
  Json parsed = Json::parse(body, &parseError);
  if (result.status < 200 || result.status >= 300) {
    std::string detail;
    if (parseError.empty() && parsed.isObject()) {
      const std::string err = parsed.stringOr("error");
      const std::string description = parsed.stringOr("error_description");
      if (!err.empty() && !description.empty()) detail = err + ": " + description;
      else if (!err.empty()) detail = err;
    }
    if (detail.empty()) {
      detail = body;
      while (!detail.empty() && std::isspace(static_cast<unsigned char>(detail.back()))) detail.pop_back();
      size_t begin = 0;
      while (begin < detail.size() && std::isspace(static_cast<unsigned char>(detail[begin]))) ++begin;
      detail = detail.substr(begin);
    }
    if (error) {
      *error = "Failed to refresh Google access token (" + std::to_string(result.status) + ")" +
               (detail.empty() ? std::string() : ": " + detail);
    }
    return false;
  }
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) *error = "Google token response was not valid JSON";
    return false;
  }
  const Json* access = parsed.find("access_token");
  if (!access || !access->isString() || access->asString().empty()) {
    if (error) *error = "Google token response did not include an access_token";
    return false;
  }
  *token = access->asString();
  *expiresInSeconds = parsed.intOr("expires_in", 3600);
  return true;
}

bool postTokenForm(const std::string& url, const std::vector<std::pair<std::string, std::string>>& form,
                   std::string* token, int64_t* expiresInSeconds, std::string* error) {
  PreparedRequest request;
  request.url = url;
  request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
  request.headers.emplace_back("Accept", "application/json");
  request.body = formUrlEncode(form);
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = 30000;
  options.connectTimeoutMs = 15000;
  HttpResult result = client.post(request, options);
  if (!result.error.empty()) {
    if (error) {
      *error = "Google token request failed: " +
               (result.error == "aborted" ? std::string("aborted") : result.error);
    }
    return false;
  }
  return parseTokenResponse(result, result.body, token, expiresInSeconds, error);
}

struct CachedToken {
  GoogleVertexToken token;
  int64_t expiresAt = 0;
};

std::mutex& tokenCacheMutex() {
  static std::mutex mutex;
  return mutex;
}

std::map<std::string, CachedToken>& tokenCache() {
  static std::map<std::string, CachedToken> cache;
  return cache;
}

bool cachedToken(const std::string& key, GoogleVertexToken* out) {
  std::lock_guard<std::mutex> lock(tokenCacheMutex());
  auto found = tokenCache().find(key);
  if (found == tokenCache().end()) return false;
  if (found->second.expiresAt - kEagerRefreshMs <= nowMs()) return false;
  *out = found->second.token;
  return true;
}

void storeCachedToken(const std::string& key, const GoogleVertexToken& token, int64_t expiresAt) {
  std::lock_guard<std::mutex> lock(tokenCacheMutex());
  tokenCache()[key] = CachedToken{token, expiresAt};
}

bool fetchFromFile(const std::string& path, const std::map<std::string, std::string>& env,
                   GoogleVertexToken* out, int64_t* expiresAtSec, std::string* error) {
  const bool explicitPath = !envLookup(env, "GOOGLE_APPLICATION_CREDENTIALS").empty();
  std::ifstream stream(expandHome(path), std::ios::binary);
  auto readError = [&](const std::string& detail) {
    if (explicitPath) {
      if (error) {
        *error = "Unable to read the credential file specified by the "
                 "GOOGLE_APPLICATION_CREDENTIALS environment variable: " + detail;
      }
    } else if (error) {
      *error = detail;
    }
  };
  if (!stream) {
    readError(path + ": cannot open file");
    return false;
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  std::string body = buffer.str();
  if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
      static_cast<unsigned char>(body[1]) == 0xBB &&
      static_cast<unsigned char>(body[2]) == 0xBF) {
    body.erase(0, 3);
  }
  std::string parseError;
  Json credentials = Json::parse(body, &parseError);
  if (!parseError.empty() || !credentials.isObject()) {
    readError(parseError.empty() ? "expected object" : parseError);
    return false;
  }
  const std::string type = stringField(credentials, "type");
  const std::string tokenUri = stringField(credentials, "token_uri").empty()
                                   ? std::string(kDefaultTokenUri)
                                   : stringField(credentials, "token_uri");
  std::vector<std::pair<std::string, std::string>> form;
  if (type == "authorized_user") {
    const std::string clientId = stringField(credentials, "client_id");
    const std::string clientSecret = stringField(credentials, "client_secret");
    const std::string refresh = stringField(credentials, "refresh_token");
    if (clientId.empty()) {
      if (error) *error = "The incoming JSON object does not contain a client_id field";
      return false;
    }
    if (clientSecret.empty()) {
      if (error) *error = "The incoming JSON object does not contain a client_secret field";
      return false;
    }
    if (refresh.empty()) {
      if (error) *error = "The incoming JSON object does not contain a refresh_token field";
      return false;
    }
    form = {{"client_id", clientId},
            {"client_secret", clientSecret},
            {"refresh_token", refresh},
            {"grant_type", "refresh_token"}};
  } else {
    const std::string email = stringField(credentials, "client_email");
    const std::string key = stringField(credentials, "private_key");
    if (email.empty()) {
      if (error) *error = "The incoming JSON object does not contain a client_email field";
      return false;
    }
    if (key.empty()) {
      if (error) *error = "The incoming JSON object does not contain a private_key field";
      return false;
    }
    const std::string assertion =
        signServiceAccountAssertion(email, key, tokenUri, nowMs() / 1000, error);
    if (assertion.empty()) return false;
    form = {{"grant_type", "urn:ietf:params:oauth:grant-type:jwt-bearer"},
            {"assertion", assertion}};
  }
  std::string token;
  int64_t expiresIn = 3600;
  if (!postTokenForm(tokenUri, form, &token, &expiresIn, error)) return false;
  GoogleVertexToken result;
  result.accessToken = token;
  const std::string quota = stringField(credentials, "quota_project_id");
  if (!quota.empty()) result.quotaProject = quota;
  const std::string envQuota = envLookup(env, "GOOGLE_CLOUD_QUOTA_PROJECT");
  if (!envQuota.empty()) result.quotaProject = envQuota;
  *out = result;
  *expiresAtSec = expiresIn;
  return true;
}

bool fetchFromMetadata(const std::string& host, GoogleVertexToken* out, int64_t* expiresAtSec,
                       std::string* error) {
  std::string url = "http://" + host + "/computeMetadata/v1/instance/service-accounts/default/token";
  url += "?scopes=" + formUrlEncode({{"scopes", kScope}}).substr(7);
  PreparedRequest request;
  request.url = url;
  request.headers.emplace_back("Metadata-Flavor", "Google");
  request.headers.emplace_back("Accept", "application/json");
  HttpClient client;
  HttpOptions options;
  options.timeoutMs = 10000;
  options.connectTimeoutMs = 5000;
  HttpResult result = client.get(request, options);
  if (!result.error.empty()) {
    if (error) {
      *error = std::string(kNoAdcFound) + " Metadata server request failed: " + result.error;
    }
    return false;
  }
  if (!parseTokenResponse(result, result.body, &out->accessToken, expiresAtSec, error)) {
    if (error) *error = std::string(kNoAdcFound) + " " + *error;
    return false;
  }
  *expiresAtSec = *expiresAtSec > 0 ? *expiresAtSec : 3600;
  return true;
}

}  // namespace

bool hasGoogleVertexAdcCredentials(const std::map<std::string, std::string>& env,
                                   std::string* resolvedPath) {
  const std::string explicitPath = envLookup(env, "GOOGLE_APPLICATION_CREDENTIALS");
  if (!explicitPath.empty()) {
    if (fileExists(explicitPath)) {
      if (resolvedPath) *resolvedPath = explicitPath;
      return true;
    }
    return false;
  }
  const std::string path = defaultAdcPath();
  if (fileExists(path)) {
    if (resolvedPath) *resolvedPath = path;
    return true;
  }
  return false;
}

bool fetchGoogleVertexToken(const std::map<std::string, std::string>& env, GoogleVertexToken* out,
                            std::string* error) {
  const std::string explicitPath = envLookup(env, "GOOGLE_APPLICATION_CREDENTIALS");
  std::string filePath;
  bool useMetadata = false;
  std::string metadataHost;
  if (!explicitPath.empty()) {
    filePath = explicitPath;
  } else {
    const std::string defaultPath = defaultAdcPath();
    if (fileExists(defaultPath)) {
      filePath = defaultPath;
    } else if (onGoogleCloud(env)) {
      useMetadata = true;
      metadataHost = envLookup(env, "GCE_METADATA_HOST");
      if (metadataHost.empty()) metadataHost = envLookup(env, "GCE_METADATA_IP");
      if (metadataHost.empty()) metadataHost = "metadata.google.internal";
    } else {
      if (error) *error = kNoAdcFound;
      return false;
    }
  }
  const std::string cacheKey = useMetadata ? "metadata:" + metadataHost : "file:" + filePath;
  if (cachedToken(cacheKey, out)) return true;
  GoogleVertexToken token;
  int64_t expiresIn = 3600;
  bool ok = useMetadata ? fetchFromMetadata(metadataHost, &token, &expiresIn, error)
                        : fetchFromFile(filePath, env, &token, &expiresIn, error);
  if (!ok) return false;
  const int64_t expiresAt = nowMs() + std::max<int64_t>(0, expiresIn) * 1000;
  storeCachedToken(cacheKey, token, expiresAt);
  if (out) *out = token;
  return true;
}

void clearGoogleVertexTokenCache() {
  std::lock_guard<std::mutex> lock(tokenCacheMutex());
  tokenCache().clear();
}

}  // namespace pi::ai
