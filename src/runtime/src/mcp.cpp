#include "mcp.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

#include "pi/ai/http.hpp"
#include "pi/ai/sha256.hpp"
#include "mcp_oauth.hpp"
#include "stdio_json.hpp"

namespace pi::runtime::detail {

namespace fs = std::filesystem;
using pi::agent::CancelToken;
using pi::agent::Tool;
using pi::agent::ToolResult;
using pi::agent::ToolUpdateCallback;
using pi::ai::ContentBlock;
using pi::ai::Json;

namespace {

constexpr const char* kProtocolVersion = "2025-11-25";
constexpr int64_t kDefaultTimeoutMs = 60000;
constexpr const char* kMcpClientVersion = "pi-cpp-mcp/phase-2b";

std::string envValue(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

std::string expandHome(std::string value) {
  if (value == "~") {
    std::string home = envValue("HOME");
    if (home.empty()) home = envValue("USERPROFILE");
    return home.empty() ? value : home;
  }
  if (value.size() >= 2 && value[0] == '~' && (value[1] == '/' || value[1] == '\\')) {
    std::string home = envValue("HOME");
    if (home.empty()) home = envValue("USERPROFILE");
    if (!home.empty()) return home + value.substr(1);
  }
  return value;
}

std::string expandEnvVars(const std::string& value) {
  std::string out;
  size_t position = 0;
  while (position < value.size()) {
    const size_t start = value.find("${", position);
    if (start == std::string::npos) {
      out.append(value, position, std::string::npos);
      break;
    }
    out.append(value, position, start - position);
    const size_t close = value.find('}', start + 2);
    if (close == std::string::npos) {
      out.append(value, start, std::string::npos);
      break;
    }
    const std::string name = value.substr(start + 2, close - start - 2);
    out += envValue(name.c_str());
    position = close + 1;
  }
  return out;
}

std::string runShellCapture(const std::string& command, bool* ok = nullptr) {
  if (ok) *ok = false;
  if (command.empty()) return {};
#ifdef _WIN32
  FILE* pipe = _popen(command.c_str(), "r");
#else
  FILE* pipe = popen(command.c_str(), "r");
#endif
  if (!pipe) return {};
  std::string output;
  char buffer[1024];
  while (std::fgets(buffer, sizeof(buffer), pipe)) output += buffer;
#ifdef _WIN32
  int status = _pclose(pipe);
#else
  int status = pclose(pipe);
#endif
  if (ok) *ok = (status == 0);
  while (!output.empty() && (output.back() == '\n' || output.back() == '\r')) output.pop_back();
  return output;
}

std::string expandConfigValue(const std::string& raw) {
  if (!raw.empty() && raw[0] == '!') {
    bool ok = false;
    std::string output = runShellCapture(raw.substr(1), &ok);
    if (!ok) {
      std::cerr << "pi-cpp: mcp: !command failed: " << raw.substr(1) << "\n";
    }
    return output;
  }
  return expandEnvVars(raw);
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string headerValue(const std::vector<std::pair<std::string, std::string>>& headers,
                        const std::string& lowerName) {
  for (const auto& header : headers) {
    if (lowerAscii(header.first) == lowerName) return header.second;
  }
  return {};
}

bool isCimdCallbackUrl(const std::string& url) {
  const std::string lower = lowerAscii(url);
  const std::string scheme = "http://";
  if (lower.rfind(scheme, 0) != 0) return false;
  if (url.find('?') != std::string::npos || url.find('#') != std::string::npos) return false;
  const size_t authorityStart = scheme.size();
  const size_t slash = url.find('/', authorityStart);
  if (slash == std::string::npos) return false;
  std::string authority = lowerAscii(url.substr(authorityStart, slash - authorityStart));
  const size_t colon = authority.find(':');
  const std::string host = colon == std::string::npos ? authority : authority.substr(0, colon);
  if (host != "localhost" && host != "127.0.0.1") return false;
  return url.substr(slash) == "/callback";
}

bool isLoopbackUrl(const std::string& url) {
  const std::string lower = lowerAscii(url);
  return lower.rfind("http://localhost", 0) == 0 || lower.rfind("http://127.0.0.1", 0) == 0 ||
         lower.rfind("http://[::1]", 0) == 0 || lower.rfind("https://localhost", 0) == 0 ||
         lower.rfind("https://127.0.0.1", 0) == 0 || lower.rfind("https://[::1]", 0) == 0;
}

std::string readFileText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

bool validServerName(const std::string& name) {
  if (name.empty()) return false;
  for (unsigned char c : name) {
    if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
  }
  return true;
}

bool globMatch(const std::string& pattern, const std::string& text) {
  size_t p = 0;
  size_t t = 0;
  size_t star = std::string::npos;
  size_t match = 0;
  while (t < text.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      match = t;
    } else if (star != std::string::npos) {
      p = star + 1;
      t = ++match;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

bool normalizeSupportedExposure(const std::string& raw, std::string& out) {
  if (raw == "direct" || raw == "deferred" || raw == "codemode" || raw == "hidden") {
    out = raw;
    return true;
  }
  if (raw == "codemode-deferred") {
    out = "codemode";
    return true;
  }
  return false;
}

std::string createMcpToolName(const std::string& server, const std::string& tool,
                              const std::set<std::string>& taken) {
  std::string name = "mcp__" + server + "__" + tool;
  for (char& c : name) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (!(std::isalnum(uc) || c == '_')) c = '_';
  }
  constexpr size_t kMaxLength = 64;
  if (name.size() <= kMaxLength && !taken.count(name)) return name;
  std::string input = server;
  input.push_back('\0');
  input += tool;
  const std::string hash = pi::ai::sha256Hex(input).substr(0, 8);
  const size_t keep = kMaxLength - hash.size() - 1;
  if (name.size() > keep) name.resize(keep);
  return name + "_" + hash;
}

void appendMcpContent(const Json& block, std::vector<ContentBlock>& out) {
  if (!block.isObject()) {
    out.push_back(ContentBlock::makeText("[unsupported MCP content]"));
    return;
  }
  const std::string type = block.stringOr("type");
  if (type == "text") {
    out.push_back(ContentBlock::makeText(block.stringOr("text")));
  } else if (type == "image") {
    out.push_back(ContentBlock::makeImage(block.stringOr("data"), block.stringOr("mimeType")));
  } else if (type == "audio") {
    out.push_back(ContentBlock::makeText("[audio " + block.stringOr("mimeType") + " omitted]"));
  } else if (type == "resource_link") {
    out.push_back(ContentBlock::makeText(block.stringOr("name") + ": " + block.stringOr("uri")));
  } else if (type == "resource") {
    const Json* resource = block.find("resource");
    if (!resource || !resource->isObject()) {
      out.push_back(ContentBlock::makeText("[unsupported MCP content resource]"));
      return;
    }
    if (const Json* text = resource->find("text"); text && text->isString()) {
      out.push_back(ContentBlock::makeText(text->asString()));
      return;
    }
    const std::string mime = resource->stringOr("mimeType");
    const std::string blob = resource->stringOr("blob");
    if (mime.rfind("image/", 0) == 0 && !blob.empty()) {
      out.push_back(ContentBlock::makeImage(blob, mime));
      return;
    }
    out.push_back(ContentBlock::makeText("[binary resource " + resource->stringOr("uri") + " (" +
                                         (mime.empty() ? "unknown type" : mime) + ") omitted]"));
  } else {
    out.push_back(ContentBlock::makeText("[unsupported MCP content " + type + "]"));
  }
}

struct McpToolInfo {
  std::string name;
  std::string description;
  Json inputSchema = Json::object();
};

struct McpServerConfig {
  std::string name;
  bool isHttp = false;
  std::string command;
  std::vector<std::string> args;
  std::map<std::string, std::string> env;
  fs::path cwd;
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string authProvider;
  McpOAuthSettings oauth;
  bool oauthEnabled = false;
  int64_t timeoutMs = kDefaultTimeoutMs;
  std::string exposure = "codemode";
  std::vector<std::pair<std::string, std::string>> toolExposure;
};

std::string effectiveExposure(const McpServerConfig& config, const std::string& toolName) {
  for (const auto& override : config.toolExposure) {
    if (override.first == toolName) return override.second;
  }
  for (const auto& override : config.toolExposure) {
    if (override.first.find('*') != std::string::npos &&
        globMatch(override.first, toolName)) {
      return override.second;
    }
  }
  return config.exposure;
}

std::optional<McpServerConfig> parseServerConfig(const std::string& name, const Json& entry,
                                                 const std::string& sessionCwd,
                                                 std::string* error) {
  if (!entry.isObject()) {
    *error = "server entry must be an object";
    return std::nullopt;
  }
  if (!validServerName(name)) {
    *error = "invalid server name (allowed: letters, digits, '_' and '-')";
    return std::nullopt;
  }
  const std::string type = entry.stringOr("type");
  const std::string command = entry.stringOr("command");
  const std::string url = entry.stringOr("url");
  if (type == "sse") {
    *error = "legacy SSE transport is not supported; use streamable HTTP";
    return std::nullopt;
  }
  bool explicitStdio = type == "stdio";
  bool explicitHttp = type == "http" || type == "streamable-http";
  if (!type.empty() && !explicitStdio && !explicitHttp) {
    *error = "unsupported MCP transport type '" + type + "' (expected stdio, http, or streamable-http)";
    return std::nullopt;
  }
  if (!command.empty() && !url.empty()) {
    *error = "specify either 'command' or 'url', not both";
    return std::nullopt;
  }
  const bool isHttp = explicitHttp || (!explicitStdio && command.empty() && !url.empty());
  if (isHttp) {
    if (url.empty()) {
      *error = "missing 'url'";
      return std::nullopt;
    }
    const std::string lowerUrl = lowerAscii(url);
    if (lowerUrl.rfind("http://", 0) != 0 && lowerUrl.rfind("https://", 0) != 0) {
      *error = "invalid URL (must start with http:// or https://)";
      return std::nullopt;
    }
  } else {
    if (command.empty()) {
      *error = "missing 'command'";
      return std::nullopt;
    }
  }

  McpServerConfig config;
  config.name = name;
  config.isHttp = isHttp;
  if (isHttp) {
    config.url = url;
    if (const Json* headers = entry.find("headers"); headers && headers->isObject()) {
      for (const auto& kv : headers->asObject()) {
        if (!kv.second.isString()) continue;
        config.headers.emplace_back(kv.first, expandConfigValue(kv.second.asString()));
      }
    }
    if (const Json* auth = entry.find("auth"); auth && auth->isObject()) {
      config.authProvider = auth->stringOr("provider");
      if (!config.authProvider.empty()) {
        const std::string lower = lowerAscii(config.url);
        if (lower.rfind("https://", 0) != 0 && !isLoopbackUrl(config.url)) {
          *error = "auth requires an https URL (except localhost)";
          return std::nullopt;
        }
      }
    }
    bool hasAuthorizationHeader = false;
    for (const auto& header : config.headers) {
      if (lowerAscii(header.first) == "authorization") hasAuthorizationHeader = true;
    }
    if (const Json* oauth = entry.find("oauth"); oauth && !oauth->isNull()) {
      if (!oauth->isObject()) {
        *error = "oauth must be an object";
        return std::nullopt;
      }
      if (!config.authProvider.empty() || hasAuthorizationHeader) {
        *error = "oauth cannot be combined with auth or an Authorization header";
        return std::nullopt;
      }
      McpOAuthSettings oauthSettings;
      oauthSettings.clientId = oauth->stringOr("clientId");
      if (const Json* secret = oauth->find("clientSecret"); secret && secret->isString()) {
        oauthSettings.clientSecret = expandConfigValue(secret->asString());
      }
      if (const Json* port = oauth->find("callbackPort"); port && !port->isNull()) {
        if (!port->isNumber() || port->asDouble() != static_cast<int>(port->asDouble()) ||
            port->asDouble() < 0 || port->asDouble() > 65535) {
          *error = "oauth.callbackPort must be an integer between 0 and 65535";
          return std::nullopt;
        }
        oauthSettings.callbackPort = static_cast<int>(port->asDouble());
      }
      oauthSettings.callbackUrl = oauth->stringOr("callbackUrl");
      if (!oauthSettings.callbackUrl.empty()) {
        const std::string lowerCallback = lowerAscii(oauthSettings.callbackUrl);
        if (lowerCallback.rfind("http://localhost", 0) != 0 &&
            lowerCallback.rfind("http://127.0.0.1", 0) != 0 &&
            lowerCallback.rfind("http://[::1]", 0) != 0) {
          *error = "oauth.callbackUrl must use http on localhost, 127.0.0.1, or [::1]";
          return std::nullopt;
        }
      }
      oauthSettings.scope = oauth->stringOr("scope");
      oauthSettings.clientName = oauth->stringOr("clientName");
      oauthSettings.clientRegistration = oauth->stringOr("clientRegistration", "auto");
      if (oauthSettings.clientRegistration.empty()) oauthSettings.clientRegistration = "auto";
      if (oauthSettings.clientRegistration != "auto" && oauthSettings.clientRegistration != "dcr" &&
          oauthSettings.clientRegistration != "cimd") {
        *error = "oauth.clientRegistration must be auto, dcr, or cimd";
        return std::nullopt;
      }
      oauthSettings.authServerMetadataUrl = oauth->stringOr("authServerMetadataUrl");
      if (!oauthSettings.authServerMetadataUrl.empty()) {
        const std::string lowerMetadata = lowerAscii(oauthSettings.authServerMetadataUrl);
        if (lowerMetadata.rfind("https://", 0) != 0 &&
            !isLoopbackUrl(oauthSettings.authServerMetadataUrl)) {
          *error = "oauth.authServerMetadataUrl must use HTTPS (except localhost)";
          return std::nullopt;
        }
      }
      if (oauthSettings.clientRegistration == "cimd") {
        if (!oauthSettings.clientId.empty() || !oauthSettings.clientName.empty()) {
          *error = "oauth.clientRegistration \"cimd\" cannot be combined with clientId or clientName";
          return std::nullopt;
        }
        if (!oauthSettings.callbackUrl.empty() &&
            !isCimdCallbackUrl(oauthSettings.callbackUrl)) {
          *error = "oauth.callbackUrl must use localhost/127.0.0.1 with /callback for cimd";
          return std::nullopt;
        }
      }
      config.oauth = std::move(oauthSettings);
    }
    config.oauthEnabled = config.authProvider.empty() && !hasAuthorizationHeader;
  } else {
  config.command = expandHome(command);
  if (const Json* args = entry.find("args"); args && args->isArray()) {
    for (const auto& arg : args->asArray()) {
      if (arg.isString()) config.args.push_back(expandHome(arg.asString()));
    }
  }
  if (const Json* env = entry.find("env"); env && env->isObject()) {
    for (const auto& kv : env->asObject()) {
      if (!kv.second.isString()) continue;
      const std::string raw = kv.second.asString();
      if (!raw.empty() && raw[0] == '!') {
        std::cerr << "pi-cpp: mcp " << name
                  << ": env values using !command are not supported yet: " << kv.first << "\n";
        continue;
      }
      config.env[kv.first] = expandEnvVars(raw);
    }
  }
  std::string cwdValue = entry.stringOr("cwd");
  fs::path cwdPath;
  if (cwdValue.empty()) {
    cwdPath = fs::path(sessionCwd);
  } else {
    cwdValue = expandHome(cwdValue);
    fs::path candidate(cwdValue);
    if (candidate.is_relative()) {
      std::error_code ec;
      cwdPath = fs::weakly_canonical(fs::path(sessionCwd) / candidate, ec);
      if (ec) cwdPath = fs::path(sessionCwd) / candidate;
    } else {
      cwdPath = candidate;
    }
  }
  config.cwd = cwdPath;
  }

  if (const Json* timeout = entry.find("timeout"); timeout && timeout->isNumber()) {
    const double seconds = timeout->asDouble();
    if (seconds > 0) {
      config.timeoutMs = static_cast<int64_t>(seconds * 1000.0);
    }
  }
  if (config.timeoutMs <= 0) config.timeoutMs = kDefaultTimeoutMs;

  const std::string rawExposure = entry.stringOr("exposure", "codemode");
  if (!normalizeSupportedExposure(rawExposure, config.exposure)) {
    *error = "invalid exposure '" + rawExposure + "'";
    return std::nullopt;
  }
  if (const Json* toolExposure = entry.find("toolExposure");
      toolExposure && toolExposure->isObject()) {
    for (const auto& kv : toolExposure->asObject()) {
      if (!kv.second.isString()) continue;
      std::string normalized;
      if (!normalizeSupportedExposure(kv.second.asString(), normalized)) {
        *error = "invalid toolExposure '" + kv.second.asString() + "' for " + kv.first;
        return std::nullopt;
      }
      config.toolExposure.emplace_back(kv.first, normalized);
    }
  }
  return config;
}

}  // namespace

struct McpHost::Connection {
  std::string name;
  McpServerConfig config;
  McpOAuthStore oauthStore;
  std::unique_ptr<JsonlProcess> process;
  std::recursive_mutex requestMutex;
  int64_t nextRequestId = 1;
  std::string protocolVersion;
  std::string instructions;
  std::string httpSessionId;
  bool started = false;
  bool hasResources_ = false;
  bool hasPrompts_ = false;
  bool oauthAuthRequired = false;
  bool authFailed = false;
  std::string authFailureError;
  std::string authFailureTokensSnapshot;
  McpOAuthChallenge oauthChallenge;
  std::atomic<bool> toolsListChanged{false};
  std::atomic<bool> promptsListChanged{false};
  std::shared_ptr<McpServerRequestHandlers> handlers;
  std::set<std::string> registeredTools;

  Connection(std::string connectionName, McpServerConfig connectionConfig,
             McpOAuthStore store, std::shared_ptr<McpServerRequestHandlers> requestHandlers)
      : name(std::move(connectionName)), config(std::move(connectionConfig)),
        oauthStore(std::move(store)), handlers(std::move(requestHandlers)) {}

  bool start(std::string* error) {
    if (config.isHttp) {
      started = true;
      return true;
    }
    process = std::make_unique<JsonlProcess>(name, config.command, config.args, config.env,
                                             config.cwd);
    if (!process->start(error)) {
      process.reset();
      return false;
    }
    started = true;
    return true;
  }

  void logNotification(const Json& message) {
    const Json* params = message.find("params");
    if (!params || !params->isObject()) return;
    const std::string level = params->stringOr("level", "info");
    const std::string logger = params->stringOr("logger");
    std::string data;
    if (const Json* value = params->find("data"); value && value->isString()) {
      data = value->asString();
    } else if (const Json* rawValue = params->find("data")) {
      data = rawValue->dump();
    } else {
      data = params->dump();
    }
    std::cerr << "pi-cpp mcp [" << name << "] " << level;
    if (!logger.empty()) std::cerr << " " << logger;
    std::cerr << ": " << data << "\n";
  }

  Json buildServerRequestResponse(const Json& request) {
    const Json* id = request.find("id");
    const std::string method = request.stringOr("method");
    Json response = Json::object();
    response.set("jsonrpc", "2.0");
    if (id) response.set("id", *id);
    auto fail = [&](int code, const std::string& message) {
      Json error = Json::object();
      error.set("code", code);
      error.set("message", message);
      response.set("error", std::move(error));
      return response;
    };
    if (method == "ping") {
      response.set("result", Json::object());
    } else if (method == "roots/list") {
      Json result = Json::object();
      result.set("roots", Json::array());
      response.set("result", std::move(result));
    } else if (method == "sampling/createMessage") {
      if (!handlers || !handlers->sampling) {
        return fail(-32601, "Sampling is not configured by the client");
      }
      try {
        const Json* params = request.find("params");
        Json result = handlers->sampling(params && params->isObject() ? *params : Json::object());
        if (!result.isObject()) return fail(-32603, "Sampling handler returned invalid result");
        response.set("result", std::move(result));
      } catch (const std::exception& error) {
        return fail(-32603, std::string("Sampling failed: ") + error.what());
      }
    } else if (method == "elicitation/create") {
      if (handlers && handlers->elicitation) {
        try {
          const Json* params = request.find("params");
          Json result = handlers->elicitation(params && params->isObject() ? *params : Json::object());
          if (result.isObject()) {
            response.set("result", std::move(result));
          } else {
            Json fallback = Json::object();
            fallback.set("action", "decline");
            response.set("result", std::move(fallback));
          }
        } catch (const std::exception& error) {
          return fail(-32603, std::string("Elicitation failed: ") + error.what());
        }
      } else {
        Json result = Json::object();
        result.set("action", "decline");
        response.set("result", std::move(result));
      }
    } else {
      return fail(-32601, "Method not found: " + method);
    }
    return response;
  }

  void handleNotification(const Json& message) {
    const std::string method = message.stringOr("method");
    if (method == "notifications/message") {
      logNotification(message);
    } else if (method == "notifications/tools/list_changed") {
      toolsListChanged.store(true);
    } else if (method == "notifications/prompts/list_changed") {
      promptsListChanged.store(true);
    } else if (method == "notifications/resources/list_changed") {
      // Resources are queried on demand; nothing to refresh eagerly.
    }
  }

  bool consumeToolsChanged() { return toolsListChanged.exchange(false); }
  bool consumePromptsChanged() { return promptsListChanged.exchange(false); }

  std::string tokensSnapshot() const {
    std::optional<Json> state;
    if (!oauthStore.readState(name, config.url, &state, nullptr) || !state || !state->isObject()) {
      return {};
    }
    const Json* tokens = state->find("tokens");
    return tokens && tokens->isObject() ? tokens->dump() : std::string();
  }

  bool httpHeaders(std::vector<std::pair<std::string, std::string>>* out,
                   std::string* usedToken, std::string* error) const {
    std::vector<std::pair<std::string, std::string>> headers;
    auto hasHeader = [&](const std::string& lowerName) {
      for (const auto& header : headers) {
        if (lowerAscii(header.first) == lowerName) return true;
      }
      return false;
    };
    headers.emplace_back("Content-Type", "application/json");
    headers.emplace_back("Accept", "application/json, text/event-stream");
    if (!protocolVersion.empty()) headers.emplace_back("MCP-Protocol-Version", protocolVersion);
    if (!httpSessionId.empty()) headers.emplace_back("Mcp-Session-Id", httpSessionId);
    for (const auto& header : config.headers) {
      if (!hasHeader(lowerAscii(header.first))) headers.push_back(header);
    }
    if (config.oauthEnabled && !hasHeader("authorization")) {
      std::string token;
      std::string tokenError;
      if (mcpOAuthAccessToken(oauthStore, name, config.url, config.oauth, config.timeoutMs, &token,
                               &tokenError)) {
        headers.emplace_back("Authorization", "Bearer " + token);
        if (usedToken) *usedToken = token;
      } else {
        std::optional<Json> state;
        std::string readError;
        const bool hasStoredTokens =
            oauthStore.readState(name, config.url, &state, &readError) && state &&
            state->isObject() && state->find("tokens") && state->find("tokens")->isObject();
        if (hasStoredTokens) {
          if (error) {
            *error = tokenError.empty()
                         ? ("MCP server '" + name + "' requires OAuth sign-in")
                         : tokenError;
          }
          return false;
        }
        // No stored OAuth state: try the request without Authorization. A 401 triggers
        // the OAuth refresh/sign-in path in httpSendRaw.
      }
    }
    *out = std::move(headers);
    return true;
  }

  bool httpSendRaw(const std::string& body, int64_t expectedId, bool expectResponse,
                   Json* outResult, std::string* outError, CancelToken* cancel, long* outStatus) {
    const int timeoutMs = static_cast<int>(std::min<int64_t>(config.timeoutMs, 3600000));
    bool refreshedAfter401 = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
      if (cancel && cancel->isCancelled()) {
        *outError = "MCP request aborted";
        return false;
      }
      std::vector<std::pair<std::string, std::string>> requestHeaders;
      std::string usedToken;
      if (!httpHeaders(&requestHeaders, &usedToken, outError)) return false;
      std::string raw;
      std::string eventData;
      bool modeKnown = false;
      bool sseMode = false;
      size_t cursor = 0;
      bool found = false;
      bool rpcError = false;
      std::string rpcErrorMessage;
      Json foundResult = Json::object();
      std::string streamFailure;

      auto dispatchMessage = [&](const std::string& text) -> bool {
        std::string parseError;
        Json msg = Json::parse(text, &parseError);
        if (!parseError.empty() || !msg.isObject()) {
          streamFailure = "invalid JSON-RPC message in SSE stream: " +
                          (parseError.empty() ? std::string("expected object") : parseError);
          return false;
        }
        const Json* method = msg.find("method");
        const Json* id = msg.find("id");
        if (method && method->isString()) {
          if (id) {
            Json response = buildServerRequestResponse(msg);
            std::string ignore;
            long ignoreStatus = 0;
            httpSendRaw(response.dump(), 0, false, nullptr, &ignore, nullptr, &ignoreStatus);
          } else {
            handleNotification(msg);
          }
          return true;
        }
        if (!id || !idMatches(*id, expectedId)) return true;
        found = true;
        if (const Json* error = msg.find("error")) {
          rpcError = true;
          int64_t code = 0;
          if (error->isObject()) {
            code = error->intOr("code", 0);
            rpcErrorMessage = error->stringOr("message", "unknown error");
          } else if (error->isString()) {
            rpcErrorMessage = error->asString();
          } else {
            rpcErrorMessage = error->dump();
          }
          rpcErrorMessage = "MCP server '" + name + "' error (" + std::to_string(code) +
                            "): " + rpcErrorMessage;
          return false;
        }
        if (const Json* result = msg.find("result")) foundResult = *result;
        else foundResult = Json::object();
        return false;
      };

      auto processLines = [&]() {
        while (cursor < raw.size()) {
          const size_t newline = raw.find('\n', cursor);
          if (newline == std::string::npos) break;
          std::string line = raw.substr(cursor, newline - cursor);
          cursor = newline + 1;
          if (!line.empty() && line.back() == '\r') line.pop_back();
          if (line.empty()) {
            if (!eventData.empty()) {
              std::string payloadText = eventData;
              eventData.clear();
              if (!payloadText.empty() && payloadText.back() == '\n') payloadText.pop_back();
              if (!dispatchMessage(payloadText)) return;
            }
            continue;
          }
          if (!line.empty() && line[0] == ':') continue;
          const size_t colon = line.find(':');
          const std::string field = colon == std::string::npos ? line : line.substr(0, colon);
          std::string value = colon == std::string::npos ? std::string() : line.substr(colon + 1);
          if (!value.empty() && value[0] == ' ') value.erase(0, 1);
          if (field == "data") {
            if (!eventData.empty()) eventData.push_back('\n');
            eventData += value;
          }
        }
      };

      pi::ai::PreparedRequest request;
      request.url = config.url;
      request.headers = std::move(requestHeaders);
      request.body = body;
      pi::ai::HttpClient client;
      pi::ai::HttpOptions options;
      options.connectTimeoutMs = std::min(timeoutMs, 5000);
      options.timeoutMs = timeoutMs;
      pi::ai::HttpResult httpResult = client.postStream(
          std::move(request),
          [&](const char* data, size_t size) -> bool {
            if (cancel && cancel->isCancelled()) return false;
            if (streamFailure.size()) return false;
            if (!expectResponse) return true;
            raw.append(data, size);
            if (!modeKnown) {
              size_t pos = 0;
              if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
                  static_cast<unsigned char>(raw[1]) == 0xBB &&
                  static_cast<unsigned char>(raw[2]) == 0xBF) {
                pos = 3;
              }
              while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '\r' ||
                                          raw[pos] == '\n')) {
                ++pos;
              }
              if (pos >= raw.size()) return true;
              const char c = raw[pos];
              if (c == '{' || c == '[') {
                modeKnown = true;
                sseMode = false;
              } else if (std::isalpha(static_cast<unsigned char>(c)) || c == ':') {
                // Could be SSE field ("data:", "event:", "id:", "retry:") or plain text.
                const size_t lineEnd = raw.find('\n', pos);
                const std::string prefix = raw.substr(pos, (lineEnd == std::string::npos
                                                                 ? raw.size()
                                                                 : lineEnd) - pos);
                if (prefix.rfind("data:", 0) == 0 || prefix.rfind("event:", 0) == 0 ||
                    prefix.rfind("id:", 0) == 0 || prefix.rfind("retry:", 0) == 0 || c == ':' ||
                    lineEnd != std::string::npos) {
                  modeKnown = true;
                  sseMode = true;
                  processLines();
                }
              }
              return !found && streamFailure.empty();
            }
            if (sseMode) {
              processLines();
            }
            return !found && streamFailure.empty();
          },
          options);
      if (outStatus) *outStatus = httpResult.status;
      const std::string sessionHeader = headerValue(httpResult.headers, "mcp-session-id");
      if (!sessionHeader.empty()) httpSessionId = sessionHeader;
      if (cancel && cancel->isCancelled()) {
        *outError = "MCP request aborted";
        return false;
      }
      if (!streamFailure.empty()) {
        *outError = streamFailure;
        return false;
      }
      const McpOAuthChallenge parsedChallenge =
          config.oauthEnabled
              ? parseMcpWwwAuthenticate(headerValue(httpResult.headers, "www-authenticate"))
              : McpOAuthChallenge{};
      const bool scopeChallenge =
          config.oauthEnabled && parsedChallenge.error == "insufficient_scope" &&
          httpResult.status == 403;
      // OAuth challenges (including 403 insufficient_scope responses that also carry a
      // JSON-RPC error object) must be handled before surfacing the JSON-RPC error.
      const bool oauthChallengeDue =
          config.oauthEnabled && (httpResult.status == 401 || scopeChallenge) && !refreshedAfter401;
      if (expectResponse && !oauthChallengeDue) {
        if (found) {
          if (rpcError) {
            *outError = rpcErrorMessage;
            return false;
          }
          if (outResult) *outResult = std::move(foundResult);
          return true;
        }
        if (sseMode) {
          processLines();
          if (!eventData.empty()) {
            std::string payloadText = eventData;
            eventData.clear();
            dispatchMessage(payloadText);
          }
          if (streamFailure.size()) {
            *outError = streamFailure;
            return false;
          }
          if (found) {
            if (rpcError) {
              *outError = rpcErrorMessage;
              return false;
            }
            if (outResult) *outResult = std::move(foundResult);
            return true;
          }
        } else {
          std::string trimmed = raw;
          if (trimmed.size() >= 3 && static_cast<unsigned char>(trimmed[0]) == 0xEF) {
            trimmed.erase(0, 3);
          }
          size_t begin = 0;
          while (begin < trimmed.size() &&
                 std::isspace(static_cast<unsigned char>(trimmed[begin]))) {
            ++begin;
          }
          if (begin < trimmed.size() && trimmed[begin] == '{') {
            dispatchMessage(trimmed.substr(begin));
            if (rpcError) {
              *outError = rpcErrorMessage;
              return false;
            }
            if (found) {
              if (outResult) *outResult = std::move(foundResult);
              return true;
            }
          }
        }
      } else if (!expectResponse && !oauthChallengeDue) {
        if (httpResult.status >= 200 && httpResult.status < 300) return true;
      }

      if (config.oauthEnabled) {
        if (oauthChallengeDue) {
          refreshedAfter401 = true;
          oauthChallenge = parsedChallenge;
          std::string refreshedToken;
          std::string refreshError;
          if (!scopeChallenge &&
              mcpOAuthRefreshAfterUnauthorized(oauthStore, name, config.url, config.oauth,
                                               usedToken, parsedChallenge, timeoutMs,
                                               &refreshedToken, &refreshError)) {
            continue;
          }
          if (scopeChallenge) {
            refreshError = mcpOAuthRefreshAfterUnauthorized(
                               oauthStore, name, config.url, config.oauth, usedToken,
                               parsedChallenge, timeoutMs, &refreshedToken, nullptr)
                               ? std::string()
                               : ("MCP server '" + name +
                                  "' requires OAuth sign-in (additional scope required: " +
                                  parsedChallenge.scope + ")");
          }
          if (parsedChallenge.error == "insufficient_scope") {
            oauthAuthRequired = true;
          }
          *outError = refreshError.empty()
                          ? ("MCP server '" + name + "' requires OAuth sign-in")
                          : refreshError;
          return false;
        }
      }
      const bool transientStatus = httpResult.status == 408 || httpResult.status == 429 ||
                                   httpResult.status >= 500;
      const bool networkFailure = httpResult.status == 0 && httpResult.error != "aborted";
      std::string detail = httpResult.error;
      if (detail.empty()) {
        std::string snippet = raw.substr(0, std::min<size_t>(raw.size(), 500));
        if (snippet.empty() && !httpResult.body.empty()) {
          snippet = httpResult.body.substr(0, std::min<size_t>(httpResult.body.size(), 500));
        }
        if (!snippet.empty()) {
          std::string parseError;
          Json parsed = Json::parse(snippet, &parseError);
          if (parseError.empty() && parsed.isObject() &&
              parsed.stringOr("message").size()) {
            snippet = parsed.stringOr("message");
          }
          detail = "HTTP " + std::to_string(httpResult.status) + ": " + snippet;
        } else {
          detail = "HTTP " + std::to_string(httpResult.status);
        }
      }
      *outError = "MCP HTTP server '" + name + "' request failed: " + detail;
      if ((transientStatus || networkFailure) && attempt < 2) {
        if (cancel) {
          for (int i = 0; i < 10; ++i) {
            if (cancel->isCancelled()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20 * (attempt + 1)));
          }
        } else {
          std::this_thread::sleep_for(std::chrono::milliseconds(100 * (attempt + 1)));
        }
        continue;
      }
      return false;
    }
    return false;
  }

  void respondServerRequest(const Json& request) {
    if (config.isHttp) {
      Json response = buildServerRequestResponse(request);
      std::string ignore;
      long ignoreStatus = 0;
      if (!httpSendRaw(response.dump(), 0, false, nullptr, &ignore, nullptr, &ignoreStatus)) {
        std::cerr << "pi-cpp: mcp " << name << ": failed to answer server request: " << ignore
                  << "\n";
      }
      return;
    }
    Json response = buildServerRequestResponse(request);
    try {
      const auto deadline = JsonlProcess::Clock::now() + std::chrono::seconds(5);
      process->writeLine(response.dump(), deadline, nullptr);
    } catch (const std::exception& error) {
      std::cerr << "pi-cpp: mcp " << name << ": failed to answer server request: "
                << error.what() << "\n";
    }
  }

  static bool idMatches(const Json& id, int64_t expected) {
    if (id.isNumber()) return id.asInt() == expected;
    if (id.isString()) {
      const std::string& value = id.asString();
      if (value.empty()) return false;
      for (unsigned char c : value) {
        if (!std::isdigit(c)) return false;
      }
      try {
        return std::stoll(value) == expected;
      } catch (...) {
        return false;
      }
    }
    return false;
  }

  bool reconnect() {
    if (config.isHttp) {
      httpSessionId.clear();
      protocolVersion.clear();
      try {
        initialize();
        return true;
      } catch (const std::exception& error) {
        std::cerr << "pi-cpp: mcp " << name << ": HTTP reconnect failed: " << error.what()
                  << "\n";
        return false;
      }
    }
    process.reset();
    started = false;
    bool restarted = false;
    try {
      std::string startError;
      if (!start(&startError)) {
        std::cerr << "pi-cpp: mcp " << name << ": reconnect failed to start: " << startError
                  << "\n";
        return false;
      }
      initialize();
      restarted = true;
    } catch (const std::exception& error) {
      std::cerr << "pi-cpp: mcp " << name << ": reconnect failed: " << error.what() << "\n";
    }
    return restarted;
  }

  Json request(const std::string& method, const Json& params, CancelToken* cancel) {
    std::lock_guard<std::recursive_mutex> lock(requestMutex);
    auto noteFailure = [&](const std::exception& error) {
      const std::string message = error.what();
      if (!config.oauthEnabled) return;
      if (message.find("requires OAuth sign-in") != std::string::npos ||
          message.find("additional scope required") != std::string::npos ||
          oauthAuthRequired) {
        authFailed = true;
        authFailureError = message;
        authFailureTokensSnapshot = tokensSnapshot();
      }
    };
    try {
      Json result = requestInternal(method, params, cancel);
      authFailed = false;
      oauthAuthRequired = false;
      return result;
    } catch (const std::exception& error) {
      noteFailure(error);
      const std::string message = error.what();
      const bool aborted = (cancel && cancel->isCancelled()) ||
                           message.find("aborted") != std::string::npos;
      const bool skip = aborted || method == "initialize" ||
                        method.rfind("notifications/", 0) == 0;
      if (!skip && reconnect()) {
        try {
          Json result = requestInternal(method, params, cancel);
          authFailed = false;
          oauthAuthRequired = false;
          return result;
        } catch (const std::exception& retryError) {
          noteFailure(retryError);
          throw;
        }
      }
      throw;
    }
  }

  Json requestInternal(const std::string& method, const Json& params, CancelToken* cancel) {
    if (!started || (!config.isHttp && (!process || !process->started()))) {
      throw std::runtime_error("MCP server '" + name + "' is not connected");
    }
    if (cancel && cancel->isCancelled()) throw std::runtime_error("MCP request aborted");
    const int64_t requestId = nextRequestId++;
    Json requestJson = Json::object();
    requestJson.set("jsonrpc", "2.0");
    requestJson.set("id", requestId);
    requestJson.set("method", method);
    requestJson.set("params", params);
    if (config.isHttp) {
      Json result;
      std::string error;
      long status = 0;
      if (!httpSendRaw(requestJson.dump(), requestId, true, &result, &error, cancel, &status)) {
        throw std::runtime_error(error.empty() ? "MCP HTTP request failed" : error);
      }
      return result;
    }
    auto deadline = JsonlProcess::Clock::now() + std::chrono::milliseconds(config.timeoutMs);
    process->writeLine(requestJson.dump(), deadline, cancel);

    for (;;) {
      std::string line;
      if (!process->readLine(line, deadline, cancel)) {
        if (cancel && cancel->isCancelled()) throw std::runtime_error("MCP request aborted");
        throw std::runtime_error("MCP server '" + name + "' timed out waiting for " + method);
      }
      if (line.empty()) continue;
      std::string parseError;
      Json response = Json::parse(line, &parseError);
      if (!parseError.empty() || !response.isObject()) {
        throw std::runtime_error("MCP server '" + name + "' sent invalid JSON: " +
                                 (parseError.empty() ? "expected object" : parseError));
      }
      const Json* messageMethod = response.find("method");
      const Json* messageId = response.find("id");
      if (messageMethod && messageMethod->isString()) {
        if (messageId) {
          respondServerRequest(response);
        } else {
          const std::string notificationMethod = messageMethod->asString();
          if (notificationMethod == "notifications/progress") {
            deadline = JsonlProcess::Clock::now() + std::chrono::milliseconds(config.timeoutMs);
          } else {
            handleNotification(response);
          }
        }
        continue;
      }
      if (!messageId || !idMatches(*messageId, requestId)) continue;
      if (const Json* error = response.find("error")) {
        std::string message;
        int64_t code = 0;
        if (error->isObject()) {
          code = error->intOr("code", 0);
          message = error->stringOr("message", "unknown error");
        } else if (error->isString()) {
          message = error->asString();
        } else {
          message = error->dump();
        }
        throw std::runtime_error("MCP server '" + name + "' error (" + std::to_string(code) +
                                 "): " + message);
      }
      if (const Json* result = response.find("result")) return *result;
      return Json::object();
    }
  }

  void initialize() {
    Json clientInfo = Json::object();
    clientInfo.set("name", "pi-cpp");
    clientInfo.set("version", kMcpClientVersion);
    Json params = Json::object();
    params.set("protocolVersion", kProtocolVersion);
    params.set("capabilities", Json::object());
    params.set("clientInfo", std::move(clientInfo));
    Json result = request("initialize", params, nullptr);
    if (!result.isObject()) throw std::runtime_error("Invalid MCP initialize result");
    const Json* version = result.find("protocolVersion");
    const Json* capabilities = result.find("capabilities");
    const Json* serverInfo = result.find("serverInfo");
    if (!version || !version->isString() || !capabilities || !capabilities->isObject() ||
        !serverInfo || !serverInfo->isObject() ||
        !serverInfo->has("name") || !serverInfo->has("version")) {
      throw std::runtime_error("Invalid MCP initialize result");
    }
    protocolVersion = version->asString();
    instructions = result.stringOr("instructions");
    hasResources_ = capabilities->has("resources");
    hasPrompts_ = capabilities->has("prompts");
    {
      std::lock_guard<std::recursive_mutex> lock(requestMutex);
      Json notification = Json::object();
      notification.set("jsonrpc", "2.0");
      notification.set("method", "notifications/initialized");
      if (config.isHttp) {
        std::string error;
        long status = 0;
        if (!httpSendRaw(notification.dump(), 0, false, nullptr, &error, nullptr, &status)) {
          throw std::runtime_error(error.empty() ? "MCP HTTP initialization failed" : error);
        }
      } else {
        const auto deadline =
            JsonlProcess::Clock::now() + std::chrono::milliseconds(config.timeoutMs);
        process->writeLine(notification.dump(), deadline, nullptr);
      }
    }
  }

  std::vector<McpToolInfo> listTools() {
    std::vector<McpToolInfo> result;
    std::string cursor;
    for (int page = 0; page < 1000; ++page) {
      Json params = Json::object();
      if (!cursor.empty()) params.set("cursor", cursor);
      Json pageResult = request("tools/list", params, nullptr);
      if (!pageResult.isObject()) throw std::runtime_error("Invalid MCP tools/list result");
      const Json* tools = pageResult.find("tools");
      if (!tools || !tools->isArray()) throw std::runtime_error("Invalid MCP tools/list result");
      for (const auto& item : tools->asArray()) {
        if (!item.isObject()) throw std::runtime_error("Invalid entry in MCP tools/list result");
        const std::string toolName = item.stringOr("name");
        const Json* schema = item.find("inputSchema");
        if (toolName.empty() || !schema || !schema->isObject()) {
          throw std::runtime_error("Invalid entry in MCP tools/list result");
        }
        McpToolInfo info;
        info.name = toolName;
        info.description = item.stringOr("description");
        info.inputSchema = *schema;
        result.push_back(std::move(info));
      }
      const Json* nextCursor = pageResult.find("nextCursor");
      if (nextCursor && nextCursor->isString() && !nextCursor->asString().empty()) {
        cursor = nextCursor->asString();
      } else {
        break;
      }
    }
    return result;
  }

  bool hasResources() const { return hasResources_; }

  Json listResourcesPage(const std::string& method, const std::string& field, const std::string& cursor,
                         CancelToken* cancel) {
    Json params = Json::object();
    if (!cursor.empty()) params.set("cursor", cursor);
    Json result = request(method, params, cancel);
    if (!result.isObject()) throw std::runtime_error("Invalid MCP " + method + " result");
    const Json* items = result.find(field);
    if (!items || !items->isArray()) throw std::runtime_error("Invalid MCP " + method + " result");
    return result;
  }

  Json listPromptsPage(const std::string& cursor, CancelToken* cancel) {
    Json params = Json::object();
    if (!cursor.empty()) params.set("cursor", cursor);
    Json result = request("prompts/list", params, cancel);
    if (!result.isObject()) throw std::runtime_error("Invalid MCP prompts/list result");
    const Json* prompts = result.find("prompts");
    if (!prompts || !prompts->isArray()) throw std::runtime_error("Invalid MCP prompts/list result");
    return result;
  }

  Json getPrompt(const std::string& promptName, const Json& args, CancelToken* cancel) {
    Json params = Json::object();
    params.set("name", promptName);
    if (args.isObject() && !args.asObject().empty()) params.set("arguments", args);
    Json result = request("prompts/get", params, cancel);
    if (!result.isObject()) throw std::runtime_error("Invalid MCP prompts/get result");
    const Json* messages = result.find("messages");
    if (!messages || !messages->isArray()) {
      throw std::runtime_error("Invalid MCP prompts/get result");
    }
    return result;
  }

  bool hasPrompts() const { return hasPrompts_; }

  Json readResource(const std::string& uri, CancelToken& cancel) {
    Json params = Json::object();
    params.set("uri", uri);
    Json result = request("resources/read", params, &cancel);
    if (!result.isObject()) throw std::runtime_error("Invalid MCP resources/read result");
    if (const Json* contents = result.find("contents"); contents && !contents->isArray()) {
      throw std::runtime_error("Invalid MCP resources/read result");
    }
    return result;
  }

  ToolResult callTool(const std::string& toolName, const Json& args, CancelToken& cancel) {
    Json params = Json::object();
    params.set("name", toolName);
    params.set("arguments", args);
    Json result = request("tools/call", params, &cancel);
    if (!result.isObject()) throw std::runtime_error("Invalid MCP tools/call result");
    if (const Json* content = result.find("content"); content && !content->isArray()) {
      throw std::runtime_error("Invalid MCP tools/call result");
    }
    ToolResult shaped;
    if (const Json* content = result.find("content"); content && content->isArray()) {
      for (const auto& block : content->asArray()) appendMcpContent(block, shaped.content);
    }
    if (const Json* structured = result.find("structuredContent")) {
      shaped.structuredContent = *structured;
      if (shaped.content.empty()) {
        shaped.content.push_back(ContentBlock::makeText(structured->dump()));
      }
    }
    shaped.isError = result.boolOr("isError", false);
    return shaped;
  }
};

