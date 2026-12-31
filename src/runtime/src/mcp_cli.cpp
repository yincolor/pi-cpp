#include "mcp_cli.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#else
#include <conio.h>
#include <io.h>
#endif

#include "mcp_oauth.hpp"
#include "mcp.hpp"
#include "pi/runtime/trust.hpp"
#include "pi/ai/config_value.hpp"
#include "pi/ai/json.hpp"

namespace pi::runtime::detail {

namespace {

namespace fs = std::filesystem;
using pi::ai::Json;

std::string getenvString(const char* name) {
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

fs::path homeDir() {
  std::string home = getenvString("HOME");
  if (home.empty()) home = getenvString("USERPROFILE");
  return fs::path(home);
}

fs::path defaultPiAgentDir() {
  std::string override = getenvString("PI_CODING_AGENT_DIR");
  if (!override.empty()) return fs::path(override);
  const fs::path home = homeDir();
  if (home.empty()) return fs::path(".pi/agent");
  return home / ".pi" / "agent";
}

fs::path defaultPiCppDir() {
  std::string override = getenvString("PI_CPP_AGENT_DIR");
  if (!override.empty()) return fs::path(override);
#ifdef _WIN32
  std::string appData = getenvString("APPDATA");
  if (!appData.empty()) return fs::path(appData) / ".pi-cpp";
#elif defined(__APPLE__)
  const fs::path home = homeDir();
  if (!home.empty()) return home / "Library" / "Application Support" / "pi-cpp";
#else
  std::string xdg = getenvString("XDG_CONFIG_HOME");
  if (!xdg.empty()) return fs::path(xdg) / "pi-cpp";
  const fs::path home = homeDir();
  if (!home.empty()) return home / ".config" / ".pi-cpp";
#endif
  return fs::path(".pi-cpp");
}

bool isTtyStdin() {
#ifdef _WIN32
  return _isatty(_fileno(stdin)) != 0;
#else
  return isatty(STDIN_FILENO) != 0;
#endif
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

bool readLineInteractive(const std::string& prompt, const std::function<bool()>& isCancelled,
                         std::string* out, std::string* error) {
  if (!isTtyStdin()) {
    if (!prompt.empty()) {
      std::cerr << prompt;
      std::cerr.flush();
    }
    std::string line;
    if (!std::getline(std::cin, line)) {
      if (error) *error = "cancelled";
      return false;
    }
    *out = line;
    return true;
  }
#ifdef _WIN32
  if (!prompt.empty()) {
    std::cout << prompt;
    std::cout.flush();
  }
  std::string line;
  while (true) {
    if (isCancelled && isCancelled()) {
      if (error) *error = "cancelled";
      return false;
    }
    if (_kbhit()) {
      int c = _getch();
      if (c == '\r') {
        std::cout << "\n";
        break;
      }
      if (c == '\b') {
        if (!line.empty()) line.pop_back();
      } else if (c >= 32) {
        line.push_back(static_cast<char>(c));
      }
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
  *out = line;
  return true;
#else
  if (!prompt.empty()) {
    std::cout << prompt;
    std::cout.flush();
  }
  std::string line;
  while (true) {
    if (isCancelled && isCancelled()) {
      if (error) *error = "cancelled";
      return false;
    }
    struct pollfd descriptor;
    descriptor.fd = STDIN_FILENO;
    descriptor.events = POLLIN;
    descriptor.revents = 0;
    const int ready = ::poll(&descriptor, 1, 50);
    if (ready <= 0) continue;
    char c = 0;
    const ssize_t count = ::read(STDIN_FILENO, &c, 1);
    if (count <= 0) {
      if (line.empty()) {
        if (error) *error = "cancelled";
        return false;
      }
      break;
    }
    if (c == '\n') break;
    if (c == '\r') continue;
    if (c == 127 || c == 8) {
      if (!line.empty()) line.pop_back();
      continue;
    }
    line.push_back(c);
  }
  std::cout << "\n";
  *out = line;
  return true;
#endif
}

void openBrowser(const std::string& url) {
#ifdef _WIN32
  std::string command = "cmd /c start \"\" \"" + url + "\"";
#elif defined(__APPLE__)
  std::string command = "open \"" + url + "\" >/dev/null 2>&1 &";
#else
  std::string command = "xdg-open \"" + url + "\" >/dev/null 2>&1 &";
#endif
  if (std::system(command.c_str()) != 0) {
    // Ignore; the URL is printed for manual opening.
  }
}

bool loadJsonFile(const fs::path& path, Json* out, std::string* error) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    *out = Json::object();
    return true;
  }
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    if (error) *error = "cannot open " + path.string();
    return false;
  }
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  std::string text = buffer.str();
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) text.erase(0, 3);
  std::string parseError;
  Json parsed = Json::parse(text, &parseError);
  if (!parseError.empty() || !parsed.isObject()) {
    if (error) *error = "invalid " + path.string() + ": " +
                        (parseError.empty() ? "expected object" : parseError);
    return false;
  }
  *out = std::move(parsed);
  return true;
}

void loadMcpEntries(const fs::path& path, std::map<std::string, Json>& entries,
                    std::string* error) {
  Json root;
  if (!loadJsonFile(path, &root, error)) return;
  const Json* servers = root.find("mcpServers");
  if (!servers || !servers->isObject()) return;
  for (const auto& kv : servers->asObject()) {
    const Json& newEntry = kv.second;
    auto existing = entries.find(kv.first);
    if (existing != entries.end() && newEntry.isObject() && existing->second.isObject() &&
        !newEntry.has("command") && !newEntry.has("url") && !newEntry.has("type")) {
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

struct McpCliContext {
  fs::path writeDir;
  fs::path fallbackDir;
  fs::path cwd;
  bool projectTrusted = false;
  fs::path trustDir;
  std::string error;
};

std::string readDefaultProjectTrust(const McpCliContext& context) {
  for (const auto& dir : {context.writeDir, context.fallbackDir}) {
    if (dir.empty()) continue;
    Json root;
    std::string ignored;
    if (!loadJsonFile(dir / "settings.json", &root, &ignored)) continue;
    const std::string value = root.stringOr("defaultProjectTrust");
    if (value == "always" || value == "never" || value == "ask") return value;
  }
  return "ask";
}

McpCliContext makeContext(const std::string& agentDirOption) {
  McpCliContext context;
  context.cwd = fs::current_path();
  if (!agentDirOption.empty()) {
    context.writeDir = fs::path(agentDirOption);
    context.fallbackDir.clear();
  } else {
    context.writeDir = defaultPiCppDir();
    const fs::path piDir = defaultPiAgentDir();
    if (piDir.lexically_normal() != context.writeDir.lexically_normal()) context.fallbackDir = piDir;
  }
  const fs::path trustDir = context.fallbackDir.empty() ? context.writeDir : context.fallbackDir;
  context.trustDir = trustDir;
  pi::runtime::ProjectTrustStore trustStore(trustDir);
  std::string trustError;
  std::optional<bool> cached = trustStore.get(context.cwd, &trustError);
  if (!pi::runtime::hasTrustRequiringProjectResources(context.cwd)) {
    context.projectTrusted = cached.value_or(true);
  } else if (cached.has_value()) {
    context.projectTrusted = *cached;
  } else {
    context.projectTrusted = readDefaultProjectTrust(context) == "always";
  }
  return context;
}

bool loadAllEntries(const McpCliContext& context, std::map<std::string, Json>& entries,
                    std::string* error) {
  if (!context.fallbackDir.empty()) {
    loadMcpEntries(context.fallbackDir / "mcp.json", entries, error);
    if (error && !error->empty()) return false;
  }
  loadMcpEntries(context.writeDir / "mcp.json", entries, error);
  if (error && !error->empty()) return false;
  if (context.projectTrusted) {
    for (const char* dir : {".pi", ".pi-cpp"}) {
      fs::path path = context.cwd / dir / "mcp.json";
      std::error_code ec;
      if (fs::is_regular_file(path, ec) && !ec) {
        loadMcpEntries(path, entries, error);
        if (error && !error->empty()) return false;
      }
    }
  }
  return true;
}

bool loadServerEntry(const McpCliContext& context, const std::string& name, Json* entry,
                     std::string* error) {
  std::map<std::string, Json> entries;
  if (!loadAllEntries(context, entries, error)) return false;
  auto found = entries.find(name);
  if (found == entries.end()) {
    if (error) *error = "MCP server '" + name + "' not found in mcp.json";
    return false;
  }
  *entry = found->second;
  return true;
}

bool serverUrlAndSettings(const Json& entry, std::string* url, McpOAuthSettings* settings,
                          std::string* error) {
  if (!entry.isObject()) {
    if (error) *error = "MCP server entry must be an object";
    return false;
  }
  if (const Json* enabledValue = entry.find("enabled");
      enabledValue && enabledValue->isBool() && !enabledValue->asBool()) {
    if (error) *error = "MCP server is disabled";
    return false;
  }
  *url = entry.stringOr("url");
  if (url->empty()) {
    if (error) *error = "MCP server is not an HTTP server";
    return false;
  }
  const std::string lowerUrl = lowerAscii(*url);
  if (lowerUrl.rfind("http://", 0) != 0 && lowerUrl.rfind("https://", 0) != 0) {
    if (error) *error = "Invalid MCP server URL";
    return false;
  }
  if (const Json* auth = entry.find("auth"); auth && auth->isObject() &&
                                              !auth->stringOr("provider").empty()) {
    if (error) *error = "MCP server uses auth.provider instead of OAuth";
    return false;
  }
  if (const Json* headers = entry.find("headers"); headers && headers->isObject()) {
    for (const auto& kv : headers->asObject()) {
      if (lowerAscii(kv.first) == "authorization") {
        if (error) *error = "MCP server configures an Authorization header instead of OAuth";
        return false;
      }
    }
  }
  *settings = McpOAuthSettings();
  if (const Json* oauth = entry.find("oauth"); oauth && oauth->isObject()) {
    settings->clientId = oauth->stringOr("clientId");
    if (const Json* secret = oauth->find("clientSecret"); secret && secret->isString()) {
      std::string resolved;
      std::string resolveError;
      if (!pi::ai::resolveConfigValue(secret->asString(), {}, &resolved, nullptr, &resolveError,
                                      true)) {
        if (error) *error = "Failed to resolve oauth.clientSecret: " + resolveError;
        return false;
      }
      settings->clientSecret = resolved;
    }
    if (const Json* port = oauth->find("callbackPort"); port && port->isNumber()) {
      settings->callbackPort = static_cast<int>(port->asDouble());
    }
    settings->callbackUrl = oauth->stringOr("callbackUrl");
    settings->scope = oauth->stringOr("scope");
    settings->clientName = oauth->stringOr("clientName");
    settings->clientRegistration = oauth->stringOr("clientRegistration", "auto");
    if (settings->clientRegistration.empty()) settings->clientRegistration = "auto";
    if (settings->clientRegistration != "auto" && settings->clientRegistration != "dcr" &&
        settings->clientRegistration != "cimd") {
      if (error) *error = "oauth.clientRegistration must be auto, dcr, or cimd";
      return false;
    }
    if (settings->clientRegistration == "cimd" &&
        (!settings->clientId.empty() || !settings->clientName.empty())) {
      if (error) {
        *error = "oauth.clientRegistration \"cimd\" cannot be combined with clientId or clientName";
      }
      return false;
    }
    settings->authServerMetadataUrl = oauth->stringOr("authServerMetadataUrl");
  }
  return true;
}

const char* kHelp = R"(Usage:
  pi-cpp mcp add <server> [options] (--url <url> | -- <command> [args...])
  pi-cpp mcp remove <server> [-l]
  pi-cpp mcp login <server> [--no-browser] [--timeout <seconds>] [--agent-dir <dir>]
  pi-cpp mcp logout <server> [--agent-dir <dir>]
  pi-cpp mcp list [--json] [--agent-dir <dir>]

Commands:
  add <server>     Add or replace a server in mcp.json
  remove <server>  Remove a server from mcp.json
  login <server>   Sign in to an OAuth protected Streamable HTTP MCP server
  logout <server>  Delete the stored OAuth credentials of a server
  list             List configured MCP servers and OAuth credential status

Options for add:
  -l, --local                    Write .pi/mcp.json in the current project
  --url <url>                    Streamable HTTP server URL (instead of a command)
  --env <KEY=VALUE>              Environment variable for a stdio server (repeatable)
  --cwd <dir>                    Working directory for a stdio server
  --header <KEY=VALUE>           HTTP header (repeatable)
  --bearer-token-env-var <NAME>  Send "Authorization: Bearer ${NAME}"
  --oauth-client-id <id>         Pre-registered OAuth client id
  --oauth-client-secret <secret> OAuth client secret (may be ${NAME} or !command)
  --oauth-callback-port <port>   Fixed OAuth callback port
  --oauth-client-name <name>     Client name sent when registering
  --oauth-client-registration <mode>  auto (default), cimd, or dcr
  --exposure <mode>              codemode (default), direct, deferred, or hidden
  --description <text>           Description of the server
)";

bool validServerName(const std::string& name) {
  if (name.empty()) return false;
  for (unsigned char c : name) {
    if (!std::isalnum(c) && c != '_' && c != '-') return false;
  }
  return true;
}

bool editMcpConfigFile(const fs::path& path,
                       const std::function<bool(Json& servers)>& edit,
                       std::string* error) {
  Json root;
  if (!loadJsonFile(path, &root, error)) return false;
  if (!root.isObject()) root = Json::object();
  Json servers = Json::object();
  if (const Json* existing = root.find("mcpServers")) {
    if (!existing->isObject()) {
      if (error) *error = path.string() + ": expected an \"mcpServers\" object";
      return false;
    }
    servers = *existing;
  }
  if (!edit(servers)) return false;
  root.set("mcpServers", std::move(servers));
  std::error_code ec;
  const fs::path parent = path.parent_path();
  if (!parent.empty()) {
    fs::create_directories(parent, ec);
    if (ec) {
      if (error) *error = "cannot create directory " + parent.string() + ": " + ec.message();
      return false;
    }
  }
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  if (!stream) {
    if (error) *error = "cannot write " + path.string();
    return false;
  }
  const std::string text = root.dump() + "\n";
  stream.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (!stream) {
    if (error) *error = "failed writing " + path.string();
    return false;
  }
  return true;
}

bool parsePairs(const std::vector<std::string>& raw, const std::string& option,
                Json* out, std::string* error) {
  Json object = Json::object();
  for (const auto& item : raw) {
    const size_t eq = item.find('=');
    if (eq == std::string::npos || eq == 0) {
      if (error) *error = "--" + option + " expects KEY=VALUE, got \"" + item + "\"";
      return false;
    }
    object.set(item.substr(0, eq), item.substr(eq + 1));
  }
  *out = std::move(object);
  return true;
}

int addServer(const McpCliContext& context, const std::vector<std::string>& args) {
  bool local = false;
  bool dashdash = false;
  std::map<std::string, std::string> values;
  std::map<std::string, std::vector<std::string>> lists;
  std::vector<std::string> positional;
  static const std::set<std::string> valueOptions = {
      "url", "cwd", "bearer-token-env-var", "oauth-client-id", "oauth-client-secret",
      "oauth-callback-port", "oauth-client-name", "oauth-client-registration", "exposure",
      "description"};
  static const std::set<std::string> listOptions = {"env", "header"};
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& raw = args[i];
    if (dashdash) {
      positional.push_back(raw);
      continue;
    }
    if (raw == "--") {
      dashdash = true;
      continue;
    }
    if (positional.size() >= 2) {
      positional.push_back(raw);
      continue;
    }
    if (raw == "-l" || raw == "--local") {
      local = true;
      continue;
    }
    if (raw.rfind("--", 0) == 0) {
      const std::string name = raw.substr(2);
      if (valueOptions.count(name)) {
        if (i + 1 >= args.size()) {
          std::cerr << "pi-cpp: --" << name << " needs a value.\n";
          return 1;
        }
        values[name] = args[++i];
        continue;
      }
      if (listOptions.count(name)) {
        if (i + 1 >= args.size()) {
          std::cerr << "pi-cpp: --" << name << " needs a value.\n";
          return 1;
        }
        lists[name].push_back(args[++i]);
        continue;
      }
      std::cerr << "pi-cpp: unknown option " << raw << "\n";
      return 1;
    }
    positional.push_back(raw);
  }
  const std::string usage =
      "Usage: pi-cpp mcp add <server> [options] (--url <url> | -- <command> [args...])";
  if (positional.empty()) {
    std::cerr << usage << "\n";
    return 1;
  }
  const std::string name = positional[0];
  const std::vector<std::string> command(positional.begin() + 1, positional.end());
  const auto urlIt = values.find("url");
  const bool hasUrl = urlIt != values.end();
  if (hasUrl == !command.empty()) {
    std::cerr << usage << "\n";
    return 1;
  }
  if (!validServerName(name)) {
    std::cerr << "pi-cpp: invalid server name (allowed: letters, digits, '_' and '-')\n";
    return 1;
  }
  const std::vector<std::string> httpOnly = {
      "header", "bearer-token-env-var", "oauth-client-id", "oauth-client-secret",
      "oauth-callback-port", "oauth-client-name", "oauth-client-registration"};
  const std::vector<std::string> stdioOnly = {"env", "cwd"};
  const auto& misplaced = hasUrl ? stdioOnly : httpOnly;
  for (const auto& option : misplaced) {
    if (values.count(option) || lists.count(option)) {
      std::cerr << "pi-cpp: --" << option << " only applies to "
                << (hasUrl ? "stdio servers." : "HTTP servers (--url).") << "\n";
      return 1;
    }
  }
  Json entry = Json::object();
  std::string error;
  if (hasUrl) {
    entry.set("url", urlIt->second);
    Json headers;
    if (!parsePairs(lists["header"], "header", &headers, &error)) {
      std::cerr << "pi-cpp: " << error << "\n";
      return 1;
    }
    if (const auto bearer = values.find("bearer-token-env-var"); bearer != values.end()) {
      headers.set("Authorization", "Bearer ${" + bearer->second + "}");
    }
    if (!headers.asObject().empty()) entry.set("headers", std::move(headers));
    Json oauth = Json::object();
    auto copyValue = [&](const char* option, const char* field) {
      if (const auto it = values.find(option); it != values.end()) oauth.set(field, it->second);
    };
    copyValue("oauth-client-id", "clientId");
    copyValue("oauth-client-secret", "clientSecret");
    copyValue("oauth-client-name", "clientName");
    copyValue("oauth-client-registration", "clientRegistration");
    if (const auto port = values.find("oauth-callback-port"); port != values.end()) {
      try {
        size_t consumed = 0;
        const int value = std::stoi(port->second, &consumed);
        if (consumed != port->second.size() || value < 1 || value > 65535) throw std::invalid_argument("");
        oauth.set("callbackPort", value);
      } catch (...) {
        std::cerr << "pi-cpp: invalid --oauth-callback-port\n";
        return 1;
      }
    }
    if (!oauth.asObject().empty()) entry.set("oauth", std::move(oauth));
  } else {
    entry.set("command", command[0]);
    if (command.size() > 1) {
      Json array = Json::array();
      for (size_t i = 1; i < command.size(); ++i) array.push(Json(command[i]));
      entry.set("args", std::move(array));
    }
    Json env;
    if (!parsePairs(lists["env"], "env", &env, &error)) {
      std::cerr << "pi-cpp: " << error << "\n";
      return 1;
    }
    if (!env.asObject().empty()) entry.set("env", std::move(env));
    if (const auto cwd = values.find("cwd"); cwd != values.end()) entry.set("cwd", cwd->second);
  }
  if (const auto exposure = values.find("exposure"); exposure != values.end()) {
    const std::string& value = exposure->second;
    if (value != "direct" && value != "deferred" && value != "codemode" &&
        value != "codemode-deferred" && value != "hidden") {
      std::cerr << "pi-cpp: invalid --exposure: " << value << "\n";
      return 1;
    }
    entry.set("exposure", value);
  }
  if (const auto description = values.find("description"); description != values.end()) {
    entry.set("description", description->second);
  }
  const fs::path projectPath = context.cwd / ".pi" / "mcp.json";
  const fs::path path = local ? projectPath : context.writeDir / "mcp.json";
  bool replaced = false;
  if (!editMcpConfigFile(
          path,
          [&](Json& servers) {
            replaced = servers.has(name);
            servers.set(name, entry);
            return true;
          },
          &error)) {
    std::cerr << "pi-cpp: Could not update " << path.string() << ": " << error << "\n";
    return 1;
  }
  std::cout << (replaced ? "Replaced " : "Added ") << (local ? "project" : "global")
            << " MCP server \"" << name << "\" in " << path.string() << ".\n";
  if (local) {
    pi::runtime::ProjectTrustStore trustStore(context.trustDir);
    const auto decision = trustStore.get(context.cwd);
    if (decision != true && readDefaultProjectTrust(context) != "always") {
      std::cout << "The project is not trusted, so " << path.string()
                << " is ignored until you trust it (use --approve for this run or update trust.json).\n";
    }
  }
  return 0;
}

int removeServer(const McpCliContext& context, const std::vector<std::string>& args) {
  bool local = false;
  std::vector<std::string> positional;
  for (const auto& arg : args) {
    if (arg == "-l" || arg == "--local") {
      local = true;
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "pi-cpp: unknown option " << arg << "\n";
      return 1;
    } else {
      positional.push_back(arg);
    }
  }
  if (positional.size() != 1) {
    std::cerr << "Usage: pi-cpp mcp remove <server> [-l]\n";
    return 1;
  }
  const std::string& name = positional[0];
  const fs::path path = local ? context.cwd / ".pi" / "mcp.json"
                              : context.writeDir / "mcp.json";
  bool removed = false;
  bool existed = false;
  std::string error;
  if (std::error_code ec; !fs::is_regular_file(path, ec) || ec) {
    std::cerr << "pi-cpp: No " << (local ? "project" : "global") << " MCP server named \"" << name
              << "\" in " << path.string() << ".\n";
    return 1;
  }
  if (!editMcpConfigFile(
          path,
          [&](Json& servers) {
            existed = servers.has(name);
            if (!existed) return false;
            servers.erase(name);
            removed = true;
            return true;
          },
          &error)) {
    if (!error.empty()) {
      std::cerr << "pi-cpp: Could not update " << path.string() << ": " << error << "\n";
    }
    if (!removed) {
      std::cerr << "pi-cpp: No " << (local ? "project" : "global") << " MCP server named \""
                << name << "\" in " << path.string() << ".\n";
    }
    return 1;
  }
  if (!removed) {
    std::cerr << "pi-cpp: No " << (local ? "project" : "global") << " MCP server named \""
              << name << "\" in " << path.string() << ".\n";
    return 1;
  }
  std::cout << "Removed " << (local ? "project" : "global") << " MCP server \"" << name
            << "\" from " << path.string() << ".\n";
  return 0;
}

}  // namespace

int runMcpCli(int argc, char** argv) {
  std::vector<std::string> args;
  std::string agentDir;
  for (int i = 2; i < argc; ++i) {
    std::string arg = argv[i];
    if ((arg == "--agent-dir" || arg == "-a") && i + 1 < argc) {
      agentDir = argv[++i];
      continue;
    }
    if (arg.rfind("--agent-dir=", 0) == 0) {
      agentDir = arg.substr(std::string("--agent-dir=").size());
      continue;
    }
    args.push_back(arg);
  }
  if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
    std::cout << kHelp;
    return 0;
  }
  const std::string command = args[0];
  if (command != "login" && command != "logout" && command != "list" && command != "add" &&
      command != "remove") {
    std::cerr << "pi-cpp: unknown mcp command: " << command << "\n" << kHelp;
    return 1;
  }
  if (command == "add" || command == "remove") {
    McpCliContext editContext = makeContext(agentDir);
    std::vector<std::string> rest(args.begin() + 1, args.end());
    return command == "add" ? addServer(editContext, rest) : removeServer(editContext, rest);
  }
  bool noBrowser = false;
  int timeoutSeconds = 300;
  bool jsonOutput = false;
  std::vector<std::string> positional;
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--no-browser") {
      noBrowser = true;
    } else if (arg == "--json") {
      jsonOutput = true;
    } else if (arg == "--timeout" && i + 1 < args.size()) {
      try {
        timeoutSeconds = std::stoi(args[++i]);
      } catch (...) {
        std::cerr << "pi-cpp: invalid --timeout\n";
        return 1;
      }
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "pi-cpp: unknown option " << arg << "\n";
      return 1;
    } else {
      positional.push_back(arg);
    }
  }

  McpCliContext context = makeContext(agentDir);
  McpOAuthStore store(context.writeDir / "mcp-auth.json",
                      context.fallbackDir.empty() ? fs::path()
                                                  : context.fallbackDir / "mcp-auth.json");

  if (command == "list") {
    std::map<std::string, Json> entries;
    std::string loadError;
    if (!loadAllEntries(context, entries, &loadError)) {
      std::cerr << "pi-cpp: " << loadError << "\n";
      return 1;
    }
    struct EntryMeta {
      std::string scope = "global";
      std::string source;
      std::string override;
    };
    std::map<std::string, EntryMeta> meta;
    auto scanConfig = [&](const fs::path& path, bool project) {
      Json root;
      std::string ignored;
      if (!loadJsonFile(path, &root, &ignored)) return;
      const Json* servers = root.find("mcpServers");
      if (!servers || !servers->isObject()) return;
      for (const auto& kv : servers->asObject()) {
        const Json& value = kv.second;
        const bool isOverride = value.isObject() && !value.has("command") &&
                                !value.has("url") && !value.has("type");
        auto existing = meta.find(kv.first);
        if (isOverride) {
          if (existing != meta.end()) existing->second.override = path.string();
          continue;
        }
        EntryMeta info;
        info.scope = project ? "project" : "global";
        info.source = path.string();
        meta[kv.first] = std::move(info);
      }
    };
    if (!context.fallbackDir.empty()) scanConfig(context.fallbackDir / "mcp.json", false);
    scanConfig(context.writeDir / "mcp.json", false);
    if (context.projectTrusted) {
      for (const char* dir : {".pi", ".pi-cpp"}) {
        scanConfig(context.cwd / dir / "mcp.json", true);
      }
    }
    std::string untrustedNote;
    if (!context.projectTrusted) {
      for (const char* dir : {".pi", ".pi-cpp"}) {
        std::error_code ec;
        const fs::path projectConfig = context.cwd / dir / "mcp.json";
        if (fs::is_regular_file(projectConfig, ec) && !ec) {
          untrustedNote = projectConfig.string() +
                          " is ignored because the project is not trusted.";
          std::cerr << "pi-cpp: " << untrustedNote << "\n";
        }
      }
    }

    auto providerAuth = [&](const std::string& provider) -> std::string {
      for (const auto& dir : {context.writeDir, context.fallbackDir}) {
        if (dir.empty()) continue;
        Json auth;
        std::string ignored;
        if (!loadJsonFile(dir / "auth.json", &auth, &ignored) || !auth.isObject()) continue;
        const Json* entry = auth.find(provider);
        if (!entry || !entry->isObject()) continue;
        for (const char* key : {"key", "apiKey", "access"}) {
          const std::string value = entry->stringOr(key);
          if (!value.empty()) return value;
        }
      }
      return {};
    };

    McpHost host(context.cwd.string(), context.writeDir.string(), context.fallbackDir.string(),
                 true, context.projectTrusted, {}, providerAuth, {});
    for (const auto& kv : entries) {
      if (!kv.second.isObject()) continue;
      if (!kv.second.boolOr("lazy", false)) continue;
      if (const Json* enabled = kv.second.find("enabled"); enabled && enabled->isBool() && !enabled->asBool()) continue;
      host.ensureLazyConnected(kv.first);
    }
    const Json statusJson = host.statusJson();
    std::map<std::string, Json> statusByName;
    if (const Json* servers = statusJson.find("servers"); servers && servers->isArray()) {
      for (const auto& status : servers->asArray()) {
        if (status.isObject()) statusByName[status.stringOr("name")] = status;
      }
    }

    Json reports = Json::array();
    bool failed = false;
    for (const auto& kv : entries) {
      const std::string& name = kv.first;
      const Json& entry = kv.second;
      if (!entry.isObject()) continue;
      bool enabled = true;
      if (const Json* enabledValue = entry.find("enabled");
          enabledValue && enabledValue->isBool()) {
        enabled = enabledValue->asBool();
      }
      const std::string url = entry.stringOr("url");
      const bool isHttp = !url.empty();
      std::string transport = url;
      if (!isHttp) {
        transport = entry.stringOr("command");
        if (const Json* argList = entry.find("args"); argList && argList->isArray()) {
          for (const auto& item : argList->asArray()) {
            if (item.isString()) transport += " " + item.asString();
          }
        }
      }
      std::string exposure = entry.stringOr("exposure", "codemode");
      if (exposure == "codemode-deferred") exposure = "codemode";
      std::string authProvider;
      if (const Json* auth = entry.find("auth"); auth && auth->isObject()) {
        authProvider = auth->stringOr("provider");
      }
      std::string oauthStatus;
      if (isHttp) {
        std::optional<Json> state;
        std::string stateError;
        if (store.readState(name, url, &state, &stateError) && state && state->isObject() &&
            state->find("tokens")) {
          oauthStatus = "oauth: signed in";
        } else if (const Json* oauth = entry.find("oauth"); oauth && oauth->isObject()) {
          oauthStatus = "oauth: needs sign-in";
        } else {
          oauthStatus = "oauth: not signed in";
        }
      }
      Json status;
      if (auto found = statusByName.find(name); found != statusByName.end()) status = found->second;
      std::string state;
      if (!enabled) state = "disabled";
      else if (status.isObject() && !status.stringOr("state").empty()) state = status.stringOr("state");
      else if (status.isObject() && status.boolOr("connected", false)) state = "connected";
      else if (status.isObject() && status.stringOr("state").empty()) state = "failed";
      else state = "configured";
      if (enabled && state != "connected") failed = true;
      const bool connected = status.isObject() && status.boolOr("connected", false);
      Json tools = Json::array();
      if (status.isObject()) {
        if (const Json* rawList = status.find("rawTools"); rawList && rawList->isArray()) tools = *rawList;
        else if (const Json* fallbackList = status.find("tools"); fallbackList && fallbackList->isArray()) tools = *fallbackList;
      }
      Json report = Json::object();
      report.set("name", name);
      EntryMeta info;
      if (auto found = meta.find(name); found != meta.end()) info = found->second;
      else info.source = context.writeDir.string() + "/mcp.json";
      report.set("scope", info.scope);
      report.set("source", info.source);
      if (!info.override.empty()) report.set("override", info.override);
      report.set("enabled", enabled);
      report.set("exposure", exposure);
      report.set("transport", transport);
      if (!url.empty()) report.set("url", url);
      if (!authProvider.empty()) report.set("authProvider", authProvider);
      report.set("state", state);
      report.set("status", !isHttp ? "configured" : (!enabled ? "disabled" : oauthStatus));
      report.set("tools", tools);
      if (!connected && enabled && state == "failed") failed = true;
      if (entry.find("toolExposure") && entry.find("toolExposure")->isObject()) {
        report.set("toolExposure", *entry.find("toolExposure"));
      }
      bool offersResources = status.isObject() &&
                             (status.boolOr("resources", false) ||
                              status.boolOr("hasResources", false));
      if (offersResources) report.set("resources", true);
      if (status.isObject() && status.find("error") && status.find("error")->isString() &&
          !status.stringOr("error").empty()) {
        report.set("error", status.stringOr("error"));
      } else if (!enabled) {
        report.set("error", std::string());
      }
      if (entry.boolOr("lazy", false)) report.set("lazy", true);
      reports.push(std::move(report));
    }

    if (jsonOutput) {
      Json output = Json::object();
      output.set("servers", std::move(reports));
      output.set("errors", Json::array());
      if (!untrustedNote.empty()) output.set("note", untrustedNote);
      std::cout << output.dump() << "\n";
      return failed ? 1 : 0;
    }
    if (entries.empty()) {
      std::cout << "No MCP servers configured. Add them to "
                << (context.writeDir / "mcp.json").string() << " or .pi/mcp.json.\n";
    }
    for (const auto& item : reports.asArray()) {
      const std::string name = item.stringOr("name");
      const std::string state = item.stringOr("state");
      const std::string exposure = item.stringOr("exposure");
      const std::string scope = item.stringOr("scope");
      const Json* tools = item.find("tools");
      const size_t toolCount = tools && tools->isArray() ? tools->asArray().size() : 0;
      std::string stateText = state;
      if (state == "connected") {
        stateText = "connected, " + std::to_string(toolCount) + " tool" +
                    (toolCount == 1 ? "" : "s");
      } else if (state == "needs-auth") {
        stateText = "needs sign-in";
      } else if (state == "disconnected") {
        stateText = "disconnected, reconnects on next call";
      }
      std::cout << name << ": " << stateText << " (" << exposure << ", " << scope << ")\n";
      std::cout << "  " << item.stringOr("transport") << "\n";
      if (item.find("override") && item.find("override")->isString()) {
        std::cout << "  project override: " << item.stringOr("override") << "\n";
      }
      const std::string url = item.stringOr("url");
      if (!url.empty() && item.find("authProvider") && item.find("authProvider")->isString()) {
        std::cout << "  sign in with: /login " << item.stringOr("authProvider") << "\n";
      } else if (state == "needs-auth" || (item.stringOr("status") == "oauth: not signed in") ||
                 (item.stringOr("status") == "oauth: needs sign-in")) {
        if (state == "needs-auth") {
          std::cout << "  sign in with: pi-cpp mcp login " << name << "\n";
        }
        if (!item.stringOr("status").empty()) std::cout << "  " << item.stringOr("status") << "\n";
      }
      if (tools && tools->isArray() && !tools->asArray().empty()) {
        std::cout << "  tools: ";
        bool first = true;
        const Json* overrides = item.find("toolExposure");
        for (const auto& tool : tools->asArray()) {
          if (!tool.isString()) continue;
          if (!first) std::cout << ", ";
          first = false;
          std::cout << tool.asString();
          if (overrides && overrides->isObject()) {
            const std::string override = overrides->stringOr(tool.asString());
            if (!override.empty() && override != exposure) std::cout << " [" << override << "]";
          }
        }
        std::cout << "\n";
      }
      if (item.boolOr("resources", false)) std::cout << "  offers resources\n";
      if (item.find("error") && item.find("error")->isString() && !item.stringOr("error").empty()) {
        std::cout << "  " << item.stringOr("error") << "\n";
      }
    }
    return failed ? 1 : 0;
  }
  if (positional.empty()) {
    std::cerr << "pi-cpp: mcp " << command << " requires a server name\n";
    return 1;
  }
  const std::string serverName = positional[0];
  Json entry;
  std::string error;
  if (!loadServerEntry(context, serverName, &entry, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  std::string url;
  McpOAuthSettings settings;
  if (!serverUrlAndSettings(entry, &url, &settings, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  if (command == "logout") {
    bool removed = false;
    if (!store.removeState(serverName, url, &removed, &error)) {
      std::cerr << "pi-cpp: " << error << "\n";
      return 1;
    }
    if (removed) std::cout << "Signed out of MCP server '" << serverName << "'.\n";
    else std::cout << "No stored credentials for MCP server '" << serverName << "'.\n";
    return 0;
  }

  McpOAuthSignInOptions options;
  // A session may have recorded an insufficient_scope challenge in mcp-auth.json;
  // use it so this sign-in asks for the granted scopes plus the challenged ones.
  std::optional<Json> loginState;
  if (store.readState(serverName, url, &loginState, nullptr) && loginState && loginState->isObject()) {
    if (const Json* last = loginState->find("lastChallenge"); last && last->isObject()) {
      options.challenge.resourceMetadataUrl = last->stringOr("resourceMetadataUrl");
      options.challenge.scope = last->stringOr("scope");
      options.challenge.error = last->stringOr("error");
      options.challenge.errorDescription = last->stringOr("errorDescription");
    }
  }
  options.noBrowser = noBrowser;
  options.timeoutMs = timeoutSeconds * 1000;
  options.stdinIsTty = isTtyStdin();
  options.log = [](const std::string& line) { std::cout << line << "\n" << std::flush; };
  options.openBrowser = [](const std::string& browserUrl) { openBrowser(browserUrl); };
  if (noBrowser || options.stdinIsTty) {
    options.promptRedirectUrl = [](const std::function<bool()>& isCancelled, std::string* line,
                                   std::string* promptError) {
      return readLineInteractive("Or paste the redirect URL from the browser: ", isCancelled, line,
                                 promptError);
    };
  }
  if (!mcpOAuthSignIn(store, serverName, url, settings, options, &error)) {
    std::cerr << "pi-cpp: " << error << "\n";
    return 1;
  }
  return 0;
}

}  // namespace pi::runtime::detail
