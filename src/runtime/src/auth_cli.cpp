#include "auth_cli.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#else
#include <conio.h>
#include <io.h>
#endif

#include <fstream>
#include <sstream>

#include "config.hpp"
#include "pi/ai/llama_cpp.hpp"
#include "pi/ai/oauth.hpp"
#include "pi/ai/types.hpp"
#include "pi/runtime/auth.hpp"

#include "pi/ai/config_value.hpp"

namespace pi::runtime::detail {

namespace {

namespace fs = std::filesystem;
using pi::ai::Json;

const char* kHelp = R"(Usage:
  pi-cpp auth login <provider> [--api-key] [--no-browser]
  pi-cpp auth logout <provider>
  pi-cpp auth print-api-key [--provider <provider>] [--model <model>]
  pi-cpp auth print-bearer-token [--provider <provider>] [--model <model>] [--min-expiry <duration>]
  pi-cpp auth check [--provider <provider>] [--model <model>] [--json] [--credentials] [--no-refresh]

Global option:
  --agent-dir <dir>       Agent directory containing auth.json (default: pi-cpp config dir)

Credentials are stored in auth.json. By default pi-cpp writes to its own
~/.config/pi-cpp/auth.json (or $PI_CPP_AGENT_DIR/auth.json).
Use --agent-dir <dir> to read and write auth.json in another directory.
)";

bool isTtyStdin() {
#ifdef _WIN32
  return _isatty(_fileno(stdin)) != 0;
#else
  return isatty(STDIN_FILENO) != 0;
#endif
}

std::string trimWhitespace(std::string value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool readInputLine(const std::string& prompt, bool secret,
                   const std::function<bool()>& isCancelled, std::string* out,
                   std::string* error) {
  if (!prompt.empty()) {
    std::cerr << prompt;
    std::cerr.flush();
  }
  std::string line;
  bool got = false;
#ifdef _WIN32
  while (true) {
    if (isCancelled && isCancelled()) {
      if (error) *error = "cancelled";
      return false;
    }
    if (!_kbhit()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    const int c = _getch();
    if (c == '\r' || c == '\n') {
      got = true;
      if (!secret && isTtyStdin()) std::cerr << "\n";
      break;
    }
    if ((c == 8 || c == 127) && !line.empty()) {
      line.pop_back();
      if (!secret && isTtyStdin()) std::cerr << "\b \b";
      continue;
    }
    if (c == 3) {
      if (error) *error = "cancelled";
      return false;
    }
    if (c >= 0) {
      line.push_back(static_cast<char>(c));
      if (!secret && isTtyStdin()) std::cerr << static_cast<char>(c);
    }
  }
#else
  bool echoDisabled = false;
  struct termios original {};
  if (secret && isTtyStdin() && tcgetattr(STDIN_FILENO, &original) == 0) {
    struct termios noEcho = original;
    noEcho.c_lflag &= static_cast<tcflag_t>(~ECHO);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &noEcho) == 0) echoDisabled = true;
  }
  while (true) {
    if (isCancelled && isCancelled()) {
      if (echoDisabled) tcsetattr(STDIN_FILENO, TCSANOW, &original);
      if (error) *error = "cancelled";
      return false;
    }
    struct pollfd descriptor;
    descriptor.fd = STDIN_FILENO;
    descriptor.events = POLLIN;
    descriptor.revents = 0;
    const int ready = ::poll(&descriptor, 1, 50);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (ready == 0) continue;
    char c = 0;
    const ssize_t count = ::read(STDIN_FILENO, &c, 1);
    if (count <= 0) {
      got = !line.empty();
      break;
    }
    if (c == '\n') {
      got = true;
      break;
    }
    if (c != '\r') line.push_back(c);
  }
  if (echoDisabled) {
    tcsetattr(STDIN_FILENO, TCSANOW, &original);
    if (!prompt.empty() && isTtyStdin()) std::cerr << "\n";
  }
#endif
  if (!got) {
    if (error) *error = "cancelled";
    return false;
  }
  if (!line.empty() && line.back() == '\r') line.pop_back();
  *out = secret ? trimWhitespace(line) : line;
  return true;
}

bool isUuid(const std::string& value) {
  if (value.size() != 36) return false;
  for (size_t i = 0; i < value.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (value[i] != '-') return false;
    } else if (!std::isxdigit(static_cast<unsigned char>(value[i]))) {
      return false;
    }
  }
  return true;
}