namespace {

class McpTool final : public Tool {
 public:
  McpTool(std::shared_ptr<McpHost::Connection> connection, std::string originalName,
          std::string registeredName, std::string description, Json parameters)
      : connection_(connection),
        originalName_(std::move(originalName)),
        registeredName_(std::move(registeredName)),
        description_(std::move(description)),
        parameters_(std::move(parameters)) {}

  std::string name() const override { return registeredName_; }
  std::string description() const override { return description_; }
  Json parameters() const override { return parameters_; }

  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    if (cancel.isCancelled()) throw std::runtime_error("Operation aborted");
    return connection_->callTool(originalName_, args, cancel);
  }

 private:
  std::shared_ptr<McpHost::Connection> connection_;
  std::string originalName_;
  std::string registeredName_;
  std::string description_;
  Json parameters_;
};

bool isMcpAppResource(const Json& item) {
  std::string uri = item.stringOr("uri", item.stringOr("uriTemplate"));
  if (uri.rfind("ui://", 0) == 0) return true;
  const std::string mime = lowerAscii(item.stringOr("mimeType"));
  if (mime.find("profile") != std::string::npos && mime.find("mcp-app") != std::string::npos) {
    return true;
  }
  return false;
}

Json listedItem(const std::string& server, const Json& item) {
  Json out = Json::object();
  out.set("server", server);
  for (const auto& kv : item.asObject()) {
    if (kv.first == "_meta" || kv.first == "icons" || kv.first == "server") continue;
    out.set(kv.first, kv.second);
  }
  return out;
}

