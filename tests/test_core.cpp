#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <asio.hpp>

#include "pi/agent/agent.hpp"
#include "pi/ai/pi_ai.hpp"
#include "pi/runtime/auth.hpp"
#include "pi/runtime/crash_log.hpp"
#include "pi/runtime/runtime.hpp"
#include "pi/session/session.hpp"
#include "pi/tools/tools.hpp"
#include "pi/ai/sha256.hpp"
#include "../src/runtime/src/config.hpp"
#include "../src/runtime/src/builtin_catalog.hpp"
#include "test_compat.hpp"

void testSettingsKeysParsing(bool* ok) {
  auto check = [&](bool condition, const char* label) {
    if (!condition) {
      std::cerr << "settings parse check failed: " << label << "\n";
      if (ok) *ok = false;
    }
  };
  namespace fs = std::filesystem;
  using pi::ai::Json;
  const fs::path temp = fs::temp_directory_path() / "pi-cpp-settings-test";
  std::error_code ec;
  fs::remove_all(temp, ec);
  fs::create_directories(temp / "agent");
  Json settings = Json::object();
  settings.set("httpProxy", "http://127.0.0.1:8080");
  settings.set("httpIdleTimeoutMs", "disabled");
  settings.set("transport", "websocket");
  settings.set("shellPath", "~/bin/my-shell");
  settings.set("shellCommandPrefix", "export X=1");
  Json images = Json::object();
  images.set("autoResize", false);
  images.set("blockImages", true);
  settings.set("images", std::move(images));
  Json terminal = Json::object();
  terminal.set("showImages", false);
  terminal.set("imageWidthCells", static_cast<int64_t>(42));
  settings.set("terminal", std::move(terminal));
  Json compaction = Json::object();
  Json overrides = Json::object();
  Json overrideEntry = Json::object();
  overrideEntry.set("reserveTokens", static_cast<int64_t>(12345));
  overrideEntry.set("keepRecentTokens", static_cast<int64_t>(678));
  overrides.set("mock/model-x", std::move(overrideEntry));
  compaction.set("modelOverrides", std::move(overrides));
  settings.set("compaction", std::move(compaction));
  Json branchSummary = Json::object();
  branchSummary.set("reserveTokens", static_cast<int64_t>(5000));
  branchSummary.set("skipPrompt", true);
  settings.set("branchSummary", std::move(branchSummary));
  settings.set("plugins", Json::array({Json("ext-a"), Json("-ext-b")}));
  settings.set("extensions", Json::array({Json("legacy-ext")}));
  settings.set("skills", Json::array({Json("skill-a"), Json("!ignored/*")}));
  settings.set("prompts", Json::array({Json("prompt-a"), Json("-prompt-b")}));
  {
    std::ofstream out(temp / "agent" / "settings.json", std::ios::binary);
    out << settings.dump();
  }
  const std::string previousHome = std::getenv("HOME") ? std::getenv("HOME") : "";
  const std::string previousCwd = fs::current_path(ec).string();
  testSetEnv("HOME", temp.string().c_str());
  fs::current_path(temp, ec);
  std::vector<std::string> args = {"pi-cpp", "--mode", "rpc", "--agent-dir",
                                   (temp / "agent").string(), "--no-session"};
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  auto cli = pi::runtime::detail::parseCli(static_cast<int>(argv.size()), argv.data());
  std::string error;
  auto config = pi::runtime::detail::loadConfig(cli, &error);
  check(error.empty(), "error.empty()");
  check((config.httpProxy) == (std::string("http://127.0.0.1:8080")), "config.httpProxy");
  check((config.httpIdleTimeoutMs) == (static_cast<int64_t>(0)), "config.httpIdleTimeoutMs");
  check((config.transport) == (std::string("websocket")), "config.transport");
  check((config.shellCommandPrefix) == (std::string("export X=1")), "config.shellCommandPrefix");
  check(!config.shellPath.empty(), "!config.shellPath.empty()");
  check(config.imageAutoResize == false, "config.imageAutoResize == false");
  check(config.blockImages == true, "config.blockImages == true");
  check(config.showImages == false, "config.showImages == false");
  check(config.imageWidthCells == 42, "config.imageWidthCells == 42");
  auto found = config.compactionModelOverrides.find("mock/model-x");
  check(found != config.compactionModelOverrides.end(), "found != config.compactionModelOverrides.end()");
  if (found != config.compactionModelOverrides.end()) {
  check(found->second.reserveTokens.has_value(), "found->second.reserveTokens.has_value()");
  check((*found->second.reserveTokens) == (static_cast<int64_t>(12345)), "*found->second.reserveTokens");
  check(found->second.keepRecentTokens.has_value(), "found->second.keepRecentTokens.has_value()");
  check((*found->second.keepRecentTokens) == (static_cast<int64_t>(678)), "*found->second.keepRecentTokens");
  }
  check((config.branchSummaryReserveTokens) == (static_cast<int64_t>(5000)), "config.branchSummaryReserveTokens");
  check(config.branchSummarySkipPrompt == true, "config.branchSummarySkipPrompt == true");
  check((config.extensionPaths.size()) == (static_cast<size_t>(1)), "config.extensionPaths.size()");
  check((config.extensionExcludePaths.size()) == (static_cast<size_t>(1)), "config.extensionExcludePaths.size()");
  check((config.skillExcludePatterns.size()) == (static_cast<size_t>(1)), "config.skillExcludePatterns.size()");
  check((config.promptExcludePaths.size()) == (static_cast<size_t>(1)), "config.promptExcludePaths.size()");
  bool legacyExtensionsDiagnostic = false;
  for (const auto& diagnostic : config.settingsDiagnostics) {
    if (diagnostic.find("\"extensions\"") != std::string::npos) legacyExtensionsDiagnostic = true;
  }
  check(legacyExtensionsDiagnostic, "settings extensions migration diagnostic");
  fs::current_path(previousCwd, ec);
  testSetEnv("HOME", previousHome.c_str());
  fs::remove_all(temp, ec);
}