std::string getOrCreateDeviceId(const fs::path& settingsPath) {
  Json settings = Json::object();
  std::error_code ec;
  if (fs::is_regular_file(settingsPath, ec) && !ec) {
    std::ifstream input(settingsPath, std::ios::binary);
    std::stringstream buffer;
    buffer << input.rdbuf();
    std::string text = buffer.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
      text.erase(0, 3);
    }
    if (!text.empty()) {
      std::string parseError;
      Json parsed = Json::parse(text, &parseError);
      if (!parseError.empty() || !parsed.isObject()) {
        std::cerr << "pi-cpp: cannot read device ID from " << settingsPath.string() << ": "
                  << (parseError.empty() ? "expected object" : parseError) << "\n";
        return {};
      }
      settings = std::move(parsed);
    }
  }
  if (const Json* existing = settings.find("deviceId"); existing && existing->isString() &&
                                                              isUuid(existing->asString())) {
    return existing->asString();
  }
  const std::string generated = pi::ai::randomUuidV4();
  settings.set("deviceId", generated);
  fs::create_directories(settingsPath.parent_path(), ec);
  std::ofstream output(settingsPath, std::ios::binary | std::ios::trunc);
  if (!output) {
    std::cerr << "pi-cpp: cannot write device ID to " << settingsPath.string() << "\n";
    return {};
  }
  output << settings.dump() << "\n";
  output.close();
  return generated;
}

void openBrowser(const std::string& url) {
#ifdef _WIN32
  std::string command = "start \"\" \"" + url + "\"";
#elif defined(__APPLE__)
  std::string command = "open '" + url + "' >/dev/null 2>&1 &";
#else
  std::string command = "xdg-open '" + url + "' >/dev/null 2>&1 &";
#endif
  int ignored = std::system(command.c_str());
  (void)ignored;
}

bool parseDurationMs(const std::string& text, int64_t* out) {
  if (text.empty()) return false;
  size_t pos = 0;
  while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos]))) ++pos;
  if (pos == 0 || pos == text.size()) return false;
  int64_t amount = 0;
  try {
    amount = std::stoll(text.substr(0, pos));
  } catch (...) {
    return false;
  }
  std::string unit = text.substr(pos);
  std::transform(unit.begin(), unit.end(), unit.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  int64_t multiplier = 0;
  if (unit == "ms") multiplier = 1;
  else if (unit == "s") multiplier = 1000;
  else if (unit == "m") multiplier = 60000;
  else if (unit == "h") multiplier = 3600000;
  else return false;
  *out = amount * multiplier;
  return true;
}

bool extractAgentDir(std::vector<std::string>& args, std::string* agentDir, std::string* error) {
  std::vector<std::string> remaining;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--agent-dir") {
      if (i + 1 >= args.size()) {
        if (error) *error = "--agent-dir requires a path";
        return false;
      }
      *agentDir = args[++i];
    } else {
      remaining.push_back(args[i]);
    }
  }
  args = std::move(remaining);
  return true;
}

bool loadAuthContext(const std::string& agentDir, RuntimeConfig* config, std::string* error) {
  CliOptions options;
  options.agentDir = agentDir;
  options.cwd = fs::current_path().string();
  error->clear();
  *config = loadConfig(options, error);
  return error->empty();
}

AuthStore makeStore(const RuntimeConfig& config) {
  return AuthStore(fs::path(config.authWritePath), fs::path(config.authFallbackPath));
}

bool providerHasEnvCredential(const std::string& provider) {
  static const fs::path neverPath = fs::temp_directory_path() / "pi-cpp-auth-never-exists.json";
  AuthStore emptyStore(neverPath);
  ResolveOptions envOnly;
  envOnly.providerKnown = true;
  const ResolvedCredential resolved =
      resolveProviderCredential(provider, emptyStore, builtinOAuthFlows(), envOnly);
  return resolved.status == CredentialStatus::Ready;
}

bool storeHasEntry(const AuthStore& store, const std::string& provider) {
  std::optional<Json> entry;
  std::string error;
  if (!store.readCredential(provider, &entry, &error)) return false;
  return entry.has_value();
}

bool isCloudflareProviderId(const std::string& provider) {
  return provider == "cloudflare-workers-ai" || provider == "cloudflare-ai-gateway";
}

bool providerKnown(const RuntimeConfig& config, const AuthStore& store,
                   const std::string& provider,
                   const std::string& configuredApiKey) {
  if (isCloudflareProviderId(provider)) return true;
  if (provider == "llama.cpp") return true;
  if (provider == "amazon-bedrock") return true;
  if (provider == "google-vertex") return true;
  if (config.registry.hasProvider(provider)) return true;
  if (storeHasEntry(store, provider)) return true;
  if (builtinOAuthFlows().find(provider) != nullptr) return true;
  if (!configuredApiKey.empty()) return true;
  return providerHasEnvCredential(provider);
}