Json resourceToolSchema(bool read) {
  if (read) {
    Json properties = Json::object();
    Json server = Json::object();
    server.set("type", "string");
    server.set("description",
               "MCP server name exactly as configured. Must match the 'server' field returned by "
               "list_mcp_resources.");
    properties.set("server", std::move(server));
    Json uri = Json::object();
    uri.set("type", "string");
    uri.set("description",
            "Resource URI to read. Must be one of the URIs returned by list_mcp_resources.");
    properties.set("uri", std::move(uri));
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", std::move(properties));
    schema.set("required", Json::array({Json("server"), Json("uri")}));
    schema.set("additionalProperties", false);
    return schema;
  }
  Json properties = Json::object();
  Json server = Json::object();
  server.set("type", "string");
  server.set("description", "MCP server name. Omit to list every server with resources.");
  properties.set("server", std::move(server));
  Json cursor = Json::object();
  cursor.set("type", "string");
  cursor.set("description",
             "Opaque cursor from a previous call with the same server; omit for the first page.");
  properties.set("cursor", std::move(cursor));
  Json schema = Json::object();
  schema.set("type", "object");
  schema.set("properties", std::move(properties));
  schema.set("additionalProperties", false);
  return schema;
}

class McpResourceTool final : public Tool {
 public:
  enum class Kind { ListResources, ListTemplates, ReadResource };
  McpResourceTool(McpHost* host, Kind kind)
      : host_(host), kind_(kind) {
    switch (kind_) {
      case Kind::ListResources:
        name_ = "list_mcp_resources";
        description_ = "List resources from connected MCP servers.";
        break;
      case Kind::ListTemplates:
        name_ = "list_mcp_resource_templates";
        description_ = "List resource templates from connected MCP servers.";
        break;
      case Kind::ReadResource:
        name_ = "read_mcp_resource";
        description_ = "Read a resource from a connected MCP server.";
        break;
    }
  }
  std::string name() const override { return name_; }
  std::string description() const override { return description_; }
  Json parameters() const override {
    return resourceToolSchema(kind_ == Kind::ReadResource);
  }
  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    if (cancel.isCancelled()) throw std::runtime_error("Operation aborted");
    if (kind_ == Kind::ReadResource) return host_->readMcpResource(args, cancel);
    return host_->listMcpResources(args, kind_ == Kind::ListTemplates, cancel);
  }

 private:
  McpHost* host_;
  Kind kind_;
  std::string name_;
  std::string description_;
};