void testModelCatalogAndOverrides(bool* ok) {
  auto check = [&](bool condition, const char* label) {
    if (!condition) {
      std::cerr << "model catalog check failed: " << label << "\n";
      if (ok) *ok = false;
    }
  };
  namespace fs = std::filesystem;
  using pi::ai::Json;
  const fs::path temp = fs::temp_directory_path() / "pi-cpp-catalog-test";
  std::error_code ec;
  fs::remove_all(temp, ec);
  fs::create_directories(temp / "agent");
  fs::create_directories(temp / "work");
  const std::string previousHome = std::getenv("HOME") ? std::getenv("HOME") : "";
  const fs::path previousCwd = fs::current_path(ec);
  testSetEnv("HOME", temp.string().c_str());
  fs::current_path(temp, ec);

  Json models = Json::parse(R"json({
    "providers": {
      "openai": {
        "apiKey": "sk-test",
        "baseUrl": "http://127.0.0.1:1/v1",
        "compat": {"supportsStore": false},
        "modelOverrides": {
          "gpt-6.2-sol": {
            "name": "Renamed Sol",
            "reasoning": false,
            "contextWindow": 123456,
            "cost": {"input": 9.5},
            "headers": {"X-Override": "yes"},
            "thinkingLevelMap": {"high": "max"},
            "samplingParams": {"top_p": 0.5}
          }
        }
      },
      "mock": {
        "baseUrl": "http://127.0.0.1:1/v1",
        "api": "openai-completions",
        "apiKey": "k",
        "models": [{"id": "a", "api": "openai-completions"}],
        "modelOverrides": {
          "a": {
            "contextWindow": 55555,
            "cost": {"output": 3.5},
            "reasoning": true,
            "samplingParams": {"temperature": 0.1}
          }
        }
      }
    }
  })json");
  {
    std::ofstream out(temp / "agent" / "models.json", std::ios::binary);
    out << models.dump();
  }
  Json settings = Json::parse(R"json({
    "defaultProvider": "mock", "defaultModel": "a"
  })json");
  {
    std::ofstream out(temp / "agent" / "settings.json", std::ios::binary);
    out << settings.dump();
  }
  std::vector<std::string> args = {"pi-cpp", "--mode", "rpc", "--agent-dir",
                                   (temp / "agent").string(), "--cwd", (temp / "work").string(),
                                   "--no-session"};
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  auto cli = pi::runtime::detail::parseCli(static_cast<int>(argv.size()), argv.data());
  std::string error;
  auto config = pi::runtime::detail::loadConfig(cli, &error);
  check(error.empty(), "loadConfig error");
  check(!error.empty() || config.registry.providerIds().size() >= 44,
        "builtin catalog provider count");
  const pi::ai::Model* sol = config.registry.findModel("openai", "gpt-6.2-sol");
  check(sol != nullptr, "openai default model exists");
  if (sol) {
    check(sol->name == "Renamed Sol", "modelOverrides name overrides catalog");
    check(!sol->reasoning, "modelOverrides reasoning overrides catalog");
    check(sol->contextWindow == 123456, "modelOverrides contextWindow");
    check(std::abs(sol->cost.input - 9.5) < 1e-9 && sol->cost.output > 0,
          "modelOverrides partial cost merges with catalog");
    check(sol->raw.stringOr("baseUrl") == "http://127.0.0.1:1/v1",
          "provider baseUrl applies to catalog models");
    const Json* headers = sol->raw.find("headers");
    check(headers && headers->isObject() && headers->stringOr("X-Override") == "yes",
          "modelOverrides headers");
    const Json* compat = sol->raw.find("compat");
    check(compat && compat->isObject() && compat->has("supportsStore") &&
              compat->boolOr("supportsStore", true) == false &&
              compat->has("supportsStrictMode"),
          "provider compat merges into catalog model compat");
    const Json* thinking = sol->raw.find("thinkingLevelMap");
    check(thinking && thinking->isObject() && thinking->stringOr("high") == "max" &&
              thinking->has("off"),
          "thinkingLevelMap overrides merge with catalog");
    const Json* sampling = sol->raw.find("samplingParams");
    check(sampling && sampling->isObject() && std::abs(sampling->doubleOr("top_p") - 0.5) < 1e-9,
          "samplingParams override");
  }
  const pi::ai::Model* a = config.registry.findModel("mock", "a");
  check(a != nullptr, "custom model exists");
  if (a) {
    check(a->contextWindow == 55555, "custom model override contextWindow");
    check(a->reasoning, "custom model override reasoning");
    check(std::abs(a->cost.output - 3.5) < 1e-9, "custom model override cost");
    const Json* sampling = a->raw.find("samplingParams");
    check(sampling && std::abs(sampling->doubleOr("temperature") - 0.1) < 1e-9,
          "custom model override samplingParams");
  }
  check(config.hasModel && config.model.provider == "mock" && config.model.id == "a",
        "default selection uses configured custom provider");
  check(config.registry.findModel("amazon-bedrock", "amazon.nova-2-lite-v1:0") != nullptr,
        "builtin catalog includes bedrock model");
  check(config.registry.findModel("anthropic", "claude-opus-5-5") != nullptr,
        "builtin catalog includes anthropic default model");
  check(config.registry.modelsForProvider("openai-codex").size() == 11,
        "builtin catalog codex model count");
  check(config.registry.modelsForProvider("google-ai-ultra").size() == 5,
        "builtin catalog google-ai-ultra model count");
  const auto available = pi::runtime::detail::availableModels(config);
  bool hasBuiltinUnconfigured = false;
  bool hasMock = false;
  for (const auto* model : available) {
    if (!model) continue;
    if (model->provider == "mock" && model->id == "a") hasMock = true;
    if (model->provider == "google" || model->provider == "amazon-bedrock") {
      hasBuiltinUnconfigured = true;
    }
  }
  check(hasMock, "configured mock model available");
  check(!hasBuiltinUnconfigured, "unconfigured builtin providers are not available");

  // Newer remote models-store overlay merges with shipped catalog; older is ignored.
  const int64_t newer = pi::runtime::detail::builtinCatalogGeneratedAtMs() + 1000;
  Json store = Json::object();
  Json openaiStore = Json::object();
  Json remoteModels = Json::array();
  remoteModels.push(Json::parse(R"json({"id":"remote-future","name":"Remote Future","api":"openai-responses","provider":"openai","baseUrl":"https://api.openai.com/v1","reasoning":true,"type":"chat"})json"));
  openaiStore.set("models", std::move(remoteModels));
  openaiStore.set("lastModified", newer);
  openaiStore.set("checkedAt", newer);
  store.set("openai", std::move(openaiStore));
  {
    std::ofstream out(temp / "agent" / "models-store.json", std::ios::binary);
    out << store.dump();
  }
  auto config2 = pi::runtime::detail::loadConfig(cli, &error);
  check(error.empty(), "loadConfig with models-store error");
  check(config2.registry.findModel("openai", "remote-future") != nullptr,
        "newer models-store overlay adds remote model");
  check(config2.registry.findModel("openai", "gpt-6.2-sol") != nullptr,
        "models-store overlay keeps catalog models");

  fs::current_path(previousCwd, ec);
  testSetEnv("HOME", previousHome.c_str());
  fs::remove_all(temp, ec);
}


static void testCrashLogRoundTrip(bool* ok) {
  namespace fs = std::filesystem;
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path temp = fs::temp_directory_path() /
                        ("pi-cpp-crash-test-" + std::to_string(stamp));
  std::error_code ec;
  fs::create_directories(temp, ec);
  const std::string path = (temp / "crashes.json").string();

  pi::runtime::CrashRecord record;
  record.timestamp = "2027-01-01T00:00:00Z";
  record.version = "test";
  record.kind = "uncaught_exception";
  record.message = "boom \"quoted\" \\ escape\nnewline";
  record.cwd = temp.string();
  pi::runtime::appendCrashRecord(record, path);

  auto records = pi::runtime::readCrashLog(path);
  bool local = records.size() == 1 && records[0].message == record.message &&
               records[0].kind == "uncaught_exception" && !records[0].notified &&
               records[0].timestamp == "2027-01-01T00:00:00Z";

  pi::runtime::CrashRecord taken;
  local = local && pi::runtime::takeUnnotifiedCrash(&taken, path);
  local = local && taken.notified && taken.message == record.message;
  local = local && !pi::runtime::takeUnnotifiedCrash(&taken, path);
  records = pi::runtime::readCrashLog(path);
  local = local && records.size() == 1 && records[0].notified;

  // Trim to the newest 5 records and drop entries older than 7 days.
  for (int i = 0; i < 8; ++i) {
    pi::runtime::CrashRecord extra;
    char ts[32];
    std::snprintf(ts, sizeof(ts), "2027-01-01T00:%02d:00Z", i);
    extra.timestamp = ts;
    extra.version = "test";
    extra.kind = "signal:SIGSEGV";
    extra.message = "crash-" + std::to_string(i);
    pi::runtime::appendCrashRecord(extra, path);
  }
  records = pi::runtime::readCrashLog(path);
  local = local && records.size() == 5;
  local = local && records.front().message == "crash-3" &&
          records.back().message == "crash-7";

  pi::runtime::CrashRecord expired;
  expired.timestamp = "2020-01-01T00:00:00Z";
  expired.version = "test";
  expired.kind = "uncaught_exception";
  expired.message = "ancient";
  pi::runtime::appendCrashRecord(expired, path);
  records = pi::runtime::readCrashLog(path);
  local = local && records.size() == 5 && records.front().message != "ancient";

  pi::runtime::clearCrashLog(path);
  local = local && pi::runtime::readCrashLog(path).empty();
  fs::remove_all(temp, ec);
  *ok = *ok && local;
}

int main() {
  // Verify standalone Asio is integrated and usable under C++17.
  asio::io_context io;
  bool timerFired = false;
  asio::steady_timer timer(io, std::chrono::milliseconds(1));
  timer.async_wait([&](const asio::error_code& ec) {
    if (!ec) timerFired = true;
  });
  io.run();

  bool ok = timerFired;
  ok = ok && pi::agent::layerVersion().find("pi-cpp-agent") == 0;
  ok = ok && pi::tools::layerVersion().find("pi-cpp-tools") == 0;
  ok = ok && pi::session::layerVersion().find("pi-cpp-session") == 0;
  ok = ok && pi::runtime::layerVersion().find("pi-cpp-runtime") == 0;

  auto adapter = pi::ai::createProtocolAdapter("openai-completions");
  ok = ok && adapter && adapter->apiType() == "openai-completions";
  auto anthropic = pi::ai::createProtocolAdapter("anthropic-messages");
  ok = ok && anthropic && anthropic->apiType() == "anthropic-messages";
  ok = ok && !pi::ai::createProtocolAdapter("unknown-api");
  ok = ok && pi::ai::createProtocolAdapter("google-generative-ai") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("google-vertex") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("openai-responses") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("openai-codex-responses") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("google-interactions") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("azure-openai-responses") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("mistral-conversations") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("pi-messages") != nullptr;
  ok = ok && pi::ai::createProtocolAdapter("bedrock-converse-stream") != nullptr;
  {
    pi::ai::ProviderConfig provider;
    provider.id = "anthropic";
    provider.apiKey = "sk-ant-oat-test-token";
    pi::ai::Model model;
    model.id = "claude-sonnet-4-6";
    model.api = "anthropic-messages";
    model.provider = "anthropic";
    model.baseUrl = "https://api.anthropic.com";
    model.reasoning = true;
    pi::ai::StreamRequest request;
    request.systemPrompt = "system";
    request.reasoningEffort = "high";
    auto prepared = anthropic->buildRequest(provider, model, request);
    bool hasBearer = false, hasBeta = false, hasApiKey = false, hasSystemArray = false;
    for (const auto& header : prepared.headers) {
      if (header.first == "Authorization" && header.second == "Bearer sk-ant-oat-test-token") {
        hasBearer = true;
      }
      if (header.first == "anthropic-beta" &&
          header.second.find("claude-code-20250219") != std::string::npos &&
          header.second.find("oauth-2025-04-20") != std::string::npos &&
          header.second.find("interleaved-thinking-2025-05-14") != std::string::npos) {
        hasBeta = true;
      }
      if (header.first == "x-api-key") hasApiKey = true;
    }
    std::string parseError;
    auto body = pi::ai::Json::parse(prepared.body, &parseError);
    if (parseError.empty() && body.isObject()) {
      const auto* system = body.find("system");
      hasSystemArray = system && system->isArray() && !system->asArray().empty() &&
                       system->asArray()[0].stringOr("text").find("You are Claude Code") == 0;
    }
    ok = ok && hasBearer && hasBeta && !hasApiKey && hasSystemArray;
  }

  using pi::ai::hmacSha256Hex;
  using pi::ai::sha256Hex;
  ok = ok && sha256Hex("abc") ==
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  ok = ok && hmacSha256Hex("key", "The quick brown fox jumps over the lazy dog") ==
                 "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8";

  // Phase 4A auth store / OAuth refresh / credential resolution.
  {
    const auto base = std::filesystem::temp_directory_path() /
                      ("pi-cpp-auth-test-" + std::to_string(
                          std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(base);
    const auto authPath = base / "auth.json";
    const auto fallbackPath = base / "fallback-auth.json";
    pi::runtime::AuthStore store(authPath, fallbackPath);
    std::string error;

    // API key write/read/remove and unknown entry preservation.
    {
      std::ofstream out(authPath);
      out << "{\"keep\":{\"type\":\"api_key\",\"key\":\"other\"}}";
    }
    ok = ok && store.modifyCredential(
                   "mock",
                   [](const std::optional<pi::ai::Json>&) -> std::optional<pi::ai::Json> {
                     auto json = pi::ai::Json::object();
                     json.set("type", "api_key");
                     json.set("key", "key-1");
                     return json;
                   },
                   nullptr, &error);
    std::optional<pi::ai::Json> stored;
    ok = ok && store.readCredential("mock", &stored, &error) && stored.has_value();
    ok = ok && stored && stored->stringOr("key") == "key-1";
    std::optional<pi::ai::Json> kept;
    ok = ok && store.readCredential("keep", &kept, &error) && kept.has_value() &&
         kept->stringOr("key") == "other";
    ok = ok && store.removeCredential("mock", &error);
    stored.reset();
    ok = ok && store.readCredential("mock", &stored, &error) && !stored.has_value();
    ok = ok && store.readCredential("keep", &kept, &error) && kept.has_value();

    // Fallback read without modifying it.
    {
      std::ofstream out(fallbackPath);
      out << "{\"fallback\":{\"type\":\"api_key\",\"key\":\"fallback-key\"}}";
    }
    ok = ok && store.readCredential("fallback", &stored, &error) &&
         stored.has_value() && stored->stringOr("key") == "fallback-key";
    pi::runtime::ResolveOptions resolveOptions;
    const auto fallbackResolved = pi::runtime::resolveProviderCredential(
        "fallback", store, pi::runtime::builtinOAuthFlows(), resolveOptions);
    ok = ok && fallbackResolved.status == pi::runtime::CredentialStatus::Ready &&
         fallbackResolved.value == "fallback-key";

    // Expired OAuth credential refreshes through a registered flow, persists, and
    // preserves unknown fields; an already-valid credential is not refreshed again.
    int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
    {
      const auto expired = pi::ai::Json::parse(
          "{\"type\":\"oauth\",\"access\":\"old-access\",\"refresh\":\"old-refresh\","
          "\"expires\":" + std::to_string(now - 1000) +
          ",\"customField\":\"keep\"}");
      ok = ok && store.modifyCredential(
                     "oauthmock",
                     [&](const std::optional<pi::ai::Json>&) -> std::optional<pi::ai::Json> {
                       return expired;
                     },
                     nullptr, &error);
    }
    pi::runtime::OAuthFlowRegistry flows;
    int refreshCalls = 0;
    pi::runtime::OAuthFlow flow;
    flow.providerId = "oauthmock";
    flow.refresh = [&](const pi::ai::Json& current, pi::ai::Json* updated,
                       std::string* refreshError) -> bool {
      ++refreshCalls;
      if (current.stringOr("customField") != "keep") {
        if (refreshError) *refreshError = "lost custom field";
        return false;
      }
      auto json = pi::ai::Json::object();
      json.set("type", "oauth");
      json.set("access", "new-access");
      json.set("refresh", "new-refresh");
      json.set("expires", now + 3600 * 1000);
      json.set("customField", "keep");
      *updated = std::move(json);
      return true;
    };
    flow.applyAuth = [](const pi::ai::Json& credential, pi::ai::ProviderConfig* provider) {
      provider->apiKey = credential.stringOr("access");
    };
    flows.registerFlow(flow);
    resolveOptions.allowRefresh = true;
    auto resolved = pi::runtime::resolveProviderCredential("oauthmock", store, flows,
                                                          resolveOptions);
    ok = ok && resolved.status == pi::runtime::CredentialStatus::Ready &&
         resolved.type == pi::runtime::CredentialType::OAuth &&
         resolved.value == "new-access" && refreshCalls == 1;
    stored.reset();
    ok = ok && store.readCredential("oauthmock", &stored, &error) && stored.has_value() &&
         stored->stringOr("access") == "new-access" &&
         stored->stringOr("customField") == "keep";
    resolved = pi::runtime::resolveProviderCredential("oauthmock", store, flows, resolveOptions);
    ok = ok && resolved.status == pi::runtime::CredentialStatus::Ready &&
         resolved.value == "new-access" && refreshCalls == 1;

    // Failed refresh preserves the stored credential and reports invalid.
    {
      const auto expired = pi::ai::Json::parse(
          "{\"type\":\"oauth\",\"access\":\"old2\",\"refresh\":\"r2\",\"expires\":" +
          std::to_string(now - 2000) + "}");
      ok = ok && store.modifyCredential(
                     "failoauth",
                     [&](const std::optional<pi::ai::Json>&) -> std::optional<pi::ai::Json> {
                       return expired;
                     },
                     nullptr, &error);
    }
    pi::runtime::OAuthFlow failing;
    failing.providerId = "failoauth";
    failing.refresh = [](const pi::ai::Json&, pi::ai::Json*, std::string* refreshError) {
      if (refreshError) *refreshError = "refresh denied";
      return false;
    };
    flows.registerFlow(failing);
    resolved = pi::runtime::resolveProviderCredential("failoauth", store, flows,
                                                      resolveOptions);
    ok = ok && resolved.status == pi::runtime::CredentialStatus::Invalid &&
         resolved.error.find("refresh denied") != std::string::npos;
    stored.reset();
    ok = ok && store.readCredential("failoauth", &stored, &error) && stored.has_value() &&
         stored->stringOr("access") == "old2";

    // allowRefresh=false keeps an expired OAuth credential readable for check --no-refresh.
    pi::runtime::ResolveOptions noRefreshOptions;
    noRefreshOptions.allowRefresh = false;
    resolved = pi::runtime::resolveProviderCredential("failoauth", store, flows,
                                                      noRefreshOptions);
    ok = ok && resolved.status == pi::runtime::CredentialStatus::Ready &&
         resolved.value == "old2";

    // !command API key resolution (and failed command invalid).
    {
      auto json = pi::ai::Json::object();
      json.set("type", "api_key");
      json.set("key", "!echo cmd-key");
      ok = ok && store.modifyCredential(
                     "cmd",
                     [&](const std::optional<pi::ai::Json>&) -> std::optional<pi::ai::Json> {
                       return json;
                     },
                     nullptr, &error);
      auto bad = pi::ai::Json::object();
      bad.set("type", "api_key");
      bad.set("key", "!exit 3");
      ok = ok && store.modifyCredential(
                     "badcmd",
                     [&](const std::optional<pi::ai::Json>&) -> std::optional<pi::ai::Json> {
                       return bad;
                     },
                     nullptr, &error);
    }
    resolved = pi::runtime::resolveProviderCredential("cmd", store, flows, resolveOptions);
    ok = ok && resolved.status == pi::runtime::CredentialStatus::Ready &&
         resolved.value == "cmd-key";
    resolved = pi::runtime::resolveProviderCredential("badcmd", store, flows, resolveOptions);
    ok = ok && resolved.status == pi::runtime::CredentialStatus::Invalid &&
         resolved.error.find("stored key did not resolve") != std::string::npos;

    std::filesystem::remove_all(base);
  }

  // Tool argument JSON Schema validation + coercion.
  {
    using pi::ai::Json;
    using pi::ai::validateJsonSchema;
    using pi::ai::validateToolArguments;
    const Json schema = Json::parse(R"json({
      "type":"object",
      "properties":{
        "count":{"type":"integer","minimum":1},
        "items":{"type":"array","items":{"type":"string"}},
        "mode":{"type":"string","enum":["a","b"]},
        "opt":{"type":"string"},
        "nested":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"]}
      },
      "required":["count"],
      "additionalProperties":false
    })json");
    Json validated;
    std::string schemaError;
    ok = ok && validateJsonSchema(schema, Json::parse(R"json({"count":"42","items":"one","mode":"a","opt":null})json"),
                                  &validated, &schemaError);
    if (ok) {
      ok = ok && validated.at("count").isInt() && validated.at("count").asInt() == 42;
      ok = ok && validated.at("items").isArray() &&
           validated.at("items").asArray().size() == 1 &&
           validated.at("items").asArray()[0].asString() == "one";
      ok = ok && !validated.has("opt");
    }
    ok = ok && !validateJsonSchema(schema, Json::parse(R"json({})json"), nullptr, &schemaError) &&
         schemaError.find("count: Missing required property") != std::string::npos;
    ok = ok && !validateJsonSchema(schema, Json::parse(R"json({"count":0})json"), nullptr, &schemaError) &&
         schemaError.find("count: Number must be at least 1") != std::string::npos;
    ok = ok && !validateJsonSchema(schema, Json::parse(R"json({"count":1,"nested":{}})json"),
                                   nullptr, &schemaError) &&
         schemaError.find("nested.name: Missing required property") != std::string::npos;
    ok = ok && !validateJsonSchema(schema, Json::parse(R"json({"count":1,"extra":true})json"),
                                   nullptr, &schemaError) &&
         schemaError.find("extra: Unexpected property") != std::string::npos;
    ok = ok && !validateJsonSchema(schema, Json::parse(R"json({"count":1,"nested":{"name":"x"},"items":["x","x"],"mode":"c"})json"),
                                   nullptr, &schemaError);
    std::string formatted;
    ok = ok && !validateToolArguments("demo", schema, Json::parse(R"json({"count":"bad"})json"),
                                      nullptr, &formatted) &&
         formatted.find("Validation failed for tool \"demo\":") == 0 &&
         formatted.find("Received arguments:") != std::string::npos;
    const Json combinators = Json::parse(R"json({
      "type":"object",
      "properties":{
        "value":{"anyOf":[{"type":"integer"},{"type":"string","pattern":"^ok"}]},
        "ref":{"$ref":"#/$defs/name"}
      },
      "$defs":{"name":{"type":"string","minLength":2}}
    })json");
    Json comboOut;
    ok = ok && validateJsonSchema(combinators, Json::parse(R"json({"value":"okay","ref":"ab"})json"),
                                  &comboOut, &schemaError);
    ok = ok && !validateJsonSchema(combinators, Json::parse(R"json({"value":"nope","ref":"ab"})json"),
                                   nullptr, &schemaError);
    ok = ok && !validateJsonSchema(combinators, Json::parse(R"json({"value":"okay","ref":"a"})json"),
                                   nullptr, &schemaError) &&
         schemaError.find("ref:") == 0;
    const Json dangling = Json::parse(R"json({"type":"object","properties":{"x":{"$ref":"#/$defs/missing"}}})json");
    ok = ok && validateJsonSchema(dangling, Json::parse(R"json({"y":1})json"), nullptr, &schemaError);
    ok = ok && !validateJsonSchema(dangling, Json::parse(R"json({"x":1})json"), nullptr, &schemaError) &&
         schemaError.find("x: Unresolved reference") == 0;

    const std::unordered_map<std::string, Json> externalSchemas = {
        {"https://example.test/schemas/name.json", Json::parse(R"json({"type":"string","minLength":3})json")},
        {"urn:example:point", Json::parse(R"json({"type":"object","properties":{"x":{"type":"integer"}},"required":["x"],"additionalProperties":false})json")},
    };
    const Json externalRef = Json::parse(R"json({
      "type":"object",
      "properties":{
        "name":{"$ref":"https://example.test/schemas/name.json"},
        "point":{"$ref":"urn:example:point"}
      },
      "required":["name","point"]
    })json");
    ok = ok && validateJsonSchema(externalRef, Json::parse(R"json({"name":"abc","point":{"x":1}})json"),
                                  nullptr, &schemaError, &externalSchemas);
    ok = ok && !validateJsonSchema(externalRef, Json::parse(R"json({"name":"ab"})json"),
                                   nullptr, &schemaError, &externalSchemas);
    ok = ok && !validateJsonSchema(externalRef, Json::parse(R"json({"name":"abc","point":{"y":1}})json"),
                                   nullptr, &schemaError, &externalSchemas);
    ok = ok && !validateJsonSchema(externalRef, Json::parse(R"json({"name":"abc"})json"),
                                   nullptr, &schemaError, nullptr);
    const Json externalFragment = Json::parse(R"json({"$ref":"https://example.test/schemas/name.json#"})json");
    ok = ok && validateJsonSchema(externalFragment, Json::parse(R"json("abcd")json"), nullptr, &schemaError,
                                  &externalSchemas);
    const std::unordered_map<std::string, Json> dynamicSchemas = {
        {"https://example.test/tree", Json::parse(R"json({
          "$id":"https://example.test/tree",
          "$dynamicAnchor":"node",
          "type":"object",
          "properties":{
            "data":{"type":"string"},
            "children":{"type":"array","items":{"$dynamicRef":"#node"}}
          },
          "required":["data"]
        })json")},
    };
    const Json strictTree = Json::parse(R"json({
      "$id":"https://example.test/strict-tree",
      "$dynamicAnchor":"node",
      "$ref":"https://example.test/tree",
      "unevaluatedProperties":false
    })json");
    ok = ok && validateJsonSchema(strictTree,
                                  Json::parse(R"json({"data":"root","children":[{"data":"child"}]})json"),
                                  nullptr, &schemaError, &dynamicSchemas);
    ok = ok && !validateJsonSchema(strictTree,
                                   Json::parse(R"json({"data":"root","children":[{"data":"child","extra":1}]})json"),
                                   nullptr, &schemaError, &dynamicSchemas);
    const Json plainTree = dynamicSchemas.at("https://example.test/tree");
    ok = ok && validateJsonSchema(plainTree,
                                  Json::parse(R"json({"data":"root","children":[{"data":"child","extra":1}]})json"),
                                  nullptr, &schemaError, &dynamicSchemas);
    const Json dynamicAnchorRef = Json::parse(R"json({
      "$defs":{"a":{"$dynamicAnchor":"named","type":"string"}},
      "$ref":"#named"
    })json");
    ok = ok && validateJsonSchema(dynamicAnchorRef, Json::parse(R"json("ok")json"), nullptr, &schemaError);
    ok = ok && !validateJsonSchema(dynamicAnchorRef, Json::parse(R"json(1)json"), nullptr, &schemaError);
    const Json dynamicPointerRef = Json::parse(R"json({
      "$defs":{"a":{"type":"integer"}},
      "$dynamicRef":"#/$defs/a"
    })json");
    ok = ok && validateJsonSchema(dynamicPointerRef, Json::parse(R"json(7)json"), nullptr, &schemaError);
    ok = ok && !validateJsonSchema(dynamicPointerRef, Json::parse(R"json("x")json"), nullptr, &schemaError);
    const Json unevaluated = Json::parse(R"json({
      "type":"object",
      "properties":{"name":{"type":"string"}},
      "patternProperties":{"^x-":{"type":"string"}},
      "unevaluatedProperties":false
    })json");
    ok = ok && validateJsonSchema(unevaluated, Json::parse(R"json({"name":"a","x-tag":"b"})json"),
                                  nullptr, &schemaError);
    ok = ok && !validateJsonSchema(unevaluated, Json::parse(R"json({"name":"a","extra":1})json"),
                                   nullptr, &schemaError);
    const Json unevaluatedItems = Json::parse(R"json({
      "type":"array",
      "prefixItems":[{"type":"string"}],
      "items":false,
      "unevaluatedItems":false
    })json");
    ok = ok && validateJsonSchema(unevaluatedItems, Json::parse(R"json(["a"])json"), nullptr, &schemaError);
    ok = ok && !validateJsonSchema(unevaluatedItems, Json::parse(R"json(["a",1])json"), nullptr, &schemaError);

    const Json remoteRefs = Json::parse(R"json({
      "type":"object",
      "properties":{
        "primary":{"$ref":"https://schemas.test/email.json"},
        "secondary":{"$ref":"https://schemas.test/email.json#/$defs/email"}
      },
      "required":["primary","secondary"]
    })json");
    int resolverCalls = 0;
    pi::ai::ExternalSchemaResolver resolver = [&](const std::string& uri) -> Json {
      ++resolverCalls;
      if (uri != "https://schemas.test/email.json") return Json();
      return Json::parse(R"json({
        "type":"string",
        "format":"email",
        "$defs":{"email":{"type":"string","format":"email"}}
      })json");
    };
    ok = ok && validateJsonSchema(remoteRefs,
                                  Json::parse(R"json({"primary":"a@b.co","secondary":"c@d.co"})json"),
                                  nullptr, &schemaError, nullptr, resolver) && resolverCalls == 1;
    ok = ok && !validateJsonSchema(remoteRefs,
                                   Json::parse(R"json({"primary":"bad","secondary":"c@d.co"})json"),
                                   nullptr, &schemaError, nullptr, resolver);
    ok = ok && !validateJsonSchema(remoteRefs,
                                   Json::parse(R"json({"primary":"a@b.co","secondary":"bad"})json"),
                                   nullptr, &schemaError, nullptr, resolver);

    const Json extended = Json::parse(R"json({
      "type":"object",
      "properties":{
        "name":{"type":"string","format":"email"},
        "mode":{"type":"string","default":"fast"},
        "label":{"type":"string"},
        "nested":{"type":"object","properties":{"count":{"type":"integer","default":1}},"required":["count"]}
      },
      "patternProperties":{"^x-":{"type":"string"}},
      "if":{"properties":{"mode":{"const":"slow"}},"required":["mode"]},
      "then":{"properties":{"label":{"type":"string","minLength":3}}},
      "else":{"properties":{"label":{"type":"string","maxLength":2}}}
    })json");
    Json extOut;
    ok = ok && validateJsonSchema(extended,
                                  Json::parse(R"json({"name":"a@b.ok","label":"go","x-tag":"v","nested":{}})json"),
                                  &extOut, &schemaError);
    if (ok) {
      ok = ok && extOut.at("mode").asString() == "fast";
      ok = ok && extOut.at("nested").at("count").asInt() == 1;
      ok = ok && extOut.at("x-tag").asString() == "v";
    }
    ok = ok && !validateJsonSchema(extended, Json::parse(R"json({"name":"bad","nested":{"count":1}})json"),
                                   nullptr, &schemaError) &&
         schemaError.find("String must match format \"email\"") != std::string::npos;
    ok = ok && validateJsonSchema(extended, Json::parse(R"json({"name":"a@b.ok","mode":"slow","label":"long","nested":{"count":1}})json"),
                                  nullptr, &schemaError);
    ok = ok && !validateJsonSchema(extended, Json::parse(R"json({"name":"a@b.ok","mode":"slow","label":"x","nested":{"count":1}})json"),
                                   nullptr, &schemaError);
    ok = ok && validateJsonSchema(extended, Json::parse(R"json({"name":"a@b.ok","mode":"fast","label":"ok","nested":{"count":1}})json"),
                                  nullptr, &schemaError);
    const Json notSchema = Json::parse(R"json({"not":{"type":"string"}})json");
    ok = ok && !validateJsonSchema(notSchema, Json::parse(R"json("nope")json"), nullptr, &schemaError);
    ok = ok && validateJsonSchema(notSchema, Json::parse(R"json(1)json"), nullptr, &schemaError);
    const Json extraKeywords = Json::parse(R"json({
      "type":"object",
      "properties":{
        "name":{"type":"string"},
        "email":{"type":"string"},
        "card":{"type":"string"},
        "cvv":{"type":"string"},
        "tags":{"type":"array","items":{"type":"string"},"contains":{"const":"need"},"minContains":1,"maxContains":2}
      },
      "propertyNames":{"pattern":"^[a-z_]+$"},
      "dependentRequired":{"email":["name"]},
      "dependentSchemas":{"card":{"required":["cvv"]}}
    })json");
    ok = ok && validateJsonSchema(extraKeywords,
                                  Json::parse(R"json({"name":"n","email":"e","tags":["need","x"]})json"),
                                  nullptr, &schemaError);
    ok = ok && !validateJsonSchema(extraKeywords,
                                   Json::parse(R"json({"email":"e"})json"), nullptr, &schemaError) &&
         schemaError.find("name: Missing required property") != std::string::npos;
    ok = ok && !validateJsonSchema(extraKeywords,
                                   Json::parse(R"json({"card":"4111"})json"), nullptr, &schemaError) &&
         schemaError.find("cvv") != std::string::npos;
    ok = ok && !validateJsonSchema(extraKeywords,
                                   Json::parse(R"json({"Bad-Key":"x"})json"), nullptr, &schemaError);
    ok = ok && !validateJsonSchema(extraKeywords,
                                   Json::parse(R"json({"tags":["x"]})json"), nullptr, &schemaError) &&
         schemaError.find("contain") != std::string::npos;
    ok = ok && !validateJsonSchema(extraKeywords,
                                   Json::parse(R"json({"tags":["need","need","need"]})json"), nullptr, &schemaError) &&
         schemaError.find("contain") != std::string::npos;
  }

  testSettingsKeysParsing(&ok);
  testModelCatalogAndOverrides(&ok);
  testCrashLogRoundTrip(&ok);

  if (ok) {
    std::cout << "core layer/asio tests passed\n";
    return 0;
  }
  std::cerr << "core layer/asio tests failed (timerFired=" << timerFired << ")\n";
  return 1;
}
