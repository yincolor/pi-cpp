#include "pi/ai/oauth.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>

#include <asio.hpp>

#include "pi/ai/http.hpp"
#include "pi/ai/sha256.hpp"

namespace pi::ai {

namespace {

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string percentEncode(const std::string& value) {
  static const char* digits = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : value) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('+');
    } else {
      out.push_back('%');
      out.push_back(digits[c >> 4]);
      out.push_back(digits[c & 0x0f]);
    }
  }
  return out;
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string percentDecode(const std::string& value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    char c = value[i];
    if (c == '+') {
      out.push_back(' ');
    } else if (c == '%' && i + 2 < value.size()) {
      int hi = hexValue(value[i + 1]);
      int lo = hexValue(value[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
      } else {
        out.push_back(c);
      }
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::map<std::string, std::string> parseQuery(const std::string& query) {
  std::map<std::string, std::string> out;
  size_t start = 0;
  while (start <= query.size()) {
    size_t amp = query.find('&', start);
    std::string part = amp == std::string::npos ? query.substr(start)
                                                : query.substr(start, amp - start);
    if (!part.empty()) {
      size_t eq = part.find('=');
      std::string key = percentDecode(eq == std::string::npos ? part : part.substr(0, eq));
      std::string value = eq == std::string::npos ? std::string() : percentDecode(part.substr(eq + 1));
      if (!key.empty()) out[key] = value;
    }
    if (amp == std::string::npos) break;
    start = amp + 1;
  }
  return out;
}

std::string oauthPage(const std::string& title, const std::string& message, bool success) {
  const char* color = success ? "#1b7f3a" : "#b42318";
  std::ostringstream out;
  out << "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>" << title
      << "</title><style>body{font-family:system-ui,sans-serif;max-width:640px;margin:60px auto;"
         "padding:0 20px;color:#222}h1{color:"
      << color << "}</style></head><body><h1>" << title << "</h1><p>" << message
      << "</p></body></html>";
  return out.str();
}

std::string escapeHtml(const std::string& value) {
  std::string out;
  for (char c : value) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

bool sleepInterruptible(std::chrono::milliseconds duration,
                        const std::function<bool()>& isCancelled) {
  const auto deadline = std::chrono::steady_clock::now() + duration;
  while (true) {
    if (isCancelled && isCancelled()) return false;
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return true;
    const auto slice = std::min(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now),
                                std::chrono::milliseconds(25));
    std::this_thread::sleep_for(std::max(slice, std::chrono::milliseconds(1)));
  }
}

std::string tokenRequestErrorMessage(const HttpResult& result, const Json& json) {
  std::string detail;
  if (json.isObject()) {
    const std::string error = json.stringOr("error");
    const std::string description =
        json.stringOr("error_description", json.stringOr("message"));
    if (!error.empty() && !description.empty()) detail = error + ": " + description;
    else if (!error.empty()) detail = error;
    else detail = description;
  }
  if (detail.empty()) detail = result.body.substr(0, std::min<size_t>(result.body.size(), 500));
  if (detail.empty()) detail = result.error;
  std::string message = "OAuth token request failed (HTTP " + std::to_string(result.status) + ")";
  if (!detail.empty()) message += ": " + detail;
  return message;
}

}  // namespace

// ---------------------------------------------------------------------------
// Credential
// ---------------------------------------------------------------------------

bool Credential::isExpired(int64_t nowMsValue, int64_t marginMs) const {
  if (!isOAuth()) return false;
  if (expires <= 0) return true;
  return expires <= nowMsValue + marginMs;
}

std::optional<Credential> Credential::fromJson(const Json& json, std::string* error) {
  if (!json.isObject()) {
    if (error) *error = "credential must be an object";
    return std::nullopt;
  }
  Credential credential;
  credential.type = json.stringOr("type");
  if (credential.type.empty()) {
    if (error) *error = "credential missing type";
    return std::nullopt;
  }
  if (credential.isApiKey()) {
    if (const Json* key = json.find("key"); key && key->isString()) credential.key = key->asString();
    if (const Json* env = json.find("env"); env && env->isObject()) {
      for (const auto& kv : env->asObject()) {
        if (kv.second.isString()) credential.env[kv.first] = kv.second.asString();
      }
    }
  } else if (credential.isOAuth()) {
    const Json* access = json.find("access");
    const Json* refresh = json.find("refresh");
    const Json* expires = json.find("expires");
    if (!access || !access->isString() || access->asString().empty()) {
      if (error) *error = "OAuth credential missing access token";
      return std::nullopt;
    }
    credential.access = access->asString();
    if (refresh && refresh->isString()) credential.refresh = refresh->asString();
    if (expires && expires->isNumber()) credential.expires = static_cast<int64_t>(expires->asDouble());
  } else {
    if (error) *error = "unsupported credential type '" + credential.type + "'";
    return std::nullopt;
  }
  for (const auto& kv : json.asObject()) {
    const std::string& key = kv.first;
    if (key == "type") continue;
    if (credential.isApiKey() && (key == "key" || key == "env")) continue;
    if (credential.isOAuth() && (key == "access" || key == "refresh" || key == "expires")) continue;
    credential.extra.set(key, kv.second);
  }
  return credential;
}

Json Credential::toJson() const {
  Json json = Json::object();
  json.set("type", type);
  if (isApiKey()) {
    if (!key.empty() || !extra.has("key")) json.set("key", key);
    if (!env.empty()) {
      Json envJson = Json::object();
      for (const auto& kv : env) envJson.set(kv.first, kv.second);
      json.set("env", std::move(envJson));
    }
  } else if (isOAuth()) {
    json.set("access", access);
    json.set("refresh", refresh);
    json.set("expires", expires);
  }
  if (extra.isObject()) {
    for (const auto& kv : extra.asObject()) {
      if (!json.has(kv.first)) json.set(kv.first, kv.second);
    }
  }
  return json;
}

// ---------------------------------------------------------------------------
// PKCE / encoding
// ---------------------------------------------------------------------------

std::string base64UrlEncode(const uint8_t* data, size_t size) {
  static const char* alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  size_t i = 0;
  while (i + 2 < size) {
    const uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                            (static_cast<uint32_t>(data[i + 1]) << 8) | data[i + 2];
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    out.push_back(alphabet[(triple >> 6) & 0x3f]);
    out.push_back(alphabet[triple & 0x3f]);
    i += 3;
  }
  if (i < size) {
    uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < size) triple |= static_cast<uint32_t>(data[i + 1]) << 8;
    out.push_back(alphabet[(triple >> 18) & 0x3f]);
    out.push_back(alphabet[(triple >> 12) & 0x3f]);
    if (i + 1 < size) out.push_back(alphabet[(triple >> 6) & 0x3f]);
  }
  return out;
}

std::string base64UrlEncode(const std::string& data) {
  return base64UrlEncode(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

std::string randomBase64Url(size_t bytes) {
  std::vector<uint8_t> data(bytes);
  std::random_device device;
  for (size_t i = 0; i < bytes; ++i) data[i] = static_cast<uint8_t>(device() & 0xff);
  return base64UrlEncode(data.data(), data.size());
}

bool base64UrlDecode(const std::string& input, std::vector<uint8_t>* out) {
  out->clear();
  uint32_t accumulated = 0;
  uint32_t bits = 0;
  for (char c : input) {
    if (std::isspace(static_cast<unsigned char>(c))) continue;
    if (c == '=') break;
    int value = -1;
    if (c >= 'A' && c <= 'Z') value = c - 'A';
    else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
    else if (c >= '0' && c <= '9') value = c - '0' + 52;
    else if (c == '-' || c == '+') value = 62;
    else if (c == '_' || c == '/') value = 63;
    else return false;
    accumulated = (accumulated << 6) | static_cast<uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back(static_cast<uint8_t>((accumulated >> bits) & 0xffu));
      accumulated &= (1u << bits) - 1u;
    }
  }
  return true;
}

std::string randomUuidV4() {
  unsigned char bytes[16];
  std::random_device device;
  for (int i = 0; i < 16; ++i) bytes[i] = static_cast<unsigned char>(device() & 0xff);
  bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0f) | 0x40);
  bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3f) | 0x80);
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6],
                bytes[7], bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13],
                bytes[14], bytes[15]);
  return std::string(buffer);
}

