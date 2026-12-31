#include "mcp_oauth.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "pi/ai/http.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/sha256.hpp"

namespace pi::runtime::detail {

namespace {

namespace fs = std::filesystem;
using pi::ai::OAuthCallbackOptions;
using pi::ai::OAuthCallbackServer;

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string trim(std::string value) {
  size_t b = 0;
  while (b < value.size() && std::isspace(static_cast<unsigned char>(value[b]))) ++b;
  size_t e = value.size();
  while (e > b && std::isspace(static_cast<unsigned char>(value[e - 1]))) --e;
  return value.substr(b, e - b);
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool startsWith(const std::string& value, const std::string& prefix) {
  return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

struct ParsedUrl {
  std::string scheme;
  std::string authority;
  std::string host;
  std::string port;
  std::string path;
  std::string query;
};

bool parseUrlString(const std::string& raw, ParsedUrl* out) {
  const std::string value = trim(raw);
  const size_t schemeEnd = value.find("://");
  if (schemeEnd == std::string::npos) return false;
  ParsedUrl parsed;
  parsed.scheme = lowerAscii(value.substr(0, schemeEnd));
  if (parsed.scheme != "http" && parsed.scheme != "https") return false;
  const size_t authorityStart = schemeEnd + 3;
  const size_t pathStart = value.find_first_of("/?#", authorityStart);
  const size_t authorityEnd = pathStart == std::string::npos ? value.size() : pathStart;
  parsed.authority = lowerAscii(value.substr(authorityStart, authorityEnd - authorityStart));
  if (parsed.authority.empty()) return false;
  if (!parsed.authority.empty() && parsed.authority[0] == '[') {
    const size_t close = parsed.authority.find(']');
    if (close == std::string::npos) return false;
    parsed.host = parsed.authority.substr(0, close + 1);
    if (close + 1 < parsed.authority.size() && parsed.authority[close + 1] == ':') {
      parsed.port = parsed.authority.substr(close + 2);
    }
  } else {
    const size_t colon = parsed.authority.find(':');
    if (colon == std::string::npos) {
      parsed.host = parsed.authority;
    } else {
      parsed.host = parsed.authority.substr(0, colon);
      parsed.port = parsed.authority.substr(colon + 1);
    }
  }
  if (pathStart == std::string::npos) {
    parsed.path = "/";
  } else {
    std::string rest = value.substr(pathStart);
    const size_t fragment = rest.find('#');
    if (fragment != std::string::npos) rest = rest.substr(0, fragment);
    const size_t question = rest.find('?');
    if (question == std::string::npos) {
      parsed.path = rest.empty() ? "/" : rest;
    } else {
      parsed.path = rest.substr(0, question);
      if (parsed.path.empty()) parsed.path = "/";
      parsed.query = rest.substr(question + 1);
    }
  }
  *out = parsed;
  return true;
}

std::string normalizedUrl(const std::string& raw) {
  ParsedUrl parsed;
  if (!parseUrlString(raw, &parsed)) {
    return trim(raw);
  }
  std::string port = parsed.port;
  if ((parsed.scheme == "http" && port == "80") || (parsed.scheme == "https" && port == "443")) {
    port.clear();
  }
  std::string result = parsed.scheme + "://" + parsed.host;
  if (!port.empty()) result += ":" + port;
  result += parsed.path;
  if (!parsed.query.empty()) result += "?" + parsed.query;
  return result;
}

std::string urlOrigin(const std::string& raw, bool* ok = nullptr) {
  ParsedUrl parsed;
  if (!parseUrlString(raw, &parsed)) {
    if (ok) *ok = false;
    return {};
  }
  if (ok) *ok = true;
  return parsed.scheme + "://" + parsed.authority;
}

bool isLoopbackHost(const std::string& host) {
  const std::string lower = lowerAscii(host);
  return lower == "localhost" || lower == "127.0.0.1" || lower == "[::1]" || lower == "::1";
}

bool isSecureOrLoopbackUrl(const std::string& raw, std::string* error, const char* what) {
  ParsedUrl parsed;
  if (!parseUrlString(raw, &parsed)) {
    if (error) *error = "Invalid " + std::string(what) + ": " + raw;
    return false;
  }
  if (parsed.scheme != "https" && !isLoopbackHost(parsed.host)) {
    if (error) *error = std::string(what) + " must use HTTPS (except localhost): " + raw;
    return false;
  }
  return true;
}

bool safeHttpUrl(const std::string& raw, std::string* error, const std::string& what) {
  ParsedUrl parsed;
  if (!parseUrlString(raw, &parsed)) {
    if (error) *error = "Invalid " + what;
    return false;
  }
  return true;
}

std::string base64Encode(const std::string& input) {
  static const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  const auto* bytes = reinterpret_cast<const unsigned char*>(input.data());
  size_t i = 0;
  while (i + 2 < input.size()) {
    const uint32_t triple = (static_cast<uint32_t>(bytes[i]) << 16) |
                            (static_cast<uint32_t>(bytes[i + 1]) << 8) | bytes[i + 2];
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    out.push_back(alphabet[(triple >> 6) & 0x3f]);
    out.push_back(alphabet[triple & 0x3f]);
    i += 3;
  }
  if (i < input.size()) {
    uint32_t triple = static_cast<uint32_t>(bytes[i]) << 16;
    if (i + 1 < input.size()) triple |= static_cast<uint32_t>(bytes[i + 1]) << 8;
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    if (i + 1 < input.size()) out.push_back(alphabet[(triple >> 6) & 0x3f]);
    else out.push_back('=');
    out.push_back('=');
  }
  return out;
}

void setHeader(std::vector<std::pair<std::string, std::string>>& headers, const std::string& name,
               const std::string& value) {
  const std::string lower = lowerAscii(name);
  for (auto& header : headers) {
    if (lowerAscii(header.first) == lower) {
      header.second = value;
      return;
    }
  }
  headers.emplace_back(name, value);
}

struct HttpReply {
  long status = 0;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string error;
  bool ok = false;
};

HttpReply httpGet(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers,
                  long timeoutMs) {
  pi::ai::PreparedRequest request;
  request.url = url;
  request.headers = headers;
  pi::ai::HttpClient client;
  pi::ai::HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min<long>(timeoutMs, 15000);
  pi::ai::HttpResult result = client.get(request, options);
  HttpReply reply;
  reply.status = result.status;
  reply.body = result.body;
  reply.headers = result.headers;
  reply.error = result.error;
  reply.ok = result.error.empty();
  return reply;
}

HttpReply httpPost(const std::string& url, const std::vector<std::pair<std::string, std::string>>& headers,
                   const std::string& body, long timeoutMs) {
  pi::ai::PreparedRequest request;
  request.url = url;
  request.headers = headers;
  request.body = body;
  pi::ai::HttpClient client;
  pi::ai::HttpOptions options;
  options.timeoutMs = timeoutMs;
  options.connectTimeoutMs = std::min<long>(timeoutMs, 15000);
  pi::ai::HttpResult result = client.post(request, options);
  HttpReply reply;
  reply.status = result.status;
  reply.body = result.body;
  reply.headers = result.headers;
  reply.error = result.error;
  reply.ok = result.error.empty();
  return reply;
}

bool parseJsonObject(const std::string& body, Json* out, std::string* error, const std::string& what) {
  std::string parseError;
  Json parsed = Json::parse(body, &parseError);
  if (!parseError.empty()) {
    if (error) *error = "Invalid " + what + ": " + parseError;
    return false;
  }
  if (!parsed.isObject()) {
    if (error) *error = "Invalid " + what + ": expected an object";
    return false;
  }
  *out = std::move(parsed);
  return true;
}

bool optionalStringArray(const Json& value, const std::string& key, std::vector<std::string>* out,
                         std::string* error, const std::string& what) {
  out->clear();
  const Json* field = value.find(key);
  if (!field || field->isNull()) return true;
  if (!field->isArray()) {
    if (error) *error = "Invalid " + what + " " + key;
    return false;
  }
  for (const auto& item : field->asArray()) {
    if (!item.isString()) {
      if (error) *error = "Invalid " + what + " " + key;
      return false;
    }
    out->push_back(item.asString());
  }
  return true;
}

// ---------------------------------------------------------------------------
// State storage
// ---------------------------------------------------------------------------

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

bool parseStatesObject(const std::string& text, const fs::path& path, Json* out, std::string* error) {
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

bool readStatesFile(const fs::path& path, Json* out, bool* missing, std::string* error) {
  std::string text;
  if (!readTextFile(path, &text, missing, error)) return false;
  if (missing && *missing) {
    *out = Json::object();
    return true;
  }
  return parseStatesObject(text, path, out, error);
}

bool writeStatesFile(const fs::path& path, const Json& root, std::string* error) {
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
#ifndef _WIN32
  const fs::path temp = path.string() + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
  {
    std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
    if (!stream) {
      if (error) *error = "cannot write " + path.string();
      return false;
    }
    stream.write(data.data(), static_cast<std::streamsize>(data.size()));
  }
  fs::permissions(temp, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
  fs::rename(temp, path, ec);
  if (ec) {
    std::error_code ignored;
    fs::remove(temp, ignored);
    if (error) *error = "cannot replace " + path.string() + ": " + ec.message();
    return false;
  }
  fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace, ec);
#else
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  if (!stream) {
    if (error) *error = "cannot write " + path.string();
    return false;
  }
  stream.write(data.data(), static_cast<std::streamsize>(data.size()));
#endif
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
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while (true) {
      std::error_code createEc;
      if (fs::create_directory(lockPath_, createEc)) {
        locked_ = true;
        return true;
      }
      if (createEc) {
        if (error) *error = "cannot acquire MCP auth lock: " + createEc.message();
        return false;
      }
      std::error_code timeEc;
      auto mtime = fs::last_write_time(lockPath_, timeEc);
      if (!timeEc) {
        const auto age = fs::file_time_type::clock::now() - mtime;
        if (age > std::chrono::seconds(20)) {
          std::error_code removeEc;
          fs::remove_all(lockPath_, removeEc);
          continue;
        }
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (error) *error = "timed out waiting for MCP auth lock";
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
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

// ---------------------------------------------------------------------------
// Discovery / OAuth protocol
// ---------------------------------------------------------------------------

struct ProtectedResourceMetadata {
  std::string resource;
  std::vector<std::string> authorizationServers;
  std::vector<std::string> scopesSupported;
};

struct AuthorizationServerMetadata {
  std::string issuer;
  std::string authorizationEndpoint;
  std::string tokenEndpoint;
  std::string registrationEndpoint;
  std::vector<std::string> scopesSupported;
  std::vector<std::string> responseTypesSupported;
  std::vector<std::string> tokenEndpointAuthMethodsSupported;
  std::vector<std::string> codeChallengeMethodsSupported;
  bool clientIdMetadataDocumentSupported = false;
  bool authorizationResponseIssParameterSupported = false;
};

bool parseProtectedResource(const Json& value, ProtectedResourceMetadata* out, std::string* error) {
  const std::string what = "OAuth protected resource metadata";
  const std::string resource = value.stringOr("resource");
  if (resource.empty() || !safeHttpUrl(resource, error, what + " resource")) return false;
  ProtectedResourceMetadata metadata;
  metadata.resource = resource;
  if (!optionalStringArray(value, "authorization_servers", &metadata.authorizationServers, error, what))
    return false;
  for (const auto& url : metadata.authorizationServers) {
    if (!safeHttpUrl(url, error, "authorization server URL")) return false;
  }
  if (!optionalStringArray(value, "scopes_supported", &metadata.scopesSupported, error, what))
    return false;
  *out = std::move(metadata);
  return true;
}

bool parseAuthServerMetadata(const Json& value, AuthorizationServerMetadata* out, std::string* error) {
  const std::string what = "authorization server metadata";
  AuthorizationServerMetadata metadata;
  metadata.issuer = value.stringOr("issuer");
  metadata.authorizationEndpoint = value.stringOr("authorization_endpoint");
  metadata.tokenEndpoint = value.stringOr("token_endpoint");
  if (metadata.issuer.empty() || !safeHttpUrl(metadata.issuer, error, what + " issuer")) return false;
  if (metadata.authorizationEndpoint.empty() ||
      !safeHttpUrl(metadata.authorizationEndpoint, error, "authorization endpoint"))
    return false;
  if (metadata.tokenEndpoint.empty() || !safeHttpUrl(metadata.tokenEndpoint, error, "token endpoint"))
    return false;
  if (const Json* reg = value.find("registration_endpoint"); reg && reg->isString() && !reg->asString().empty()) {
    metadata.registrationEndpoint = reg->asString();
    if (!safeHttpUrl(metadata.registrationEndpoint, error, "registration endpoint")) return false;
  }
  if (!optionalStringArray(value, "scopes_supported", &metadata.scopesSupported, error, what))
    return false;
  if (!optionalStringArray(value, "response_types_supported", &metadata.responseTypesSupported, error, what))
    return false;
  if (value.find("response_types_supported") == nullptr) {
    if (error) *error = "Invalid response_types_supported";
    return false;
  }
  if (!optionalStringArray(value, "token_endpoint_auth_methods_supported",
                           &metadata.tokenEndpointAuthMethodsSupported, error, what))
    return false;
  if (!optionalStringArray(value, "code_challenge_methods_supported",
                           &metadata.codeChallengeMethodsSupported, error, what))
    return false;
  metadata.clientIdMetadataDocumentSupported = value.boolOr("client_id_metadata_document_supported", false);
  metadata.authorizationResponseIssParameterSupported =
      value.boolOr("authorization_response_iss_parameter_supported", false);
  *out = std::move(metadata);
  return true;
}

bool isDiscoveryMiss(long status) {
  return (status >= 400 && status < 500) || status == 502;
}

std::string pathSuffix(const std::string& path) {
  if (!path.empty() && path.back() == '/') return path.substr(0, path.size() - 1);
  return path;
}

bool discoverProtectedResource(const std::string& serverUrl, const std::string& resourceMetadataUrl,
                               long timeoutMs, std::optional<ProtectedResourceMetadata>* out,
                               std::string* error) {
  std::string target;
  std::string fallback;
  if (!resourceMetadataUrl.empty()) {
    if (!safeHttpUrl(resourceMetadataUrl, error, "resource metadata URL")) return false;
    target = resourceMetadataUrl;
  } else {
    ParsedUrl parsed;
    if (!parseUrlString(serverUrl, &parsed)) {
      if (error) *error = "Invalid MCP server URL: " + serverUrl;
      return false;
    }
    const std::string origin = parsed.scheme + "://" + parsed.authority;
    const std::string suffix = pathSuffix(parsed.path);
    target = origin + "/.well-known/oauth-protected-resource" + suffix;
    if (!suffix.empty()) fallback = origin + "/.well-known/oauth-protected-resource";
  }
  auto fetchOnce = [&](const std::string& url, HttpReply* reply) {
    *reply = httpGet(url, {{"Accept", "application/json"}, {"MCP-Protocol-Version", "2025-11-25"}},
                     timeoutMs);
  };
  HttpReply reply;
  fetchOnce(target, &reply);
  if (!resourceMetadataUrl.empty() && reply.ok && isDiscoveryMiss(reply.status)) {
    // configured resource metadata URL should report the error directly
  } else if (resourceMetadataUrl.empty() && !fallback.empty() && reply.ok && isDiscoveryMiss(reply.status)) {
    fetchOnce(fallback, &reply);
  }
  if (!reply.ok) {
    if (error) *error = "Failed loading OAuth protected resource metadata: " + reply.error;
    return false;
  }
  if (reply.status < 200 || reply.status >= 300) {
    if (error) *error = "HTTP " + std::to_string(reply.status) + " loading OAuth protected resource metadata";
    return false;
  }
  Json json;
  if (!parseJsonObject(reply.body, &json, error, "OAuth protected resource metadata")) return false;
  ProtectedResourceMetadata metadata;
  if (!parseProtectedResource(json, &metadata, error)) return false;
  if (out) *out = std::move(metadata);
  return true;
}

bool discoverAuthServerMetadata(const std::string& authServerUrl, long timeoutMs,
                                AuthorizationServerMetadata* out, std::string* error) {
  ParsedUrl issuer;
  if (!parseUrlString(authServerUrl, &issuer)) {
    if (error) *error = "Invalid authorization server URL: " + authServerUrl;
    return false;
  }
  const std::string origin = issuer.scheme + "://" + issuer.authority;
  const std::string suffix = pathSuffix(issuer.path);
  std::vector<std::string> urls;
  urls.push_back(origin + "/.well-known/oauth-authorization-server" + suffix);
  urls.push_back(origin + "/.well-known/openid-configuration" + suffix);
  if (!suffix.empty()) urls.push_back(origin + suffix + "/.well-known/openid-configuration");
  long lastStatus = 0;
  for (const auto& url : urls) {
    HttpReply reply = httpGet(url, {{"Accept", "application/json"}, {"MCP-Protocol-Version", "2025-11-25"}},
                              timeoutMs);
    if (!reply.ok) {
      if (error) *error = "Failed loading authorization server metadata: " + reply.error;
      return false;
    }
    if (reply.status < 200 || reply.status >= 300) {
      lastStatus = reply.status;
      if (isDiscoveryMiss(reply.status)) continue;
      if (error)
        *error = "HTTP " + std::to_string(reply.status) +
                 " loading authorization server metadata from " + url;
      return false;
    }
    Json json;
    if (!parseJsonObject(reply.body, &json, error, "authorization server metadata")) return false;
    AuthorizationServerMetadata metadata;
    if (!parseAuthServerMetadata(json, &metadata, error)) return false;
    auto trimSlash = [](std::string value) {
      if (!value.empty() && value.back() == '/') value.pop_back();
      return value;
    };
    if (trimSlash(metadata.issuer) != trimSlash(authServerUrl)) {
      if (error)
        *error = "OAuth authorization server issuer mismatch: expected " + authServerUrl + ", got " +
                 metadata.issuer;
      return false;
    }
    *out = std::move(metadata);
    return true;
  }
  if (lastStatus != 0) {
    if (error) error->clear();
    return false;
  }
  if (error) *error = "No authorization server metadata discovery endpoint responded";
  return false;
}

bool loadConfiguredMetadata(const std::string& metadataUrl, long timeoutMs,
                            AuthorizationServerMetadata* out, std::string* error) {
  if (!isSecureOrLoopbackUrl(metadataUrl, error, "Authorization server metadata URL")) return false;
  HttpReply reply = httpGet(metadataUrl, {{"Accept", "application/json"}, {"MCP-Protocol-Version", "2025-11-25"}},
                            timeoutMs);
  if (!reply.ok) {
    if (error) *error = "Failed loading authorization server metadata: " + reply.error;
    return false;
  }
  if (reply.status < 200 || reply.status >= 300) {
    if (error)
      *error = "HTTP " + std::to_string(reply.status) +
               " loading authorization server metadata from " + metadataUrl;
    return false;
  }
  Json json;
  if (!parseJsonObject(reply.body, &json, error, "authorization server metadata")) return false;
  return parseAuthServerMetadata(json, out, error);
}

struct DiscoveryResult {
  std::string authorizationServerUrl;
  std::optional<AuthorizationServerMetadata> metadata;
  std::optional<ProtectedResourceMetadata> resourceMetadata;
  std::string resource;
};

bool discoverServerInfo(const std::string& serverUrl, const McpOAuthSettings& settings,
                        const std::string& resourceMetadataUrl, long timeoutMs,
                        DiscoveryResult* out, std::string* error) {
  DiscoveryResult result;
  std::optional<ProtectedResourceMetadata> resourceMetadata;
  std::string discoveryError;
  if (discoverProtectedResource(serverUrl, resourceMetadataUrl, timeoutMs, &resourceMetadata,
                                &discoveryError)) {
    result.resourceMetadata = resourceMetadata;
  }
  if (!settings.authServerMetadataUrl.empty()) {
    AuthorizationServerMetadata metadata;
    if (!loadConfiguredMetadata(settings.authServerMetadataUrl, timeoutMs, &metadata, error)) return false;
    result.authorizationServerUrl = metadata.issuer;
    result.metadata = std::move(metadata);
  } else {
    if (resourceMetadata && !resourceMetadata->authorizationServers.empty()) {
      result.authorizationServerUrl = resourceMetadata->authorizationServers[0];
    } else {
      bool ok = false;
      result.authorizationServerUrl = urlOrigin(serverUrl, &ok);
      if (!ok) {
        if (error) *error = "Invalid MCP server URL: " + serverUrl;
        return false;
      }
    }
    AuthorizationServerMetadata metadata;
    std::string metadataError;
    if (discoverAuthServerMetadata(result.authorizationServerUrl, timeoutMs, &metadata, &metadataError)) {
      result.metadata = std::move(metadata);
    } else if (!metadataError.empty()) {
      if (error) *error = metadataError;
      return false;
    }
  }
  if (resourceMetadata) {
    const std::string& resource = resourceMetadata->resource;
    ParsedUrl requested;
    ParsedUrl configured;
    if (!parseUrlString(serverUrl, &requested) || !parseUrlString(resource, &configured)) {
      if (error) *error = "Invalid protected resource URL";
      return false;
    }
    if (requested.authority != configured.authority ||
        requested.scheme != configured.scheme) {
      if (error)
        *error = "Protected resource " + resource + " does not match MCP server " + serverUrl;
      return false;
    }
    std::string reqPath = requested.path;
    if (!reqPath.empty() && reqPath.back() != '/') reqPath += '/';
    std::string confPath = configured.path;
    if (!confPath.empty() && confPath.back() != '/') confPath += '/';
    if (!startsWith(reqPath, confPath)) {
      if (error)
        *error = "Protected resource " + resource + " does not match MCP server " + serverUrl;
      return false;
    }
    result.resource = resource;
  }
  *out = std::move(result);
  return true;
}

Json discoveryToJson(const DiscoveryResult& discovery) {
  Json state = Json::object();
  state.set("authorizationServerUrl", discovery.authorizationServerUrl);
  if (discovery.metadata) {
    const auto& m = *discovery.metadata;
    Json metadata = Json::object();
    metadata.set("issuer", m.issuer);
    metadata.set("authorization_endpoint", m.authorizationEndpoint);
    metadata.set("token_endpoint", m.tokenEndpoint);
    if (!m.registrationEndpoint.empty()) metadata.set("registration_endpoint", m.registrationEndpoint);
    if (!m.scopesSupported.empty()) {
      Json arr = Json::array();
      for (const auto& s : m.scopesSupported) arr.push(Json(s));
      metadata.set("scopes_supported", std::move(arr));
    }
    Json responseTypes = Json::array();
    for (const auto& s : m.responseTypesSupported) responseTypes.push(Json(s));
    metadata.set("response_types_supported", std::move(responseTypes));
    if (!m.tokenEndpointAuthMethodsSupported.empty()) {
      Json arr = Json::array();
      for (const auto& s : m.tokenEndpointAuthMethodsSupported) arr.push(Json(s));
      metadata.set("token_endpoint_auth_methods_supported", std::move(arr));
    }
    if (!m.codeChallengeMethodsSupported.empty()) {
      Json arr = Json::array();
      for (const auto& s : m.codeChallengeMethodsSupported) arr.push(Json(s));
      metadata.set("code_challenge_methods_supported", std::move(arr));
    }
    metadata.set("client_id_metadata_document_supported", m.clientIdMetadataDocumentSupported);
    metadata.set("authorization_response_iss_parameter_supported",
                 m.authorizationResponseIssParameterSupported);
    state.set("authorizationServerMetadata", std::move(metadata));
  }
  if (discovery.resourceMetadata) {
    Json rm = Json::object();
    rm.set("resource", discovery.resourceMetadata->resource);
    if (!discovery.resourceMetadata->authorizationServers.empty()) {
      Json arr = Json::array();
      for (const auto& s : discovery.resourceMetadata->authorizationServers) arr.push(Json(s));
      rm.set("authorization_servers", std::move(arr));
    }
    if (!discovery.resourceMetadata->scopesSupported.empty()) {
      Json arr = Json::array();
      for (const auto& s : discovery.resourceMetadata->scopesSupported) arr.push(Json(s));
      rm.set("scopes_supported", std::move(arr));
    }
    state.set("resourceMetadata", std::move(rm));
  }
  return state;
}

bool discoveryFromStoredJson(const Json& state, DiscoveryResult* out) {
  const Json* discovery = state.find("discovery");
  if (!discovery || !discovery->isObject()) return false;
  DiscoveryResult result;
  result.authorizationServerUrl = discovery->stringOr("authorizationServerUrl");
  if (result.authorizationServerUrl.empty()) return false;
  if (const Json* metadataValue = discovery->find("authorizationServerMetadata");
      metadataValue && metadataValue->isObject()) {
    const Json& value = *metadataValue;
    AuthorizationServerMetadata metadata;
    metadata.issuer = value.stringOr("issuer");
    metadata.authorizationEndpoint = value.stringOr("authorization_endpoint");
    metadata.tokenEndpoint = value.stringOr("token_endpoint");
    if (metadata.issuer.empty() || metadata.authorizationEndpoint.empty() || metadata.tokenEndpoint.empty())
      return false;
    metadata.registrationEndpoint = value.stringOr("registration_endpoint");
    optionalStringArray(value, "scopes_supported", &metadata.scopesSupported, nullptr, "");
    optionalStringArray(value, "response_types_supported", &metadata.responseTypesSupported, nullptr, "");
    optionalStringArray(value, "token_endpoint_auth_methods_supported",
                        &metadata.tokenEndpointAuthMethodsSupported, nullptr, "");
    optionalStringArray(value, "code_challenge_methods_supported", &metadata.codeChallengeMethodsSupported,
                        nullptr, "");
    metadata.clientIdMetadataDocumentSupported =
        value.boolOr("client_id_metadata_document_supported", false);
    metadata.authorizationResponseIssParameterSupported =
        value.boolOr("authorization_response_iss_parameter_supported", false);
    result.metadata = std::move(metadata);
  }
  if (const Json* rmValue = discovery->find("resourceMetadata"); rmValue && rmValue->isObject()) {
    ProtectedResourceMetadata rm;
    rm.resource = rmValue->stringOr("resource");
    optionalStringArray(*rmValue, "authorization_servers", &rm.authorizationServers, nullptr, "");
    optionalStringArray(*rmValue, "scopes_supported", &rm.scopesSupported, nullptr, "");
    if (!rm.resource.empty()) {
      result.resourceMetadata = std::move(rm);
      result.resource = result.resourceMetadata->resource;
    }
  }
  *out = std::move(result);
  return true;
}

// ---------------------------------------------------------------------------
// Client / token operations
// ---------------------------------------------------------------------------

bool containsString(const std::vector<std::string>& values, const std::string& expected) {
  return std::find(values.begin(), values.end(), expected) != values.end();
}

std::string mergeScopeValues(const std::string& first, const std::string& second) {
  std::vector<std::string> scopes;
  auto append = [&](const std::string& value) {
    std::size_t start = 0;
    while (start < value.size()) {
      while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
      if (start >= value.size()) break;
      std::size_t end = start;
      while (end < value.size() && !std::isspace(static_cast<unsigned char>(value[end]))) ++end;
      const std::string token = value.substr(start, end - start);
      if (!token.empty() && std::find(scopes.begin(), scopes.end(), token) == scopes.end()) {
        scopes.push_back(token);
      }
      start = end;
    }
  };
  append(first);
  append(second);
  std::string merged;
  for (const auto& scope : scopes) {
    if (!merged.empty()) merged.push_back(' ');
    merged += scope;
  }
  return merged;
}

std::string stepUpScopeValue(const std::string& granted, const std::string& challenged) {
  if (challenged.empty()) return {};
  return mergeScopeValues(granted, challenged);
}

Json challengeToJson(const McpOAuthChallenge& challenge) {
  Json value = Json::object();
  if (!challenge.resourceMetadataUrl.empty()) value.set("resourceMetadataUrl", challenge.resourceMetadataUrl);
  if (!challenge.scope.empty()) value.set("scope", challenge.scope);
  if (!challenge.error.empty()) value.set("error", challenge.error);
  if (!challenge.errorDescription.empty()) value.set("errorDescription", challenge.errorDescription);
  return value;
}

constexpr const char* kPiClientMetadataBaseUrl = "https://pi.dev/oauth";

bool listsClientMetadataRedirect(const std::string& callbackUrl) {
  if (callbackUrl.empty()) return true;
  if (callbackUrl.find('#') != std::string::npos || callbackUrl.find('?') != std::string::npos) return false;
  ParsedUrl parsed;
  if (!parseUrlString(callbackUrl, &parsed)) return false;
  if (parsed.scheme != "http") return false;
  const std::string host = lowerAscii(parsed.host);
  if (host != "localhost" && host != "127.0.0.1") return false;
  return parsed.path == "/callback";
}

std::string serverCallbackId(const std::string& serverUrl) {
  const std::string normalized = normalizedUrl(serverUrl);
  const auto digest = pi::ai::sha256(
      reinterpret_cast<const uint8_t*>(normalized.data()), normalized.size());
  return pi::ai::base64UrlEncode(digest.data(), 9);
}

bool metadataSupportsCimd(const AuthorizationServerMetadata* metadata) {
  return metadata && metadata->clientIdMetadataDocumentSupported &&
         containsString(metadata->tokenEndpointAuthMethodsSupported, "none");
}

bool offersClientMetadataDocument(const McpOAuthSettings& settings,
                                  const std::string& callbackUrl) {
  const std::string registration =
      settings.clientRegistration.empty() ? "auto" : settings.clientRegistration;
  if (registration == "cimd") return true;
  if (registration != "auto") return false;
  return settings.clientId.empty() && settings.clientName.empty() &&
         listsClientMetadataRedirect(callbackUrl);
}

std::string clientMetadataDocumentUrl(const std::string& serverUrl,
                                      const AuthorizationServerMetadata* metadata) {
  if (metadata && metadata->authorizationResponseIssParameterSupported) {
    return std::string(kPiClientMetadataBaseUrl) + "/client.json";
  }
  return std::string(kPiClientMetadataBaseUrl) + "/" + serverCallbackId(serverUrl) +
         "/client.json";
}

std::string serverSpecificCallbackPath(const std::string& basePath, const std::string& id) {
  std::string path = basePath.empty() ? "/" : basePath;
  while (path.size() > 1 && path.back() == '/') path.pop_back();
  if (path == "/") return "/" + id;
  return path + "/" + id;
}

std::string selectClientAuthMethod(const Json& client, const AuthorizationServerMetadata* metadata) {
  const std::string hinted = client.stringOr("token_endpoint_auth_method");
  std::vector<std::string> supported =
      metadata ? metadata->tokenEndpointAuthMethodsSupported : std::vector<std::string>();
  if (!hinted.empty() && (hinted == "client_secret_basic" || hinted == "client_secret_post" ||
                          hinted == "none") &&
      (supported.empty() ||
       std::find(supported.begin(), supported.end(), hinted) != supported.end())) {
    return hinted;
  }
  const std::string secret = client.stringOr("client_secret");
  if (supported.empty()) return secret.empty() ? "none" : "client_secret_basic";
  if (!secret.empty() && std::find(supported.begin(), supported.end(), "client_secret_basic") !=
                            supported.end())
    return "client_secret_basic";
  if (!secret.empty() && std::find(supported.begin(), supported.end(), "client_secret_post") !=
                            supported.end())
    return "client_secret_post";
  if (std::find(supported.begin(), supported.end(), "none") != supported.end()) return "none";
  return secret.empty() ? "none" : "client_secret_post";
}

void applyClientAuth(const std::string& method, const Json& client,
                     std::vector<std::pair<std::string, std::string>>& headers,
                     std::vector<std::pair<std::string, std::string>>& form) {
  const std::string clientId = client.stringOr("client_id");
  const std::string clientSecret = client.stringOr("client_secret");
  if (method == "client_secret_basic") {
    if (clientSecret.empty()) throw std::runtime_error("client_secret_basic requires a client secret");
    setHeader(headers, "Authorization", "Basic " + base64Encode(clientId + ":" + clientSecret));
  } else {
    form.emplace_back("client_id", clientId);
    if (method == "client_secret_post" && !clientSecret.empty()) {
      form.emplace_back("client_secret", clientSecret);
    }
  }
}

bool registerClient(const DiscoveryResult& discovery, const McpOAuthSettings& settings,
                    const std::string& redirectUri, const std::string& scope, long timeoutMs,
                    Json* outClient, std::string* error) {
  std::string endpoint;
  if (discovery.metadata) {
    endpoint = discovery.metadata->registrationEndpoint;
    if (endpoint.empty()) {
      if (error) *error = "Authorization server does not support dynamic client registration";
      return false;
    }
  } else {
    bool ok = false;
    const std::string origin = urlOrigin(discovery.authorizationServerUrl, &ok);
    if (!ok) {
      if (error) *error = "Invalid authorization server URL";
      return false;
    }
    endpoint = origin + "/register";
  }
  Json metadata = Json::object();
  metadata.set("redirect_uris", Json::array({Json(redirectUri)}));
  metadata.set("client_name", settings.clientName.empty() ? "pi-cpp" : settings.clientName);
  metadata.set("grant_types", Json::array({Json("authorization_code"), Json("refresh_token")}));
  metadata.set("response_types", Json::array({Json("code")}));
  metadata.set("token_endpoint_auth_method", settings.clientSecret.empty() ? "none" : "client_secret_post");
  metadata.set("application_type", "native");
  if (!scope.empty()) metadata.set("scope", scope);
  HttpReply reply = httpPost(endpoint,
                             {{"Accept", "application/json"}, {"Content-Type", "application/json"}},
                             metadata.dump(), timeoutMs);
  if (!reply.ok) {
    if (error) *error = "Dynamic client registration failed: " + reply.error;
    return false;
  }
  if (reply.status < 200 || reply.status >= 300) {
    if (error)
      *error = "Dynamic client registration failed (HTTP " + std::to_string(reply.status) + "): " +
               reply.body.substr(0, 500);
    return false;
  }
  Json json;
  if (!parseJsonObject(reply.body, &json, error, "OAuth client registration response")) return false;
  if (json.stringOr("client_id").empty()) {
    if (error) *error = "OAuth client registration response missing client_id";
    return false;
  }
  Json client = Json::object();
  client.set("client_id", json.stringOr("client_id"));
  const std::string secret = json.stringOr("client_secret");
  if (!secret.empty()) client.set("client_secret", secret);
  if (const Json* redirects = json.find("redirect_uris"); redirects && redirects->isArray()) {
    client.set("redirect_uris", *redirects);
  }
  if (const Json* method = json.find("token_endpoint_auth_method"); method && method->isString() &&
                                                                      !method->asString().empty()) {
    client.set("token_endpoint_auth_method", method->asString());
  }
  *outClient = std::move(client);
  return true;
}

std::string tokenEndpointFor(const DiscoveryResult& discovery) {
  if (discovery.metadata) return discovery.metadata->tokenEndpoint;
  bool ok = false;
  const std::string origin = urlOrigin(discovery.authorizationServerUrl, &ok);
  return ok ? origin + "/token" : discovery.authorizationServerUrl + "/token";
}

bool exchangeOrRefreshToken(const DiscoveryResult& discovery, const Json& client,
                            std::vector<std::pair<std::string, std::string>> form,
                            const std::string& scopeFallback, long timeoutMs, Json* outTokens,
                            int64_t* outExpiresAt, std::string* error) {
  const std::string tokenUrl = tokenEndpointFor(discovery);
  if (!isSecureOrLoopbackUrl(tokenUrl, error, "OAuth token endpoint")) return false;
  if (!discovery.resource.empty()) form.emplace_back("resource", discovery.resource);
  std::vector<std::pair<std::string, std::string>> headers;
  headers.emplace_back("Accept", "application/json");
  headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
  try {
    applyClientAuth(selectClientAuthMethod(client, discovery.metadata ? &*discovery.metadata : nullptr),
                    client, headers, form);
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return false;
  }
  HttpReply reply = httpPost(tokenUrl, headers, pi::ai::formUrlEncode(form), timeoutMs);
  if (!reply.ok) {
    if (error) *error = "OAuth token request failed: " + reply.error;
    return false;
  }
  Json json;
  std::string parseError;
  bool parsed = true;
  if (reply.body.empty()) {
    parsed = false;
  } else {
    json = Json::parse(reply.body, &parseError);
    if (!parseError.empty() || !json.isObject()) parsed = false;
  }
  if (parsed) {
    const std::string oauthError = json.stringOr("error");
    if (!oauthError.empty()) {
      const std::string description = json.stringOr("error_description", json.stringOr("error", oauthError));
      if (error) *error = "OAuth error (" + oauthError + "): " + description;
      return false;
    }
  }
  if (reply.status < 200 || reply.status >= 300) {
    if (error)
      *error = "OAuth token request failed (HTTP " + std::to_string(reply.status) + "): " +
               reply.body.substr(0, 500);
    return false;
  }
  if (!parsed) {
    if (error) *error = "Invalid OAuth token response: " + (parseError.empty() ? "not JSON" : parseError);
    return false;
  }
  const std::string access = json.stringOr("access_token");
  const std::string tokenType = json.stringOr("token_type");
  if (access.empty()) {
    if (error) *error = "OAuth token response missing access_token";
    return false;
  }
  if (tokenType.empty()) {
    if (error) *error = "OAuth token response missing token_type";
    return false;
  }
  Json tokens = Json::object();
  tokens.set("access_token", access);
  tokens.set("token_type", tokenType);
  if (const Json* expires = json.find("expires_in"); expires && !expires->isNull()) {
    if (expires->isNumber()) {
      tokens.set("expires_in", expires->asDouble());
      *outExpiresAt = nowMs() + static_cast<int64_t>(expires->asDouble() * 1000.0);
    } else if (expires->isString() && !expires->asString().empty()) {
      try {
        double value = std::stod(expires->asString());
        tokens.set("expires_in", value);
        *outExpiresAt = nowMs() + static_cast<int64_t>(value * 1000.0);
      } catch (...) {
        if (error) *error = "Invalid expires_in";
        return false;
      }
    } else if (!(expires->isString() && expires->asString().empty())) {
      if (error) *error = "Invalid expires_in";
      return false;
    }
  }
  auto setOptionalString = [&](const char* key) {
    if (const Json* value = json.find(key); value && value->isString() && !value->asString().empty()) {
      tokens.set(key, value->asString());
    }
  };
  setOptionalString("refresh_token");
  setOptionalString("scope");
  setOptionalString("id_token");
  if (!tokens.has("scope") && !scopeFallback.empty()) tokens.set("scope", scopeFallback);
  *outTokens = std::move(tokens);
  return true;
}

bool performRefresh(const McpOAuthStore& store, const std::string& serverName,
                    const std::string& serverUrl, const McpOAuthSettings& settings,
                    const std::optional<Json>& stateOpt, Json* updatedState, std::string* error,
                    long timeoutMs) {
  if (!stateOpt || !stateOpt->isObject()) {
    if (error) *error = "No stored MCP OAuth credentials";
    return false;
  }
  const Json& state = *stateOpt;
  const Json* tokens = state.find("tokens");
  if (!tokens || !tokens->isObject() || tokens->stringOr("refresh_token").empty()) {
    if (error) *error = "No refresh token stored";
    return false;
  }
  DiscoveryResult discovery;
  if (!discoveryFromStoredJson(state, &discovery)) {
    if (!discoverServerInfo(serverUrl, settings, "", timeoutMs, &discovery, error)) return false;
  }
  Json client = Json::object();
  if (!settings.clientId.empty()) {
    client.set("client_id", settings.clientId);
    if (!settings.clientSecret.empty()) client.set("client_secret", settings.clientSecret);
  } else if (const Json* storedClient = state.find("clientInformation"); storedClient && storedClient->isObject()) {
    client = *storedClient;
  } else {
    // Tokens obtained with a Client ID Metadata Document have no stored
    // clientInformation; refresh uses the same document URL as client_id.
    const AuthorizationServerMetadata* metadata =
        discovery.metadata ? &*discovery.metadata : nullptr;
    const bool offers = offersClientMetadataDocument(settings, settings.callbackUrl);
    if (!offers || !listsClientMetadataRedirect(settings.callbackUrl)) {
      if (error) *error = "OAuth client information is missing";
      return false;
    }
    if (!metadataSupportsCimd(metadata)) {
      if (error) {
        *error = settings.clientRegistration == "cimd"
                     ? "The authorization server does not support Client ID Metadata Documents for public clients; remove oauth.clientRegistration \"cimd\""
                     : "OAuth client information is missing";
      }
      return false;
    }
    client.set("client_id", clientMetadataDocumentUrl(serverUrl, metadata));
    client.set("token_endpoint_auth_method", "none");
  }
  std::vector<std::pair<std::string, std::string>> form;
  form.emplace_back("grant_type", "refresh_token");
  form.emplace_back("refresh_token", tokens->stringOr("refresh_token"));
  Json newTokens;
  int64_t expiresAt = 0;
  if (!exchangeOrRefreshToken(discovery, client, form, tokens->stringOr("scope"), timeoutMs, &newTokens,
                              &expiresAt, error)) {
    return false;
  }
  Json next = state;
  next.set("serverUrl", normalizeMcpServerUrl(serverUrl));
  next.set("tokens", std::move(newTokens));
  if (expiresAt > 0) next.set("tokensExpireAt", expiresAt);
  else next.erase("tokensExpireAt");
  *updatedState = std::move(next);
  (void)store;
  (void)serverName;
  return true;
}

bool refreshUnderLock(const McpOAuthStore& store, const std::string& serverName,
                      const std::string& serverUrl, const McpOAuthSettings& settings,
                      const std::string& staleToken, long timeoutMs, std::string* newToken,
                      std::string* error, bool force) {
  std::optional<Json> result;
  std::string modifyError;
  const bool modified = store.modifyState(
      serverName, serverUrl,
      [&](const std::optional<Json>& current) -> std::optional<Json> {
        if (!current || !current->isObject()) {
          modifyError = "No stored MCP OAuth credentials";
          return std::nullopt;
        }
        const Json* tokens = current->find("tokens");
        const std::string access = tokens && tokens->isObject() ? tokens->stringOr("access_token") : "";
        if (!force && !staleToken.empty() && !access.empty() && access != staleToken) {
          modifyError.clear();
          if (newToken) *newToken = access;
          return std::nullopt;
        }
        if (tokens && tokens->isObject() && access != staleToken && !staleToken.empty() && !force) {
          if (newToken) *newToken = access;
          return std::nullopt;
        }
        Json next;
        std::string refreshError;
        if (!performRefresh(store, serverName, serverUrl, settings, current, &next, &refreshError,
                            timeoutMs)) {
          modifyError = refreshError;
          return std::nullopt;
        }
        if (newToken) *newToken = next.find("tokens")->stringOr("access_token");
        return next;
      },
      &result, &modifyError);
  if (!modified) {
    if (error) *error = modifyError.empty() ? "Failed to refresh MCP OAuth token" : modifyError;
    return false;
  }
  if (!modifyError.empty()) {
    if (error) *error = modifyError;
    return false;
  }
  if (newToken) {
    if (result && result->isObject()) {
      const Json* tokens = result->find("tokens");
      if (tokens && tokens->isObject()) *newToken = tokens->stringOr("access_token");
    }
  }
  return true;
}

std::string authorizationRequiredMessage(const std::string& serverName, const std::string& detail = {}) {
  std::string message = "MCP server '" + serverName +
                        "' requires OAuth sign-in. Run `pi-cpp mcp login " + serverName + "`.";
  if (!detail.empty()) message += " (" + detail + ")";
  return message;
}

}  // namespace

Json mcpOAuthServerNamespace(const std::string& serverName) {
  std::string name = "mcp__" + serverName;
  for (char& c : name) {
    if (c == '-') c = '_';
  }
  return Json(name);
}

std::string normalizeMcpServerUrl(const std::string& serverUrl) {
  return normalizedUrl(serverUrl);
}

std::string mcpOAuthStoreKey(const std::string& serverName, const std::string& serverUrl) {
  return mcpOAuthServerNamespace(serverName).asString() + "|" + normalizedUrl(serverUrl);
}

McpOAuthChallenge parseMcpWwwAuthenticate(const std::string& header) {
  McpOAuthChallenge challenge;
  if (header.empty()) return challenge;
  std::string lower = lowerAscii(header);
  size_t pos = 0;
  while (pos < lower.size() && std::isspace(static_cast<unsigned char>(lower[pos]))) ++pos;
  size_t schemeEnd = pos;
  while (schemeEnd < lower.size() && !std::isspace(static_cast<unsigned char>(lower[schemeEnd]))) ++schemeEnd;
  const std::string scheme = lower.substr(pos, schemeEnd - pos);
  if (scheme != "bearer" && scheme != "dpop") return challenge;
  auto field = [&](const std::string& name) -> std::string {
    const std::string lname = lowerAscii(name);
    size_t i = 0;
    while (true) {
      size_t found = lower.find(lname + "=", i);
      if (found == std::string::npos) return {};
      const bool boundary = found == 0 || lower[found - 1] == ',' || lower[found - 1] == ' ' ||
                            lower[found - 1] == '\t' || lower[found - 1] == '\n' || lower[found - 1] == '\r';
      if (!boundary) {
        i = found + 1;
        continue;
      }
      size_t valueStart = found + lname.size() + 1;
      std::string value;
      if (valueStart < header.size() && header[valueStart] == '"') {
        ++valueStart;
        const size_t close = header.find('"', valueStart);
        if (close == std::string::npos) return {};
        value = header.substr(valueStart, close - valueStart);
      } else {
        size_t end = valueStart;
        while (end < header.size() && header[end] != ',' && !std::isspace(static_cast<unsigned char>(header[end]))) ++end;
        value = header.substr(valueStart, end - valueStart);
      }
      return value;
    }
  };
  challenge.resourceMetadataUrl = field("resource_metadata");
  challenge.scope = field("scope");
  challenge.error = field("error");
  challenge.errorDescription = field("error_description");
  return challenge;
}

McpOAuthStore::McpOAuthStore(fs::path writePath, fs::path fallbackReadPath)
    : writePath_(std::move(writePath)), fallbackReadPath_(std::move(fallbackReadPath)) {}

bool McpOAuthStore::readState(const std::string& serverName, const std::string& serverUrl,
                              std::optional<Json>* state, std::string* error) const {
  if (state) state->reset();
  const std::string key = mcpOAuthStoreKey(serverName, serverUrl);
  const std::string legacyKey = normalizedUrl(serverUrl);
  auto readFrom = [&](const fs::path& path) -> bool {
    Json root;
    bool missing = false;
    if (!readStatesFile(path, &root, &missing, error)) return false;
    if (missing) return true;
    if (const Json* value = root.find(key)) {
      if (state) *state = *value;
      return true;
    }
    if (const Json* legacy = root.find(legacyKey)) {
      // Take over legacy URL-only state on first use.
      if (state) *state = *legacy;
    }
    return true;
  };
  if (!readFrom(writePath_)) return false;
  if (state && state->has_value()) return true;
  if (!fallbackReadPath_.empty() &&
      fallbackReadPath_.lexically_normal() != writePath_.lexically_normal()) {
    if (!readFrom(fallbackReadPath_)) return false;
  }
  return true;
}

bool McpOAuthStore::modifyState(
    const std::string& serverName, const std::string& serverUrl,
    const std::function<std::optional<Json>(const std::optional<Json>&)>& transform,
    std::optional<Json>* result, std::string* error) const {
  if (result) result->reset();
  FileLock lock(fs::path(writePath_.string() + ".lock"));
  if (!lock.acquire(error)) return false;
  Json root;
  bool missing = false;
  if (!readStatesFile(writePath_, &root, &missing, error)) return false;
  const std::string key = mcpOAuthStoreKey(serverName, serverUrl);
  std::optional<Json> current;
  if (const Json* existing = root.find(key)) current = *existing;
  if (!current.has_value()) {
    Json fallbackRoot;
    bool fallbackMissing = false;
    if (!readStatesFile(fallbackReadPath_, &fallbackRoot, &fallbackMissing, nullptr) &&
        fallbackReadPath_.empty()) {
      // ignore missing fallback
    }
    if (!fallbackReadPath_.empty()) {
      if (const Json* legacy = fallbackRoot.find(normalizedUrl(serverUrl))) current = *legacy;
    }
  }
  std::optional<Json> next;
  try {
    next = transform(current);
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return false;
  }
  if (next.has_value()) {
    root.set(key, *next);
    if (!writeStatesFile(writePath_, root, error)) return false;
    if (result) *result = next;
  } else {
    if (result) *result = current;
  }
  return true;
}

bool McpOAuthStore::removeState(const std::string& serverName, const std::string& serverUrl,
                                bool* removed, std::string* error) const {
  if (removed) *removed = false;
  FileLock lock(fs::path(writePath_.string() + ".lock"));
  if (!lock.acquire(error)) return false;
  Json root;
  bool missing = false;
  if (!readStatesFile(writePath_, &root, &missing, error)) return false;
  const std::string key = mcpOAuthStoreKey(serverName, serverUrl);
  const std::string legacyKey = normalizedUrl(serverUrl);
  bool any = false;
  if (root.has(key)) {
    root.erase(key);
    any = true;
  }
  if (root.has(legacyKey)) {
    root.erase(legacyKey);
    any = true;
  }
  if (!any && missing) {
    if (removed) *removed = false;
    return true;
  }
  if (any) {
    if (!writeStatesFile(writePath_, root, error)) return false;
  }
  if (removed) *removed = any;
  return true;
}

bool mcpOAuthAccessToken(const McpOAuthStore& store, const std::string& serverName,
                         const std::string& serverUrl, const McpOAuthSettings& settings,
                         int64_t timeoutMs, std::string* token, std::string* error) {
  std::optional<Json> state;
  std::string readError;
  if (!store.readState(serverName, serverUrl, &state, &readError)) {
    if (error) *error = readError;
    return false;
  }
  if (!state || !state->isObject()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  const Json* tokens = state->find("tokens");
  if (!tokens || !tokens->isObject()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  const std::string access = tokens->stringOr("access_token");
  const int64_t expiresAt = state->intOr("tokensExpireAt", 0);
  const bool expired = expiresAt > 0 && expiresAt - 30000 <= nowMs();
  if (expired && !tokens->stringOr("refresh_token").empty()) {
    std::string refreshed;
    std::string refreshError;
    if (refreshUnderLock(store, serverName, serverUrl, settings, access, static_cast<long>(timeoutMs), &refreshed,
                         &refreshError, false) &&
        !refreshed.empty()) {
      if (token) *token = refreshed;
      return true;
    }
    if (error) *error = authorizationRequiredMessage(serverName, refreshError);
    return false;
  }
  if (access.empty()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  if (token) *token = access;
  return true;
}

bool mcpOAuthRefreshAfterUnauthorized(const McpOAuthStore& store, const std::string& serverName,
                                      const std::string& serverUrl,
                                      const McpOAuthSettings& settings,
                                      const std::string& staleToken, const McpOAuthChallenge& challenge,
                                      int64_t timeoutMs, std::string* token, std::string* error) {
  if (challenge.error == "insufficient_scope") {
    // Keep the stored tokens and pending sign-in state, and remember the
    // challenge so a later `mcp login` (possibly in another process) performs
    // a step-up with the granted scopes plus the challenged ones.
    std::string saveError;
    store.modifyState(
        serverName, serverUrl,
        [&](const std::optional<Json>& current) -> std::optional<Json> {
          if (!current || !current->isObject()) return std::nullopt;
          Json next = *current;
          next.set("lastChallenge", challengeToJson(challenge));
          return next;
        },
        nullptr, &saveError);
    if (error) {
      *error = authorizationRequiredMessage(
          serverName, "additional scope required: " + challenge.scope);
    }
    return false;
  }
  std::optional<Json> state;
  std::string readError;
  if (!store.readState(serverName, serverUrl, &state, &readError) || !state || !state->isObject()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  const Json* tokens = state->find("tokens");
  if (!tokens || !tokens->isObject()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  const std::string currentAccess = tokens->stringOr("access_token");
  if (!staleToken.empty() && !currentAccess.empty() && currentAccess != staleToken) {
    if (token) *token = currentAccess;
    return true;
  }
  if (tokens->stringOr("refresh_token").empty()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  std::string refreshed;
  std::string refreshError;
  if (!refreshUnderLock(store, serverName, serverUrl, settings, staleToken, static_cast<long>(timeoutMs), &refreshed,
                        &refreshError, true)) {
    if (error) *error = authorizationRequiredMessage(serverName, refreshError);
    return false;
  }
  if (refreshed.empty()) {
    if (error) *error = authorizationRequiredMessage(serverName);
    return false;
  }
  if (token) *token = refreshed;
  return true;
}

bool mcpOAuthSignIn(const McpOAuthStore& store, const std::string& serverName,
                    const std::string& serverUrl, const McpOAuthSettings& settings,
                    const McpOAuthSignInOptions& options, std::string* error) {
  const long timeoutMs = 15000;
  const std::string registration =
      settings.clientRegistration.empty() ? "auto" : settings.clientRegistration;
  if (registration != "auto" && registration != "dcr" && registration != "cimd") {
    if (error) *error = "Invalid oauth.clientRegistration: " + settings.clientRegistration;
    return false;
  }
  if (registration == "cimd") {
    if (!settings.clientId.empty() || !settings.clientName.empty()) {
      if (error) {
        *error =
            "oauth.clientRegistration \"cimd\" cannot be combined with oauth.clientId or oauth.clientName";
      }
      return false;
    }
    if (!listsClientMetadataRedirect(settings.callbackUrl)) {
      if (error) {
        *error =
            "oauth.clientRegistration \"cimd\" needs Client ID Metadata Documents that list the redirect URI " +
            (settings.callbackUrl.empty() ? std::string("http://127.0.0.1/callback")
                                          : settings.callbackUrl);
      }
      return false;
    }
  }
  if (urlOrigin(serverUrl).empty()) {
    if (error) *error = "Invalid MCP server URL: " + serverUrl;
    return false;
  }
  const std::string normalizedServerUrl = normalizedUrl(serverUrl);
  const McpOAuthChallenge challenge = options.challenge;
  const bool stepUp = challenge.error == "insufficient_scope";

  // Existing refreshable credentials sign in without a browser, except for a
  // step-up (the user must grant more scope) or when CIMD replaces a stored
  // dynamically registered client.
  std::optional<Json> existing;
  if (store.readState(serverName, serverUrl, &existing, nullptr) && existing && existing->isObject()) {
    const Json* existingTokens = existing->find("tokens");
    const Json* existingClient = existing->find("clientInformation");
    const bool cimdReplacesClient =
        registration == "cimd" && settings.clientId.empty() && existingClient &&
        existingClient->isObject();
    if (!stepUp && !cimdReplacesClient && existingTokens && existingTokens->isObject() &&
        !existingTokens->stringOr("refresh_token").empty()) {
      std::optional<Json> result;
      std::string refreshError;
      bool refreshSucceeded = false;
      const bool refreshed = store.modifyState(
          serverName, serverUrl,
          [&](const std::optional<Json>& current) -> std::optional<Json> {
            Json next;
            if (!performRefresh(store, serverName, serverUrl, settings, current, &next, &refreshError,
                                timeoutMs)) {
              return std::nullopt;
            }
            refreshSucceeded = true;
            return next;
          },
          &result, &refreshError);
      if (refreshed && refreshSucceeded && result && result->find("tokens")) {
        if (options.log) options.log("Signed in to MCP server '" + serverName + "' using stored credentials.");
        return true;
      }
    }
  }

  DiscoveryResult discovery;
  if (!discoverServerInfo(serverUrl, settings, challenge.resourceMetadataUrl, timeoutMs, &discovery,
                          error)) {
    return false;
  }

  // Callback settings.
  std::string callbackUrl = settings.callbackUrl;
  std::string callbackHost = "127.0.0.1";
  std::string callbackPath = "/callback";
  std::string redirectHost = "127.0.0.1";
  int callbackPort = settings.callbackPort.value_or(0);
  bool fixedRedirectUrl = false;
  std::string configuredRedirectUrl;
  if (!callbackUrl.empty()) {
    if (!isSecureOrLoopbackUrl(callbackUrl, error, "oauth.callbackUrl")) return false;
    ParsedUrl parsed;
    if (!parseUrlString(callbackUrl, &parsed)) {
      if (error) *error = "Invalid oauth.callbackUrl";
      return false;
    }
    if (parsed.scheme != "http") {
      if (error) *error = "oauth.callbackUrl must use http";
      return false;
    }
    if (!isLoopbackHost(parsed.host)) {
      if (error) *error = "oauth.callbackUrl must use localhost, 127.0.0.1, or [::1]";
      return false;
    }
    if (callbackPort < 0 || callbackPort > 65535) {
      if (error) *error = "Invalid oauth.callbackPort";
      return false;
    }
    callbackHost = lowerAscii(parsed.host) == "localhost" ? "127.0.0.1" : parsed.host;
    redirectHost = parsed.host;
    callbackPath = parsed.path.empty() ? "/" : parsed.path;
    if (!parsed.port.empty()) {
      try {
        callbackPort = std::stoi(parsed.port);
      } catch (...) {
        if (error) *error = "Invalid oauth.callbackPort";
        return false;
      }
      fixedRedirectUrl = true;
      configuredRedirectUrl = trim(callbackUrl);
    } else if (callbackPort > 0) {
      fixedRedirectUrl = true;
      configuredRedirectUrl = "http://" + redirectHost + ":" + std::to_string(callbackPort) +
                              (callbackPath.empty() ? "/" : callbackPath);
    }
  }
  if (callbackPort < 0 || callbackPort > 65535) {
    if (error) *error = "Invalid oauth.callbackPort";
    return false;
  }

  // Verify authorization metadata supports authorization code + PKCE.
  if (discovery.metadata) {
    const auto& metadata = *discovery.metadata;
    if (std::find(metadata.responseTypesSupported.begin(), metadata.responseTypesSupported.end(), "code") ==
        metadata.responseTypesSupported.end()) {
      if (error) *error = "Authorization server does not support authorization codes";
      return false;
    }
    if (!metadata.codeChallengeMethodsSupported.empty() &&
        std::find(metadata.codeChallengeMethodsSupported.begin(),
                  metadata.codeChallengeMethodsSupported.end(), "S256") ==
            metadata.codeChallengeMethodsSupported.end()) {
      if (error) *error = "Authorization server does not support PKCE S256";
      return false;
    }
  }

  // Choose Client ID Metadata Document vs. configured/DCR client.
  const AuthorizationServerMetadata* metadata =
      discovery.metadata ? &*discovery.metadata : nullptr;
  const bool offersDocument = offersClientMetadataDocument(settings, settings.callbackUrl);
  const bool cimdSupported = metadataSupportsCimd(metadata);
  bool useClientDocument = false;
  if (offersDocument) {
    if (cimdSupported) {
      useClientDocument = true;
    } else if (registration == "cimd") {
      if (error) {
        *error =
            "The authorization server does not support Client ID Metadata Documents for public clients; remove oauth.clientRegistration \"cimd\"";
      }
      return false;
    }
  }
  // Without the RFC 9207 iss parameter, both the document URL and the redirect
  // URI are specific to this MCP server, preventing cross-server mix-ups.
  const bool serverSpecificDocument =
      useClientDocument && !(metadata && metadata->authorizationResponseIssParameterSupported);
  if (serverSpecificDocument) {
    callbackPath = serverSpecificCallbackPath(callbackPath, serverCallbackId(serverUrl));
  }

  const std::string state = pi::ai::randomBase64Url(32);
  OAuthCallbackOptions callbackOptions;
  callbackOptions.providerName = serverName;
  callbackOptions.host = callbackHost;
  callbackOptions.port = callbackPort;
  callbackOptions.path = callbackPath;
  callbackOptions.redirectHost = redirectHost;
  callbackOptions.state = state;
  callbackOptions.timeoutMs = options.timeoutMs;
  OAuthCallbackServer callbackServer(callbackOptions);
  std::string callbackStartError;
  if (!callbackServer.start(&callbackStartError)) {
    if (error) *error = "Could not start OAuth callback server: " + callbackStartError;
    return false;
  }
  std::string redirectUri = fixedRedirectUrl ? configuredRedirectUrl : callbackServer.redirectUri();
  if (fixedRedirectUrl && serverSpecificDocument) {
    ParsedUrl parsed;
    if (parseUrlString(configuredRedirectUrl, &parsed)) {
      redirectUri = parsed.scheme + "://" + parsed.authority + callbackPath;
    }
  }
  if (redirectUri.empty()) {
    callbackServer.close();
    if (error) *error = "Could not determine OAuth callback URL";
    return false;
  }

  // Requested scopes: configured scope + the challenge scope, and for a
  // step-up also the scopes granted so far (a challenge may list only the
  // missing scopes and the new token must not lose the old ones).
  const std::string grantedScope = [&]() {
    if (!existing || !existing->isObject()) return std::string();
    const Json* tokens = existing->find("tokens");
    return tokens && tokens->isObject() ? tokens->stringOr("scope") : std::string();
  }();
  std::string scope;
  if (!challenge.scope.empty()) {
    const std::string challenged =
        stepUp ? stepUpScopeValue(grantedScope, challenge.scope) : challenge.scope;
    scope = mergeScopeValues(settings.scope, challenged);
  } else {
    scope = settings.scope;
  }
  if (scope.empty() && discovery.resourceMetadata && !discovery.resourceMetadata->scopesSupported.empty()) {
    scope = mergeScopeValues("", [&]() {
      std::string joined;
      for (const auto& item : discovery.resourceMetadata->scopesSupported) {
        if (!joined.empty()) joined.push_back(' ');
        joined += item;
      }
      return joined;
    }());
  }

  // Determine/register the client.
  Json client = Json::object();
  bool registeredNew = false;
  bool storedClientUsable = false;
  if (useClientDocument) {
    client.set("client_id", clientMetadataDocumentUrl(serverUrl, metadata));
    client.set("token_endpoint_auth_method", "none");
  } else if (!settings.clientId.empty()) {
    client.set("client_id", settings.clientId);
    if (!settings.clientSecret.empty()) client.set("client_secret", settings.clientSecret);
    client.set("token_endpoint_auth_method",
               settings.clientSecret.empty() ? "none" : "client_secret_post");
  } else if (existing && existing->isObject() && registration != "cimd") {
    const Json* storedClient = existing->find("clientInformation");
    if (storedClient && storedClient->isObject()) {
      const Json* redirects = storedClient->find("redirect_uris");
      bool matches = !redirects || !redirects->isArray() || redirects->asArray().empty();
      if (redirects && redirects->isArray()) {
        for (const auto& item : redirects->asArray()) {
          if (item.isString() && item.asString() == redirectUri) {
            matches = true;
            break;
          }
        }
      }
      if (matches) {
        client = *storedClient;
        storedClientUsable = true;
      }
    }
  }
  if (!client.has("client_id") && !useClientDocument) {
    if (!registerClient(discovery, settings, redirectUri, scope, timeoutMs, &client, error)) {
      callbackServer.close();
      return false;
    }
    registeredNew = true;
  }

  const std::string authEndpoint = discovery.metadata
                                       ? discovery.metadata->authorizationEndpoint
                                       : urlOrigin(discovery.authorizationServerUrl) + "/authorize";
  if (!safeHttpUrl(authEndpoint, error, "authorization endpoint")) {
    callbackServer.close();
    return false;
  }
  const pi::ai::PkcePair pkce = pi::ai::generatePkce();
  std::vector<std::pair<std::string, std::string>> params;
  params.emplace_back("response_type", "code");
  params.emplace_back("client_id", client.stringOr("client_id"));
  params.emplace_back("code_challenge", pkce.challenge);
  params.emplace_back("code_challenge_method", "S256");
  params.emplace_back("redirect_uri", redirectUri);
  params.emplace_back("state", state);
  if (!scope.empty()) params.emplace_back("scope", scope);
  if (!discovery.resource.empty()) params.emplace_back("resource", discovery.resource);
  if (!scope.empty() && scope.find("offline_access") != std::string::npos) {
    params.emplace_back("prompt", "consent");
  }
  std::string sep = authEndpoint.find('?') == std::string::npos ? "?" : "&";
  const std::string authorizationUrl = authEndpoint + sep + pi::ai::formUrlEncode(params);

  // Save sign-in state (verifier/state/discovery/client). Step-up keeps the
  // old tokens while the browser is open; CIMD and a replaced client drop a
  // previously stored registered client and its tokens.
  {
    std::string saveError;
    const bool saved = store.modifyState(
        serverName, serverUrl,
        [&](const std::optional<Json>& current) -> std::optional<Json> {
          Json next = current && current->isObject() ? *current : Json::object();
          next.set("serverUrl", normalizedServerUrl);
          next.set("oauthState", state);
          next.set("codeVerifier", pkce.verifier);
          next.set("discovery", discoveryToJson(discovery));
          next.set("signInRedirectUrl", redirectUri);
          if (useClientDocument) {
            next.erase("clientInformation");
            next.erase("tokens");
            next.erase("tokensExpireAt");
          } else if (!settings.clientId.empty()) {
            next.set("clientInformation", client);
          } else if (registeredNew || !storedClientUsable) {
            next.erase("tokens");
            next.erase("tokensExpireAt");
            next.set("clientInformation", client);
          } else {
            next.set("clientInformation", client);
          }
          return next;
        },
        nullptr, &saveError);
    if (!saved) {
      callbackServer.close();
      if (error) *error = saveError.empty() ? "Failed to save OAuth state" : saveError;
      return false;
    }
  }

  if (options.log) options.log("Open this URL to sign in to MCP server '" + serverName + "':");
  if (options.log) options.log(authorizationUrl);
  if (!options.noBrowser && options.openBrowser) options.openBrowser(authorizationUrl);

  // Race the loopback callback with a pasted redirect URL.
  std::mutex waitMutex;
  std::condition_variable waitCv;
  std::atomic<bool> callbackDone{false};
  bool callbackOk = false;
  std::string callbackCode;
  std::string callbackError;
  std::thread waiter([&]() {
    const bool ok = callbackServer.waitForCode(&callbackCode, &callbackError);
    {
      std::lock_guard<std::mutex> lock(waitMutex);
      callbackOk = ok;
      callbackDone.store(true);
    }
    waitCv.notify_all();
  });

  bool gotCode = false;
  std::string code;
  std::string stateFromResponse;
  std::string responseError;
  bool promptCancelled = false;
  if (options.promptRedirectUrl) {
    std::string line;
    std::string promptError;
    const bool haveLine = options.promptRedirectUrl(
        [&]() { return callbackDone.load(); }, &line, &promptError);
    if (haveLine && !trim(line).empty()) {
      std::map<std::string, std::string> redirectParams;
      if (!pi::ai::oauthRedirectParams(line, &redirectParams, &promptError)) {
        responseError = promptError;
      } else if (redirectParams.count("error") && !redirectParams["error"].empty()) {
        std::string description = redirectParams["error"];
        if (redirectParams.count("error_description") && !redirectParams["error_description"].empty()) {
          description = redirectParams["error_description"];
        }
        responseError = "MCP authorization failed: " + description;
      } else if (!redirectParams.count("code") || redirectParams["code"].empty()) {
        responseError = "Missing authorization code";
      } else {
        code = redirectParams["code"];
        stateFromResponse = redirectParams.count("state") ? redirectParams["state"] : "";
        gotCode = true;
      }
      callbackServer.cancel();
    } else if (!haveLine && !callbackDone.load()) {
      promptCancelled = true;
      callbackServer.cancel();
    }
  }
  waiter.join();
  if (!gotCode && !responseError.empty()) {
    callbackServer.close();
    if (error) *error = responseError;
    return false;
  }
  if (!gotCode) {
    if (callbackDone.load() && callbackOk) {
      gotCode = true;
      code = callbackCode;
      stateFromResponse = state;
    } else if (callbackDone.load()) {
      callbackServer.close();
      if (error) *error = callbackError.empty() ? "MCP sign-in cancelled" : callbackError;
      return false;
    } else if (promptCancelled) {
      callbackServer.close();
      if (error) *error = "MCP sign-in cancelled";
      return false;
    } else {
      callbackServer.close();
      if (error) *error = "OAuth sign-in did not complete";
      return false;
    }
  }
  callbackServer.close();
  if (stateFromResponse != state) {
    if (error) *error = "The authorization response belongs to a different sign-in";
    return false;
  }

  // Complete: verify stored state/verifier, exchange code.
  std::optional<Json> stored;
  std::string storedError;
  if (!store.readState(serverName, serverUrl, &stored, &storedError) || !stored || !stored->isObject()) {
    if (error) *error = storedError.empty() ? "OAuth sign-in state was lost" : storedError;
    return false;
  }
  if (stored->stringOr("oauthState") != state) {
    if (error) *error = "Another sign-in to this MCP server started since; sign in again";
    return false;
  }
  const std::string verifier = stored->stringOr("codeVerifier");
  if (verifier.empty()) {
    if (error) *error = "No OAuth PKCE code verifier is stored";
    return false;
  }
  if (const std::string requestedRedirect = stored->stringOr("signInRedirectUrl");
      !requestedRedirect.empty() && requestedRedirect != redirectUri) {
    if (error) *error = "The code exchange would use a different redirect URI than the authorization request";
    return false;
  }
  std::vector<std::pair<std::string, std::string>> form;
  form.emplace_back("grant_type", "authorization_code");
  form.emplace_back("code", code);
  form.emplace_back("code_verifier", verifier);
  form.emplace_back("redirect_uri", redirectUri);
  Json tokens;
  int64_t expiresAt = 0;
  if (!exchangeOrRefreshToken(discovery, client, form, scope, timeoutMs, &tokens, &expiresAt,
                              error)) {
    return false;
  }
  std::string saveError;
  const bool saved = store.modifyState(
      serverName, serverUrl,
      [&](const std::optional<Json>& current) -> std::optional<Json> {
        Json next = current && current->isObject() ? *current : Json::object();
        if (next.stringOr("oauthState") != state) {
          saveError = "Another sign-in to this MCP server started since; sign in again";
          return std::nullopt;
        }
        next.set("serverUrl", normalizedServerUrl);
        next.set("tokens", tokens);
        if (expiresAt > 0) next.set("tokensExpireAt", expiresAt);
        else next.erase("tokensExpireAt");
        next.erase("oauthState");
        next.erase("codeVerifier");
        next.erase("signInRedirectUrl");
        next.erase("lastChallenge");
        if (useClientDocument) next.erase("clientInformation");
        return next;
      },
      nullptr, &saveError);
  if (!saved) {
    if (error) *error = saveError.empty() ? "Failed to save MCP OAuth credentials" : saveError;
    return false;
  }
  if (options.log) options.log("Signed in to MCP server '" + serverName + "'.");
  return true;
}
}  // namespace pi::runtime::detail
