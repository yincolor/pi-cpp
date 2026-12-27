#include "pi/ai/constrained_sampling.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <stdexcept>

namespace pi::ai {

namespace {

const std::vector<std::string>& unsupportedStrictKeys() {
  static const std::vector<std::string> keys = {
      "$ref",          "$dynamicRef",  "$dynamicAnchor",    "$defs",
      "definitions",       "allOf",
      "oneOf",         "patternProperties", "dependentSchemas", "dependencies",
      "unevaluatedProperties", "unevaluatedItems", "propertyNames", "contains", "prefixItems",
      "not",           "if",           "then",              "else",
  };
  return keys;
}

bool hasTypeContaining(const Json& schema, const char* wanted) {
  const Json* type = schema.find("type");
  if (!type) return false;
  if (type->isString()) return type->asString() == wanted;
  if (type->isArray()) {
    for (const auto& item : type->asArray()) {
      if (item.isString() && item.asString() == wanted) return true;
    }
  }
  return false;
}

bool isStructuredSchema(const Json& schema) {
  if (!schema.isObject()) return false;
  const Json* type = schema.find("type");
  bool objectOrArray = false;
  if (type && type->isString()) {
    objectOrArray = type->asString() == "object" || type->asString() == "array";
  } else if (type && type->isArray()) {
    for (const auto& item : type->asArray()) {
      if (item.isString() && (item.asString() == "object" || item.asString() == "array")) {
        objectOrArray = true;
      }
    }
  }
  return objectOrArray || schema.find("properties") != nullptr || schema.find("items") != nullptr;
}

bool schemaAllowsNull(const Json& schema) {
  if (!schema.isObject()) return false;
  if (schema.find("const") && schema.find("const")->isNull()) return true;
  if (hasTypeContaining(schema, "null")) return true;
  if (const Json* enumValue = schema.find("enum"); enumValue && enumValue->isArray()) {
    for (const auto& item : enumValue->asArray()) {
      if (item.isNull()) return true;
    }
  }
  if (const Json* anyOf = schema.find("anyOf"); anyOf && anyOf->isArray()) {
    for (const auto& variant : anyOf->asArray()) {
      if (schemaAllowsNull(variant)) return true;
    }
  }
  return false;
}

bool makeStrictNode(Json& schema, std::string* error,
                    const UnsupportedStrictSchemaKeywordCheck& isUnsupportedKeyword) {
  if (!schema.isObject()) {
    *error = "boolean schemas are unsupported";
    return false;
  }
  for (const auto& key : unsupportedStrictKeys()) {
    if (schema.find(key) != nullptr) {
      *error = key + " schemas are unsupported";
      return false;
    }
  }
  if (isUnsupportedKeyword) {
    for (const auto& kv : schema.asObject()) {
      if (isUnsupportedKeyword(kv.first, kv.second)) {
        *error = kv.first + ": " + kv.second.dump() + " is unsupported";
        return false;
      }
    }
  }
  const Json* type = schema.find("type");
  const Json* anyOf = schema.find("anyOf");
  const Json* enumValue = schema.find("enum");
  if ((!type || type->isNull()) && (!anyOf || anyOf->isNull()) &&
      (!enumValue || enumValue->isNull())) {
    *error = "schemas without a type are unsupported";
    return false;
  }

  if (anyOf && !anyOf->isNull()) {
    if (!anyOf->isArray() || anyOf->asArray().empty()) {
      *error = "anyOf must contain at least one schema";
      return false;
    }
    for (auto& entry : schema.asObject()) {
      if (entry.first != "anyOf") continue;
      for (auto& variant : entry.second.asArray()) {
        if (isStructuredSchema(variant)) {
          *error = "object and array unions are unsupported";
          return false;
        }
        if (!makeStrictNode(variant, error, isUnsupportedKeyword)) return false;
      }
    }
  }

  if (const Json* items = schema.find("items"); items && !items->isNull()) {
    if (items->isArray()) {
      *error = "tuple schemas are unsupported";
      return false;
    }
    for (auto& entry : schema.asObject()) {
      if (entry.first != "items") continue;
      if (!makeStrictNode(entry.second, error, isUnsupportedKeyword)) return false;
    }
  }

  const bool isObjectSchema = type && type->isString() && type->asString() == "object";
  const Json* properties = schema.find("properties");
  if (properties && !isObjectSchema) {
    *error = "properties require type object";
    return false;
  }
  if (!isObjectSchema) return true;

  if (const Json* additional = schema.find("additionalProperties");
      additional && !(additional->isBool() && !additional->asBool())) {
    *error = "schema-valued or true additionalProperties is unsupported";
    return false;
  }
  if (properties && !properties->isObject()) {
    *error = "object properties must be a schema map";
    return false;
  }
  if (const Json* required = schema.find("required"); required && !required->isNull()) {
    if (!required->isArray()) {
      *error = "object required must be a string array";
      return false;
    }
    for (const auto& item : required->asArray()) {
      if (!item.isString()) {
        *error = "object required must be a string array";
        return false;
      }
    }
  }

  std::vector<std::string> propertyNames;
  if (properties && properties->isObject()) {
    for (const auto& kv : properties->asObject()) propertyNames.push_back(kv.first);
  }
  std::vector<std::string> requiredList;
  if (const Json* required = schema.find("required"); required && required->isArray()) {
    for (const auto& item : required->asArray()) requiredList.push_back(item.asString());
  }
  for (const auto& key : requiredList) {
    if (std::find(propertyNames.begin(), propertyNames.end(), key) == propertyNames.end()) {
      *error = "required contains an unknown property";
      return false;
    }
  }

  // Recurse and make every property required; optional non-nullable properties
  // become anyOf [property, null] just like pi-ai's strict schema maker.
  if (properties) {
    for (auto& entry : schema.asObject()) {
      if (entry.first != "properties") continue;
      for (auto& kv : entry.second.asObject()) {
        if (!makeStrictNode(kv.second, error, isUnsupportedKeyword)) return false;
        const bool required = std::find(requiredList.begin(), requiredList.end(), kv.first) !=
                              requiredList.end();
        if (!required && !schemaAllowsNull(kv.second)) {
          Json nullable = Json::object();
          nullable.set("type", "null");
          Json wrapped = Json::object();
          wrapped.set("anyOf", Json::array({kv.second, nullable}));
          kv.second = std::move(wrapped);
        }
      }
    }
  }
  Json requiredArray = Json::array();
  for (const auto& name : propertyNames) requiredArray.push(std::string(name));
  schema.set("required", std::move(requiredArray));
  schema.set("additionalProperties", false);
  return true;
}

std::string trimCopy(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
  size_t end = value.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
  return value.substr(begin, end - begin);
}

bool inferGrammarInputProperty(const Json& parameters, std::string* property,
                              std::string* error) {
  if (!parameters.isObject() || parameters.stringOr("type") != "object") {
    *error = "grammar constrained sampling requires an object parameter schema";
    return false;
  }
  const Json* required = parameters.find("required");
  if (!required || !required->isArray() || required->asArray().size() != 1 ||
      !required->asArray()[0].isString()) {
    *error = "grammar constrained sampling requires exactly one required string property";
    return false;
  }
  const std::string name = required->asArray()[0].asString();
  const Json* properties = parameters.find("properties");
  const Json* propertySchema = properties && properties->isObject() ? properties->find(name) : nullptr;
  if (!propertySchema) {
    *error = "grammar constrained sampling requires a properties entry for " + name;
    return false;
  }
  if (!propertySchema->isObject() || propertySchema->stringOr("type") != "string") {
    *error = "grammar constrained sampling property " + name + " must have type string";
    return false;
  }
  *property = name;
  return true;
}

}  // namespace

bool makeStrictJsonSchema(const Json& schema, Json* out, std::string* error,
                          const UnsupportedStrictSchemaKeywordCheck& isUnsupportedKeyword) {
  if (!schema.isObject()) {
    if (error) *error = "root schema must have type object";
    return false;
  }
  Json cloned = schema;
  std::string localError;
  if (!makeStrictNode(cloned, &localError, isUnsupportedKeyword)) {
    if (error) *error = localError;
    return false;
  }
  if (cloned.stringOr("type") != "object") {
    if (error) *error = "root schema must have type object";
    return false;
  }
  if (out) *out = std::move(cloned);
  return true;
}

StrictToolResolution resolveJsonSchemaStrictSampling(const ToolDefinition& tool,
                                                     bool supportsStrictMode) {
  return resolveJsonSchemaStrictSampling(tool, supportsStrictMode,
                                         UnsupportedStrictSchemaKeywordCheck());
}

StrictToolResolution resolveJsonSchemaStrictSampling(
    const ToolDefinition& tool, bool supportsStrictMode,
    const UnsupportedStrictSchemaKeywordCheck& isUnsupportedKeyword) {
  StrictToolResolution result;
  result.parameters = tool.parameters;
  if (!tool.constrainedSampling.isObject() ||
      tool.constrainedSampling.stringOr("type") != "json_schema") {
    return result;
  }
  result.constrained = true;
  const std::string strict = tool.constrainedSampling.stringOr("strict");
  Json strictSchema;
  std::string schemaError;
  if (supportsStrictMode) {
    if (makeStrictJsonSchema(tool.parameters, &strictSchema, &schemaError,
                             isUnsupportedKeyword)) {
      result.strict = true;
      result.parameters = std::move(strictSchema);
      return result;
    }
    if (strict != "require") return result;
    result.error = "Tool \"" + tool.name +
                   "\" requires JSON-schema constrained sampling, but " + schemaError + ".";
    return result;
  }
  if (strict == "require") {
    result.error = "Tool \"" + tool.name +
                   "\" requires JSON-schema constrained sampling, but strict tools are unsupported.";
  }
  return result;
}

bool prefersJsonSchemaStrictSampling(const ToolDefinition& tool) {
  return tool.constrainedSampling.isObject() &&
         tool.constrainedSampling.stringOr("type") == "json_schema" &&
         tool.constrainedSampling.stringOr("strict") == "prefer";
}

bool resolveGrammarConstrainedSampling(const ToolDefinition& tool, bool supportsGrammar,
                                       GrammarConstrainedSampling* out, std::string* error) {
  if (!tool.constrainedSampling.isObject() ||
      tool.constrainedSampling.stringOr("type") != "grammar") {
    return false;
  }
  if (!supportsGrammar) return false;

  std::string lark;
  std::string regex;
  if (const Json* variants = tool.constrainedSampling.find("variants");
      variants && variants->isObject()) {
    lark = trimCopy(variants->stringOr("openai_lark"));
    regex = trimCopy(variants->stringOr("openai_regex"));
  }
  const bool hasLark = !lark.empty();
  const bool hasRegex = !regex.empty();
  if (!hasLark && !hasRegex) {
    if (error) {
      *error = "Tool \"" + tool.name +
               "\" cannot use grammar constrained sampling: no supported grammar variant was provided.";
    }
    return false;
  }
  std::string inputProperty;
  std::string inferError;
  if (!inferGrammarInputProperty(tool.parameters, &inputProperty, &inferError)) {
    if (error) {
      *error = "Tool \"" + tool.name + "\" cannot use grammar constrained sampling: " +
               inferError + ".";
    }
    return false;
  }
  if (out) {
    out->format = hasLark ? "lark" : "regex";
    out->definition = hasLark ? lark : regex;
    out->inputProperty = inputProperty;
  }
  return true;
}

std::string escapeJsonStringContent(const std::string& text) {
  std::string escaped;
  escaped.reserve(text.size() + 8);
  static const char* hex = "0123456789abcdef";
  for (unsigned char c : text) {
    switch (c) {
      case '"': escaped += "\\\""; break;
      case '\\': escaped += "\\\\"; break;
      case '\b': escaped += "\\b"; break;
      case '\f': escaped += "\\f"; break;
      case '\n': escaped += "\\n"; break;
      case '\r': escaped += "\\r"; break;
      case '\t': escaped += "\\t"; break;
      default:
        if (c < 0x20) {
          escaped += "\\u00";
          escaped.push_back(hex[(c >> 4) & 0xF]);
          escaped.push_back(hex[c & 0xF]);
        } else {
          escaped.push_back(static_cast<char>(c));
        }
    }
  }
  return escaped;
}

std::string grammarToolInputStart(const std::string& inputProperty) {
  return "{\"" + escapeJsonStringContent(inputProperty) + "\":\"";
}

std::string GrammarToolInputBuffer::append(const std::string& inputDelta) {
  if (closed) {
    throw std::runtime_error("grammar tool input for property \"" + inputProperty +
                             "\" changed after it was closed");
  }
  if (inputDelta.empty()) return {};
  input += inputDelta;
  std::string delta;
  if (!started) {
    started = true;
    delta = grammarToolInputStart(inputProperty);
  }
  delta += escapeJsonStringContent(inputDelta);
  return delta;
}

std::string GrammarToolInputBuffer::close(const std::string* finalInput, std::string* error) {
  if (closed) {
    if (!finalInput || *finalInput == input) return {};
    if (error) {
      *error = "grammar tool input for property \"" + inputProperty +
               "\" changed after it was closed";
    }
    return {};
  }
  std::string delta;
  if (!started) {
    started = true;
    delta = grammarToolInputStart(inputProperty);
  }
  if (finalInput) {
    if (finalInput->rfind(input, 0) != 0) {
      if (error) {
        *error = "grammar tool input for property \"" + inputProperty +
                 "\" changed non-monotonically";
      }
      return {};
    }
    const std::string rest = finalInput->substr(input.size());
    input = *finalInput;
    delta += escapeJsonStringContent(rest);
  }
  closed = true;
  delta += "\"}";
  return delta;
}

std::string clampPromptCacheKey(const std::string& key) {
  // Count UTF-8 code points (bytes that are not continuation bytes 10xxxxxx).
  size_t count = 0;
  size_t cut = key.size();
  for (size_t i = 0; i < key.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(key[i]);
    if ((c & 0xC0) == 0x80) continue;
    if (count == 64) {
      cut = i;
      break;
    }
    ++count;
  }
  return key.substr(0, cut);
}

}  // namespace pi::ai
