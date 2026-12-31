#include "pi/ai/tool_schema.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <regex>
#include <set>
#include <unordered_map>
#include <sstream>
#include <string>
#include <vector>

namespace pi::ai {

namespace {

struct ValidationError {
  std::vector<std::string> path;
  std::string message;
};

thread_local const std::unordered_map<std::string, Json>* gExternalSchemas = nullptr;
thread_local ExternalSchemaResolver gExternalResolver;
thread_local std::unordered_map<std::string, Json> gFetchedSchemas;
thread_local std::vector<const Json*> gDynamicScope;

struct ResolvedRef {
  const Json* schema = nullptr;
  const Json* root = nullptr;
};

struct EvalInfo {
  std::set<std::string> props;
  bool allProps = false;
  std::set<size_t> items;
  bool allItems = false;
};

std::string formatPath(const std::vector<std::string>& path) {
  if (path.empty()) return "root";
  std::string out;
  for (size_t i = 0; i < path.size(); ++i) {
    if (i > 0) out.push_back('.');
    out += path[i];
  }
  return out;
}

std::vector<std::string> joinPath(const std::vector<std::string>& base, const std::string& segment) {
  std::vector<std::string> out = base;
  out.push_back(segment);
  return out;
}

std::string jsonTypeName(const Json& value) {
  switch (value.type()) {
    case Json::Type::Null: return "null";
    case Json::Type::Bool: return "boolean";
    case Json::Type::Int: return "integer";
    case Json::Type::Double: return "number";
    case Json::Type::String: return "string";
    case Json::Type::Array: return "array";
    case Json::Type::Object: return "object";
  }
  return "unknown";
}

bool jsonEquals(const Json& a, const Json& b) {
  if (a.isNumber() && b.isNumber()) return a.asDouble() == b.asDouble();
  if (a.type() != b.type()) return false;
  switch (a.type()) {
    case Json::Type::Null: return true;
    case Json::Type::Bool: return a.asBool() == b.asBool();
    case Json::Type::String: return a.asString() == b.asString();
    case Json::Type::Array: {
      const auto& av = a.asArray();
      const auto& bv = b.asArray();
      if (av.size() != bv.size()) return false;
      for (size_t i = 0; i < av.size(); ++i) {
        if (!jsonEquals(av[i], bv[i])) return false;
      }
      return true;
    }
    case Json::Type::Object: {
      const auto& ao = a.asObject();
      const auto& bo = b.asObject();
      if (ao.size() != bo.size()) return false;
      for (const auto& kv : ao) {
        const Json* other = b.find(kv.first);
        if (!other || !jsonEquals(kv.second, *other)) return false;
      }
      return true;
    }
    default: break;
  }
  return a.asDouble() == b.asDouble();
}

size_t utf8Length(const std::string& value) {
  size_t count = 0;
  for (unsigned char c : value) {
    if ((c & 0xC0) != 0x80) ++count;
  }
  return count;
}

bool schemaAllowsNull(const Json& schema) {
  if (!schema.isObject()) return true;
  if (schema.boolOr("nullable", false)) return true;
  if (const Json* type = schema.find("type")) {
    if (type->isString() && type->asString() == "null") return true;
    if (type->isArray()) {
      for (const auto& item : type->asArray()) {
        if (item.isString() && item.asString() == "null") return true;
      }
    }
  }
  return false;
}

std::string unescapePointer(const std::string& segment) {
  std::string out;
  for (size_t i = 0; i < segment.size(); ++i) {
    if (segment[i] == '~' && i + 1 < segment.size()) {
      if (segment[i + 1] == '1') {
        out.push_back('/');
        ++i;
        continue;
      }
      if (segment[i + 1] == '0') {
        out.push_back('~');
        ++i;
        continue;
      }
    }
    out.push_back(segment[i]);
  }
  return out;
}

const Json* resolveLocalRef(const Json& root, const std::string& ref) {
  if (ref.size() < 2 || ref.rfind("#/", 0) != 0) return nullptr;
  const Json* current = &root;
  size_t start = 2;
  while (start <= ref.size()) {
    const size_t slash = ref.find('/', start);
    std::string raw = slash == std::string::npos ? ref.substr(start)
                                                 : ref.substr(start, slash - start);
    std::string segment = unescapePointer(raw);
    if (!current->isObject()) return nullptr;
    current = current->find(segment);
    if (!current) return nullptr;
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return current;
}

const Json* findAnchorIn(const Json& node, const std::string& name, bool dynamicOnly) {
  if (node.isObject()) {
    if (const Json* anchor = node.find("$dynamicAnchor");
        anchor && anchor->isString() && anchor->asString() == name) {
      return &node;
    }
    if (!dynamicOnly) {
      if (const Json* anchor = node.find("$anchor");
          anchor && anchor->isString() && anchor->asString() == name) {
        return &node;
      }
    }
    for (const auto& kv : node.asObject()) {
      if (kv.first == "const" || kv.first == "enum" || kv.first == "default" ||
          kv.first == "examples") {
        continue;
      }
      if (const Json* found = findAnchorIn(kv.second, name, dynamicOnly)) return found;
    }
  } else if (node.isArray()) {
    for (const auto& item : node.asArray()) {
      if (const Json* found = findAnchorIn(item, name, dynamicOnly)) return found;
    }
  }
  return nullptr;
}

const Json* resolveFragment(const Json& root, const std::string& fragment) {
  if (fragment.empty()) return &root;
  if (fragment[0] == '/') return resolveLocalRef(root, "#" + fragment);
  return findAnchorIn(root, fragment, false);
}

ResolvedRef resolveRef(const Json& root, const std::string& ref) {
  if (ref.rfind("#", 0) == 0) {
    return {resolveFragment(root, ref.substr(1)), &root};
  }
  const size_t hash = ref.find('#');
  const std::string base = hash == std::string::npos ? ref : ref.substr(0, hash);
  const std::string fragment = hash == std::string::npos ? "" : ref.substr(hash + 1);
  const Json* document = nullptr;
  if (gExternalSchemas) {
    auto it = gExternalSchemas->find(base);
    if (it != gExternalSchemas->end()) {
      document = &it->second;
    } else {
      it = gExternalSchemas->find(ref);
      if (it != gExternalSchemas->end()) {
        return {&it->second, &it->second};
      }
    }
  }
  if (!document && gExternalResolver) {
    auto fetched = gFetchedSchemas.find(base);
    if (fetched == gFetchedSchemas.end()) {
      Json loaded = gExternalResolver(base);
      if (!loaded.isNull()) {
        fetched = gFetchedSchemas.emplace(base, std::move(loaded)).first;
      }
    }
    if (fetched != gFetchedSchemas.end()) document = &fetched->second;
  }
  if (!document) return {};
  if (fragment.empty()) return {document, document};
  return {resolveFragment(*document, fragment), document};
}

ResolvedRef resolveDynamicRef(const Json& root, const std::string& ref) {
  ResolvedRef base = resolveRef(root, ref);
  if (!base.schema) return base;
  const size_t hash = ref.find('#');
  if (hash == std::string::npos) return base;
  const std::string fragment = ref.substr(hash + 1);
  if (fragment.empty() || fragment[0] == '/') return base;
  if (!base.schema->isObject()) return base;
  const Json* anchor = base.schema->find("$dynamicAnchor");
  if (!anchor || !anchor->isString() || anchor->asString() != fragment) return base;
  for (const Json* scopeRoot : gDynamicScope) {
    if (!scopeRoot) continue;
    if (const Json* candidate = findAnchorIn(*scopeRoot, fragment, true)) {
      return {candidate, scopeRoot};
    }
  }
  return base;
}

struct DynamicScopeGuard {
  bool pushed = false;
  explicit DynamicScopeGuard(const Json* root) {
    if (root && (gDynamicScope.empty() || gDynamicScope.back() != root)) {
      gDynamicScope.push_back(root);
      pushed = true;
    }
  }
  ~DynamicScopeGuard() {
    if (pushed) gDynamicScope.pop_back();
  }
};

bool validateInternal(const Json& schema, const Json& value, const Json& root, Json* out,
                      std::vector<ValidationError>* errors, size_t depth,
                      const EvalInfo* inheritedEval = nullptr);

void collectEvaluated(const Json& schema, const Json& value, const Json& root, EvalInfo* info) {
  if (!schema.isObject()) {
    if (schema.isBool() && schema.asBool()) {
      if (value.isObject()) info->allProps = true;
      if (value.isArray()) info->allItems = true;
    }
    return;
  }
  for (const char* refKey : {"$ref", "$dynamicRef"}) {
    const Json* ref = schema.find(refKey);
    if (ref && ref->isString()) {
      ResolvedRef resolved = std::string(refKey) == "$dynamicRef"
                                 ? resolveDynamicRef(root, ref->asString())
                                 : resolveRef(root, ref->asString());
      if (resolved.schema) {
        DynamicScopeGuard scopeGuard(resolved.root);
        collectEvaluated(*resolved.schema, value, *resolved.root, info);
      }
      break;
    }
  }
  if (const Json* allOf = schema.find("allOf"); allOf && allOf->isArray()) {
    for (const auto& branch : allOf->asArray()) collectEvaluated(branch, value, root, info);
  }
  auto mergeMatching = [&](const Json* list, bool exactlyOne) {
    if (!list || !list->isArray()) return;
    int matches = 0;
    for (const auto& branch : list->asArray()) {
      std::vector<ValidationError> scratch;
      Json ignored;
      if (validateInternal(branch, value, root, &ignored, &scratch, 0)) {
        ++matches;
        if (!exactlyOne || matches == 1) collectEvaluated(branch, value, root, info);
      }
    }
  };
  // For oneOf, collect only the single matching branch (validation already ensured exactly one).
  auto mergeOneOf = [&](const Json* list) {
    if (!list || !list->isArray()) return;
    for (const auto& branch : list->asArray()) {
      std::vector<ValidationError> scratch;
      Json ignored;
      if (validateInternal(branch, value, root, &ignored, &scratch, 0)) {
        collectEvaluated(branch, value, root, info);
        break;
      }
    }
  };
  mergeMatching(schema.find("anyOf"), false);
  mergeOneOf(schema.find("oneOf"));
  if (const Json* ifSchema = schema.find("if")) {
    std::vector<ValidationError> scratch;
    Json ignored;
    const bool cond = validateInternal(*ifSchema, value, root, &ignored, &scratch, 0);
    const Json* branch = cond ? schema.find("then") : schema.find("else");
    if (branch) collectEvaluated(*branch, value, root, info);
  }
  if (value.isObject()) {
    const Json* properties = schema.find("properties");
    if (const Json* patternProperties = schema.find("patternProperties");
        patternProperties && patternProperties->isObject()) {
      for (const auto& kv : value.asObject()) {
        for (const auto& pat : patternProperties->asObject()) {
          try {
            if (std::regex_search(kv.first, std::regex(pat.first, std::regex::ECMAScript))) {
              info->props.insert(kv.first);
            }
          } catch (const std::regex_error&) {
          }
        }
      }
    }
    std::set<std::string> named;
    if (properties && properties->isObject()) {
      for (const auto& prop : properties->asObject()) {
        named.insert(prop.first);
        if (value.find(prop.first)) info->props.insert(prop.first);
      }
    }
    if (schema.find("additionalProperties")) {
      for (const auto& kv : value.asObject()) {
        if (named.find(kv.first) == named.end()) info->props.insert(kv.first);
      }
    }
  } else if (value.isArray()) {
    const auto& arr = value.asArray();
    size_t prefixCount = 0;
    bool hasPrefixItems = false;
    if (const Json* prefix = schema.find("prefixItems"); prefix && prefix->isArray()) {
      hasPrefixItems = true;
      prefixCount = std::min(arr.size(), prefix->asArray().size());
      for (size_t i = 0; i < prefixCount; ++i) info->items.insert(i);
    }
    const Json* items = schema.find("items");
    if (items) {
      if (items->isArray()) {
        for (size_t i = 0; i < std::min(arr.size(), items->asArray().size()); ++i) info->items.insert(i);
        if (schema.find("additionalItems")) {
          for (size_t i = items->asArray().size(); i < arr.size(); ++i) info->items.insert(i);
        }
      } else {
        for (size_t i = hasPrefixItems ? prefixCount : 0; i < arr.size(); ++i) info->items.insert(i);
      }
    } else if (const Json* additional = schema.find("additionalItems")) {
      (void)additional;
      for (size_t i = prefixCount; i < arr.size(); ++i) info->items.insert(i);
    }
    if (const Json* contains = schema.find("contains")) {
      for (size_t i = 0; i < arr.size(); ++i) {
        std::vector<ValidationError> scratch;
        Json ignored;
        if (validateInternal(*contains, arr[i], root, &ignored, &scratch, 0)) info->items.insert(i);
      }
    }
  }
}

bool parseNumberString(const std::string& raw, double* out) {
  std::string trimmed = raw;
  const size_t begin = trimmed.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) return false;
  const size_t end = trimmed.find_last_not_of(" \t\r\n");
  trimmed = trimmed.substr(begin, end - begin + 1);
  if (trimmed.empty()) return false;
  char* parseEnd = nullptr;
  const double value = std::strtod(trimmed.c_str(), &parseEnd);
  if (parseEnd == trimmed.c_str() || *parseEnd != '\0' || !std::isfinite(value)) return false;
  *out = value;
  return true;
}

bool coerceToType(const std::string& type, const Json& value, Json* out) {
  if (type == "string") {
    if (value.isNumber()) {
      if (value.isInt()) {
        *out = Json(static_cast<int64_t>(value.asInt()));
      } else {
        std::ostringstream stream;
        stream << value.asDouble();
        *out = Json(stream.str());
      }
      if (value.isDouble() && value.asDouble() == static_cast<int64_t>(value.asDouble())) {
        *out = Json(std::to_string(static_cast<int64_t>(value.asDouble())));
      }
      return true;
    }
    if (value.isBool()) {
      *out = Json(value.asBool() ? "true" : "false");
      return true;
    }
    return false;
  }
  if (type == "number" || type == "integer") {
    if (value.isString()) {
      double parsed = 0;
      if (!parseNumberString(value.asString(), &parsed)) return false;
      if (type == "integer" && parsed != std::floor(parsed)) return false;
      if (parsed == std::floor(parsed) && std::abs(parsed) < 9.0e15) {
        *out = Json(static_cast<int64_t>(parsed));
      } else {
        *out = Json(parsed);
      }
      return true;
    }
    if (type == "integer" && value.isDouble()) {
      const double d = value.asDouble();
      if (d != std::floor(d) || std::abs(d) > 9.0e15) return false;
      *out = Json(static_cast<int64_t>(d));
      return true;
    }
    return false;
  }
  if (type == "boolean") {
    if (value.isString()) {
      std::string lower = value.asString();
      std::transform(lower.begin(), lower.end(), lower.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (lower == "true") {
        *out = Json(true);
        return true;
      }
      if (lower == "false") {
        *out = Json(false);
        return true;
      }
      return false;
    }
    if (value.isNumber()) {
      if (value.asDouble() == 0) {
        *out = Json(false);
        return true;
      }
      if (value.asDouble() == 1) {
        *out = Json(true);
        return true;
      }
    }
    return false;
  }
  if (type == "array") {
    Json wrapped = Json::array();
    wrapped.push(value);
    *out = std::move(wrapped);
    return true;
  }
  if (type == "object") {
    if (value.isString()) {
      std::string parseError;
      Json parsed = Json::parse(value.asString(), &parseError);
      if (parseError.empty() && parsed.isObject()) {
        *out = std::move(parsed);
        return true;
      }
    }
    return false;
  }
  if (type == "null") {
    if (value.isNull()) {
      *out = value;
      return true;
    }
    return false;
  }
  return false;
}

bool validateStringFormat(const std::string& format, const std::string& value) {
  auto fullMatch = [&](const std::string& pattern) {
    try {
      return std::regex_match(value, std::regex(pattern, std::regex::ECMAScript));
    } catch (const std::regex_error&) {
      return true;
    }
  };
  if (format == "date-time") {
    return fullMatch(
        R"(^\d{4}-\d{2}-\d{2}[Tt ]\d{2}:\d{2}:\d{2}(\.\d+)?([Zz]|[+-]\d{2}:\d{2})$)");
  }
  if (format == "date") return fullMatch(R"(^\d{4}-\d{2}-\d{2}$)");
  if (format == "time") {
    return fullMatch(R"(^\d{2}:\d{2}:\d{2}(\.\d+)?([Zz]|[+-]\d{2}:\d{2})?$)");
  }
  if (format == "email") return fullMatch(R"(^[^@\s]+@[^@\s]+\.[^@\s]+$)");
  if (format == "uri" || format == "url") {
    return fullMatch(R"(^[A-Za-z][A-Za-z0-9+.-]*:[^\s]*$)");
  }
  if (format == "uuid") {
    return fullMatch(
        R"(^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$)");
  }
  if (format == "ipv4") {
    return fullMatch(
        R"(^((25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)$)");
  }
  if (format == "hostname") {
    return fullMatch(R"(^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*$)");
  }
  // Unknown formats are ignored, matching permissive JSON Schema validators.
  return true;
}

bool validateInternal(const Json& schema, const Json& value, const Json& root, Json* out,
                      std::vector<ValidationError>* errors, size_t depth,
                      const EvalInfo* inheritedEval) {
  if (depth > 64) {
    errors->push_back({{}, "Schema nesting too deep"});
    return false;
  }
  if (schema.isBool()) {
    if (schema.asBool()) {
      if (out) *out = value;
      return true;
    }
    errors->push_back({{}, "Value is not allowed"});
    return false;
  }
  if (!schema.isObject()) {
    if (out) *out = value;
    return true;
  }

  const Json* ref = nullptr;
  bool isDynamicRef = false;
  if (const Json* plainRef = schema.find("$ref"); plainRef && plainRef->isString()) {
    ref = plainRef;
  } else if (const Json* dynamicRef = schema.find("$dynamicRef");
             dynamicRef && dynamicRef->isString()) {
    ref = dynamicRef;
    isDynamicRef = true;
  }
  if (ref) {
    ResolvedRef resolvedRef = isDynamicRef ? resolveDynamicRef(root, ref->asString())
                                           : resolveRef(root, ref->asString());
    if (!resolvedRef.schema) {
      errors->push_back({{}, "Unresolved reference " + ref->asString()});
      return false;
    }
    DynamicScopeGuard scopeGuard(resolvedRef.root);
    const size_t before = errors->size();
    Json resolved;
    bool ok = validateInternal(*resolvedRef.schema, value, *resolvedRef.root, &resolved, errors,
                               depth + 1);
    if (!ok) return false;
    // Validate any sibling keywords besides $ref/$dynamicRef against the resolved value.
    if (schema.asObject().size() > 1) {
      Json stripped = Json::object();
      bool needsRefEval = false;
      for (const auto& kv : schema.asObject()) {
        if (kv.first == "$ref" || kv.first == "$dynamicRef") continue;
        if (kv.first == "unevaluatedProperties" || kv.first == "unevaluatedItems") {
          needsRefEval = true;
        }
        stripped.set(kv.first, kv.second);
      }
      EvalInfo refEval;
      if (needsRefEval) {
        collectEvaluated(*resolvedRef.schema, resolved, *resolvedRef.root, &refEval);
      }
      Json siblingOut;
      if (!validateInternal(stripped, resolved, root, &siblingOut, errors, depth + 1,
                            needsRefEval ? &refEval : nullptr)) {
        return false;
      }
      resolved = std::move(siblingOut);
    }
    if (out) *out = std::move(resolved);
    return errors->size() == before;
  }

  const size_t initialErrorCount = errors->size();
  Json current = value;

  // Combinators first.
  if (const Json* allOf = schema.find("allOf"); allOf && allOf->isArray()) {
    for (const auto& branch : allOf->asArray()) {
      Json next;
      if (!validateInternal(branch, current, root, &next, errors, depth + 1)) return false;
      current = std::move(next);
    }
  }
  if (const Json* anyOf = schema.find("anyOf"); anyOf && anyOf->isArray()) {
    bool matched = false;
    Json firstMatch;
    std::vector<ValidationError> lastBranchErrors;
    for (const auto& branch : anyOf->asArray()) {
      std::vector<ValidationError> branchErrors;
      Json candidate;
      if (validateInternal(branch, current, root, &candidate, &branchErrors, depth + 1)) {
        if (!matched) firstMatch = std::move(candidate);
        matched = true;
        break;
      }
      lastBranchErrors = std::move(branchErrors);
    }
    if (!matched) {
      if (!lastBranchErrors.empty()) {
        errors->insert(errors->end(), lastBranchErrors.begin(), lastBranchErrors.end());
      } else {
        errors->push_back({{}, "Value does not match any allowed schema"});
      }
      return false;
    }
    current = std::move(firstMatch);
  }
  if (const Json* oneOf = schema.find("oneOf"); oneOf && oneOf->isArray()) {
    int matches = 0;
    Json matchValue;
    for (const auto& branch : oneOf->asArray()) {
      std::vector<ValidationError> branchErrors;
      Json candidate;
      if (validateInternal(branch, current, root, &candidate, &branchErrors, depth + 1)) {
        ++matches;
        if (matches == 1) matchValue = std::move(candidate);
      }
    }
    if (matches != 1) {
      errors->push_back({{}, matches == 0 ? "Value does not match any allowed schema"
                                          : "Value matches more than one schema"});
      return false;
    }
    current = std::move(matchValue);
  }

  if (const Json* notSchema = schema.find("not")) {
    std::vector<ValidationError> scratch;
    Json ignored;
    if (validateInternal(*notSchema, current, root, &ignored, &scratch, depth + 1)) {
      errors->push_back({{}, "Value must not match disallowed schema"});
      return false;
    }
  }

  if (const Json* ifSchema = schema.find("if")) {
    std::vector<ValidationError> scratch;
    Json ignored;
    const bool condition =
        validateInternal(*ifSchema, current, root, &ignored, &scratch, depth + 1);
    const Json* branch = condition ? schema.find("then") : schema.find("else");
    if (branch) {
      Json branchOut;
      if (!validateInternal(*branch, current, root, &branchOut, errors, depth + 1)) {
        return false;
      }
      current = std::move(branchOut);
    }
  }

  // Type handling and coercion.
  std::vector<std::string> allowedTypes;
  bool hasType = false;
  bool allowNull = schema.boolOr("nullable", false);
  if (const Json* type = schema.find("type")) {
    hasType = true;
    if (type->isString()) {
      allowedTypes.push_back(type->asString());
    } else if (type->isArray()) {
      for (const auto& item : type->asArray()) {
        if (item.isString()) allowedTypes.push_back(item.asString());
      }
    }
  }
  if (allowNull && std::find(allowedTypes.begin(), allowedTypes.end(), "null") == allowedTypes.end()) {
    allowedTypes.push_back("null");
  }

  auto matchesType = [&](const Json& candidate, const std::string& type) -> bool {
    if (type == "null") return candidate.isNull();
    if (type == "boolean") return candidate.isBool();
    if (type == "string") return candidate.isString();
    if (type == "number") return candidate.isNumber();
    if (type == "integer") {
      if (candidate.isInt()) return true;
      if (candidate.isDouble()) {
        const double d = candidate.asDouble();
        return d == std::floor(d);
      }
      return false;
    }
    if (type == "array") return candidate.isArray();
    if (type == "object") return candidate.isObject();
    return true;
  };

  if (current.isNull()) {
    const bool nullAllowed = !hasType ? true : (std::find(allowedTypes.begin(), allowedTypes.end(), "null") != allowedTypes.end());
    if (!nullAllowed) {
      std::string expected;
      for (size_t i = 0; i < allowedTypes.size(); ++i) {
        if (i > 0) expected += " or ";
        expected += allowedTypes[i];
      }
      errors->push_back({{}, "Expected " + expected + ", received null"});
      return false;
    }
    if (hasType) {
      // Check remaining constraints (enum/const) even for null.
    }
  } else if (hasType) {
    bool typeOk = false;
    for (const auto& type : allowedTypes) {
      if (matchesType(current, type)) {
        typeOk = true;
        break;
      }
    }
    if (!typeOk) {
      Json coerced;
      bool coercedOk = false;
      for (const auto& type : allowedTypes) {
        std::vector<ValidationError> scratch;
        if (coerceToType(type, current, &coerced)) {
          // Re-run child validation in case wrapped array/object still needs checking.
          coercedOk = true;
          break;
        }
      }
      if (coercedOk) {
        current = std::move(coerced);
        typeOk = false;
        for (const auto& type : allowedTypes) {
          if (matchesType(current, type)) {
            typeOk = true;
            break;
          }
        }
      }
      if (!typeOk) {
        std::string expected;
        for (size_t i = 0; i < allowedTypes.size(); ++i) {
          if (i > 0) expected += " or ";
          expected += allowedTypes[i];
        }
        errors->push_back({{}, "Expected " + expected + ", received " + jsonTypeName(current)});
        return false;
      }
    }
    // Coerce integer double to int representation.
    if (current.isDouble()) {
      const bool integerAllowed = std::find(allowedTypes.begin(), allowedTypes.end(), "integer") != allowedTypes.end();
      const bool numberAllowed = std::find(allowedTypes.begin(), allowedTypes.end(), "number") != allowedTypes.end();
      const double d = current.asDouble();
      if (integerAllowed && !numberAllowed && d == std::floor(d) && std::abs(d) < 9.0e15) {
        current = Json(static_cast<int64_t>(d));
      }
    }
  }

  if (const Json* constValue = schema.find("const")) {
    if (!jsonEquals(current, *constValue)) {
      errors->push_back({{}, "Value must equal " + constValue->dump()});
      return false;
    }
  }
  if (const Json* enumValue = schema.find("enum"); enumValue && enumValue->isArray()) {
    bool found = false;
    for (const auto& candidate : enumValue->asArray()) {
      if (jsonEquals(current, candidate)) {
        found = true;
        break;
      }
    }
    if (!found) {
      errors->push_back({{}, "Value must be one of " + enumValue->dump()});
      return false;
    }
  }

  if (current.isString()) {
    const std::string& stringValue = current.asString();
    const size_t length = utf8Length(stringValue);
    if (const Json* minLength = schema.find("minLength"); minLength && minLength->isNumber()) {
      if (length < static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(minLength->asDouble())))) {
        errors->push_back({{}, "String must be at least " + std::to_string(static_cast<int64_t>(minLength->asDouble())) + " characters"});
        return false;
      }
    }
    if (const Json* maxLength = schema.find("maxLength"); maxLength && maxLength->isNumber()) {
      if (length > static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(maxLength->asDouble())))) {
        errors->push_back({{}, "String must be at most " + std::to_string(static_cast<int64_t>(maxLength->asDouble())) + " characters"});
        return false;
      }
    }
    if (const Json* pattern = schema.find("pattern"); pattern && pattern->isString()) {
      try {
        std::regex regex(pattern->asString(), std::regex::ECMAScript);
        if (!std::regex_search(stringValue, regex)) {
          errors->push_back({{}, "String must match pattern " + pattern->asString()});
          return false;
        }
      } catch (const std::regex_error&) {
        // Invalid schema pattern: ignore, like permissive validators.
      }
    }
    if (const Json* format = schema.find("format"); format && format->isString()) {
      if (!validateStringFormat(format->asString(), stringValue)) {
        errors->push_back({{}, "String must match format \"" + format->asString() + "\""});
        return false;
      }
    }
  } else if (current.isNumber()) {
    const double number = current.asDouble();
    if (const Json* minimum = schema.find("minimum"); minimum && minimum->isNumber()) {
      const double limit = minimum->asDouble();
      const bool exclusive = [&]() {
        const Json* ex = schema.find("exclusiveMinimum");
        return ex && ex->isBool() && ex->asBool();
      }();
      if (exclusive ? !(number > limit) : !(number >= limit)) {
        errors->push_back({{}, "Number must be " + std::string(exclusive ? "greater than " : "at least ") + minimum->dump()});
        return false;
      }
    }
    if (const Json* exclusiveMin = schema.find("exclusiveMinimum");
        exclusiveMin && exclusiveMin->isNumber()) {
      if (!(number > exclusiveMin->asDouble())) {
        errors->push_back({{}, "Number must be greater than " + exclusiveMin->dump()});
        return false;
      }
    }
    if (const Json* maximum = schema.find("maximum"); maximum && maximum->isNumber()) {
      const double limit = maximum->asDouble();
      const bool exclusive = [&]() {
        const Json* ex = schema.find("exclusiveMaximum");
        return ex && ex->isBool() && ex->asBool();
      }();
      if (exclusive ? !(number < limit) : !(number <= limit)) {
        errors->push_back({{}, "Number must be " + std::string(exclusive ? "less than " : "at most ") + maximum->dump()});
        return false;
      }
    }
    if (const Json* exclusiveMax = schema.find("exclusiveMaximum");
        exclusiveMax && exclusiveMax->isNumber()) {
      if (!(number < exclusiveMax->asDouble())) {
        errors->push_back({{}, "Number must be less than " + exclusiveMax->dump()});
        return false;
      }
    }
  } else if (current.isArray()) {
    const auto& array = current.asArray();
    if (const Json* minItems = schema.find("minItems"); minItems && minItems->isNumber()) {
      if (array.size() < static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(minItems->asDouble())))) {
        errors->push_back({{}, "Array must have at least " + std::to_string(static_cast<int64_t>(minItems->asDouble())) + " items"});
        return false;
      }
    }
    if (const Json* maxItems = schema.find("maxItems"); maxItems && maxItems->isNumber()) {
      if (array.size() > static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(maxItems->asDouble())))) {
        errors->push_back({{}, "Array must have at most " + std::to_string(static_cast<int64_t>(maxItems->asDouble())) + " items"});
        return false;
      }
    }
    if (schema.boolOr("uniqueItems", false)) {
      for (size_t i = 0; i < array.size(); ++i) {
        for (size_t j = i + 1; j < array.size(); ++j) {
          if (jsonEquals(array[i], array[j])) {
            errors->push_back({{}, "Array items must be unique"});
            return false;
          }
        }
      }
    }
    if (const Json* prefix = schema.find("prefixItems"); prefix && prefix->isArray()) {
      const Json* items = schema.find("items");
      const Json* additionalItems = schema.find("additionalItems");
      Json outArray = Json::array();
      for (size_t index = 0; index < array.size(); ++index) {
        Json itemOut = array[index];
        const Json* itemSchema = nullptr;
        if (index < prefix->asArray().size()) {
          itemSchema = &prefix->asArray()[index];
        } else if (items) {
          itemSchema = items;
        } else if (additionalItems) {
          itemSchema = additionalItems;
        }
        if (itemSchema) {
          auto beforeErrors = errors->size();
          if (!validateInternal(*itemSchema, array[index], root, &itemOut, errors, depth + 1)) {
            if (errors->size() > beforeErrors) {
              for (size_t k = beforeErrors; k < errors->size(); ++k) {
                auto path = joinPath({}, std::to_string(index));
                path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
                (*errors)[k].path = std::move(path);
              }
            }
            return false;
          }
        }
        outArray.push(std::move(itemOut));
      }
      current = std::move(outArray);
    } else if (const Json* items = schema.find("items")) {
      Json outArray = Json::array();
      for (size_t index = 0; index < array.size(); ++index) {
        if (items->isArray()) {
          // Tuple validation.
          Json itemOut = array[index];
          if (index < items->asArray().size()) {
            if (!validateInternal(items->asArray()[index], array[index], root, &itemOut, errors,
                                  depth + 1)) {
              return false;
            }
          } else if (const Json* additional = schema.find("additionalItems")) {
            if (!validateInternal(*additional, array[index], root, &itemOut, errors, depth + 1)) {
              return false;
            }
          }
          outArray.push(std::move(itemOut));
        } else {
          auto beforeErrors = errors->size();
          Json itemOut;
          if (!validateInternal(*items, array[index], root, &itemOut, errors, depth + 1)) {
            // Prefix child path with array index if the error came from this item.
            if (errors->size() > beforeErrors) {
              for (size_t k = beforeErrors; k < errors->size(); ++k) {
                auto path = joinPath({}, std::to_string(index));
                path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
                (*errors)[k].path = std::move(path);
              }
            }
            return false;
          }
          outArray.push(std::move(itemOut));
        }
      }
      current = std::move(outArray);
    }
    if (const Json* contains = schema.find("contains")) {
      int64_t matches = 0;
      for (const auto& item : current.asArray()) {
        std::vector<ValidationError> scratch;
        Json ignored;
        if (validateInternal(*contains, item, root, &ignored, &scratch, depth + 1)) ++matches;
      }
      int64_t minContains = 1;
      if (const Json* minValue = schema.find("minContains");
          minValue && minValue->isNumber()) {
        minContains = std::max<int64_t>(0, static_cast<int64_t>(minValue->asDouble()));
      }
      int64_t maxContains = -1;
      if (const Json* maxValue = schema.find("maxContains");
          maxValue && maxValue->isNumber()) {
        maxContains = std::max<int64_t>(0, static_cast<int64_t>(maxValue->asDouble()));
      }
      if (matches < minContains) {
        errors->push_back({{}, "Array must contain at least " + std::to_string(minContains) +
                                   (minContains == 1 ? " matching item" : " matching items")});
        return false;
      }
      if (maxContains >= 0 && matches > maxContains) {
        errors->push_back({{}, "Array must contain at most " + std::to_string(maxContains) +
                                   (maxContains == 1 ? " matching item" : " matching items")});
        return false;
      }
    }
  } else if (current.isObject()) {
    const auto& object = current.asObject();
    if (const Json* minProps = schema.find("minProperties"); minProps && minProps->isNumber()) {
      if (object.size() < static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(minProps->asDouble())))) {
        errors->push_back({{}, "Object must have at least " + std::to_string(static_cast<int64_t>(minProps->asDouble())) + " properties"});
        return false;
      }
    }
    if (const Json* maxProps = schema.find("maxProperties"); maxProps && maxProps->isNumber()) {
      if (object.size() > static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(maxProps->asDouble())))) {
        errors->push_back({{}, "Object must have at most " + std::to_string(static_cast<int64_t>(maxProps->asDouble())) + " properties"});
        return false;
      }
    }
    const Json* properties = schema.find("properties");
    if (!properties || !properties->isObject()) properties = nullptr;
    // Apply property defaults (annotation-as-coercion, matching pi-schema coercion mode).
    if (properties) {
      Json withDefaults = current;
      bool changed = false;
      for (const auto& prop : properties->asObject()) {
        if (withDefaults.find(prop.first)) continue;
        if (!prop.second.isObject()) continue;
        const Json* defaultValue = prop.second.find("default");
        if (!defaultValue) continue;
        Json coerced;
        std::vector<ValidationError> scratch;
        if (validateInternal(prop.second, *defaultValue, root, &coerced, &scratch, depth + 2)) {
          withDefaults.set(prop.first, std::move(coerced));
        } else {
          withDefaults.set(prop.first, *defaultValue);
        }
        changed = true;
      }
      if (changed) {
        current = std::move(withDefaults);
        const auto& updatedObject = current.asObject();
        (void)updatedObject;
        // Re-enter validation with the defaults materialized so all downstream checks see them.
        return validateInternal(schema, current, root, out, errors, depth + 1) &&
               errors->size() == initialErrorCount;
      }
    }
    std::vector<std::string> required;
    if (const Json* requiredJson = schema.find("required"); requiredJson && requiredJson->isArray()) {
      for (const auto& item : requiredJson->asArray()) {
        if (item.isString()) required.push_back(item.asString());
      }
    }
    const Json* additional = schema.find("additionalProperties");
    for (const auto& name : required) {
      const Json* foundProperty = current.find(name);
      if (!foundProperty) {
        errors->push_back({joinPath({}, name), "Missing required property"});
        return false;
      }
    }
    Json outObject = Json::object();
    for (const auto& kv : object) {
      const Json* propSchema = properties ? properties->find(kv.first) : nullptr;
      const bool isRequired =
          std::find(required.begin(), required.end(), kv.first) != required.end();
      if (propSchema) {
        if (kv.second.isNull() && !isRequired && !schemaAllowsNull(*propSchema)) {
          // pi-schema coercion treats null on an omitted optional property as omission.
          continue;
        }
        const size_t beforeErrors = errors->size();
        Json propOut;
        if (!validateInternal(*propSchema, kv.second, root, &propOut, errors, depth + 1)) {
          if (errors->size() > beforeErrors) {
            for (size_t k = beforeErrors; k < errors->size(); ++k) {
              auto path = joinPath({}, kv.first);
              path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
              (*errors)[k].path = std::move(path);
            }
          }
          return false;
        }
        outObject.set(kv.first, std::move(propOut));
      } else {
        const Json* patternProperties = schema.find("patternProperties");
        bool patternMatched = false;
        if (patternProperties && patternProperties->isObject()) {
          for (const auto& patternKv : patternProperties->asObject()) {
            try {
              if (!std::regex_search(kv.first,
                                     std::regex(patternKv.first, std::regex::ECMAScript))) {
                continue;
              }
            } catch (const std::regex_error&) {
              continue;
            }
            patternMatched = true;
            const size_t beforeErrors = errors->size();
            Json propOut;
            if (!validateInternal(patternKv.second, kv.second, root, &propOut, errors,
                                  depth + 1)) {
              if (errors->size() > beforeErrors) {
                for (size_t k = beforeErrors; k < errors->size(); ++k) {
                  auto path = joinPath({}, kv.first);
                  path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
                  (*errors)[k].path = std::move(path);
                }
              }
              return false;
            }
            outObject.set(kv.first, std::move(propOut));
          }
        }
        if (patternMatched) continue;
        if (additional && additional->isBool() && !additional->asBool()) {
          errors->push_back({joinPath({}, kv.first), "Unexpected property"});
          return false;
        }
        if (additional && additional->isObject()) {
          const size_t beforeErrors = errors->size();
          Json propOut;
          if (!validateInternal(*additional, kv.second, root, &propOut, errors, depth + 1)) {
            if (errors->size() > beforeErrors) {
              for (size_t k = beforeErrors; k < errors->size(); ++k) {
                auto path = joinPath({}, kv.first);
                path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
                (*errors)[k].path = std::move(path);
              }
            }
            return false;
          }
          outObject.set(kv.first, std::move(propOut));
        } else {
          outObject.set(kv.first, kv.second);
        }
      }
    }
    // propertyNames, dependentRequired, dependentSchemas and legacy dependencies.
    if (const Json* propertyNames = schema.find("propertyNames")) {
      for (const auto& kv : outObject.asObject()) {
        std::vector<ValidationError> scratch;
        Json ignored;
        if (!validateInternal(*propertyNames, Json(kv.first), root, &ignored, &scratch,
                              depth + 1)) {
          errors->push_back({joinPath({}, kv.first), "Property name is invalid"});
          return false;
        }
      }
    }
    auto validateDependentSchemas = [&](const char* keyword) -> bool {
      const Json* deps = schema.find(keyword);
      if (!deps || !deps->isObject()) return true;
      for (const auto& dep : deps->asObject()) {
        const Json* value = current.find(dep.first);
        if (!value || value->isNull()) continue;
        if (dep.second.isArray()) {
          for (const auto& requiredName : dep.second.asArray()) {
            if (!requiredName.isString()) continue;
            if (!current.find(requiredName.asString())) {
              errors->push_back({joinPath({}, requiredName.asString()),
                                 "Missing required property"});
              return false;
            }
          }
        } else {
          std::vector<ValidationError> depErrors;
          Json ignored;
          if (!validateInternal(dep.second, current, root, &ignored, &depErrors, depth + 1)) {
            if (!depErrors.empty()) errors->insert(errors->end(), depErrors.begin(), depErrors.end());
            else errors->push_back({{}, "Dependent schema validation failed"});
            return false;
          }
        }
      }
      return true;
    };
    for (const char* keyword : {"dependentRequired", "dependencies"}) {
      const Json* deps = schema.find(keyword);
      if (!deps || !deps->isObject()) continue;
      for (const auto& dep : deps->asObject()) {
        if (!dep.second.isArray()) continue;
        const Json* depValue = current.find(dep.first);
        if (!depValue || depValue->isNull()) continue;
        for (const auto& requiredName : dep.second.asArray()) {
          if (!requiredName.isString()) continue;
          if (!current.find(requiredName.asString())) {
            errors->push_back({joinPath({}, requiredName.asString()),
                               "Missing required property"});
            return false;
          }
        }
      }
    }
    if (!validateDependentSchemas("dependentSchemas")) return false;
    {
      const Json* deps = schema.find("dependencies");
      if (deps && deps->isObject()) {
        for (const auto& dep : deps->asObject()) {
          if (dep.second.isArray()) continue;
          const Json* dependencyValue = current.find(dep.first);
          if (!dependencyValue || dependencyValue->isNull()) continue;
          std::vector<ValidationError> depErrors;
          Json ignored;
          if (!validateInternal(dep.second, current, root, &ignored, &depErrors, depth + 1)) {
            if (!depErrors.empty()) errors->insert(errors->end(), depErrors.begin(), depErrors.end());
            else errors->push_back({{}, "Dependent schema validation failed"});
            return false;
          }
        }
      }
    }
    current = std::move(outObject);
    if (const Json* unevaluated = schema.find("unevaluatedProperties")) {
      EvalInfo info;
      collectEvaluated(schema, current, root, &info);
      if (inheritedEval) {
        info.props.insert(inheritedEval->props.begin(), inheritedEval->props.end());
        info.allProps = info.allProps || inheritedEval->allProps;
      }
      if (current.isObject()) {
        Json updated = current;
        for (const auto& kv : current.asObject()) {
          if (info.allProps || info.props.find(kv.first) != info.props.end()) continue;
          if (unevaluated->isBool()) {
            if (!unevaluated->asBool()) {
              errors->push_back({joinPath({}, kv.first), "Unevaluated property is not allowed"});
              return false;
            }
            updated.set(kv.first, kv.second);
          } else {
            const size_t beforeErrors = errors->size();
            Json propOut;
            if (!validateInternal(*unevaluated, kv.second, root, &propOut, errors, depth + 1)) {
              if (errors->size() > beforeErrors) {
                for (size_t k = beforeErrors; k < errors->size(); ++k) {
                  auto path = joinPath({}, kv.first);
                  path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
                  (*errors)[k].path = std::move(path);
                }
              }
              return false;
            }
            updated.set(kv.first, std::move(propOut));
          }
        }
        current = std::move(updated);
      }
    }
  }

  if (current.isArray()) {
    if (const Json* unevaluated = schema.find("unevaluatedItems")) {
      EvalInfo info;
      collectEvaluated(schema, current, root, &info);
      if (inheritedEval) {
        info.items.insert(inheritedEval->items.begin(), inheritedEval->items.end());
        info.allItems = info.allItems || inheritedEval->allItems;
      }
      if (!info.allItems) {
        Json updated = Json::array();
        const auto& arr = current.asArray();
        for (size_t i = 0; i < arr.size(); ++i) {
          if (info.items.find(i) != info.items.end()) {
            updated.push(arr[i]);
            continue;
          }
          if (unevaluated->isBool()) {
            if (!unevaluated->asBool()) {
              errors->push_back({joinPath({}, std::to_string(i)), "Unevaluated item is not allowed"});
              return false;
            }
            updated.push(arr[i]);
          } else {
            const size_t beforeErrors = errors->size();
            Json itemOut;
            if (!validateInternal(*unevaluated, arr[i], root, &itemOut, errors, depth + 1)) {
              if (errors->size() > beforeErrors) {
                for (size_t k = beforeErrors; k < errors->size(); ++k) {
                  auto path = joinPath({}, std::to_string(i));
                  path.insert(path.end(), (*errors)[k].path.begin(), (*errors)[k].path.end());
                  (*errors)[k].path = std::move(path);
                }
              }
              return false;
            }
            updated.push(std::move(itemOut));
          }
        }
        current = std::move(updated);
      }
    }
  }

  if (errors->size() != initialErrorCount) return false;
  if (out) *out = std::move(current);
  return true;
}

