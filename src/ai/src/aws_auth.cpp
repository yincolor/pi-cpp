#include "pi/ai/aws_auth.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>

#include "pi/ai/http.hpp"
#include "pi/ai/json.hpp"
#include "pi/ai/sha256.hpp"

namespace pi::ai {

namespace {

namespace fs = std::filesystem;

using Section = std::map<std::string, std::string>;

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string trim(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string envValue(const std::map<std::string, std::string>& env, const std::string& name) {
  auto found = env.find(name);
  if (found != env.end() && !found->second.empty()) return found->second;
  const char* value = std::getenv(name.c_str());
  return value ? std::string(value) : std::string();
}

std::string homeDir(const std::map<std::string, std::string>& env) {
#ifdef _WIN32
  std::string home = envValue(env, "USERPROFILE");
  if (home.empty()) home = envValue(env, "HOME");
#else
  std::string home = envValue(env, "HOME");
#endif
  return home;
}

fs::path expandHome(const std::string& value, const std::string& home) {
  if (value.rfind("~/", 0) == 0 || value.rfind("~\\", 0) == 0) {
    return fs::path(home) / value.substr(2);
  }
  return fs::path(value);
}

bool readTextFile(const fs::path& path, std::string* out) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) return false;
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  *out = buffer.str();
  if (out->size() >= 3 && static_cast<unsigned char>((*out)[0]) == 0xEF &&
      static_cast<unsigned char>((*out)[1]) == 0xBB &&
      static_cast<unsigned char>((*out)[2]) == 0xBF) {
    out->erase(0, 3);
  }
  return true;
}

std::string stripInlineComment(const std::string& value) {
  size_t cut = std::string::npos;
  for (const char* marker : {" #", "\t#", " ;", "\t;"}) {
    const size_t pos = value.find(marker);
    if (pos != std::string::npos && (cut == std::string::npos || pos < cut)) cut = pos;
  }
  if (cut == std::string::npos) return trim(value);
  return trim(value.substr(0, cut));
}

std::vector<std::pair<std::string, Section>> parseIni(const std::string& text) {
  std::vector<std::pair<std::string, Section>> sections;
  std::istringstream stream(text);
  std::string raw;
  while (std::getline(stream, raw)) {
    if (!raw.empty() && raw.back() == '\r') raw.pop_back();
    const std::string line = trim(raw);
    if (line.empty() || line[0] == '#' || line[0] == ';') continue;
    if (line.front() == '[' && line.back() == ']') {
      sections.emplace_back(trim(line.substr(1, line.size() - 2)), Section{});
      continue;
    }
    if (!raw.empty() && (raw[0] == ' ' || raw[0] == '\t')) continue;
    if (sections.empty()) continue;
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = lowerAscii(trim(line.substr(0, eq)));
    const std::string value = stripInlineComment(line.substr(eq + 1));
    if (!key.empty()) sections.back().second[key] = value;
  }
  return sections;
}

struct SharedConfig {
  std::map<std::string, Section> profiles;
  std::map<std::string, Section> ssoSessions;

  static SharedConfig load(const std::map<std::string, std::string>& env) {
    SharedConfig config;
    const std::string home = homeDir(env);
    const std::string configPath =
        envValue(env, "AWS_CONFIG_FILE").empty()
            ? (fs::path(home) / ".aws" / "config").string()
            : expandHome(envValue(env, "AWS_CONFIG_FILE"), home).string();
    const std::string credentialsPath =
        envValue(env, "AWS_SHARED_CREDENTIALS_FILE").empty()
            ? (fs::path(home) / ".aws" / "credentials").string()
            : expandHome(envValue(env, "AWS_SHARED_CREDENTIALS_FILE"), home).string();
    std::string configText;
    std::string credentialsText;
    readTextFile(fs::path(configPath), &configText);
    readTextFile(fs::path(credentialsPath), &credentialsText);
    return parse(configText, credentialsText);
  }

  static SharedConfig parse(const std::string& configText, const std::string& credentialsText) {
    SharedConfig config;
    for (const auto& entry : parseIni(configText)) {
      const std::string& name = entry.first;
      if (name == "default") {
        config.profiles["default"].insert(entry.second.begin(), entry.second.end());
      } else if (name.rfind("profile ", 0) == 0) {
        config.profiles[trim(name.substr(8))].insert(entry.second.begin(), entry.second.end());
      } else if (name.rfind("sso-session ", 0) == 0) {
        config.ssoSessions[trim(name.substr(12))].insert(entry.second.begin(), entry.second.end());
      }
    }
    for (const auto& entry : parseIni(credentialsText)) {
      std::string name = entry.first;
      if (name.rfind("profile ", 0) == 0) name = trim(name.substr(8));
      config.profiles[trim(name)].insert(entry.second.begin(), entry.second.end());
    }
    return config;
  }

  const Section* profile(const std::string& name) const {
    auto found = profiles.find(name);
    return found == profiles.end() ? nullptr : &found->second;
  }
  const Section* session(const std::string& name) const {
    auto found = ssoSessions.find(name);
    return found == ssoSessions.end() ? nullptr : &found->second;
  }
};

// ---------------------------------------------------------------------------
// Timestamps
// ---------------------------------------------------------------------------

int64_t daysFromCivil(int64_t year, unsigned month, unsigned day) {
  year -= month <= 2;
  const int64_t era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civilFromDays(int64_t days, int64_t* year, unsigned* month, unsigned* day) {
  const int64_t z = days + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t y = static_cast<int64_t>(yoe) + era * 400;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  *day = doy - (153 * mp + 2) / 5 + 1;
  *month = mp < 10 ? mp + 3 : mp - 9;
  *year = y + (*month <= 2);
}

std::string formatAmzDate(int64_t ms) {
  const int64_t seconds = ms / 1000;
  const int64_t days = seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
  const int64_t rem = seconds - days * 86400;
  int64_t year = 1970;
  unsigned month = 1;
  unsigned day = 1;
  civilFromDays(days, &year, &month, &day);
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%04lld%02u%02uT%02lld%02lld%02lldZ",
                static_cast<long long>(year), month, day, static_cast<long long>(rem / 3600),
                static_cast<long long>((rem % 3600) / 60), static_cast<long long>(rem % 60));
  return buffer;
}

// ---------------------------------------------------------------------------
// SigV4 helpers
// ---------------------------------------------------------------------------

std::string uriEncode(const std::string& input) {
  static const char* digits = "0123456789ABCDEF";
  std::string out;
  out.reserve(input.size());
  for (unsigned char c : input) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(digits[c >> 4]);
      out.push_back(digits[c & 0x0f]);
    }
  }
  return out;
}