class McpPromptTool final : public Tool {
 public:
  enum class Kind { ListPrompts, GetPrompt };
  McpPromptTool(McpHost* host, Kind kind) : host_(host), kind_(kind) {
    name_ = kind_ == Kind::ListPrompts ? "list_mcp_prompts" : "get_mcp_prompt";
  }
  std::string name() const override { return name_; }
  std::string description() const override {
    return kind_ == Kind::ListPrompts
               ? "List prompt templates exposed by connected MCP servers."
               : "Instantiate a prompt template from a connected MCP server.";
  }
  Json parameters() const override {
    if (kind_ == Kind::ListPrompts) {
      Json properties = Json::object();
      Json server = Json::object();
      server.set("type", "string");
      server.set("description", "Optional MCP server name");
      properties.set("server", std::move(server));
      Json schema = Json::object();
      schema.set("type", "object");
      schema.set("properties", std::move(properties));
      return schema;
    }
    Json properties = Json::object();
    Json server = Json::object();
    server.set("type", "string");
    properties.set("server", std::move(server));
    Json name = Json::object();
    name.set("type", "string");
    properties.set("name", std::move(name));
    Json args = Json::object();
    args.set("type", "object");
    args.set("additionalProperties", true);
    properties.set("arguments", std::move(args));
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", std::move(properties));
    schema.set("required", Json::array({Json("server"), Json("name")}));
    return schema;
  }
  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    if (cancel.isCancelled()) throw std::runtime_error("Operation aborted");
    if (kind_ == Kind::ListPrompts) return host_->listMcpPrompts(args, cancel);
    return host_->getMcpPrompt(args, cancel);
  }

 private:
  McpHost* host_;
  Kind kind_;
  std::string name_;
};

