#pragma once

#include <functional>
#include <string>
#include <vector>

#include "pi/runtime/auth.hpp"

namespace pi::runtime::detail {

// Callback-driven login UI. The CLI fills these with terminal I/O; the TUI
// fills them with local modals so login can run in a background thread.
struct AuthLoginUi {
  // Prompt for a text/secret line. Contract matches the CLI reader: the
  // returned value is trimmed when secret is true.
  std::function<bool(const std::string& prompt, bool secret,
                     const std::function<bool()>& cancelled, std::string* value,
                     std::string* error)>
      readInput;
  // Prompt for an OAuth provider prompt (select/text/secret/manual code).
  std::function<bool(const OAuthPrompt& prompt, const std::function<bool()>& cancelled,
                     std::string* value, std::string* error)>
      oauthPrompt;
  std::function<void(const OAuthNotify& event)> notify;
  std::function<void(const std::string& message)> info;
  std::function<bool()> isCancelled;
  bool noBrowser = false;
};

// Interactive login for one provider. Returns 0 on success; fills `error` on
// failure. Writes credentials to the same store as `pi-cpp auth login`.
int runAuthLoginInteractive(const std::string& provider, const std::string& agentDir,
                            bool apiKey, const AuthLoginUi& ui, std::string* error);

// Provider ids offered by the interactive `/login` picker: configured models
// plus built-in OAuth and special providers, sorted and deduplicated.
std::vector<std::string> authLoginProviders(const std::string& agentDir, std::string* error);

// Open a URL in the platform browser (no-op without a usable command).
void openAuthBrowser(const std::string& url);

// Entry point for `pi-cpp auth ...` (argv[1] == "auth").
int runAuthCli(int argc, char** argv);

}  // namespace pi::runtime::detail
