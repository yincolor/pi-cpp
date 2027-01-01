#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "pi/ai/json.hpp"
#include "pi/ai/types.hpp"

namespace pi::runtime::detail {

// Generation timestamp of the shipped pi-ai model catalog (Unix ms, 0 if unknown).
int64_t builtinCatalogGeneratedAtMs();

// Built-in provider catalogs converted to provider configs (models ordered as
// in the generated catalog data). Providers are marked builtin=true and
// available=false until credentials are configured.
const std::vector<pi::ai::ProviderConfig>& builtinCatalogProviders();
// Shared immutable views over the static catalog providers for zero-copy
// registration into ModelRegistry copies.
const std::vector<std::shared_ptr<const pi::ai::ProviderConfig>>&
builtinCatalogSharedProviders();
const pi::ai::ProviderConfig* findBuiltinCatalogProvider(const std::string& id);
const std::map<std::string, std::string>& defaultModelPerProvider();

// Built-in catalog in pi-ai `MODELS`/`IMAGE_MODELS`/`CLASSIFIER_MODELS` shape:
// { generatedAtMs, providers: { id: { name, baseUrl, defaultModel, models: [...] } } }
// Model entries are the generated catalog objects (id/name/api/provider/.../type).
const pi::ai::Json& builtinCatalogSnapshot();

}  // namespace pi::runtime::detail