PkcePair generatePkce() {
  PkcePair pair;
  pair.verifier = randomBase64Url(32);
  auto digest = sha256(reinterpret_cast<const uint8_t*>(pair.verifier.data()), pair.verifier.size());
  pair.challenge = base64UrlEncode(digest.data(), digest.size());
  return pair;
}

std::string formUrlEncode(const std::vector<std::pair<std::string, std::string>>& values) {
  std::string out;
  for (const auto& kv : values) {
    if (!out.empty()) out.push_back('&');
    out += percentEncode(kv.first) + "=" + percentEncode(kv.second);
  }
  return out;
}

// ---------------------------------------------------------------------------
// Token endpoint
// ---------------------------------------------------------------------------

bool requestOAuthToken(const OAuthTokenRequestOptions& options, OAuthTokens* out,
                       std::string* error) {
  PreparedRequest request;
  request.url = options.tokenUrl;
  request.headers = options.headers;
  bool hasAccept = false;
  bool hasContentType = false;
  for (const auto& header : request.headers) {
    std::string lower = header.first;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "accept") hasAccept = true;
    if (lower == "content-type") hasContentType = true;
  }
  if (!hasAccept) request.headers.emplace_back("Accept", "application/json");
  if (!hasContentType) request.headers.emplace_back("Content-Type", "application/x-www-form-urlencoded");
  request.body = formUrlEncode(options.form);

  HttpClient client;
  HttpOptions httpOptions;
  httpOptions.timeoutMs = options.timeoutMs;
  httpOptions.connectTimeoutMs = std::min<long>(options.timeoutMs, 15000);
  httpOptions.isCancelled = options.isCancelled;
  HttpResult result = client.post(request, httpOptions);
  if (!result.error.empty()) {
    if (error) *error = result.error == "aborted" ? "OAuth request cancelled"
                                                   : "OAuth token request failed: " + result.error;
    return false;
  }
  std::string parseError;
  Json json = Json::parse(result.body, &parseError);
  if (result.status < 200 || result.status >= 300) {
    if (error) {
      *error = tokenRequestErrorMessage(result, parseError.empty() ? json : Json::object());
    }
    return false;
  }
  if (!parseError.empty() || !json.isObject()) {
    if (error) *error = "OAuth token endpoint returned invalid JSON: " +
                        (parseError.empty() ? std::string("expected object") : parseError);
    return false;
  }
  const Json* access = json.find("access_token");
  if (!access || !access->isString() || access->asString().empty()) {
    if (error) *error = "OAuth token response missing access_token";
    return false;
  }
  const Json* expiresIn = json.find("expires_in");
  if (!expiresIn || !expiresIn->isNumber() || expiresIn->asDouble() <= 0) {
    if (error) *error = "OAuth token response missing valid expires_in";
    return false;
  }
  OAuthTokens tokens;
  tokens.access = access->asString();
  if (const Json* refresh = json.find("refresh_token"); refresh && refresh->isString()) {
    tokens.refresh = refresh->asString();
  }
  tokens.expiresAt = nowMs() + static_cast<int64_t>(expiresIn->asDouble() * 1000.0) -
                     options.expiryMarginMs;
  tokens.raw = json;
  if (out) *out = std::move(tokens);
  return true;
}