class McpLazyTool final : public Tool {
 public:
  enum class Kind { ListServers, ListTools, CallTool };
  McpLazyTool(McpHost* host, Kind kind) : host_(host), kind_(kind) {
    switch (kind_) {
      case Kind::ListServers: name_ = "list_mcp_servers"; break;
      case Kind::ListTools: name_ = "list_mcp_tools"; break;
      case Kind::CallTool: name_ = "call_mcp_tool"; break;
    }
  }
  std::string name() const override { return name_; }
  std::string description() const override {
    switch (kind_) {
      case Kind::ListServers: return "List configured MCP servers and lazy connection status.";
      case Kind::ListTools: return "Connect (if lazy) and list tools for an MCP server.";
      case Kind::CallTool: return "Connect (if lazy) and call a tool on an MCP server.";
    }
    return "MCP lazy tool";
  }
  Json parameters() const override {
    Json properties = Json::object();
    Json server = Json::object();
    server.set("type", "string");
    properties.set("server", std::move(server));
    if (kind_ == Kind::ListServers) {
      Json schema = Json::object();
      schema.set("type", "object");
      schema.set("properties", std::move(properties));
      return schema;
    }
    if (kind_ == Kind::ListTools) {
      Json schema = Json::object();
      schema.set("type", "object");
      schema.set("properties", std::move(properties));
      schema.set("required", Json::array({Json("server")}));
      return schema;
    }
    Json tool = Json::object();
    tool.set("type", "string");
    properties.set("name", std::move(tool));
    Json args = Json::object();
    args.set("type", "object");
    args.set("additionalProperties", true);
    properties.set("arguments", std::move(args));
    Json schema = Json::object();
    schema.set("type", "object");
    schema.set("properties", std::move(properties));
    schema.set("required", Json::array({Json("server"), Json("name")}));
    return schema;
  }
  ToolResult execute(const std::string&, const Json& args, CancelToken& cancel,
                     const ToolUpdateCallback&) override {
    if (cancel.isCancelled()) throw std::runtime_error("Operation aborted");
    switch (kind_) {
      case Kind::ListServers: return host_->listMcpServers(args, cancel);
      case Kind::ListTools: return host_->listMcpServerTools(args, cancel);
      case Kind::CallTool: return host_->callMcpTool(args, cancel);
    }
    return ToolResult{};
  }

 private:
  McpHost* host_;
  Kind kind_;
  std::string name_;
};

}  // namespace

namespace {

Json challengeToJsonLocal(const McpOAuthChallenge& challenge) {
  Json value = Json::object();
  if (!challenge.resourceMetadataUrl.empty()) value.set("resourceMetadataUrl", challenge.resourceMetadataUrl);
  if (!challenge.scope.empty()) value.set("scope", challenge.scope);
  if (!challenge.error.empty()) value.set("error", challenge.error);
  if (!challenge.errorDescription.empty()) value.set("errorDescription", challenge.errorDescription);
  return value;
}

bool errorNeedsAuth(const std::string& message, bool oauthAuthRequired) {
  return oauthAuthRequired || message.find("requires OAuth sign-in") != std::string::npos ||
         message.find("additional scope required") != std::string::npos;
}

}  // namespace

McpHost::McpHost(std::string cwd, std::string configDir, std::string fallbackAgentDir,
                 bool enabled, bool projectTrusted,
                 const std::set<std::string>& reservedToolNames,
                 ProviderAuthResolver providerAuth,
                 const std::vector<pi::ai::Json>& externalServers)
    : cwd_(std::move(cwd)), projectTrusted_(projectTrusted),
      providerAuth_(std::move(providerAuth)),
      baseReservedToolNames_(reservedToolNames), toolNames_(reservedToolNames) {
  if (!configDir.empty()) {
    fs::path writePath = fs::path(configDir) / "mcp-auth.json";
    fs::path fallbackPath;
    if (!fallbackAgentDir.empty() && fs::path(fallbackAgentDir).lexically_normal() !=
                                       fs::path(configDir).lexically_normal()) {
      fallbackPath = fs::path(fallbackAgentDir) / "mcp-auth.json";
    }
    oauthStore_ = McpOAuthStore(writePath, fallbackPath);
    cachePath_ = (fs::path(configDir) / "mcp-cache.json").string();
  } else if (!fallbackAgentDir.empty()) {
    cachePath_ = (fs::path(fallbackAgentDir) / "mcp-cache.json").string();
  }
  if (!cachePath_.empty()) {
    const std::string cacheText = readFileText(fs::path(cachePath_));
    if (!cacheText.empty()) {
      std::string parseError;
      Json parsed = Json::parse(cacheText, &parseError);
      if (parseError.empty() && parsed.isObject()) {
        for (const auto& kv : parsed.asObject()) {
          if (kv.second.isObject()) toolCache_[kv.first] = kv.second;
        }
      }
    }
  }
  if (!enabled) return;
  std::map<std::string, Json> entries;
  auto loadIfPresent = [&](const std::string& dir) {
    if (dir.empty()) return;
    fs::path path = fs::path(dir) / "mcp.json";
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) return;
    loadConfigFile(path, entries);
  };
  if (!fallbackAgentDir.empty()) loadIfPresent(fallbackAgentDir);
  if (!configDir.empty() && configDir != fallbackAgentDir) loadIfPresent(configDir);
  if (projectTrusted_ && !cwd_.empty()) {
    for (const char* projectDir : {".pi", ".pi-cpp"}) {
      fs::path path = fs::path(cwd_) / projectDir / "mcp.json";
      std::error_code ec;
      if (fs::is_regular_file(path, ec) && !ec) loadConfigFile(path, entries, true);
    }
  }
  for (const auto& item : externalServers) {
    if (!item.isObject()) continue;
    const std::string name = item.stringOr("name");
    if (name.empty()) continue;
    const Json* config = item.find("config");
    if (!config || !config->isObject()) continue;
    // Servers from mcp.json with the same name take precedence.
    if (!entries.count(name)) entries[name] = *config;
  }
  for (const auto& kv : entries) {
    const std::string& name = kv.first;
    const Json& entry = kv.second;
    if (!entry.isObject()) {
      recordFailedServer(name, entry, "server entry must be an object", false, Json::object());
      continue;
    }
    if (const Json* enabledValue = entry.find("enabled");
        enabledValue && enabledValue->isBool() && !enabledValue->asBool()) {
      continue;
    }
    serverEntries_[name] = entry;
    if (entry.boolOr("lazy", false)) {
      lazyEntries_[name] = entry;
      bool isHttp = entry.stringOr("type") == "http" ||
                    entry.stringOr("type") == "streamable-http" ||
                    (entry.stringOr("command").empty() && !entry.stringOr("url").empty());
      Json status = Json::object();
      status.set("name", name);
      status.set("transport", isHttp ? "http" : "stdio");
      status.set("endpoint", isHttp ? entry.stringOr("url") : entry.stringOr("command"));
      status.set("connected", false);
      status.set("state", "disconnected");
      status.set("lazy", true);
      Json cachedTools = Json::array();
      auto cached = toolCache_.find(name);
      if (cached != toolCache_.end() && cached->second.isObject()) {
        if (const Json* tools = cached->second.find("tools"); tools && tools->isArray()) {
          for (const auto& item : tools->asArray()) {
            if (item.isObject()) cachedTools.push(item.stringOr("name"));
          }
        }
      }
      status.set("tools", cachedTools);
      status.set("rawTools", cachedTools);
      status.set("toolCount", static_cast<int64_t>(cachedTools.asArray().size()));
      serverStatus_.push_back(std::move(status));
      continue;
    }
    connectServer(name, entry, baseReservedToolNames_);
  }
  syncMetaTools();
  serverCount_ = connections_.size();
}

McpHost::~McpHost() = default;

void McpHost::updateServerStatus(const std::string& name, const pi::ai::Json& status) {
  for (auto& existing : serverStatus_) {
    if (!existing.isObject()) continue;
    if (existing.stringOr("name") == name || existing.stringOr("server") == name) {
      existing = status;
      return;
    }
  }
  serverStatus_.push_back(status);
}

std::string McpHost::storedTokensSnapshot(const std::string& name, const std::string& url) const {
  if (url.empty()) return {};
  std::optional<Json> state;
  if (!oauthStore_.readState(name, url, &state, nullptr) || !state || !state->isObject()) {
    return {};
  }
  const Json* tokens = state->find("tokens");
  return tokens && tokens->isObject() ? tokens->dump() : std::string();
}