bool resolveModelProvider(const RuntimeConfig& config, const std::string& providerArg,
                          const std::string& modelArg, std::string* providerId,
                          std::string* error) {
  *providerId = trimWhitespace(providerArg);
  std::string modelId = trimWhitespace(modelArg);
  if (!modelId.empty()) {
    const size_t slash = modelId.find('/');
    if (slash != std::string::npos && providerId->empty()) {
      *providerId = modelId.substr(0, slash);
      modelId = modelId.substr(slash + 1);
    }
    if (!providerId->empty()) {
      if (const pi::ai::Model* model = config.registry.findModel(*providerId, modelId)) {
        (void)model;
        return true;
      }
      if (error) {
        *error = "Model \"" + (providerArg.empty() ? modelArg : providerArg + "/" + modelArg) +
                 "\" not found in configured models";
      }
      return false;
    }
    const pi::ai::Model* matched = nullptr;
    for (const pi::ai::Model* model : detail::availableModels(config)) {
      if (model->id == modelId) {
        matched = model;
        break;
      }
    }
    if (!matched) {
      if (error) {
        *error = "Model \"" + modelArg + "\" not found. Use --list-models to see available models.";
      }
      return false;
    }
    *providerId = matched->provider;
    return true;
  }
  if (providerId->empty()) {
    if (!config.model.provider.empty()) {
      *providerId = config.model.provider;
      return true;
    }
    if (error) *error = "Auth checks require --provider <provider> or --model <model>";
    return false;
  }
  return true;
}

int runLogin(const std::vector<std::string>& args, const std::string& agentDir,
             std::string* error) {
  bool apiKey = false;
  bool noBrowser = false;
  std::string provider;
  for (const auto& arg : args) {
    if (arg == "--api-key") apiKey = true;
    else if (arg == "--no-browser") noBrowser = true;
    else if (!arg.empty() && arg[0] == '-') {
      *error = "Unknown option " + arg;
      return 1;
    } else if (provider.empty()) {
      provider = arg;
    } else {
      *error = "Usage: pi-cpp auth login <provider> [--api-key] [--no-browser]";
      return 1;
    }
  }
  if (provider.empty()) {
    *error = "Usage: pi-cpp auth login <provider> [--api-key] [--no-browser]";
    return 1;
  }
  if (apiKey && noBrowser) {
    *error = "--no-browser only applies to account sign-in; omit it with --api-key.";
    return 1;
  }

  std::atomic<bool> cancelled{false};
  AuthLoginUi ui;
  ui.noBrowser = noBrowser;
  ui.isCancelled = []() { return false; };
  ui.info = [](const std::string& message) {
    std::cout << message << "\n";
    std::cout.flush();
  };
  ui.readInput = [&](const std::string& prompt, bool secret,
                     const std::function<bool()>& promptCancelled, std::string* value,
                     std::string* promptError) -> bool {
    auto abort = [&]() {
      return cancelled.load() || (promptCancelled && promptCancelled());
    };
    if (!readInputLine(prompt, secret, abort, value, promptError)) {
      cancelled.store(true);
      return false;
    }
    return true;
  };
  ui.oauthPrompt = [&](const OAuthPrompt& prompt, const std::function<bool()>& promptCancelled,
                       std::string* value, std::string* promptError) -> bool {
    auto abort = [&]() {
      return cancelled.load() || (promptCancelled && promptCancelled());
    };
    if (abort()) {
      if (promptError) *promptError = "Login cancelled";
      return false;
    }
    if (prompt.type == OAuthPrompt::Type::Select) {
      if (prompt.options.empty()) {
        if (promptError) *promptError = "No login methods available";
        return false;
      }
      if (prompt.options.size() == 1) {
        *value = prompt.options[0].id;
        return true;
      }
      if (!prompt.defaultOption.empty() && !noBrowser) {
        *value = prompt.defaultOption;
        return true;
      }
      if (!prompt.defaultOption.empty() && noBrowser) {
        std::vector<AuthSelectOption> others;
        for (const auto& option : prompt.options) {
          if (option.id != prompt.defaultOption) others.push_back(option);
        }
        if (others.size() == 1) {
          std::cerr << prompt.message << " " << others[0].label << "\n";
          *value = others[0].id;
          return true;
        }
      }
      std::cerr << prompt.message << "\n";
      for (size_t i = 0; i < prompt.options.size(); ++i) {
        std::cerr << "  " << (i + 1) << ". " << prompt.options[i].label;
        if (!prompt.options[i].description.empty()) {
          std::cerr << " - " << prompt.options[i].description;
        }
        std::cerr << "\n";
      }
      while (true) {
        std::string line;
        if (!readInputLine("Select 1-" + std::to_string(prompt.options.size()) + ": ", false,
                           abort, &line, promptError)) {
          cancelled.store(true);
          return false;
        }
        line = trimWhitespace(line);
        bool numeric = !line.empty() &&
                       std::all_of(line.begin(), line.end(), [](unsigned char c) {
                         return std::isdigit(c);
                       });
        if (numeric) {
          size_t index = static_cast<size_t>(std::stoul(line));
          if (index >= 1 && index <= prompt.options.size()) {
            *value = prompt.options[index - 1].id;
            return true;
          }
        } else {
          for (const auto& option : prompt.options) {
            if (option.id == line) {
              *value = option.id;
              return true;
            }
          }
        }
        std::cerr << "Enter a number from 1 to " << prompt.options.size() << ".\n";
      }
    }
    std::string text = prompt.message;
    if (!prompt.placeholder.empty()) text += " (" + prompt.placeholder + ")";
    text += ": ";
    std::string input;
    if (!readInputLine(text, prompt.type == OAuthPrompt::Type::Secret, abort, &input,
                       promptError)) {
      cancelled.store(true);
      return false;
    }
    *value = trimWhitespace(input);
    return true;
  };
  ui.notify = [&](const OAuthNotify& event) {
    switch (event.type) {
      case OAuthNotify::Type::Info:
        std::cout << event.message << "\n";
        for (const auto& link : event.links) {
          std::cout << "  " << (link.label.empty() ? "More information" : link.label) << ": "
                    << link.url << "\n";
        }
        break;
      case OAuthNotify::Type::AuthUrl:
        std::cout << "Open this URL to sign in:\n  " << event.url << "\n";
        if (!event.instructions.empty()) std::cout << event.instructions << "\n";
        if (!noBrowser) openBrowser(event.url);
        break;
      case OAuthNotify::Type::DeviceCode:
        std::cout << "Open " << event.verificationUri << " and enter code: " << event.userCode
                  << "\n";
        if (!noBrowser && event.openBrowserOnConfirm) {
          openBrowser(event.verificationUriComplete.empty() ? event.verificationUri
                                                            : event.verificationUriComplete);
        }
        std::cout << "Waiting for authentication...\n";
        break;
      case OAuthNotify::Type::Progress:
        std::cout << event.message << "\n";
        break;
    }
    std::cout.flush();
  };
  return runAuthLoginInteractive(provider, agentDir, apiKey, ui, error);
}