bool refreshOAuthToken(const std::string& tokenUrl, const std::string& refreshToken,
                       const std::string& clientId, const std::string& clientSecret,
                       const std::vector<std::pair<std::string, std::string>>& extraForm,
                       int64_t expiryMarginMs, OAuthTokens* out, std::string* error,
                       const std::function<bool()>& isCancelled) {
  OAuthTokenRequestOptions options;
  options.tokenUrl = tokenUrl;
  options.expiryMarginMs = expiryMarginMs;
  options.isCancelled = isCancelled;
  options.form.emplace_back("grant_type", "refresh_token");
  options.form.emplace_back("refresh_token", refreshToken);
  if (!clientId.empty()) options.form.emplace_back("client_id", clientId);
  if (!clientSecret.empty()) options.form.emplace_back("client_secret", clientSecret);
  for (const auto& kv : extraForm) options.form.push_back(kv);
  return requestOAuthToken(options, out, error);
}

// ---------------------------------------------------------------------------
// Callback server
// ---------------------------------------------------------------------------

struct OAuthCallbackServer::Impl {
  OAuthCallbackOptions options;
  asio::io_context io;
  asio::ip::tcp::acceptor acceptor{io};
  std::thread thread;
  std::mutex mutex;
  std::condition_variable cv;
  bool done = false;
  bool success = false;
  bool stopping = false;
  std::string code;
  std::string error;
  std::map<std::string, std::string> callbackParams;
  std::string redirectUri;
  std::string callbackPath;