void McpHost::recordFailedServer(const std::string& name, const pi::ai::Json& entry,
                                 const std::string& error, bool needsAuth,
                                 const pi::ai::Json& challenge) {
  const bool validEntry = entry.isObject();
  const bool isHttp = validEntry &&
                      (entry.stringOr("type") == "http" ||
                       entry.stringOr("type") == "streamable-http" ||
                       (entry.stringOr("command").empty() && !entry.stringOr("url").empty()));
  const std::string endpoint =
      validEntry ? (isHttp ? entry.stringOr("url") : entry.stringOr("command")) : "";
  const std::string url = validEntry ? entry.stringOr("url") : "";
  Json failed = Json::object();
  failed.set("entry", entry);
  failed.set("error", error);
  failed.set("needsAuth", needsAuth);
  if (challenge.isObject() && !challenge.asObject().empty()) failed.set("challenge", challenge);
  failed.set("tokensSnapshot", storedTokensSnapshot(name, url));
  failedServers_[name] = std::move(failed);

  Json status = Json::object();
  status.set("name", name);
  status.set("transport", isHttp ? "http" : "stdio");
  if (!endpoint.empty()) status.set("endpoint", endpoint);
  status.set("connected", false);
  status.set("state", needsAuth ? "needs-auth" : "failed");
  status.set("error", error);
  status.set("authRequired", needsAuth);
  if (challenge.isObject() && !challenge.asObject().empty()) status.set("challenge", challenge);
  status.set("tools", Json::array());
  status.set("rawTools", Json::array());
  status.set("toolCount", static_cast<int64_t>(0));
  status.set("resources", false);
  updateServerStatus(name, status);
}

void McpHost::addServer(const std::string& name, const pi::ai::Json& entry,
                        const std::set<std::string>& reservedToolNames) {
  if (name.empty() || !entry.isObject()) return;
  removeServer(name);
  for (const auto& item : reservedToolNames) {
    baseReservedToolNames_.insert(item);
  }
  toolNames_.insert(baseReservedToolNames_.begin(), baseReservedToolNames_.end());
  if (const Json* enabled = entry.find("enabled"); enabled && enabled->isBool() && !enabled->asBool()) return;
  serverEntries_[name] = entry;
  if (entry.boolOr("lazy", false)) {
    lazyEntries_[name] = entry;
    const bool isHttp = entry.stringOr("type") == "http" ||
                        entry.stringOr("type") == "streamable-http" ||
                        (entry.stringOr("command").empty() && !entry.stringOr("url").empty());
    Json status = Json::object();
    status.set("name", name);
    status.set("transport", isHttp ? "http" : "stdio");
    status.set("endpoint", isHttp ? entry.stringOr("url") : entry.stringOr("command"));
    status.set("connected", false);
    status.set("state", "disconnected");
    status.set("lazy", true);
    status.set("tools", Json::array());
    status.set("rawTools", Json::array());
    status.set("toolCount", static_cast<int64_t>(0));
    serverStatus_.push_back(std::move(status));
  } else {
    connectServer(name, entry, baseReservedToolNames_);
  }
  syncMetaTools();
  serverCount_ = connections_.size();
}

void McpHost::removeServer(const std::string& name) {
  if (name.empty()) return;
  std::string sanitized = name;
  for (char& c : sanitized) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (!(std::isalnum(uc) || c == '_')) c = '_';
  }
  const std::string prefix = "mcp__" + sanitized + "__";
  tools_.erase(std::remove_if(tools_.begin(), tools_.end(), [&](const pi::agent::ToolPtr& tool) {
    if (!tool) return false;
    const std::string toolName = tool->name();
    if (toolName.rfind(prefix, 0) != 0) return false;
    toolNames_.erase(toolName);
    toolExposures_.erase(toolName);
    return true;
  }), tools_.end());
  connections_.erase(std::remove_if(connections_.begin(), connections_.end(),
                                    [&](const std::shared_ptr<Connection>& conn) {
                                      return conn && conn->name == name;
                                    }),
                     connections_.end());
  serverStatus_.erase(std::remove_if(serverStatus_.begin(), serverStatus_.end(),
                                     [&](const Json& status) {
                                       return status.isObject() &&
                                              (status.stringOr("name") == name ||
                                               status.stringOr("server") == name);
                                     }),
                      serverStatus_.end());
  lazyEntries_.erase(name);
  failedServers_.erase(name);
  serverEntries_.erase(name);
  std::string normalized = name;
  std::replace(normalized.begin(), normalized.end(), '-', '_');
  serverNamespaces_.erase(normalized);
  if (toolCache_.erase(name) > 0 && !cachePath_.empty()) {
    Json root = Json::object();
    for (const auto& kv : toolCache_) root.set(kv.first, kv.second);
    if (toolCache_.empty()) {
      std::error_code ec;
      fs::remove(cachePath_, ec);
    } else {
      std::ofstream out(cachePath_, std::ios::binary | std::ios::trunc);
      if (out) out << root.dump();
    }
  }
  syncMetaTools();
  serverCount_ = connections_.size();
}

void McpHost::syncMetaTools() {
  bool hasResources = false;
  bool hasPrompts = false;
  for (const auto& connection : connections_) {
    if (!connection || connection->config.exposure == "hidden") continue;
    if (connection->hasResources()) hasResources = true;
    if (connection->hasPrompts()) hasPrompts = true;
  }
  const bool hasLazy = !lazyEntries_.empty();
  auto wanted = [&](const std::string& name) {
    if (name == "list_mcp_resources" || name == "list_mcp_resource_templates" ||
        name == "read_mcp_resource") {
      return hasResources;
    }
    if (name == "list_mcp_prompts" || name == "get_mcp_prompt") return hasPrompts;
    if (name == "list_mcp_servers" || name == "list_mcp_tools" ||
        name == "call_mcp_tool") {
      return hasLazy;
    }
    return false;
  };
  // Remove meta tools that are no longer needed (never remove reserved user tools).
  std::vector<std::string> toErase;
  for (const auto& name : registeredMetaTools_) {
    if (!wanted(name)) toErase.push_back(name);
  }
  for (const auto& name : toErase) {
    registeredMetaTools_.erase(name);
    toolNames_.erase(name);
    toolExposures_.erase(name);
    tools_.erase(std::remove_if(tools_.begin(), tools_.end(),
                                [&](const pi::agent::ToolPtr& tool) {
                                  return tool && tool->name() == name;
                                }),
                 tools_.end());
  }
  auto addMeta = [&](const std::string& name, pi::agent::ToolPtr tool) {
    if (registeredMetaTools_.count(name) || toolNames_.count(name)) return;
    toolNames_.insert(name);
    registeredMetaTools_.insert(name);
    tools_.push_back(std::move(tool));
  };
  if (hasResources) {
    const std::pair<const char*, McpResourceTool::Kind> resourceTools[] = {
        {"list_mcp_resources", McpResourceTool::Kind::ListResources},
        {"list_mcp_resource_templates", McpResourceTool::Kind::ListTemplates},
        {"read_mcp_resource", McpResourceTool::Kind::ReadResource},
    };
    for (const auto& item : resourceTools) {
      addMeta(item.first, std::make_shared<McpResourceTool>(this, item.second));
    }
  }
  if (hasPrompts) {
    const std::pair<const char*, McpPromptTool::Kind> promptTools[] = {
        {"list_mcp_prompts", McpPromptTool::Kind::ListPrompts},
        {"get_mcp_prompt", McpPromptTool::Kind::GetPrompt},
    };
    for (const auto& item : promptTools) {
      addMeta(item.first, std::make_shared<McpPromptTool>(this, item.second));
    }
  }
  if (hasLazy) {
    const std::pair<const char*, McpLazyTool::Kind> lazyTools[] = {
        {"list_mcp_servers", McpLazyTool::Kind::ListServers},
        {"list_mcp_tools", McpLazyTool::Kind::ListTools},
        {"call_mcp_tool", McpLazyTool::Kind::CallTool},
    };
    for (const auto& item : lazyTools) {
      addMeta(item.first, std::make_shared<McpLazyTool>(this, item.second));
    }
  }
}

std::vector<pi::agent::ToolPtr> McpHost::tools() const {
  const_cast<McpHost*>(this)->refreshDirty();
  return tools_;
}

Json McpHost::statusJson() const {
  const_cast<McpHost*>(this)->refreshDirty();
  for (const auto& connection : connections_) {
    if (!connection) continue;
    Json updated = Json::object();
    bool found = false;
    for (const auto& status : serverStatus_) {
      if (status.isObject() && status.stringOr("name") == connection->name) {
        updated = status;
        found = true;
        break;
      }
    }
    if (!found) continue;
    if (connection->authFailed) {
      updated.set("connected", false);
      updated.set("state", "needs-auth");
      updated.set("error", connection->authFailureError);
      updated.set("authRequired", true);
      if (!connection->oauthChallenge.scope.empty() ||
          !connection->oauthChallenge.error.empty()) {
        updated.set("challenge", challengeToJsonLocal(connection->oauthChallenge));
      }
    } else if (updated.stringOr("state") == "needs-auth" || updated.boolOr("authRequired", false)) {
      updated.set("connected", true);
      updated.set("state", "connected");
      updated.erase("error");
      updated.set("authRequired", false);
      updated.erase("challenge");
    }
    const_cast<McpHost*>(this)->updateServerStatus(connection->name, updated);
  }
  Json data = Json::object();
  Json servers = Json::array();
  for (const auto& server : serverStatus_) servers.push(server);
  data.set("servers", std::move(servers));
  data.set("serverCount", static_cast<int64_t>(serverCount_));
  data.set("toolCount", static_cast<int64_t>(tools_.size()));
  return data;
}

void McpHost::reconnectSignedIn() {
  // Servers that failed at startup and later got credentials from another process.
  std::vector<std::pair<std::string, Json>> toConnect;
  for (const auto& kv : failedServers_) {
    if (!kv.second.isObject() || !kv.second.boolOr("needsAuth", false)) continue;
    const Json* entry = kv.second.find("entry");
    if (!entry || !entry->isObject()) continue;
    const std::string url = entry->stringOr("url");
    if (url.empty()) continue;
    const std::string current = storedTokensSnapshot(kv.first, url);
    const std::string old = kv.second.stringOr("tokensSnapshot");
    if (!current.empty() && current != old) {
      toConnect.emplace_back(kv.first, *entry);
    }
  }
  for (const auto& item : toConnect) {
    failedServers_.erase(item.first);
    serverStatus_.erase(std::remove_if(serverStatus_.begin(), serverStatus_.end(),
                                       [&](const Json& status) {
                                         return status.isObject() &&
                                                status.stringOr("name") == item.first;
                                       }),
                        serverStatus_.end());
    connectServer(item.first, item.second, baseReservedToolNames_);
  }
  // Live connections that failed with needs-auth/step-up after tokens changed.
  for (const auto& connection : connections_) {
    if (!connection || !connection->config.oauthEnabled) continue;
    if (!connection->authFailed) continue;
    const std::string current = storedTokensSnapshot(connection->name, connection->config.url);
    if (current.empty() || current == connection->authFailureTokensSnapshot) continue;
    if (connection->reconnect()) {
      connection->authFailed = false;
      connection->oauthAuthRequired = false;
      connection->authFailureError.clear();
      connection->authFailureTokensSnapshot.clear();
      Json updated = Json::object();
      bool found = false;
      for (const auto& status : serverStatus_) {
        if (status.isObject() && status.stringOr("name") == connection->name) {
          updated = status;
          found = true;
          break;
        }
      }
      if (found) {
        updated.set("connected", true);
        updated.set("state", "connected");
        updated.set("authRequired", false);
        updated.erase("error");
        updated.erase("challenge");
        const_cast<McpHost*>(this)->updateServerStatus(connection->name, updated);
      }
    }
  }
  syncMetaTools();
  serverCount_ = connections_.size();
}

void McpHost::setSamplingHandler(std::function<Json(const Json&)> handler) {
  requestHandlers_->sampling = std::move(handler);
}

void McpHost::setElicitationHandler(std::function<Json(const Json&)> handler) {
  requestHandlers_->elicitation = std::move(handler);
}