std::string prettyJson(const Json& value, int indent = 0) {
  const std::string pad(static_cast<size_t>(indent), ' ');
  const std::string childPad(static_cast<size_t>(indent + 2), ' ');
  switch (value.type()) {
    case Json::Type::Null: return "null";
    case Json::Type::Bool: return value.asBool() ? "true" : "false";
    case Json::Type::Int: return std::to_string(value.asInt());
    case Json::Type::Double: {
      std::ostringstream stream;
      stream << value.asDouble();
      return stream.str();
    }
    case Json::Type::String: return value.dump();
    case Json::Type::Array: {
      const auto& array = value.asArray();
      if (array.empty()) return "[]";
      std::string out = "[\n";
      for (size_t i = 0; i < array.size(); ++i) {
        out += childPad + prettyJson(array[i], indent + 2);
        if (i + 1 < array.size()) out += ",";
        out += "\n";
      }
      return out + pad + "]";
    }
    case Json::Type::Object: {
      const auto& object = value.asObject();
      if (object.empty()) return "{}";
      std::string out = "{\n";
      for (size_t i = 0; i < object.size(); ++i) {
        out += childPad + Json(object[i].first).dump() + ": " +
               prettyJson(object[i].second, indent + 2);
        if (i + 1 < object.size()) out += ",";
        out += "\n";
      }
      return out + pad + "}";
    }
  }
  return "null";
}

}  // namespace