  explicit Impl(OAuthCallbackOptions value) : options(std::move(value)) {
    if (options.path.empty() || options.path[0] != '/') options.path = "/" + options.path;
    if (options.redirectHost.empty()) options.redirectHost = options.host;
  }

  void finish(bool ok, const std::string& value, const std::string& failure) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (done) return;
      done = true;
      success = ok;
      if (ok) code = value;
      else error = failure;
    }
    cv.notify_all();
    asio::post(io, [this]() {
      std::error_code ec;
      acceptor.close(ec);
      io.stop();
    });
  }

  void sendResponse(asio::ip::tcp::socket& socket, int status, const std::string& statusText,
                    const std::string& body) {
    std::ostringstream response;
    response << "HTTP/1.1 " << status << " " << statusText << "\r\n"
             << "Content-Type: text/html; charset=utf-8\r\n"
             << "Cache-Control: no-store\r\n"
             << "Content-Length: " << body.size() << "\r\n"
             << "Connection: close\r\n\r\n"
             << body;
    std::error_code ec;
    asio::write(socket, asio::buffer(response.str()), ec);
    asio::error_code closeEc;
    socket.shutdown(asio::ip::tcp::socket::shutdown_both, closeEc);
    socket.close(closeEc);
  }

  void handleConnection(std::shared_ptr<asio::ip::tcp::socket> socket) {
    auto request = std::make_shared<std::string>();
    asio::async_read_until(
        *socket, asio::dynamic_buffer(*request), "\r\n\r\n",
        [this, socket, request](const asio::error_code& ec, size_t) {
          if (ec) {
            socket->close();
            return;
          }
          const size_t lineEnd = request->find("\r\n");
          const std::string line = lineEnd == std::string::npos ? std::string()
                                                                  : request->substr(0, lineEnd);
          const size_t firstSpace = line.find(' ');
          const size_t secondSpace =
              firstSpace == std::string::npos ? std::string::npos : line.find(' ', firstSpace + 1);
          const std::string method = firstSpace == std::string::npos ? std::string()
                                                                     : line.substr(0, firstSpace);
          const std::string target =
              firstSpace == std::string::npos
                  ? std::string()
                  : line.substr(firstSpace + 1,
                                secondSpace == std::string::npos
                                    ? std::string::npos
                                    : secondSpace - firstSpace - 1);
          if (method != "GET") {
            sendResponse(*socket, 405, "Method Not Allowed",
                         oauthPage("Method not allowed", "Use the browser link to sign in.", false));
            startAccept();
            return;
          }
          const size_t question = target.find('?');
          const std::string path = question == std::string::npos ? target : target.substr(0, question);
          const std::string query = question == std::string::npos ? std::string() : target.substr(question + 1);
          if (path != options.path) {
            sendResponse(*socket, 404, "Not Found",
                         oauthPage("Callback route not found", "Return to the terminal and try again.", false));
            startAccept();
            return;
          }
          const auto params = parseQuery(query);
          const auto stateIt = params.find("state");
          if (!options.state.empty() &&
              (stateIt == params.end() || stateIt->second != options.state)) {
            sendResponse(*socket, 400, "Bad Request",
                         oauthPage("State mismatch", "The sign-in response did not match this request.", false));
            startAccept();
            return;
          }
          const auto errorIt = params.find("error");
          if (errorIt != params.end() && !errorIt->second.empty()) {
            std::string description = errorIt->second;
            const auto descriptionIt = params.find("error_description");
            if (descriptionIt != params.end() && !descriptionIt->second.empty()) {
              description = descriptionIt->second;
            }
            sendResponse(*socket, 400, "Bad Request",
                         oauthPage(options.providerName + " authorization failed",
                                   escapeHtml(description), false));
            finish(false, "", options.providerName + " authorization failed: " + description);
            return;
          }
          const auto codeIt = params.find("code");
          if (codeIt == params.end() || codeIt->second.empty()) {
            sendResponse(*socket, 400, "Bad Request",
                         oauthPage("Missing authorization code",
                                   "The callback did not include an authorization code.", false));
            startAccept();
            return;
          }
          sendResponse(*socket, 200, "OK",
                       oauthPage("Signed in to " + options.providerName,
                                 "You may now close this page.", true));
          {
            std::lock_guard<std::mutex> lock(mutex);
            callbackParams = params;
          }
          finish(true, codeIt->second, "");
        });
  }

  void startAccept() {
    if (stopping) return;
    auto socket = std::make_shared<asio::ip::tcp::socket>(io);
    acceptor.async_accept(*socket, [this, socket](const asio::error_code& ec) {
      if (ec) {
        if (!stopping) {
          std::error_code ignored;
          // Listener closed while still waiting: let wait() report closure below.
        }
        return;
      }
      handleConnection(socket);
    });
  }

  bool start(std::string* failure) {
    try {
      asio::ip::tcp::endpoint endpoint;
      if (options.host == "localhost") {
        endpoint = asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"),
                                           static_cast<unsigned short>(options.port));
      } else {
        auto addresses = asio::ip::make_address(options.host);
        endpoint = asio::ip::tcp::endpoint(addresses,
                                           static_cast<unsigned short>(options.port));
      }
      acceptor.open(endpoint.protocol());
      acceptor.set_option(asio::ip::tcp::acceptor::reuse_address(true));
      acceptor.bind(endpoint);
      acceptor.listen(asio::socket_base::max_listen_connections);
      const auto local = acceptor.local_endpoint();
      const unsigned short port = local.port();
      const std::string host = options.redirectHost;
      redirectUri = "http://" + (host.find(':') != std::string::npos ? "[" + host + "]" : host) +
                    ":" + std::to_string(port) + options.path;
      startAccept();
      thread = std::thread([this]() {
        try {
          io.run();
        } catch (...) {
        }
      });
      return true;
    } catch (const std::exception& error) {
      if (failure) *failure = error.what();
      return false;
    }
  }
};