int runLogout(const std::vector<std::string>& args, const std::string& agentDir,
              std::string* error) {
  if (args.size() != 1 || args[0].empty() || args[0][0] == '-') {
    *error = "Usage: pi-cpp auth logout <provider>";
    return 1;
  }
  const std::string provider = args[0];
  RuntimeConfig config;
  if (!loadAuthContext(agentDir, &config, error)) return 1;
  AuthStore store = makeStore(config);
  AuthStore writeOnly(store.writePath());
  std::optional<Json> entry;
  std::string readError;
  if (!writeOnly.readCredential(provider, &entry, &readError)) {
    *error = "Could not read stored credentials: " + readError;
    return 1;
  }
  if (!entry.has_value()) {
    if (storeHasEntry(store, provider)) {
      *error = "Stored credentials for \"" + provider + "\" are in " +
               store.fallbackReadPath().string() +
               " (read-only fallback). Pass --agent-dir to manage them.";
      return 1;
    }
    std::cout << "No stored credentials for " << provider
              << ". Environment variables and models.json config are unchanged.\n";
    return 0;
  }
  bool wasOAuth = entry->isObject() && entry->stringOr("type") == "oauth";
  if (!writeOnly.removeCredential(provider, error)) return 1;
  if (wasOAuth) {
    std::cout << "Logged out of " << provider << ".\n";
  } else {
    std::cout << "Removed stored API key for " << provider
              << ". Environment variables and models.json config are unchanged.\n";
  }
  return 0;
}

