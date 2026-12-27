#pragma once

#include <functional>
#include <string>
#include <unordered_map>

#include "pi/ai/json.hpp"

namespace pi::ai {

// Optional lazy resolver for external schema documents referenced by $ref or
// $dynamicRef. The callback receives the document URI (without fragment) and
// returns the schema value, or a null Json when it cannot be resolved. Core
// validation never performs network I/O itself; callers inject a loader.
using ExternalSchemaResolver = std::function<Json(const std::string&)>;

// Validate (and coerce) tool arguments against a JSON Schema subset matching
// pi's tool argument validation (pi-schema compile({coerce:true})).
// On failure returns false and fills `error` with the model-facing message
// `Validation failed for tool "<toolName>": ...`.
bool validateToolArguments(const std::string& toolName, const Json& schema, const Json& arguments,
                           Json* validated, std::string* error,
                           const std::unordered_map<std::string, Json>* externalSchemas = nullptr,
                           const ExternalSchemaResolver& resolver = {});

// Exposed for testing: validate without formatting tool name wrapper.
bool validateJsonSchema(const Json& schema, const Json& value, Json* validated,
                        std::string* error,
                        const std::unordered_map<std::string, Json>* externalSchemas = nullptr,
                        const ExternalSchemaResolver& resolver = {});

}  // namespace pi::ai
