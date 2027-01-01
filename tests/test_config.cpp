// Unit tests for RuntimeConfig/loadConfig with an isolated agent directory.
// Guards settings-key parsing, built-in catalog injection, and the default
// provider/model resolution contract in src/runtime/src/config.cpp.
#include "config.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

using pi::runtime::detail::CliOptions;
using pi::runtime::detail::RuntimeConfig;

static fs::path makeTempDir(const std::string& tag) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  fs::path temp = fs::temp_directory_path() / ("pi-cpp-config-test-" + tag + "-" + std::to_string(stamp));
  fs::create_directories(temp);
  return temp;
}

static void testBareConfig(bool* ok, const fs::path& agent) {
  CliOptions options;
  options.cwd = agent.string();
  options.agentDir = agent.string();
  std::string error;
  RuntimeConfig config = pi::runtime::detail::loadConfig(options, &error);
  *ok = *ok && error.empty();
  *ok = *ok && config.agentDir == agent.string();
  // Built-in catalog injected as shared providers.
  *ok = *ok && config.registry.providerIds().size() >= 44;
  *ok = *ok && config.registry.findProvider("deepseek") != nullptr;
  // No credentials configured: no auth errors recorded.
  *ok = *ok && config.authErrors.empty();
}

static void testDefaultProviderAndModel(bool* ok, const fs::path& agent) {
  { std::ofstream out(agent / "settings.json");
    out << R"({"defaultProvider": "deepseek", "defaultModel": "deepseek-v4-pro"})"; }
  CliOptions options;
  options.cwd = agent.string();
  options.agentDir = agent.string();
  std::string error;
  RuntimeConfig config = pi::runtime::detail::loadConfig(options, &error);
  *ok = *ok && error.empty();
  *ok = *ok && config.hasModel;
  *ok = *ok && config.model.id == "deepseek-v4-pro";
  *ok = *ok && config.model.provider == "deepseek";
  // Active provider snapshot carries connection metadata but no model list
  // (copyProviderMetadata contract).
  *ok = *ok && config.provider.id == "deepseek";
  *ok = *ok && config.provider.models.empty();
  // Without credentials the provider is not yet available.
  *ok = *ok && !config.provider.available;
}

static void testEnabledModelsPassThrough(bool* ok, const fs::path& agent) {
  { std::ofstream out(agent / "settings.json");
    out << R"({"enabledModels": ["deepseek/*"]})"; }
  CliOptions options;
  options.cwd = agent.string();
  options.agentDir = agent.string();
  std::string error;
  RuntimeConfig config = pi::runtime::detail::loadConfig(options, &error);
  *ok = *ok && error.empty();
  *ok = *ok && config.enabledModels.size() == 1 &&
        config.enabledModels[0] == "deepseek/*";
}

int main() {
  bool ok = true;
  {
    const fs::path agent = makeTempDir("bare");
    testBareConfig(&ok, agent);
    fs::remove_all(agent);
  }
  {
    const fs::path agent = makeTempDir("model");
    testDefaultProviderAndModel(&ok, agent);
    fs::remove_all(agent);
  }
  {
    const fs::path agent = makeTempDir("models");
    testEnabledModelsPassThrough(&ok, agent);
    fs::remove_all(agent);
  }
  if (ok) {
    std::cout << "config tests passed\n";
    return 0;
  }
  std::cerr << "config tests failed\n";
  return 1;
}
