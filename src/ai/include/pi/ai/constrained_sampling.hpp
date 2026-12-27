#pragma once

#include <functional>
#include <string>
#include <vector>

#include "pi/ai/types.hpp"

namespace pi::ai {

struct GrammarConstrainedSampling {
  // "lark" or "regex"
  std::string format;
  std::string definition;
  std::string inputProperty;
};

struct StrictToolResolution {
  bool constrained = false;
  bool strict = false;
  Json parameters;
  std::string error;
};

using UnsupportedStrictSchemaKeywordCheck =
    std::function<bool(const std::string& key, const Json& value)>;

// Mirrors pi-ai's constrained-sampling helpers.
bool makeStrictJsonSchema(const Json& schema, Json* out, std::string* error,
                          const UnsupportedStrictSchemaKeywordCheck& isUnsupportedKeyword = {});
StrictToolResolution resolveJsonSchemaStrictSampling(const ToolDefinition& tool,
                                                     bool supportsStrictMode);
StrictToolResolution resolveJsonSchemaStrictSampling(
    const ToolDefinition& tool, bool supportsStrictMode,
    const UnsupportedStrictSchemaKeywordCheck& isUnsupportedKeyword);
// Returns true for a tool that asks for strict JSON-schema sampling only when possible.
bool prefersJsonSchemaStrictSampling(const ToolDefinition& tool);
bool resolveGrammarConstrainedSampling(const ToolDefinition& tool, bool supportsGrammar,
                                       GrammarConstrainedSampling* out, std::string* error);

std::string grammarToolInputStart(const std::string& inputProperty);
std::string escapeJsonStringContent(const std::string& text);

struct GrammarToolInputBuffer {
  std::string input;
  std::string inputProperty;
  bool started = false;
  bool closed = false;

  // Returns the JSON arguments delta to append, or empty string.
  std::string append(const std::string& inputDelta);
  // Closes the JSON arguments; finalInput optionally replaces/continues input.
  // Returns delta (possibly empty). Throws std::runtime_error on inconsistent input.
  std::string close(const std::string* finalInput, std::string* error);
};

// OpenAI's prompt_cache_key limit is 64 Unicode code points (not bytes).
std::string clampPromptCacheKey(const std::string& key);

}  // namespace pi::ai