int runCheckOrPrint(const std::string& kind, const std::vector<std::string>& args,
                    const std::string& agentDir, std::string* error) {
  std::string providerArg;
  std::string modelArg;
  bool json = false;
  bool credentials = false;
  bool noRefresh = false;
  int64_t minExpiryMs = 30 * 60000;
  const bool isCheck = kind == "check";
  const bool isBearer = kind == "print-bearer-token";
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--provider") {
      if (i + 1 >= args.size()) {
        *error = "--provider requires a value";
        return isCheck ? 2 : 1;
      }
      providerArg = args[++i];
    } else if (arg == "--model") {
      if (i + 1 >= args.size()) {
        *error = "--model requires a value";
        return isCheck ? 2 : 1;
      }
      modelArg = args[++i];
    } else if (arg == "--min-expiry") {
      if (!isBearer) {
        *error = "--min-expiry is only supported by print-bearer-token";
        return 1;
      }
      if (i + 1 >= args.size() || !parseDurationMs(args[i + 1], &minExpiryMs)) {
        *error = "--min-expiry must use a duration such as 30m or 1h";
        return 1;
      }
      ++i;
    } else if (arg == "--json") {
      if (!isCheck) {
        *error = "--json is only supported by auth check";
        return 1;
      }
      json = true;
    } else if (arg == "--credentials") {
      if (!isCheck) {
        *error = "--credentials is only supported by auth check";
        return 1;
      }
      credentials = true;
    } else if (arg == "--no-refresh") {
      if (!isCheck) {
        *error = "--no-refresh is only supported by auth check";
        return 1;
      }
      noRefresh = true;
    } else if (!arg.empty() && arg[0] == '-') {
      *error = "Unknown option " + arg;
      return isCheck ? 2 : 1;
    } else {
      *error = "Auth commands only accept --provider and --model";
      return isCheck ? 2 : 1;
    }
  }
  RuntimeConfig config;
  if (!loadAuthContext(agentDir, &config, error)) return isCheck ? 2 : 1;
  std::string provider;
  if (!resolveModelProvider(config, providerArg, modelArg, &provider, error)) {
    return isCheck ? 2 : 1;
  }
  AuthStore store = makeStore(config);
  std::string configuredApiKey;
  std::string configuredBaseUrl;
  if (const pi::ai::ProviderConfig* configured = config.registry.findProvider(provider)) {
    configuredApiKey = configured->apiKey;
    configuredBaseUrl = configured->baseUrl;
  }
  ResolveOptions options;
  options.providerKnown = providerKnown(config, store, provider, configuredApiKey);
  options.configuredApiKey = configuredApiKey;
  options.configuredBaseUrl = configuredBaseUrl;
  options.configuredApiKeySource = "models.json";
  options.allowRefresh = isCheck ? !noRefresh : true;
  options.minExpiryMs = isBearer ? minExpiryMs : 0;
  const ResolvedCredential resolved =
      resolveProviderCredential(provider, store, builtinOAuthFlows(), options);

  if (isCheck) {
    if (json) {
      Json out = Json::object();
      out.set("status", credentialStatusString(resolved.status));
      out.set("provider", provider);
      if (resolved.status == CredentialStatus::Ready) {
        out.set("authType", credentialTypeString(resolved.type));
      } else if (!resolved.reason.empty()) {
        out.set("reason", resolved.reason);
      }
      if (credentials && resolved.status == CredentialStatus::Ready && !resolved.value.empty()) {
        out.set("credentials", resolved.value);
      }
      std::cout << out.dump() << "\n";
    } else if (credentials && resolved.status == CredentialStatus::Ready &&
               !resolved.value.empty()) {
      std::cout << resolved.value << "\n";
    } else {
      std::cout << credentialStatusString(resolved.status) << "\n";
    }
    return resolved.status == CredentialStatus::Ready
               ? 0
               : resolved.status == CredentialStatus::NotReady ? 1 : 2;
  }

  if (!resolved.error.empty()) {
    *error = resolved.error;
    return 1;
  }
  if (resolved.status != CredentialStatus::Ready) {
    *error = resolved.reason == "provider_not_found"
                 ? "Unknown provider \"" + provider + "\""
                 : "No usable " + std::string(isBearer ? "OAuth bearer token" : "API key") +
                       " is configured";
    return 1;
  }
  if (isBearer) {
    if (resolved.type != CredentialType::OAuth) {
      *error = "Provider \"" + provider + "\" is not configured with an OAuth bearer token";
      return 1;
    }
    std::string token = resolved.value;
    if (token.empty()) {
      for (const auto& header : resolved.headers) {
        std::string name = header.first;
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "authorization" && header.second.rfind("Bearer ", 0) == 0) {
          token = header.second.substr(7);
          break;
        }
      }
    }
    if (token.empty()) {
      *error = "Provider \"" + provider + "\" has no usable OAuth bearer token";
      return 1;
    }
    std::cout << token << "\n";
    return 0;
  }
  if (resolved.type != CredentialType::ApiKey) {
    *error = "Provider \"" + provider + "\" is configured with OAuth, not an API key";
    return 1;
  }
  std::string printValue = resolved.value;
  if (pi::ai::isCommandConfigValue(printValue)) {
    std::string resolvedValue;
    std::string resolveError;
    if (!pi::ai::resolveConfigValue(printValue, resolved.env, &resolvedValue, nullptr,
                                    &resolveError, false) ||
        resolvedValue.empty()) {
      *error = "Failed to resolve API key for provider \"" + provider + "\": " +
               (resolveError.empty() ? "empty value" : resolveError);
      return 1;
    }
    printValue = resolvedValue;
  }
  std::cout << printValue << "\n";
  return 0;
}

}  // namespace