OAuthCallbackServer::OAuthCallbackServer(OAuthCallbackOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

OAuthCallbackServer::~OAuthCallbackServer() {
  close();
  if (impl_->thread.joinable()) impl_->thread.join();
}

bool OAuthCallbackServer::start(std::string* error) { return impl_->start(error); }

std::string OAuthCallbackServer::redirectUri() const { return impl_->redirectUri; }

std::map<std::string, std::string> OAuthCallbackServer::callbackParams() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->callbackParams;
}

bool OAuthCallbackServer::waitForCode(std::string* code, std::string* error) {
  std::unique_lock<std::mutex> lock(impl_->mutex);
  if (!impl_->cv.wait_for(lock, std::chrono::milliseconds(impl_->options.timeoutMs),
                          [&]() { return impl_->done; })) {
    lock.unlock();
    {
      std::lock_guard<std::mutex> guard(impl_->mutex);
      if (!impl_->done) {
        impl_->done = true;
        impl_->success = false;
        impl_->error = impl_->options.providerName + " sign-in timed out";
      }
    }
    impl_->cv.notify_all();
    asio::post(impl_->io, [this]() {
      std::error_code ec;
      impl_->stopping = true;
      impl_->acceptor.close(ec);
      impl_->io.stop();
    });
    lock.lock();
  }
  if (impl_->success) {
    if (code) *code = impl_->code;
    return true;
  }
  if (error) *error = impl_->error;
  return false;
}

void OAuthCallbackServer::cancel() {
  impl_->finish(false, "", "Login cancelled");
}

void OAuthCallbackServer::close() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->stopping = true;
    if (!impl_->done) {
      impl_->done = true;
      impl_->success = false;
      impl_->error = "OAuth callback server closed";
    }
  }
  impl_->cv.notify_all();
  asio::post(impl_->io, [this]() {
    std::error_code ec;
    impl_->acceptor.close(ec);
    impl_->io.stop();
  });
  if (impl_->thread.joinable() && std::this_thread::get_id() != impl_->thread.get_id()) {
    impl_->thread.join();
  }
}