std::string normalizeHeaderValue(const std::string& value) {
  std::string out;
  bool inSpace = true;
  for (unsigned char c : value) {
    if (std::isspace(c)) {
      if (!inSpace) {
        out.push_back(' ');
        inSpace = true;
      }
    } else {
      out.push_back(static_cast<char>(c));
      inSpace = false;
    }
  }
  if (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

struct ParsedUrl {
  std::string host;
  std::string path;
  std::string query;
};

ParsedUrl parseUrl(const std::string& url) {
  ParsedUrl parsed;
  size_t start = 0;
  const size_t schemeEnd = url.find("://");
  if (schemeEnd != std::string::npos) start = schemeEnd + 3;
  const size_t pathStart = url.find('/', start);
  if (pathStart == std::string::npos) {
    parsed.host = url.substr(start);
    parsed.path = "/";
  } else {
    parsed.host = url.substr(start, pathStart - start);
    parsed.path = url.substr(pathStart);
  }
  const size_t question = parsed.path.find('?');
  if (question != std::string::npos) {
    parsed.query = parsed.path.substr(question + 1);
    parsed.path = parsed.path.substr(0, question);
  }
  if (parsed.path.empty()) parsed.path = "/";
  return parsed;
}

std::string canonicalQuery(const std::string& query) {
  std::vector<std::pair<std::string, std::string>> pairs;
  size_t start = 0;
  while (start <= query.size()) {
    const size_t amp = query.find('&', start);
    std::string pair = amp == std::string::npos ? query.substr(start)
                                                : query.substr(start, amp - start);
    if (!pair.empty()) {
      const size_t eq = pair.find('=');
      pairs.emplace_back(pair.substr(0, eq), eq == std::string::npos ? "" : pair.substr(eq + 1));
    }
    if (amp == std::string::npos) break;
    start = amp + 1;
  }
  std::sort(pairs.begin(), pairs.end());
  std::string out;
  for (const auto& pair : pairs) {
    if (!out.empty()) out.push_back('&');
    out += pair.first + "=" + pair.second;
  }
  return out;
}

std::string xmlTag(const std::string& xml, const std::string& tag) {
  const std::string open = "<" + tag + ">";
  const std::string close = "</" + tag + ">";
  const size_t start = xml.find(open);
  if (start == std::string::npos) return {};
  const size_t contentStart = start + open.size();
  const size_t end = xml.find(close, contentStart);
  if (end == std::string::npos) return {};
  std::string text = xml.substr(contentStart, end - contentStart);
  auto replaceAll = [&](const std::string& from, const std::string& to) {
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
      text.replace(pos, from.size(), to);
      pos += to.size();
    }
  };
  replaceAll("&lt;", "<");
  replaceAll("&gt;", ">");
  replaceAll("&quot;", "\"");
  replaceAll("&apos;", "'");
  replaceAll("&amp;", "&");
  return text;
}

std::string formBody(const std::vector<std::pair<std::string, std::string>>& pairs) {
  std::string body;
  for (const auto& pair : pairs) {
    if (!body.empty()) body.push_back('&');
    body += uriEncode(pair.first) + "=" + uriEncode(pair.second);
  }
  return body;
}

std::string serviceHost(const std::string& service, const std::string& region) {
  const std::string suffix =
      region.rfind("cn-", 0) == 0 ? "amazonaws.com.cn" : "amazonaws.com";
  if (region.rfind("us-gov-", 0) == 0) {
    return service + "." + region + ".amazonaws.com";
  }
  return service + "." + region + "." + suffix;
}

bool sendTextRequest(const std::string& method, const std::string& url,
                     const std::vector<std::pair<std::string, std::string>>& headers,
                     const std::string& body, long timeoutMs, std::string* out, std::string* error) {
  PreparedRequest request;
  request.url = url;
  request.headers = headers;
  request.body = body;
  HttpClient client;
  HttpOptions options;
  options.connectTimeoutMs = std::min<long>(timeoutMs, 1500);
  options.timeoutMs = timeoutMs;
  HttpResult result;
  if (method == "GET") result = client.get(request, options);
  else if (method == "PUT") result = client.put(request, options);
  else result = client.post(request, options);
  if (!result.error.empty()) {
    if (error) *error = "Credential request failed: " + result.error;
    return false;
  }
  if (result.status < 200 || result.status >= 300) {
    std::string detail = xmlTag(result.body, "Message");
    if (detail.empty()) detail = trim(result.body.substr(0, 300));
    if (error) {
      *error = "Credential request failed with HTTP " + std::to_string(result.status) +
               (detail.empty() ? "" : ": " + detail);
    }
    return false;
  }
  if (out) *out = result.body;
  return true;
}

// ---------------------------------------------------------------------------
// Credentials from documents and remote endpoints
// ---------------------------------------------------------------------------

bool parseExpiration(const Json& json, const char* key, int64_t* out) {
  const Json* value = json.find(key);
  if (!value || !value->isString()) return true;
  *out = parseAwsTimestampMs(value->asString());
  return *out > 0;
}

bool credentialsFromJson(const Json& json, AwsCredentials* out, std::string* error) {
  if (!json.isObject()) {
    if (error) *error = "Credential response is not an object";
    return false;
  }
  AwsCredentials credentials;
  credentials.accessKeyId = json.stringOr("AccessKeyId");
  if (credentials.accessKeyId.empty()) {
    if (error) *error = "Credential response is missing AccessKeyId";
    return false;
  }
  credentials.secretAccessKey = json.stringOr("SecretAccessKey");
  if (credentials.secretAccessKey.empty()) {
    if (error) *error = "Credential response is missing SecretAccessKey";
    return false;
  }
  credentials.sessionToken = json.stringOr("Token", json.stringOr("SessionToken"));
  if (!parseExpiration(json, "Expiration", &credentials.expirationMs)) {
    if (error) *error = "Credential response has an invalid Expiration";
    return false;
  }
  if (out) *out = std::move(credentials);
  return true;
}

std::string stsUrl(const std::map<std::string, std::string>& env, const std::string& region) {
  const std::string configured = envValue(env, "AWS_ENDPOINT_URL_STS");
  if (!configured.empty()) return configured;
  const std::string generic = envValue(env, "AWS_ENDPOINT_URL");
  if (!generic.empty()) return generic;
  return "https://" + serviceHost("sts", region) + "/";
}

bool parseStsResponse(const std::string& xml, AwsCredentials* out, std::string* error) {
  const std::string access = xmlTag(xml, "AccessKeyId");
  const std::string secret = xmlTag(xml, "SecretAccessKey");
  const std::string token = xmlTag(xml, "SessionToken");
  if (access.empty()) {
    if (error) *error = "STS response is missing AccessKeyId";
    return false;
  }
  if (secret.empty()) {
    if (error) *error = "STS response is missing SecretAccessKey";
    return false;
  }
  if (token.empty()) {
    if (error) *error = "STS response is missing SessionToken";
    return false;
  }
  AwsCredentials credentials;
  credentials.accessKeyId = access;
  credentials.secretAccessKey = secret;
  credentials.sessionToken = token;
  credentials.expirationMs = parseAwsTimestampMs(xmlTag(xml, "Expiration"));
  if (out) *out = std::move(credentials);
  return true;
}

bool assumeRoleWithWebIdentity(const std::string& tokenFile, const std::string& roleArn,
                               const std::string& sessionName, const std::string& region,
                               const std::map<std::string, std::string>& env, AwsCredentials* out,
                               std::string* error) {
  std::string token;
  if (!readTextFile(fs::path(tokenFile), &token)) {
    if (error) *error = "Cannot read web identity token file " + tokenFile;
    return false;
  }
  token = trim(token);
  std::vector<std::pair<std::string, std::string>> pairs = {
      {"Action", "AssumeRoleWithWebIdentity"},
      {"Version", "2011-06-15"},
      {"RoleArn", roleArn},
      {"RoleSessionName", sessionName.empty() ? "aws-sdk-js-session" : sessionName},
      {"WebIdentityToken", token},
  };
  const std::string body = formBody(pairs);
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/x-www-form-urlencoded"},
  };
  std::string response;
  std::string requestError;
  if (!sendTextRequest("POST", stsUrl(env, region), headers, body, 30000, &response,
                       &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  return parseStsResponse(response, out, error);
}

bool assumeRole(const std::string& roleArn, const std::string& sessionName,
                const std::string& region, const std::string& externalId,
                const std::string& durationSeconds, const AwsCredentials& source,
                const std::map<std::string, std::string>& env, AwsCredentials* out,
                std::string* error) {
  std::vector<std::pair<std::string, std::string>> pairs = {
      {"Action", "AssumeRole"},
      {"Version", "2011-06-15"},
      {"RoleArn", roleArn},
      {"RoleSessionName", sessionName},
      {"DurationSeconds", durationSeconds.empty() ? "3600" : durationSeconds},
  };
  if (!externalId.empty()) pairs.emplace_back("ExternalId", externalId);
  const std::string body = formBody(pairs);
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/x-www-form-urlencoded"},
  };
  auto signedHeaders =
      signAwsRequest("POST", stsUrl(env, region), headers, body, source, region, "sts");
  std::string response;
  std::string requestError;
  if (!sendTextRequest("POST", stsUrl(env, region), signedHeaders, body, 30000, &response,
                       &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  return parseStsResponse(response, out, error);
}

bool environmentCredentials(const std::map<std::string, std::string>& env, AwsCredentials* out) {
  const std::string access = envValue(env, "AWS_ACCESS_KEY_ID");
  const std::string secret = envValue(env, "AWS_SECRET_ACCESS_KEY");
  if (access.empty() || secret.empty()) return false;
  AwsCredentials credentials;
  credentials.accessKeyId = access;
  credentials.secretAccessKey = secret;
  credentials.sessionToken = envValue(env, "AWS_SESSION_TOKEN");
  const std::string expiration = envValue(env, "AWS_CREDENTIAL_EXPIRATION");
  if (!expiration.empty()) credentials.expirationMs = parseAwsTimestampMs(expiration);
  if (out) *out = std::move(credentials);
  return true;
}

using CredentialLoader = std::function<bool(AwsCredentials*, std::string*)>;

std::mutex& credentialCacheMutex() {
  static std::mutex mutex;
  return mutex;
}

std::map<std::string, AwsCredentials>& credentialCache() {
  static std::map<std::string, AwsCredentials> cache;
  return cache;
}

bool cachedLoad(const std::string& key, const CredentialLoader& loader, AwsCredentials* out,
                std::string* error) {
  const int64_t now = nowMs();
  {
    std::lock_guard<std::mutex> lock(credentialCacheMutex());
    auto found = credentialCache().find(key);
    if (found != credentialCache().end() && !found->second.expiresWithin(now, 5 * 60 * 1000)) {
      if (out) *out = found->second;
      return true;
    }
  }
  AwsCredentials fresh;
  if (!loader(&fresh, error)) return false;
  if (fresh.expirationMs > 0) {
    std::lock_guard<std::mutex> lock(credentialCacheMutex());
    credentialCache()[key] = fresh;
  }
  if (out) *out = std::move(fresh);
  return true;
}

std::string containerSourceKey(const std::map<std::string, std::string>& env) {
  return "container:" + envValue(env, "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI") + "|" +
         envValue(env, "AWS_CONTAINER_CREDENTIALS_FULL_URI");
}

bool containerCredentials(const std::map<std::string, std::string>& env, AwsCredentials* out,
                          std::string* error) {
  const std::string relative = envValue(env, "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI");
  const std::string full = envValue(env, "AWS_CONTAINER_CREDENTIALS_FULL_URI");
  std::string url;
  if (!relative.empty()) url = "http://169.254.170.2" + relative;
  else if (!full.empty()) url = full;
  else {
    if (error) *error = "Container credentials are not configured";
    return false;
  }
  std::vector<std::pair<std::string, std::string>> headers;
  std::string tokenFile = envValue(env, "AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE");
  if (!tokenFile.empty()) {
    std::string token;
    if (!readTextFile(fs::path(tokenFile), &token)) {
      if (error) *error = "Cannot read container authorization token " + tokenFile;
      return false;
    }
    headers.emplace_back("Authorization", trim(token));
  } else {
    const std::string token = envValue(env, "AWS_CONTAINER_AUTHORIZATION_TOKEN");
    if (!token.empty()) headers.emplace_back("Authorization", token);
  }
  std::string response;
  std::string requestError;
  if (!sendTextRequest("GET", url, headers, "", 3000, &response, &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  std::string parseError;
  Json json = Json::parse(response, &parseError);
  if (!parseError.empty()) {
    if (error) *error = "Invalid container credentials: " + parseError;
    return false;
  }
  return credentialsFromJson(json, out, error);
}

std::string imdsSourceKey(const std::map<std::string, std::string>& env) {
  return "imds:" + envValue(env, "AWS_EC2_METADATA_SERVICE_ENDPOINT");
}

bool instanceMetadataCredentials(const std::map<std::string, std::string>& env, AwsCredentials* out,
                                 std::string* error) {
  const std::string disabled = envValue(env, "AWS_EC2_METADATA_DISABLED");
  if (!disabled.empty() && disabled != "false") {
    if (error) *error = "EC2 instance metadata access is disabled";
    return false;
  }
  std::string base = envValue(env, "AWS_EC2_METADATA_SERVICE_ENDPOINT");
  if (base.empty()) base = "http://169.254.169.254";
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string token;
  std::string requestError;
  if (!sendTextRequest("PUT", base + "/latest/api/token",
                       {{"x-aws-ec2-metadata-token-ttl-seconds", "21600"}}, "", 1500, &token,
                       &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  token = trim(token);
  std::string roles;
  if (!sendTextRequest("GET", base + "/latest/meta-data/iam/security-credentials/",
                       {{"x-aws-ec2-metadata-token", token}}, "", 1500, &roles, &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  std::string role;
  std::istringstream lines(roles);
  std::string line;
  while (std::getline(lines, line)) {
    line = trim(line);
    if (!line.empty()) {
      role = line;
      break;
    }
  }
  if (role.empty()) {
    if (error) *error = "No EC2 instance role is attached";
    return false;
  }
  std::string response;
  if (!sendTextRequest("GET", base + "/latest/meta-data/iam/security-credentials/" + role,
                       {{"x-aws-ec2-metadata-token", token}}, "", 1500, &response,
                       &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  std::string parseError;
  Json json = Json::parse(response, &parseError);
  if (!parseError.empty()) {
    if (error) *error = "Invalid instance credentials: " + parseError;
    return false;
  }
  return credentialsFromJson(json, out, error);
}

bool readJsonFile(const fs::path& path, Json* out, std::string* error) {
  std::string text;
  if (!readTextFile(path, &text)) {
    if (error) *error = "Cannot read " + path.string();
    return false;
  }
  std::string parseError;
  Json parsed = Json::parse(text, &parseError);
  if (!parseError.empty()) {
    if (error) *error = "Invalid JSON in " + path.string() + ": " + parseError;
    return false;
  }
  *out = std::move(parsed);
  return true;
}

bool loginCredentials(const std::string& session,
                      const std::map<std::string, std::string>& env, AwsCredentials* out,
                      std::string* error) {
  const std::string home = homeDir(env);
  std::string directory = envValue(env, "AWS_LOGIN_CACHE_DIRECTORY");
  if (directory.empty()) directory = (fs::path(home) / ".aws" / "login" / "cache").string();
  const std::string name = sha256Hex(session);
  Json token;
  std::string readError;
  if (!readJsonFile(fs::path(directory) / (name + ".json"), &token, &readError)) {
    if (error) *error = readError;
    return false;
  }
  const Json* access = token.find("accessToken");
  if (!access || !access->isObject()) {
    if (error) *error = "Login cache is missing accessToken";
    return false;
  }
  AwsCredentials credentials;
  credentials.accessKeyId = access->stringOr("accessKeyId");
  credentials.secretAccessKey = access->stringOr("secretAccessKey");
  credentials.sessionToken = access->stringOr("sessionToken");
  if (credentials.accessKeyId.empty() || credentials.secretAccessKey.empty()) {
    if (error) *error = "Login cache is missing accessKeyId or secretAccessKey";
    return false;
  }
  if (!parseExpiration(*access, "expiresAt", &credentials.expirationMs)) {
    if (error) *error = "Login cache has an invalid expiresAt";
    return false;
  }
  if (credentials.expiresWithin(nowMs(), 0)) {
    if (error) *error = "AWS login credentials have expired. Run `aws login` again.";
    return false;
  }
  if (out) *out = std::move(credentials);
  return true;
}

bool ssoCredentials(const Section& profile,
                    const SharedConfig& shared, const std::map<std::string, std::string>& env,
                    AwsCredentials* out, std::string* error) {
  const std::string accountId = profile.count("sso_account_id") ? profile.at("sso_account_id") : "";
  const std::string roleName = profile.count("sso_role_name") ? profile.at("sso_role_name") : "";
  if (accountId.empty() || roleName.empty()) {
    if (error) *error = "SSO profile is missing sso_account_id or sso_role_name";
    return false;
  }
  std::string startUrl = profile.count("sso_start_url") ? profile.at("sso_start_url") : "";
  std::string region = profile.count("sso_region") ? profile.at("sso_region") : "";
  const std::string sessionName = profile.count("sso_session") ? profile.at("sso_session") : "";
  if (!sessionName.empty()) {
    const Section* session = shared.session(sessionName);
    if (!session) {
      if (error) *error = "sso-session '" + sessionName + "' was not found in the AWS config file";
      return false;
    }
    if (startUrl.empty() && session->count("sso_start_url")) startUrl = session->at("sso_start_url");
    if (region.empty() && session->count("sso_region")) region = session->at("sso_region");
  }
  if (region.empty()) {
    if (error) *error = "SSO profile is missing sso_region";
    return false;
  }
  const std::string home = homeDir(env);
  const fs::path cacheDir = fs::path(home) / ".aws" / "sso" / "cache";
  std::string accessToken;
  std::error_code ec;
  const int64_t now = nowMs();
  if (fs::is_directory(cacheDir, ec)) {
    for (const auto& entry : fs::directory_iterator(cacheDir, ec)) {
      if (!entry.is_regular_file()) continue;
      Json token;
      std::string readError;
      if (!readJsonFile(entry.path(), &token, &readError) || !token.isObject()) continue;
      const std::string tokenStart = token.stringOr("startUrl");
      const std::string tokenSession = token.stringOr("sessionName");
      bool matches = (!startUrl.empty() && tokenStart == startUrl) ||
                     (!sessionName.empty() && tokenSession == sessionName);
      if (!matches) continue;
      const Json* expires = token.find("expiresAt");
      if (expires && expires->isString()) {
        const int64_t expiration = parseAwsTimestampMs(expires->asString());
        if (expiration > 0 && expiration <= now) {
          if (error) *error = "AWS SSO token has expired. Run `aws sso login` again.";
          return false;
        }
      }
      const std::string tokenValue = token.stringOr("accessToken");
      if (!tokenValue.empty()) {
        accessToken = tokenValue;
        break;
      }
    }
  }
  if (accessToken.empty()) {
    if (error) *error = "No cached AWS SSO token found. Run `aws sso login` first.";
    return false;
  }
  std::string base = envValue(env, "AWS_ENDPOINT_URL_SSO");
  if (base.empty()) base = envValue(env, "AWS_ENDPOINT_URL");
  if (base.empty()) base = "https://" + serviceHost("portal.sso", region);
  while (!base.empty() && base.back() == '/') base.pop_back();
  const std::string url = base + "/federation/credentials?account_id=" + uriEncode(accountId) +
                          "&role_name=" + uriEncode(roleName);
  std::string response;
  std::string requestError;
  if (!sendTextRequest("GET", url, {{"x-amz-sso_bearer_token", accessToken}}, "", 30000,
                       &response, &requestError)) {
    if (error) *error = requestError;
    return false;
  }
  std::string parseError;
  Json json = Json::parse(response, &parseError);
  if (!parseError.empty() || !json.isObject()) {
    if (error) *error = "Invalid SSO credentials response";
    return false;
  }
  const Json* role = json.find("roleCredentials");
  if (!role || !role->isObject()) {
    if (error) *error = "SSO returns an invalid temporary credential.";
    return false;
  }
  AwsCredentials credentials;
  credentials.accessKeyId = role->stringOr("accessKeyId");
  credentials.secretAccessKey = role->stringOr("secretAccessKey");
  credentials.sessionToken = role->stringOr("sessionToken");
  if (credentials.accessKeyId.empty() || credentials.secretAccessKey.empty() ||
      credentials.sessionToken.empty()) {
    if (error) *error = "SSO returns an invalid temporary credential.";
    return false;
  }
  const Json* expiration = role->find("expiration");
  if (expiration && expiration->isNumber()) {
    credentials.expirationMs = static_cast<int64_t>(expiration->asDouble());
  }
  if (out) *out = std::move(credentials);
  return true;
}

std::string runCommandCapture(const std::string& command, std::string* error) {
#ifdef _WIN32
  FILE* pipe = _popen(command.c_str(), "r");
#else
  FILE* pipe = popen(command.c_str(), "r");
#endif
  if (!pipe) {
    if (error) *error = "failed to start command";
    return {};
  }
  std::string output;
  char buffer[1024];
  while (std::fgets(buffer, sizeof(buffer), pipe)) output += buffer;
#ifdef _WIN32
  const int status = _pclose(pipe);
#else
  const int status = pclose(pipe);
#endif
  if (status != 0) {
    if (error) *error = "command exited with status " + std::to_string(status);
    return {};
  }
  return output;
}

bool processCredentials(const std::string& profileName, const std::string& command,
                        AwsCredentials* out, std::string* error) {
  std::string processError;
  const std::string output = runCommandCapture(command, &processError);
  if (!processError.empty()) {
    if (error) *error = "credential_process for " + profileName + " failed: " + processError;
    return false;
  }
  std::string parseError;
  Json json = Json::parse(output, &parseError);
  if (!parseError.empty() || !json.isObject()) {
    if (error) {
      *error = "Profile " + profileName + " credential_process returned invalid JSON: " +
               (parseError.empty() ? "expected object" : parseError);
    }
    return false;
  }
  const Json* version = json.find("Version");
  if (!version || !version->isNumber() || version->asInt() != 1) {
    if (error) *error = "Profile " + profileName + " credential_process did not return Version 1.";
    return false;
  }
  AwsCredentials credentials;
  if (!credentialsFromJson(json, &credentials, error)) return false;
  if (credentials.expiresWithin(nowMs(), 0)) {
    if (error) *error = "Profile " + profileName + " credential_process returned expired credentials.";
    return false;
  }
  if (out) *out = std::move(credentials);
  return true;
}

bool resolveProfile(const std::string& name, const SharedConfig& shared,
                    const std::map<std::string, std::string>& env, const std::string& inputRegion,
                    std::set<std::string>& visited, bool asSource, AwsCredentials* out,
                    std::string* error);
std::string profileRegion(const std::string& name, const SharedConfig& shared);

bool credentialSource(const std::string& source, const std::map<std::string, std::string>& env,
                      AwsCredentials* out, std::string* error) {
  if (source == "Environment") {
    if (environmentCredentials(env, out)) return true;
    if (error) *error = "credential_source Environment has no AWS_ACCESS_KEY_ID";
    return false;
  }
  if (source == "Ec2InstanceMetadata") {
    return cachedLoad(imdsSourceKey(env),
                      [&](AwsCredentials* c, std::string* e) {
                        return instanceMetadataCredentials(env, c, e);
                      },
                      out, error);
  }
  if (source == "EcsContainer") {
    return cachedLoad(containerSourceKey(env),
                      [&](AwsCredentials* c, std::string* e) {
                        return containerCredentials(env, c, e);
                      },
                      out, error);
  }
  if (error) *error = "Unsupported credential source in profile: " + source;
  return false;
}

bool resolveProfile(const std::string& name, const SharedConfig& shared,
                    const std::map<std::string, std::string>& env, const std::string& inputRegion,
                    std::set<std::string>& visited, bool asSource, AwsCredentials* out,
                    std::string* error) {
  const Section* dataPtr = shared.profile(name);
  if (!dataPtr) {
    if (error) *error = "Profile " + name + " was not found in the shared AWS config files";
    return false;
  }
  const Section& data = *dataPtr;
  auto has = [&](const std::string& key) { return data.find(key) != data.end(); };
  auto get = [&](const std::string& key) -> std::string {
    auto found = data.find(key);
    return found == data.end() ? std::string() : found->second;
  };
  auto staticCredentials = [&]() -> bool {
    if (!has("aws_access_key_id") || !has("aws_secret_access_key")) return false;
    AwsCredentials credentials;
    credentials.accessKeyId = get("aws_access_key_id");
    credentials.secretAccessKey = get("aws_secret_access_key");
    credentials.sessionToken = get("aws_session_token");
    if (out) *out = std::move(credentials);
    return true;
  };

  if (!visited.empty() && staticCredentials()) return true;
  const bool sourceOnly = !has("role_arn") && has("credential_source");
  const bool assumeRoleProfile =
      has("role_arn") && (has("source_profile") != has("credential_source"));
  if ((asSource && sourceOnly) || assumeRoleProfile) {
    AwsCredentials source;
    const std::string sourceProfile = get("source_profile");
    if (!sourceProfile.empty()) {
      if (visited.count(sourceProfile)) {
        std::string path;
        for (const auto& item : visited) {
          if (!path.empty()) path += ", ";
          path += item;
        }
        if (error) {
          *error = "Detected a cycle attempting to resolve credentials for profile " + name +
                   ". Profiles visited: " + path;
        }
        return false;
      }
      visited.insert(sourceProfile);
      const Section* sourceData = shared.profile(sourceProfile);
      const bool nestedSourceOnly =
          sourceData && !sourceData->count("role_arn") && sourceData->count("credential_source");
      if (!resolveProfile(sourceProfile, shared, env, inputRegion, visited, nestedSourceOnly,
                          &source, error)) {
        return false;
      }
    } else {
      const std::string credentialSourceName = get("credential_source");
      if (!credentialSource(credentialSourceName, env, &source, error)) return false;
    }
    if (sourceOnly) {
      if (out) *out = std::move(source);
      return true;
    }
    if (has("mfa_serial")) {
      if (error) *error = "Profile " + name + " requires multi-factor authentication, which is not supported.";
      return false;
    }
    const std::string roleArn = get("role_arn");
    const std::string region = get("region").empty() ? inputRegion : get("region");
    const std::string sessionName =
        get("role_session_name").empty()
            ? "aws-sdk-js-" + std::to_string(nowMs())
            : get("role_session_name");
    const std::string externalId = get("external_id");
    const std::string duration = get("duration_seconds");
    const std::string key = "assume-role:" + name + ":" + roleArn + ":" + stsUrl(env, region);
    return cachedLoad(
        key,
        [&](AwsCredentials* c, std::string* e) {
          return assumeRole(roleArn, sessionName, region, externalId, duration, source, env, c, e);
        },
        out, error);
  }
  if (staticCredentials()) return true;
  if (has("web_identity_token_file") && has("role_arn")) {
    const std::string tokenFile = get("web_identity_token_file");
    const std::string roleArn = get("role_arn");
    const std::string region = get("region").empty() ? inputRegion : get("region");
    const std::string sessionName = get("role_session_name").empty()
                                        ? "aws-sdk-js-session-" + std::to_string(nowMs())
                                        : get("role_session_name");
    const std::string key = "web-identity:" + roleArn + ":" + stsUrl(env, region) + ":" + tokenFile;
    return cachedLoad(
        key,
        [&](AwsCredentials* c, std::string* e) {
          return assumeRoleWithWebIdentity(tokenFile, roleArn, sessionName, region, env, c, e);
        },
        out, error);
  }
  if (has("credential_process")) {
    return processCredentials(name, get("credential_process"), out, error);
  }
  if (has("login_session")) {
    return loginCredentials(get("login_session"), env, out, error);
  }
  for (const char* key :
       {"sso_start_url", "sso_account_id", "sso_session", "sso_region", "sso_role_name"}) {
    if (has(key)) {
      const std::string cacheKey = "sso:" + name + ":" + profileRegion(name, shared);
      return cachedLoad(
          cacheKey,
          [&](AwsCredentials* c, std::string* e) {
            return ssoCredentials(data, shared, env, c, e);
          },
          out, error);
    }
  }
  if (error) {
    *error = "Could not resolve credentials using profile: [" + name +
             "] in configuration/credentials file(s).";
  }
  return false;
}

std::string profileRegion(const std::string& name, const SharedConfig& shared) {
  const Section* section = shared.profile(name);
  if (!section) return {};
  auto found = section->find("region");
  return found == section->end() ? std::string() : found->second;
}

}  // namespace

int64_t parseAwsTimestampMs(const std::string& text) {
  const std::string value = trim(text);
  if (value.size() < 19) return 0;
  auto number = [&](size_t start, size_t length) -> int64_t {
    if (start + length > value.size()) return -1;
    for (size_t i = start; i < start + length; ++i) {
      if (!std::isdigit(static_cast<unsigned char>(value[i]))) return -1;
    }
    return std::stoll(value.substr(start, length));
  };
  const int64_t year = number(0, 4);
  const int64_t month = number(5, 2);
  const int64_t day = number(8, 2);
  const int64_t hour = number(11, 2);
  const int64_t minute = number(14, 2);
  const int64_t second = number(17, 2);
  if (year < 0 || month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 ||
      minute < 0 || minute > 59 || second < 0 || second > 60) {
    return 0;
  }
  size_t index = 19;
  int64_t millis = 0;
  if (index < value.size() && value[index] == '.') {
    ++index;
    int digits = 0;
    while (index < value.size() && std::isdigit(static_cast<unsigned char>(value[index]))) {
      if (digits < 3) {
        millis = millis * 10 + (value[index] - '0');
        ++digits;
      }
      ++index;
    }
    while (digits < 3) {
      millis *= 10;
      ++digits;
    }
  }
  int64_t offsetSeconds = 0;
  if (index < value.size() && value[index] != 'Z' && value[index] != 'z') {
    const int sign = value[index] == '-' ? -1 : 1;
    if (value[index] != '+' && value[index] != '-') return 0;
    if (index + 6 > value.size()) return 0;
    const int64_t offsetHours = number(index + 1, 2);
    const int64_t offsetMinutes = number(index + 4, 2);
    if (offsetHours < 0 || offsetMinutes < 0) return 0;
    offsetSeconds = sign * (offsetHours * 3600 + offsetMinutes * 60);
  }
  const int64_t seconds =
      daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day)) * 86400 +
      hour * 3600 + minute * 60 + second - offsetSeconds;
  return seconds * 1000 + millis;
}

bool AwsCredentials::expiresWithin(int64_t nowMsValue, int64_t marginMs) const {
  if (expirationMs <= 0) return false;
  return expirationMs <= nowMsValue + marginMs;
}

void clearAwsCredentialCache() {
  std::lock_guard<std::mutex> lock(credentialCacheMutex());
  credentialCache().clear();
}

std::vector<std::pair<std::string, std::string>> signAwsRequest(
    const std::string& method, const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
    const AwsCredentials& credentials, const std::string& region, const std::string& service) {
  const int64_t now = nowMs();
  const std::string amzDate = formatAmzDate(now);
  const std::string dateStamp = amzDate.substr(0, 8);
  const ParsedUrl parsed = parseUrl(url);

  std::vector<std::pair<std::string, std::string>> output;
  for (const auto& header : headers) {
    const std::string lower = lowerAscii(header.first);
    if (lower == "authorization" || lower == "x-amz-date" ||
        lower == "x-amz-security-token") {
      continue;
    }
    output.push_back(header);
  }
  bool hasHost = false;
  for (const auto& header : output) {
    if (lowerAscii(header.first) == "host") {
      hasHost = true;
      break;
    }
  }
  if (!hasHost) output.emplace_back("Host", parsed.host);

  std::map<std::string, std::string> canonical;
  for (const auto& header : output) {
    const std::string lower = lowerAscii(header.first);
    if (lower == "authorization" || lower == "user-agent") continue;
    canonical[lower] = normalizeHeaderValue(header.second);
  }
  canonical["x-amz-date"] = amzDate;
  if (!credentials.sessionToken.empty()) canonical["x-amz-security-token"] = credentials.sessionToken;

  std::string canonicalHeaders;
  std::string signedHeaders;
  for (const auto& kv : canonical) {
    canonicalHeaders += kv.first + ":" + kv.second + "\n";
    if (!signedHeaders.empty()) signedHeaders.push_back(';');
    signedHeaders += kv.first;
  }
  const std::string canonicalRequest = method + "\n" + parsed.path + "\n" +
                                       canonicalQuery(parsed.query) + "\n" + canonicalHeaders +
                                       "\n" + signedHeaders + "\n" + sha256Hex(body);
  const std::string scope = dateStamp + "/" + region + "/" + service + "/aws4_request";
  const std::string stringToSign = "AWS4-HMAC-SHA256\n" + amzDate + "\n" + scope + "\n" +
                                   sha256Hex(canonicalRequest);
  const std::string initialKey = "AWS4" + credentials.secretAccessKey;
  auto kDate = hmacSha256(reinterpret_cast<const uint8_t*>(initialKey.data()), initialKey.size(),
                          reinterpret_cast<const uint8_t*>(dateStamp.data()), dateStamp.size());
  auto kRegion = hmacSha256(kDate.data(), kDate.size(),
                            reinterpret_cast<const uint8_t*>(region.data()), region.size());
  auto kService = hmacSha256(kRegion.data(), kRegion.size(),
                             reinterpret_cast<const uint8_t*>(service.data()), service.size());
  auto kSigning = hmacSha256(kService.data(), kService.size(),
                             reinterpret_cast<const uint8_t*>("aws4_request"), 12);
  auto signatureDigest = hmacSha256(kSigning.data(), kSigning.size(),
                                    reinterpret_cast<const uint8_t*>(stringToSign.data()),
                                    stringToSign.size());
  const std::string signature = toHex(signatureDigest.data(), signatureDigest.size());
  output.emplace_back("x-amz-date", amzDate);
  if (!credentials.sessionToken.empty()) {
    output.emplace_back("x-amz-security-token", credentials.sessionToken);
  }
  output.emplace_back("Authorization", "AWS4-HMAC-SHA256 Credential=" + credentials.accessKeyId +
                                           "/" + scope + ", SignedHeaders=" + signedHeaders +
                                           ", Signature=" + signature);
  return output;
}

bool resolveAwsCredentials(const std::map<std::string, std::string>& env,
                           const std::string& explicitProfile, const std::string& region,
                           AwsCredentials* out, std::string* error) {
  const std::string profileName =
      !explicitProfile.empty() ? explicitProfile : envValue(env, "AWS_PROFILE");
  const bool profileRequested = !profileName.empty();
  if (!profileRequested && environmentCredentials(env, out)) return true;

  const SharedConfig shared = SharedConfig::load(env);
  const std::string targetProfile = profileRequested ? profileName : "default";
  std::vector<std::string> errors;
  if (shared.profile(targetProfile)) {
    std::set<std::string> visited;
    std::string profileError;
    std::string effectiveRegion = region;
    if (effectiveRegion.empty()) {
      const std::string profileRegionValue = profileRegion(targetProfile, shared);
      if (!profileRegionValue.empty()) effectiveRegion = profileRegionValue;
    }
    if (effectiveRegion.empty()) effectiveRegion = "us-east-1";
    if (resolveProfile(targetProfile, shared, env, effectiveRegion, visited, false, out,
                       &profileError)) {
      return true;
    }
    if (profileRequested) {
      if (error) *error = profileError;
      return false;
    }
    errors.push_back(profileError);
  } else if (profileRequested) {
    if (error) *error = "Profile " + profileName + " was not found in the shared AWS config files";
    return false;
  }

  const std::string tokenFile = envValue(env, "AWS_WEB_IDENTITY_TOKEN_FILE");
  if (!tokenFile.empty()) {
    const std::string roleArn = envValue(env, "AWS_ROLE_ARN");
    if (roleArn.empty()) {
      if (error) *error = "AWS_ROLE_ARN is required with AWS_WEB_IDENTITY_TOKEN_FILE";
      return false;
    }
    const std::string sessionName = envValue(env, "AWS_ROLE_SESSION_NAME");
    std::string token;
    readTextFile(fs::path(tokenFile), &token);
    const std::string tokenTrimmed = trim(token);
    const std::string key = "web-identity-env:" + roleArn + ":" + stsUrl(env, region) + ":" +
                            sha256Hex(tokenTrimmed);
    std::string loadError;
    if (cachedLoad(
            key,
            [&](AwsCredentials* c, std::string* e) {
              return assumeRoleWithWebIdentity(tokenFile, roleArn, sessionName, region, env, c,
                                               e);
            },
            out, &loadError)) {
      return true;
    }
    errors.push_back(loadError);
  }

  if (!envValue(env, "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI").empty() ||
      !envValue(env, "AWS_CONTAINER_CREDENTIALS_FULL_URI").empty()) {
    std::string loadError;
    if (cachedLoad(containerSourceKey(env),
                   [&](AwsCredentials* c, std::string* e) {
                     return containerCredentials(env, c, e);
                   },
                   out, &loadError)) {
      return true;
    }
    errors.push_back(loadError);
  }

  std::string loadError;
  if (cachedLoad(imdsSourceKey(env),
                 [&](AwsCredentials* c, std::string* e) {
                   return instanceMetadataCredentials(env, c, e);
                 },
                 out, &loadError)) {
    return true;
  }
  errors.push_back(loadError);

  if (errors.empty()) {
    if (error) {
      *error =
          "Amazon Bedrock requires AWS credentials. Configure an AWS profile, AWS_ACCESS_KEY_ID/"
          "AWS_SECRET_ACCESS_KEY, AWS_BEARER_TOKEN_BEDROCK, ECS credentials, web identity, or "
          "instance metadata.";
    }
  } else {
    std::string combined = "Could not load AWS credentials from any provider: ";
    for (size_t i = 0; i < errors.size(); ++i) {
      if (i > 0) combined += "; ";
      combined += errors[i];
    }
    if (error) *error = combined;
  }
  return false;
}

std::string resolveAwsProfileRegion(const std::string& profile,
                                    const std::map<std::string, std::string>& env) {
  std::string name = profile;
  if (name.empty()) name = envValue(env, "AWS_PROFILE");
  if (name.empty()) name = "default";
  const SharedConfig shared = SharedConfig::load(env);
  return profileRegion(name, shared);
}

std::string resolveAwsRegion(const std::map<std::string, std::string>& env,
                             const std::string& explicitProfile,
                             const std::string& explicitRegion) {
  if (!explicitRegion.empty()) return explicitRegion;
  std::string value = envValue(env, "AWS_REGION");
  if (!value.empty()) return value;
  value = envValue(env, "AWS_DEFAULT_REGION");
  if (!value.empty()) return value;
  return resolveAwsProfileRegion(explicitProfile, env);
}

}  // namespace pi::ai