void McpHost::refreshDirty() {
  std::lock_guard<std::mutex> lock(refreshMutex_);
  for (auto& connection : connections_) {
    if (!connection) continue;
    connection->consumePromptsChanged();
    if (!connection->consumeToolsChanged()) continue;
    const std::set<std::string> oldNames = connection->registeredTools;
    for (const auto& oldName : oldNames) {
      toolNames_.erase(oldName);
      toolExposures_.erase(oldName);
    }
    tools_.erase(std::remove_if(tools_.begin(), tools_.end(),
                                [&](const pi::agent::ToolPtr& tool) {
                                  return tool && oldNames.count(tool->name()) > 0;
                                }),
                 tools_.end());
    connection->registeredTools.clear();
    try {
      auto remoteTools = connection->listTools();
      Json namesArray = Json::array();
      Json rawNamesArray = Json::array();
      for (const auto& info : remoteTools) {
        const std::string exposure = effectiveExposure(connection->config, info.name);
        if (exposure == "hidden") continue;
        const std::string registered =
            createMcpToolName(connection->name, info.name, toolNames_);
        toolNames_.insert(registered);
        toolExposures_[registered] = exposure;
        connection->registeredTools.insert(registered);
        tools_.push_back(std::make_shared<McpTool>(connection, info.name, registered,
                                                   info.description, info.inputSchema));
        namesArray.push(Json(registered));
        rawNamesArray.push(Json(info.name));
      }
      for (auto& status : serverStatus_) {
        if (!status.isObject()) continue;
        if (status.stringOr("name") != connection->name &&
            status.stringOr("server") != connection->name) {
          continue;
        }
        status.set("tools", namesArray);
        status.set("rawTools", rawNamesArray);
        status.set("toolCount", static_cast<int64_t>(namesArray.asArray().size()));
      }
      std::cerr << "pi-cpp: mcp " << connection->name
                << ": tools/list_changed -> refreshed " << namesArray.asArray().size()
                << " tool(s)\n";
    } catch (const std::exception& error) {
      std::cerr << "pi-cpp: mcp " << connection->name
                << ": failed to refresh tools after tools/list_changed: " << error.what()
                << "\n";
    }
  }
  syncMetaTools();
}
void McpHost::loadConfigFile(const fs::path& path, std::map<std::string, Json>& entries,
                             bool projectScope) {
  std::string text = readFileText(path);
  if (text.empty()) return;
  std::string parseError;
  Json root = Json::parse(text, &parseError);
  if (!parseError.empty() || !root.isObject()) {
    std::cerr << "pi-cpp: mcp: invalid " << path.string() << ": "
              << (parseError.empty() ? "expected object" : parseError) << "\n";
    return;
  }
  const Json* servers = root.find("mcpServers");
  if (!servers || !servers->isObject()) return;
  for (const auto& kv : servers->asObject()) {
    const Json& newEntry = kv.second;
    const bool isOverride =
        newEntry.isObject() && !newEntry.has("command") && !newEntry.has("url") &&
        !newEntry.has("type");
    auto existing = entries.find(kv.first);
    if (projectScope && isOverride) {
      if (existing == entries.end() || !existing->second.isObject()) {
        std::cerr << "pi-cpp: mcp: " << path.string() << ": server \"" << kv.first
                  << "\" needs \"command\" or \"url\", or a global server to override\n";
        continue;
      }
      bool invalid = false;
      for (const auto& field : newEntry.asObject()) {
        if (field.first != "enabled" && field.first != "exposure" &&
            field.first != "toolExposure") {
          std::cerr << "pi-cpp: mcp: " << path.string() << ": server \"" << kv.first
                    << "\": an override can only set enabled, exposure, toolExposure\n";
          invalid = true;
          break;
        }
      }
      if (invalid) continue;
      Json merged = existing->second;
      for (const char* key : {"enabled", "exposure", "toolExposure"}) {
        if (const Json* value = newEntry.find(key)) merged.set(key, *value);
      }
      existing->second = std::move(merged);
      continue;
    }
    if (projectScope && newEntry.isObject() && newEntry.has("auth")) {
      std::cerr << "pi-cpp: mcp: " << path.string() << ": server \"" << kv.first
                << "\": auth is only allowed in the global mcp.json\n";
      continue;
    }
    if (existing != entries.end() && isOverride && existing->second.isObject()) {
      Json merged = existing->second;
      for (const char* key : {"enabled", "exposure", "toolExposure"}) {
        if (const Json* value = newEntry.find(key)) merged.set(key, *value);
      }
      existing->second = std::move(merged);
    } else {
      entries[kv.first] = newEntry;
    }
  }
}

ToolResult McpHost::listMcpResources(const Json& args, bool templates,
                                      CancelToken& cancel) {
  auto stringArg = [&](const char* key) -> std::string {
    const Json* value = args.find(key);
    if (!value || value->isNull()) return {};
    if (!value->isString()) throw std::runtime_error(std::string(key) + " must be a string");
    std::string text = value->asString();
    size_t b = 0;
    while (b < text.size() && std::isspace(static_cast<unsigned char>(text[b]))) ++b;
    size_t e = text.size();
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1]))) --e;
    return text.substr(b, e - b);
  };
  const std::string serverName = stringArg("server");
  const std::string cursor = stringArg("cursor");
  const std::string method = templates ? "resources/templates/list" : "resources/list";
  const std::string field = templates ? "resourceTemplates" : "resources";
  const std::string toolName = templates ? "list_mcp_resource_templates" : "list_mcp_resources";
  auto findServer = [&](const std::string& name) -> Connection* {
    for (const auto& connection : connections_) {
      if (connection->name == name && connection->hasResources()) return connection.get();
    }
    return nullptr;
  };
  Json payload = Json::object();
  auto makeResult = [&](Json data, const std::string& server) {
    ToolResult result;
    result.content.push_back(ContentBlock::makeText(data.dump()));
    Json details = Json::object();
    details.set("server", server);
    details.set("tool", toolName);
    result.details = std::move(details);
    result.structuredContent = std::move(data);
    return result;
  };
  if (!serverName.empty()) {
    Connection* server = findServer(serverName);
    if (!server) {
      std::string available;
      for (const auto& connection : connections_) {
        if (!connection->hasResources()) continue;
        if (!available.empty()) available += ", ";
        available += connection->name;
      }
      throw std::runtime_error("MCP server \"" + serverName + "\" has no resources" +
                               (available.empty() ? "" : ". Servers with resources: " + available));
    }
    Json page = server->listResourcesPage(method, field, cursor, &cancel);
    Json items = Json::array();
    for (const auto& item : page.find(field)->asArray()) {
      if (!item.isObject() || isMcpAppResource(item)) continue;
      items.push(listedItem(server->name, item));
    }
    payload.set("server", server->name);
    payload.set(field, std::move(items));
    if (const Json* next = page.find("nextCursor"); next && next->isString() &&
                                                   !next->asString().empty()) {
      payload.set("nextCursor", *next);
    }
    return makeResult(std::move(payload), server->name);
  }
  if (!cursor.empty()) throw std::runtime_error("cursor can only be used when a server is specified");
  std::vector<Connection*> servers;
  for (const auto& connection : connections_) {
    if (connection->hasResources()) servers.push_back(connection.get());
  }
  std::sort(servers.begin(), servers.end(),
            [](const Connection* a, const Connection* b) { return a->name < b->name; });
  Json items = Json::array();
  Json errors = Json::array();
  for (Connection* server : servers) {
    std::string nextCursor;
    bool failed = false;
    try {
      for (int page = 0; page < 1000; ++page) {
        Json pageResult = server->listResourcesPage(method, field, nextCursor, &cancel);
        for (const auto& item : pageResult.find(field)->asArray()) {
          if (!item.isObject() || isMcpAppResource(item)) continue;
          items.push(listedItem(server->name, item));
        }
        const Json* next = pageResult.find("nextCursor");
        if (next && next->isString() && !next->asString().empty()) nextCursor = next->asString();
        else break;
      }
    } catch (const std::exception& error) {
      failed = true;
      Json entry = Json::object();
      entry.set("server", server->name);
      entry.set("error", error.what());
      errors.push(std::move(entry));
    }
    (void)failed;
  }
  payload.set(field, std::move(items));
  if (!errors.asArray().empty()) payload.set("errors", std::move(errors));
  return makeResult(std::move(payload), "");
}

ToolResult McpHost::readMcpResource(const Json& args, CancelToken& cancel) {
  const Json* serverValue = args.find("server");
  const Json* uriValue = args.find("uri");
  if (!serverValue || !serverValue->isString() || serverValue->asString().empty()) {
    throw std::runtime_error("server must be a non-empty string");
  }
  if (!uriValue || !uriValue->isString() || uriValue->asString().empty()) {
    throw std::runtime_error("uri must be a non-empty string");
  }
  const std::string serverName = serverValue->asString();
  const std::string uri = uriValue->asString();
  Connection* server = nullptr;
  for (const auto& connection : connections_) {
    if (connection->name == serverName && connection->hasResources()) {
      server = connection.get();
      break;
    }
  }
  if (!server) {
    std::string available;
    for (const auto& connection : connections_) {
      if (!connection->hasResources()) continue;
      if (!available.empty()) available += ", ";
      available += connection->name;
    }
    throw std::runtime_error("MCP server \"" + serverName + "\" has no resources" +
                             (available.empty() ? "" : ". Servers with resources: " + available));
  }
  Json raw = server->readResource(uri, cancel);
  Json contents = Json::array();
  if (const Json* rawContents = raw.find("contents");
      rawContents && rawContents->isArray()) {
    for (const auto& item : rawContents->asArray()) {
      if (!item.isObject()) continue;
      Json filtered = Json::object();
      for (const char* key : {"uri", "mimeType", "text", "blob"}) {
        if (const Json* value = item.find(key)) filtered.set(key, *value);
      }
      contents.push(std::move(filtered));
    }
  }
  Json payload = Json::object();
  payload.set("server", serverName);
  payload.set("uri", uri);
  payload.set("contents", contents);
  ToolResult result;
  for (const auto& content : contents.asArray()) {
    const std::string mime = content.stringOr("mimeType");
    if (mime.rfind("image/", 0) == 0 && content.find("blob") && content.find("blob")->isString()) {
      result.content.push_back(
          ContentBlock::makeImage(content.find("blob")->asString(), mime));
    } else if (content.find("text") && content.find("text")->isString()) {
      result.content.push_back(ContentBlock::makeText(content.find("text")->asString()));
    } else if (content.find("blob") && content.find("blob")->isString()) {
      result.content.push_back(ContentBlock::makeText(
          "[binary resource " + content.stringOr("uri") + " (" +
          (mime.empty() ? "unknown type" : mime) + ")]"));
    }
  }
  if (result.content.empty()) result.content.push_back(ContentBlock::makeText(payload.dump()));
  Json details = Json::object();
  details.set("server", serverName);
  details.set("tool", "read_mcp_resource");
  result.details = std::move(details);
  result.structuredContent = std::move(payload);
  return result;
}

ToolResult McpHost::listMcpPrompts(const Json& args, CancelToken& cancel) {
  auto stringArg = [&](const char* key) -> std::string {
    const Json* value = args.find(key);
    if (!value || value->isNull()) return {};
    if (!value->isString()) throw std::runtime_error(std::string(key) + " must be a string");
    return value->asString();
  };
  const std::string serverName = stringArg("server");
  std::vector<Connection*> servers;
  for (const auto& connection : connections_) {
    if (!connection || !connection->hasPrompts()) continue;
    if (!serverName.empty() && connection->name != serverName) continue;
    servers.push_back(connection.get());
  }
  if (!serverName.empty() && servers.empty()) {
    throw std::runtime_error("MCP server \"" + serverName + "\" has no prompts");
  }
  std::sort(servers.begin(), servers.end(),
            [](const Connection* a, const Connection* b) { return a->name < b->name; });
  Json prompts = Json::array();
  Json errors = Json::array();
  for (Connection* server : servers) {
    try {
      std::string cursor;
      for (int page = 0; page < 1000; ++page) {
        Json pageResult = server->listPromptsPage(cursor, &cancel);
        const Json* items = pageResult.find("prompts");
        for (const auto& item : items->asArray()) {
          if (!item.isObject()) continue;
          Json entry = item;
          entry.set("server", server->name);
          prompts.push(std::move(entry));
        }
        const Json* next = pageResult.find("nextCursor");
        if (next && next->isString() && !next->asString().empty()) cursor = next->asString();
        else break;
      }
    } catch (const std::exception& error) {
      Json entry = Json::object();
      entry.set("server", server->name);
      entry.set("error", error.what());
      errors.push(std::move(entry));
    }
  }
  Json payload = Json::object();
  payload.set("prompts", std::move(prompts));
  if (!errors.asArray().empty()) payload.set("errors", std::move(errors));
  ToolResult result;
  result.content.push_back(ContentBlock::makeText(payload.dump()));
  Json details = Json::object();
  details.set("tool", "list_mcp_prompts");
  result.details = std::move(details);
  result.structuredContent = std::move(payload);
  return result;
}

