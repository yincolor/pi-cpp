// Unit tests for the built-in model catalog (per-provider slicing, shared
// provider views, snapshot shape). Guards the memory-refactor contract in
// src/runtime/src/builtin_catalog.cpp.
#include "builtin_catalog.hpp"

#include <cassert>
#include <iostream>
#include <set>
#include <string>

using namespace pi::runtime::detail;

static void testCatalogProviders(bool* ok) {
  const auto& providers = builtinCatalogProviders();
  *ok = *ok && providers.size() == 44;
  std::set<std::string> ids;
  for (const auto& provider : providers) {
    *ok = *ok && !provider.id.empty();
    *ok = *ok && ids.insert(provider.id).second;
    *ok = *ok && provider.builtin;
    *ok = *ok && !provider.available;
    *ok = *ok && !provider.models.empty();
    // Models ordered as generated; ids unique per provider.
    std::set<std::string> modelIds;
    for (const auto& model : provider.models) {
      *ok = *ok && !model.id.empty();
      *ok = *ok && model.provider.empty() || model.provider == provider.id;
      *ok = *ok && modelIds.insert(model.id).second;
    }
  }
  // Well-known catalog members.
  *ok = *ok && findBuiltinCatalogProvider("deepseek") != nullptr;
  *ok = *ok && findBuiltinCatalogProvider("openrouter") != nullptr;
  *ok = *ok && findBuiltinCatalogProvider("no-such-provider") == nullptr;
  const pi::ai::ProviderConfig* deepseek = findBuiltinCatalogProvider("deepseek");
  *ok = *ok && deepseek->api == "openai-completions";
}

static void testSharedProviders(bool* ok) {
  const auto& providers = builtinCatalogProviders();
  const auto& shared = builtinCatalogSharedProviders();
  *ok = *ok && shared.size() == providers.size();
  // Zero-copy: aliasing shared_ptr views over the static catalog elements.
  for (size_t i = 0; i < providers.size(); ++i) {
    *ok = *ok && shared[i] != nullptr;
    *ok = *ok && shared[i].get() == &providers[i];
    *ok = *ok && shared[i]->id == providers[i].id;
  }
}

static void testDefaults(bool* ok) {
  const auto& defaults = defaultModelPerProvider();
  *ok = *ok && !defaults.empty();
  const auto deepseek = defaults.find("deepseek");
  *ok = *ok && deepseek != defaults.end() && !deepseek->second.empty();
  *ok = *ok && builtinCatalogGeneratedAtMs() > 0;
}

static void testSnapshot(bool* ok) {
  const pi::ai::Json& snapshot = builtinCatalogSnapshot();
  *ok = *ok && snapshot.isObject();
  *ok = *ok && snapshot.intOr("generatedAtMs") == builtinCatalogGeneratedAtMs();
  const pi::ai::Json* providers = snapshot.find("providers");
  *ok = *ok && providers && providers->isObject();
  if (!providers || !providers->isObject()) return;
  const pi::ai::Json* deepseek = providers->find("deepseek");
  *ok = *ok && deepseek && deepseek->isObject();
  if (!deepseek) return;
  *ok = *ok && !deepseek->stringOr("name").empty();
  const pi::ai::Json* models = deepseek->find("models");
  *ok = *ok && models && models->isArray() && !models->asArray().empty();
  if (!models || !models->isArray()) return;
  for (const auto& model : models->asArray()) {
    *ok = *ok && model.isObject();
    *ok = *ok && !model.stringOr("id").empty();
    *ok = *ok && !model.stringOr("name").empty();
    *ok = *ok && !model.stringOr("api").empty();
    *ok = *ok && model.stringOr("provider") == "deepseek";
    *ok = *ok && model.stringOr("type") == "chat";
    *ok = *ok && model.find("cost") != nullptr;
  }
}

int main() {
  bool ok = true;
  testCatalogProviders(&ok);
  testSharedProviders(&ok);
  testDefaults(&ok);
  testSnapshot(&ok);
  if (ok) {
    std::cout << "builtin catalog tests passed\n";
    return 0;
  }
  std::cerr << "builtin catalog tests failed\n";
  return 1;
}
