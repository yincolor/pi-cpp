#pragma once

#include <string>

#include "pi/ai/json.hpp"

namespace pi::ai {

// Validate (and coerce) tool arguments against a JSON Schema subset matching
// pi's tool argument validation (pi-schema compile({coerce:true})).
// On failure returns false and fills `error` with the model-facing message
// `Validation failed for tool "<toolName>": ...`.
bool validateToolArguments(const std::string& toolName, const Json& schema, const Json& arguments,
                           Json* validated, std::string* error);

// Exposed for testing: validate without formatting tool name wrapper.
bool validateJsonSchema(const Json& schema, const Json& value, Json* validated,
                        std::string* error);

}  // namespace pi::ai