int runAuthLoginInteractive(const std::string& provider, const std::string& agentDir,
                            bool apiKey, const AuthLoginUi& ui, std::string* error) {
  auto info = [&](const std::string& message) {
    if (ui.info) ui.info(message);
  };
  auto uiCancelled = [&]() { return ui.isCancelled && ui.isCancelled(); };
  auto promptInput = [&](const std::string& prompt, bool secret, std::string* value,
                         std::string* promptError) -> bool {
    if (uiCancelled()) {
      if (promptError) *promptError = "Login cancelled";
      return false;
    }
    if (ui.readInput) {
      return ui.readInput(prompt, secret, uiCancelled, value, promptError);
    }
    if (ui.oauthPrompt) {
      OAuthPrompt oauthPrompt;
      oauthPrompt.type = secret ? OAuthPrompt::Type::Secret : OAuthPrompt::Type::Text;
      oauthPrompt.message = prompt;
      return ui.oauthPrompt(oauthPrompt, uiCancelled, value, promptError);
    }
    if (promptError) *promptError = "No login input handler configured";
    return false;
  };

  if (provider.empty()) {
    if (error) *error = "Usage: pi-cpp auth login <provider> [--api-key] [--no-browser]";
    return 1;
  }
  if (apiKey && ui.noBrowser) {
    if (error) *error = "--no-browser only applies to account sign-in; omit it with --api-key.";
    return 1;
  }
  RuntimeConfig config;
  if (!loadAuthContext(agentDir, &config, error)) return 1;
  AuthStore store = makeStore(config);
  const OAuthFlow* flow = builtinOAuthFlows().find(provider);
  if (!config.registry.hasProvider(provider) && !flow && !providerHasEnvCredential(provider) &&
      !isCloudflareProviderId(provider) && provider != "llama.cpp" &&
      provider != "amazon-bedrock" && provider != "google-vertex") {
    if (error) *error = "Unknown provider \"" + provider + "\"";
    return 1;
  }

  if (provider == "amazon-bedrock" && !apiKey) {
    std::string method;
    if (!promptInput(
            "Select Amazon Bedrock authentication method:\n"
            "  1. Bearer token\n"
            "  2. AWS profile\n"
            "  3. Existing AWS credential chain\n"
            "> ",
            false, &method, error)) {
      return 1;
    }
    method = trimWhitespace(method);
    Json credential = Json::object();
    credential.set("type", "api_key");
    if (method == "1" || method == "bearer-token" || method == "bearer") {
      std::string token;
      if (!promptInput("Enter Amazon Bedrock bearer token: ", true, &token, error)) return 1;
      token = trimWhitespace(token);
      if (token.empty()) {
        if (error) *error = "Bearer token cannot be empty";
        return 1;
      }
      credential.set("key", token);
    } else if (method == "2" || method == "aws-profile" || method == "profile") {
      std::string profile;
      if (!promptInput("Enter AWS profile name: ", false, &profile, error)) return 1;
      profile = trimWhitespace(profile);
      if (profile.empty()) {
        if (error) *error = "AWS profile name cannot be empty";
        return 1;
      }
      Json env = Json::object();
      env.set("AWS_PROFILE", profile);
      credential.set("env", std::move(env));
    } else if (method == "3" || method == "credential-chain" || method == "chain") {
      info(
          "Amazon Bedrock supports AWS profiles, IAM credentials, and role-based credentials.\n"
          "AWS credential provider chain: "
          "https://docs.aws.amazon.com/sdkref/latest/guide/standardized-credentials.html");
      std::string ignored;
      if (!promptInput("Configure AWS credentials, then press Enter to continue: ", false,
                       &ignored, error)) {
        return 1;
      }
    } else {
      if (error) *error = "Unknown Amazon Bedrock auth method: " + method;
      return 1;
    }
    std::optional<Json> stored;
    std::string storeError;
    if (!store.modifyCredential(
            provider, [&](const std::optional<Json>&) -> std::optional<Json> { return credential; },
            &stored, &storeError)) {
      if (error) *error = "Failed to save credentials: " + storeError;
      return 1;
    }
    info("Logged in to " + provider + ". Credentials saved to " + store.writePath().string());
    return 0;
  }

  if (provider == "google-vertex") {
    std::string method;
    if (!promptInput(
            "Select Google Vertex AI authentication method:\n"
            "  1. Google Cloud API key\n"
            "  2. Application Default Credentials\n"
            "  3. Service account credentials file\n"
            "> ",
            false, &method, error)) {
      return 1;
    }
    method = trimWhitespace(method);
    Json credential = Json::object();
    credential.set("type", "api_key");
    if (method == "1" || method == "api-key") {
      std::string key;
      if (!promptInput("Enter Google Cloud API key: ", true, &key, error)) return 1;
      key = trimWhitespace(key);
      if (key.empty()) {
        if (error) *error = "API key cannot be empty";
        return 1;
      }
      credential.set("key", key);
    } else if (method == "2" || method == "adc" || method == "3" ||
               method == "service-account") {
      const bool serviceAccount = method == "3" || method == "service-account";
      info(std::string(serviceAccount
                           ? "Provide a service account credentials file, project, and location.\n"
                           : "Run `gcloud auth application-default login`, then provide the project "
                             "and location.\n") +
           "Application Default Credentials: "
           "https://cloud.google.com/docs/authentication/provide-credentials-adc");
      std::string project;
      std::string location;
      if (!promptInput("Enter Google Cloud project ID: ", false, &project, error)) return 1;
      if (!promptInput("Enter Google Cloud location: ", false, &location, error)) return 1;
      project = trimWhitespace(project);
      location = trimWhitespace(location);
      if (project.empty() || location.empty()) {
        if (error) *error = "Google Cloud project ID and location cannot be empty";
        return 1;
      }
      Json env = Json::object();
      env.set("GOOGLE_CLOUD_PROJECT", project);
      env.set("GOOGLE_CLOUD_LOCATION", location);
      if (serviceAccount) {
        std::string credentialsPath;
        if (!promptInput("Enter service account credentials file path: ", false, &credentialsPath,
                         error)) {
          return 1;
        }
        credentialsPath = trimWhitespace(credentialsPath);
        if (credentialsPath.empty()) {
          if (error) *error = "Service account credentials file path cannot be empty";
          return 1;
        }
        env.set("GOOGLE_APPLICATION_CREDENTIALS", credentialsPath);
      }
      credential.set("env", std::move(env));
    } else {
      if (error) *error = "Unknown Google Vertex AI auth method: " + method;
      return 1;
    }
    std::optional<Json> stored;
    std::string storeError;
    if (!store.modifyCredential(
            provider, [&](const std::optional<Json>&) -> std::optional<Json> { return credential; },
            &stored, &storeError)) {
      if (error) *error = "Failed to save credentials: " + storeError;
      return 1;
    }
    info("Logged in to " + provider + ". Credentials saved to " + store.writePath().string());
    return 0;
  }

  if (provider == "llama.cpp") {
    std::string defaultUrl = "http://127.0.0.1:9931";
    if (const char* envUrl = std::getenv("LLAMA_BASE_URL"); envUrl && *envUrl) {
      defaultUrl = envUrl;
    }
    std::string enteredUrl;
    if (!promptInput("llama.cpp server URL [" + defaultUrl + "]: ", false, &enteredUrl, error)) {
      return 1;
    }
    enteredUrl = trimWhitespace(enteredUrl);
    if (enteredUrl.empty()) enteredUrl = defaultUrl;
    std::string normalized;
    try {
      normalized = pi::ai::normalizeLlamaServerUrl(enteredUrl);
    } catch (const std::exception& exception) {
      if (error) *error = exception.what();
      return 1;
    }
    std::string llamaKey;
    if (!promptInput("API key (optional): ", true, &llamaKey, error)) return 1;
    llamaKey = trimWhitespace(llamaKey);
    pi::ai::LlamaCatalog catalog;
    std::string checkError;
    if (!pi::ai::fetchLlamaCatalog(normalized, llamaKey, &catalog, &checkError, 15000)) {
      if (error) *error = checkError;
      return 1;
    }
    Json credential = Json::object();
    credential.set("type", "api_key");
    if (!llamaKey.empty()) credential.set("key", llamaKey);
    Json env = Json::object();
    env.set("LLAMA_BASE_URL", normalized);
    credential.set("env", std::move(env));
    std::optional<Json> stored;
    std::string storeError;
    if (!store.modifyCredential(
            provider, [&](const std::optional<Json>&) -> std::optional<Json> { return credential; },
            &stored, &storeError)) {
      if (error) *error = "Failed to save credentials: " + storeError;
      return 1;
    }
    info("Logged in to " + provider + ". Credentials saved to " + store.writePath().string());
    return 0;
  }

  if (!apiKey) {
    if (!flow || !flow->login) {
      if (error) {
        *error = "Provider \"" + provider +
                 "\" does not support account login. Use --api-key to save an API key.";
      }
      return 1;
    }
    OAuthLoginInteraction interaction;
    interaction.noBrowser = ui.noBrowser;
    if (const pi::ai::ProviderConfig* configured = config.registry.findProvider(provider)) {
      interaction.providerBaseUrl = configured->baseUrl;
    }
    interaction.isCancelled = [&]() { return uiCancelled(); };
    interaction.agentName = "Pi";
    interaction.getDeviceId = [&]() -> std::string {
      return getOrCreateDeviceId(store.writePath().parent_path() / "settings.json");
    };
    interaction.prompt = [&](const OAuthPrompt& prompt,
                             const std::function<bool()>& promptCancelled, std::string* value,
                             std::string* promptError) -> bool {
      auto abort = [&]() {
        return uiCancelled() || (promptCancelled && promptCancelled());
      };
      if (abort()) {
        if (promptError) *promptError = "Login cancelled";
        return false;
      }
      bool ok = false;
      if (ui.oauthPrompt) {
        ok = ui.oauthPrompt(prompt, abort, value, promptError);
      } else {
        if (prompt.type == OAuthPrompt::Type::Select) {
          if (prompt.options.empty()) {
            if (promptError) *promptError = "No login methods available";
            return false;
          }
          if (prompt.options.size() == 1) {
            *value = prompt.options[0].id;
            ok = true;
          } else if (!prompt.defaultOption.empty()) {
            *value = prompt.defaultOption;
            ok = true;
          } else {
            std::string line;
            if (!promptInput(prompt.message, false, &line, promptError)) return false;
            line = trimWhitespace(line);
            for (const auto& option : prompt.options) {
              if (option.id == line) {
                *value = option.id;
                ok = true;
                break;
              }
            }
            if (!ok) {
              if (promptError) *promptError = "Invalid login method selection";
            }
          }
        } else {
          std::string text = prompt.message;
          if (!prompt.placeholder.empty()) text += " (" + prompt.placeholder + ")";
          text += ": ";
          std::string entered;
          if (!promptInput(text, prompt.type == OAuthPrompt::Type::Secret, &entered,
                           promptError)) {
            return false;
          }
          *value = trimWhitespace(entered);
          ok = true;
        }
      }
      return ok;
    };
    interaction.notify = [&](const OAuthNotify& event) {
      if (ui.notify) ui.notify(event);
    };
    Json credential;
    std::string flowError;
    if (!flow->login(interaction, &credential, &flowError)) {
      if (error) *error = flowError.empty() ? "Login cancelled" : flowError;
      return 1;
    }
    std::string parseError;
    auto parsed = pi::ai::Credential::fromJson(credential, &parseError);
    if (!parsed || !parsed->isOAuth()) {
      if (error) {
        *error = "OAuth login returned an invalid credential" +
                 (parseError.empty() ? std::string() : ": " + parseError);
      }
      return 1;
    }
    std::optional<Json> stored;
    std::string storeError;
    if (!store.modifyCredential(
            provider, [&](const std::optional<Json>&) -> std::optional<Json> { return credential; },
            &stored, &storeError)) {
      if (error) *error = "Failed to save credentials: " + storeError;
      return 1;
    }
    info("Logged in to " + provider + ". Credentials saved to " + store.writePath().string());
    return 0;
  }

  std::string key;
  if (!promptInput("Enter API key for " + provider + ": ", true, &key, error)) return 1;
  if (key.empty()) {
    if (error) *error = "API key cannot be empty";
    return 1;
  }
  Json credential = Json::object();
  credential.set("type", "api_key");
  credential.set("key", key);
  if (isCloudflareProviderId(provider)) {
    std::string accountId;
    if (!promptInput("Enter Cloudflare account ID: ", false, &accountId, error)) return 1;
    accountId = trimWhitespace(accountId);
    if (accountId.empty()) {
      if (error) *error = "Cloudflare account ID cannot be empty";
      return 1;
    }
    Json env = Json::object();
    env.set("CLOUDFLARE_ACCOUNT_ID", accountId);
    if (provider == "cloudflare-ai-gateway") {
      std::string gatewayId;
      if (!promptInput("Enter Cloudflare AI Gateway ID: ", false, &gatewayId, error)) return 1;
      gatewayId = trimWhitespace(gatewayId);
      if (gatewayId.empty()) {
        if (error) *error = "Cloudflare AI Gateway ID cannot be empty";
        return 1;
      }
      env.set("CLOUDFLARE_GATEWAY_ID", gatewayId);
    }
    credential.set("env", std::move(env));
  }
  std::optional<Json> stored;
  std::string storeError;
  if (!store.modifyCredential(
          provider, [&](const std::optional<Json>&) -> std::optional<Json> { return credential; },
          &stored, &storeError)) {
    if (error) *error = "Failed to save credentials: " + storeError;
    return 1;
  }
  info("Saved API key for " + provider + ". Credentials saved to " + store.writePath().string());
  return 0;
}