bool validateJsonSchema(const Json& schema, const Json& value, Json* validated,
                        std::string* error,
                        const std::unordered_map<std::string, Json>* externalSchemas,
                        const ExternalSchemaResolver& resolver) {
  const auto* previousExternal = gExternalSchemas;
  gExternalSchemas = externalSchemas;
  ExternalSchemaResolver previousResolver = gExternalResolver;
  gExternalResolver = resolver;
  gFetchedSchemas.clear();
  struct RestoreExternal {
    const std::unordered_map<std::string, Json>* previous;
    ExternalSchemaResolver previousResolver;
    ~RestoreExternal() {
      gExternalSchemas = previous;
      gExternalResolver = previousResolver;
      gFetchedSchemas.clear();
    }
  } restore{previousExternal, std::move(previousResolver)};
  std::vector<const Json*> previousScope = gDynamicScope;
  struct RestoreScope {
    std::vector<const Json*> previous;
    ~RestoreScope() { gDynamicScope = std::move(previous); }
  } restoreScope{std::move(previousScope)};
  gDynamicScope.clear();
  gDynamicScope.push_back(&schema);
  std::vector<ValidationError> errors;
  Json result;
  if (!validateInternal(schema, value, schema, &result, &errors, 0)) {
    if (error) {
      if (!errors.empty()) {
        std::string out;
        for (size_t i = 0; i < errors.size(); ++i) {
          if (i > 0) out += "\n";
          out += formatPath(errors[i].path) + ": " + errors[i].message;
        }
        *error = out;
      } else {
        *error = "Validation failed";
      }
    }
    return false;
  }
  if (validated) *validated = std::move(result);
  return true;
}