bool oauthRedirectParams(const std::string& address,
                         std::map<std::string, std::string>* params, std::string* error) {
  std::string input = address;
  size_t begin = 0;
  while (begin < input.size() && std::isspace(static_cast<unsigned char>(input[begin]))) ++begin;
  size_t end = input.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(input[end - 1]))) --end;
  input = input.substr(begin, end - begin);
  const size_t scheme = input.find("://");
  if (scheme == std::string::npos) {
    if (error) *error = "Paste the full callback URL from the browser";
    return false;
  }
  const size_t queryStart = input.find('?', scheme + 3);
  if (queryStart == std::string::npos) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  std::string query = input.substr(queryStart + 1);
  const size_t fragment = query.find('#');
  if (fragment != std::string::npos) query = query.substr(0, fragment);
  if (params) *params = parseQuery(query);
  return true;
}

bool authorizationCodeFromRedirect(const std::string& address, const std::string& providerName,
                                   const std::string& expectedState, std::string* code,
                                   std::string* error) {
  std::map<std::string, std::string> params;
  if (!oauthRedirectParams(address, &params, error)) return false;
  if (!expectedState.empty()) {
    const auto stateIt = params.find("state");
    if (stateIt == params.end() || stateIt->second != expectedState) {
      if (error) *error = "State mismatch";
      return false;
    }
  }
  const auto errorIt = params.find("error");
  if (errorIt != params.end() && !errorIt->second.empty()) {
    std::string description = errorIt->second;
    const auto descriptionIt = params.find("error_description");
    if (descriptionIt != params.end() && !descriptionIt->second.empty()) {
      description = descriptionIt->second;
    }
    if (error) *error = providerName + " authorization failed: " + description;
    return false;
  }
  const auto codeIt = params.find("code");
  if (codeIt == params.end() || codeIt->second.empty()) {
    if (error) *error = "Missing authorization code";
    return false;
  }
  if (code) *code = codeIt->second;
  return true;
}

// ---------------------------------------------------------------------------
// Device code polling
// ---------------------------------------------------------------------------

bool pollOAuthDeviceCode(const std::function<OAuthDevicePollResult()>& poll,
                         const OAuthDevicePollOptions& options, std::string* outValue,
                         std::string* error) {
  auto cancelled = [&]() { return options.isCancelled && options.isCancelled(); };
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(std::max(0, options.expiresInMs));
  int intervalMs = std::max(0, options.intervalMs);
  int slowDownCount = 0;
  if (options.waitBeforeFirstPoll) {
    if (!sleepInterruptible(std::chrono::milliseconds(intervalMs), cancelled)) {
      if (error) *error = "Login cancelled";
      return false;
    }
  }
  while (std::chrono::steady_clock::now() < deadline) {
    if (cancelled()) {
      if (error) *error = "Login cancelled";
      return false;
    }
    OAuthDevicePollResult result = poll();
    if (result.status == OAuthDevicePollResult::Status::Complete) {
      if (outValue) *outValue = result.value;
      return true;
    }
    if (result.status == OAuthDevicePollResult::Status::Failed) {
      if (error) *error = result.error.empty() ? "Device flow failed" : result.error;
      return false;
    }
    if (result.status == OAuthDevicePollResult::Status::SlowDown) {
      ++slowDownCount;
      if (result.intervalSeconds && *result.intervalSeconds > 0) {
        intervalMs = std::max(0, *result.intervalSeconds * 1000);
      } else {
        intervalMs += 5000;
      }
    }
    const auto remaining = deadline - std::chrono::steady_clock::now();
    if (remaining <= std::chrono::milliseconds(0)) break;
    const auto wait = std::min(std::chrono::duration_cast<std::chrono::milliseconds>(remaining),
                               std::chrono::milliseconds(intervalMs));
    if (!sleepInterruptible(wait, cancelled)) {
      if (error) *error = "Login cancelled";
      return false;
    }
  }
  if (error) {
    *error = slowDownCount > 0 ? "Device flow timed out after slow_down; check system clock"
                               : "Device flow timed out";
  }
  return false;
}

}  // namespace pi::ai