std::vector<std::string> authLoginProviders(const std::string& agentDir, std::string* error) {
  RuntimeConfig config;
  if (!loadAuthContext(agentDir, &config, error)) return {};
  std::set<std::string> ids;
  for (const auto& id : config.registry.providerIds()) ids.insert(id);
  for (const auto& id : builtinOAuthFlows().providerIds()) ids.insert(id);
  for (const char* extra : {"amazon-bedrock", "google-vertex", "llama.cpp",
                            "cloudflare-workers-ai", "cloudflare-ai-gateway"}) {
    ids.insert(extra);
  }
  return std::vector<std::string>(ids.begin(), ids.end());
}

void openAuthBrowser(const std::string& url) { openBrowser(url); }

int runAuthCli(int argc, char** argv) {
  std::vector<std::string> args;
  for (int i = 2; i < argc; ++i) args.emplace_back(argv[i]);
  std::string agentDir;
  std::string error;
  if (!extractAgentDir(args, &agentDir, &error)) {
    std::cerr << "Error: " << error << "\n";
    return 1;
  }
  if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
    std::cout << kHelp;
    return 0;
  }
  const std::string kind = args[0];
  std::vector<std::string> rest(args.begin() + 1, args.end());
  if (kind == "login") {
    const int code = runLogin(rest, agentDir, &error);
    if (!error.empty()) std::cerr << "Error: " << error << "\n";
    return code;
  }
  if (kind == "logout") {
    const int code = runLogout(rest, agentDir, &error);
    if (!error.empty()) std::cerr << "Error: " << error << "\n";
    return code;
  }
  if (kind == "check" || kind == "print-api-key" || kind == "print-bearer-token") {
    int code = runCheckOrPrint(kind, rest, agentDir, &error);
    if (!error.empty()) std::cerr << "Error: " << error << "\n";
    return code;
  }
  std::cerr << "Error: Unknown auth command \"" << kind
            << "\". Use \"pi-cpp auth --help\".\n";
  return 1;
}

}  // namespace pi::runtime::detail