bool validateToolArguments(const std::string& toolName, const Json& schema, const Json& arguments,
                           Json* validated, std::string* error,
                           const std::unordered_map<std::string, Json>* externalSchemas,
                           const ExternalSchemaResolver& resolver) {
  const auto* previousExternal = gExternalSchemas;
  gExternalSchemas = externalSchemas;
  ExternalSchemaResolver previousResolver = gExternalResolver;
  gExternalResolver = resolver;
  gFetchedSchemas.clear();
  struct RestoreExternal {
    const std::unordered_map<std::string, Json>* previous;
    ExternalSchemaResolver previousResolver;
    ~RestoreExternal() {
      gExternalSchemas = previous;
      gExternalResolver = previousResolver;
      gFetchedSchemas.clear();
    }
  } restore{previousExternal, std::move(previousResolver)};
  std::vector<const Json*> previousScope = gDynamicScope;
  struct RestoreScope {
    std::vector<const Json*> previous;
    ~RestoreScope() { gDynamicScope = std::move(previous); }
  } restoreScope{std::move(previousScope)};
  gDynamicScope.clear();
  gDynamicScope.push_back(&schema);
  std::vector<ValidationError> errors;
  Json result;
  if (!validateInternal(schema, arguments, schema, &result, &errors, 0)) {
    if (error) {
      std::string out = "Validation failed for tool \"" + toolName + "\":\n";
      for (const auto& entry : errors) {
        out += "  - " + formatPath(entry.path) + ": " + entry.message + "\n";
      }
      out += "\nReceived arguments:\n" + prettyJson(arguments);
      *error = out;
    }
    return false;
  }
  if (validated) *validated = std::move(result);
  return true;
}

}  // namespace pi::ai
