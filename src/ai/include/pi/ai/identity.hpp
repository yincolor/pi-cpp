#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/ai/types.hpp"

namespace pi::ai {

// Upstream @earendil-works/pi-ai version this port tracks for the frozen
// extension API surface (virtual modules / PI_AI_VERSION).
inline constexpr const char* kPiAiVersion = "1.12.0";

// pi-cpp's own version used in the default User-Agent (`pi-cpp/<ver>`).
// Keep in sync with PI_CPP_PACKAGE_VERSION in CMakeLists.txt.
inline constexpr const char* kPiCppVersion = "0.1.0";

struct ClientAttribution {
  std::string name;
  std::string url;
  bool categoriesPresent = false;
  std::vector<std::string> categories;
};

struct ClientIdentity {
  // "detailed" (default), "short", or custom.
  bool userAgentCustom = false;
  std::string userAgentMode = "detailed";
  std::string customUserAgent;

  // attributionPresent && !attributionEnabled means explicit JSON null.
  bool attributionPresent = false;
  bool attributionEnabled = false;
  ClientAttribution attribution;

  bool hasVersion = false;
  std::string version;

  bool hasClient = false;
  std::string client;
};

ClientIdentity parseClientIdentity(const Json& json);
ClientIdentity mergeClientIdentity(const ClientIdentity& base, const ClientIdentity& overrideValue);
const char* identityVersion(const ClientIdentity* identity);
std::string formatUserAgent(const ClientIdentity* identity, const std::string& clientOverride = "\x01");
std::vector<std::pair<std::string, std::string>> attributionHeaders(
    const std::string& providerId, const std::string& baseUrl,
    const ClientIdentity* identity);
std::vector<std::pair<std::string, std::string>> identityHeaders(
    const std::string& providerId, const std::string& baseUrl,
    const ClientIdentity* identity, const std::string& clientOverride = "\x01");

// Appends identity headers (User-Agent + attribution + OpenCode session when
// applicable) to an adapter's header list, replacing same-name existing
// headers. Configured model/provider/request headers are applied afterwards
// and therefore override these defaults.
void appendIdentityHeaders(std::vector<std::pair<std::string, std::string>>& headers,
                           const ProviderConfig& provider, const Model& model,
                           const Json& identityJson,
                           const std::string& sessionId = std::string());
std::string bedrockUserAgent(const ClientIdentity* identity);

}  // namespace pi::ai