ToolResult McpHost::getMcpPrompt(const Json& args, CancelToken& cancel) {
  const Json* serverValue = args.find("server");
  const Json* nameValue = args.find("name");
  if (!serverValue || !serverValue->isString() || serverValue->asString().empty()) {
    throw std::runtime_error("server must be a non-empty string");
  }
  if (!nameValue || !nameValue->isString() || nameValue->asString().empty()) {
    throw std::runtime_error("name must be a non-empty string");
  }
  const std::string serverName = serverValue->asString();
  const std::string promptName = nameValue->asString();
  const Json* arguments = args.find("arguments");
  Connection* server = nullptr;
  for (const auto& connection : connections_) {
    if (connection && connection->name == serverName && connection->hasPrompts()) {
      server = connection.get();
      break;
    }
  }
  if (!server) {
    throw std::runtime_error("MCP server \"" + serverName + "\" has no prompts");
  }
  Json raw = server->getPrompt(promptName, arguments && arguments->isObject() ? *arguments
                                                                                : Json::object(),
                               &cancel);
  Json payload = Json::object();
  payload.set("server", serverName);
  payload.set("name", promptName);
  if (const Json* description = raw.find("description")) payload.set("description", *description);
  Json messages = Json::array();
  if (const Json* rawMessages = raw.find("messages"); rawMessages && rawMessages->isArray()) {
    for (const auto& item : rawMessages->asArray()) {
      if (!item.isObject()) continue;
      messages.push(item);
    }
  }
  payload.set("messages", std::move(messages));
  ToolResult result;
  for (const auto& item : payload.find("messages")->asArray()) {
    const std::string role = item.stringOr("role");
    const Json* content = item.find("content");
    std::string text;
    if (content && content->isObject()) {
      text = content->stringOr("text");
      if (text.empty() && content->stringOr("type") == "resource") {
        const Json* resource = content->find("resource");
        if (resource && resource->isObject()) text = resource->stringOr("text");
      }
    } else if (content && content->isString()) {
      text = content->asString();
    }
    if (!text.empty()) {
      result.content.push_back(ContentBlock::makeText(role + ": " + text));
    }
  }
  if (result.content.empty()) {
    result.content.push_back(ContentBlock::makeText(payload.dump()));
  }
  Json details = Json::object();
  details.set("server", serverName);
  details.set("tool", "get_mcp_prompt");
  result.details = std::move(details);
  result.structuredContent = std::move(payload);
  return result;
}

McpHost::Connection* McpHost::ensureLazyConnected(const std::string& name) {
  for (const auto& connection : connections_) {
    if (connection && connection->name == name) return connection.get();
  }
  auto lazy = lazyEntries_.find(name);
  if (lazy == lazyEntries_.end()) return nullptr;
  serverStatus_.erase(std::remove_if(serverStatus_.begin(), serverStatus_.end(),
                                     [&](const Json& status) {
                                       return status.isObject() &&
                                              status.stringOr("name") == name &&
                                              status.boolOr("lazy", false);
                                     }),
                      serverStatus_.end());
  connectServer(name, lazy->second, toolNames_);
  Connection* connected = nullptr;
  for (const auto& connection : connections_) {
    if (connection && connection->name == name) {
      connected = connection.get();
      break;
    }
  }
  if (!connected) return nullptr;
  try {
    Json cachedTools = Json::array();
    for (const auto& info : connected->listTools()) {
      Json entry = Json::object();
      entry.set("name", info.name);
      entry.set("description", info.description);
      entry.set("inputSchema", info.inputSchema);
      cachedTools.push(std::move(entry));
    }
    toolCache_[name] = Json::object({{"tools", std::move(cachedTools)}});
    if (!cachePath_.empty()) {
      Json root = Json::object();
      for (const auto& kv : toolCache_) root.set(kv.first, kv.second);
      std::ofstream out(cachePath_, std::ios::binary | std::ios::trunc);
      if (out) out << root.dump();
    }
  } catch (const std::exception& error) {
    std::cerr << "pi-cpp: mcp " << name << ": lazy tool cache update failed: "
              << error.what() << "\n";
  }
  return connected;
}

ToolResult McpHost::listMcpServers(const Json&, CancelToken&) {
  Json servers = Json::array();
  for (const auto& status : serverStatus_) {
    if (!status.isObject()) continue;
    Json entry = Json::object();
    entry.set("name", status.stringOr("name"));
    entry.set("transport", status.stringOr("transport"));
    entry.set("connected", status.boolOr("connected", false));
    entry.set("lazy", status.boolOr("lazy", false));
    entry.set("toolCount", status.intOr("toolCount", 0));
    servers.push(std::move(entry));
  }
  Json payload = Json::object();
  payload.set("servers", std::move(servers));
  ToolResult result;
  result.content.push_back(ContentBlock::makeText(payload.dump()));
  result.structuredContent = std::move(payload);
  return result;
}

ToolResult McpHost::listMcpServerTools(const Json& args, CancelToken& cancel) {
  (void)cancel;
  const Json* serverValue = args.find("server");
  if (!serverValue || !serverValue->isString() || serverValue->asString().empty()) {
    throw std::runtime_error("server must be a non-empty string");
  }
  const std::string serverName = serverValue->asString();
  Connection* connection = ensureLazyConnected(serverName);
  if (!connection) {
    for (const auto& existing : connections_) {
      if (existing && existing->name == serverName) connection = existing.get();
    }
  }
  if (!connection) throw std::runtime_error("MCP server \"" + serverName + "\" is not configured");
  Json tools = Json::array();
  for (const auto& info : connection->listTools()) {
    Json entry = Json::object();
    entry.set("name", info.name);
    entry.set("description", info.description);
    entry.set("inputSchema", info.inputSchema);
    tools.push(std::move(entry));
  }
  Json payload = Json::object();
  payload.set("server", serverName);
  payload.set("tools", std::move(tools));
  ToolResult result;
  result.content.push_back(ContentBlock::makeText(payload.dump()));
  result.structuredContent = std::move(payload);
  return result;
}

ToolResult McpHost::callMcpTool(const Json& args, CancelToken& cancel) {
  const Json* serverValue = args.find("server");
  const Json* nameValue = args.find("name");
  if (!serverValue || !serverValue->isString() || serverValue->asString().empty()) {
    throw std::runtime_error("server must be a non-empty string");
  }
  if (!nameValue || !nameValue->isString() || nameValue->asString().empty()) {
    throw std::runtime_error("name must be a non-empty string");
  }
  const std::string serverName = serverValue->asString();
  const std::string toolName = nameValue->asString();
  Connection* connection = ensureLazyConnected(serverName);
  if (!connection) {
    for (const auto& existing : connections_) {
      if (existing && existing->name == serverName) connection = existing.get();
    }
  }
  if (!connection) throw std::runtime_error("MCP server \"" + serverName + "\" is not configured");
  const Json* arguments = args.find("arguments");
  return connection->callTool(toolName, arguments && arguments->isObject() ? *arguments
                                                                           : Json::object(),
                              cancel);
}

void McpHost::connectServer(const std::string& name, const Json& entry,
                            const std::set<std::string>&) {
  serverEntries_[name] = entry;
  std::string normalizedNamespace = name;
  std::replace(normalizedNamespace.begin(), normalizedNamespace.end(), '-', '_');
  if (serverNamespaces_.count(normalizedNamespace)) {
    const std::string message =
        "server name conflicts with another server (names differing only in '-' and '_' are not allowed)";
    std::cerr << "pi-cpp: mcp " << name << ": " << message << "\n";
    recordFailedServer(name, entry, message, false, Json::object());
    return;
  }
  std::string parseError;
  auto config = parseServerConfig(name, entry, cwd_, &parseError);
  if (!config) {
    std::cerr << "pi-cpp: mcp " << name << ": " << parseError << "\n";
    recordFailedServer(name, entry, parseError, false, Json::object());
    return;
  }
  if (config->isHttp && !config->authProvider.empty()) {
    const std::string token =
        providerAuth_ ? providerAuth_(config->authProvider) : std::string();
    if (token.empty()) {
      const std::string message = "auth provider '" + config->authProvider +
                                  "' is not configured or has no API key; skipping server";
      std::cerr << "pi-cpp: mcp " << name << ": " << message << "\n";
      recordFailedServer(name, entry, message, false, Json::object());
      return;
    }
    auto& headers = config->headers;
    headers.erase(std::remove_if(headers.begin(), headers.end(),
                                 [](const auto& header) {
                                   return lowerAscii(header.first) == "authorization";
                                 }),
                  headers.end());
    headers.emplace_back("Authorization", "Bearer " + token);
  }
  auto connection = std::make_shared<Connection>(name, std::move(*config), oauthStore_,
                                                 requestHandlers_);
  std::string startError;
  if (!connection->start(&startError)) {
    const std::string message = "failed to start '" +
                                (connection->config.isHttp ? connection->config.url
                                                           : connection->config.command) +
                                "': " + startError;
    std::cerr << "pi-cpp: mcp " << name << ": " << message << "\n";
    recordFailedServer(name, entry, message, false, Json::object());
    return;
  }
  try {
    connection->initialize();
    auto remoteTools = connection->listTools();
    const bool isHttp = connection->config.isHttp;
    const std::string endpoint =
        isHttp ? connection->config.url : connection->config.command;
    connections_.push_back(connection);
    serverNamespaces_.insert(normalizedNamespace);
    failedServers_.erase(name);
    Json toolNames = Json::array();
    Json rawToolNames = Json::array();
    for (const auto& info : remoteTools) {
      const std::string exposure = effectiveExposure(connection->config, info.name);
      if (exposure == "hidden") continue;
      const std::string registered = createMcpToolName(name, info.name, toolNames_);
      toolNames_.insert(registered);
      toolExposures_[registered] = exposure;
      tools_.push_back(std::make_shared<McpTool>(connection, info.name, registered,
                                                 info.description, info.inputSchema));
      connection->registeredTools.insert(registered);
      toolNames.push(registered);
      rawToolNames.push(Json(info.name));
    }
    Json status = Json::object();
    status.set("name", name);
    status.set("transport", isHttp ? "http" : "stdio");
    status.set("endpoint", endpoint);
    status.set("connected", true);
    status.set("state", "connected");
    status.set("tools", std::move(toolNames));
    status.set("rawTools", std::move(rawToolNames));
    status.set("toolCount", static_cast<int64_t>(status.find("tools")->asArray().size()));
    status.set("resources", connection->hasResources());
    status.set("hasResources", connection->hasResources());
    if (!connection->config.authProvider.empty()) {
      status.set("authProvider", connection->config.authProvider);
    }
    if (!connection->instructions.empty()) {
      status.set("instructions", connection->instructions);
    }
    updateServerStatus(name, status);
  } catch (const std::exception& error) {
    const std::string message = error.what();
    const bool needsAuth = errorNeedsAuth(message, connection->oauthAuthRequired);
    std::cerr << "pi-cpp: mcp " << name << ": " << message << "\n";
    recordFailedServer(name, entry, message, needsAuth,
                       challengeToJsonLocal(connection->oauthChallenge));
  }
}
}  // namespace pi::runtime::detail
