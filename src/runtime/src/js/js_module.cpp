#include "js_module.hpp"

#include "pi/ai/sha256.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace pi::runtime::js {

namespace {

const char* const kExtensions[] = {".js", ".mjs", ".cjs", ".ts", ".mts", ".cts", ".json"};

bool hasKnownExtension(const std::string& path) {
  const fs::path p(path);
  const std::string ext = p.extension().string();
  for (const char* e : kExtensions) {
    if (ext == e) return true;
  }
  return false;
}

bool isTsExtension(const std::string& path) {
  const std::string ext = fs::path(path).extension().string();
  return ext == ".ts" || ext == ".mts" || ext == ".cts" || ext == ".tsx";
}

bool isPathLike(const std::string& spec) {
  if (spec.empty()) return false;
  if (spec[0] == '/' || spec[0] == '\\') return true;
  if (spec.rfind("./", 0) == 0 || spec.rfind("../", 0) == 0) return true;
  if (spec.size() >= 2 && std::isalpha(static_cast<unsigned char>(spec[0])) &&
      spec[1] == ':') {
    return true;
  }
  return false;
}

bool readFileText(const fs::path& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buf;
  buf << in.rdbuf();
  if (in.bad()) return false;
  out = buf.str();
  return true;
}

std::vector<std::string> extensionOrder(const std::string& from) {
  if (isTsExtension(from)) {
    return {".ts", ".mts", ".cts", ".js", ".mjs", ".cjs", ".json"};
  }
  return {".js", ".mjs", ".cjs", ".ts", ".mts", ".cts", ".json"};
}

std::string dirnameGeneric(const std::string& path) {
  if (path.empty()) return std::string();
  return fs::path(path).parent_path().generic_string();
}

// Extracts a C string from a JSValueConst; returns empty on failure and clears
// any pending exception.
std::string valueToString(JSContext* ctx, JSValueConst value) {
  const char* str = JS_ToCString(ctx, value);
  if (!str) {
    if (JS_HasException(ctx)) JS_FreeValue(ctx, JS_GetException(ctx));
    return std::string();
  }
  std::string out(str);
  JS_FreeCString(ctx, str);
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// VirtualModules
// ---------------------------------------------------------------------------
void VirtualModules::addSource(const std::string& name, const std::string& source) {
  VirtualModule module;
  module.kind = VirtualModule::Kind::Source;
  module.source = source;
  modules_[name] = std::move(module);
}

void VirtualModules::addCjsSource(const std::string& name, const std::string& source) {
  VirtualModule module;
  module.kind = VirtualModule::Kind::Cjs;
  module.source = source;
  modules_[name] = std::move(module);
}

void VirtualModules::addJson(const std::string& name, const pi::ai::Json& value) {
  VirtualModule module;
  module.kind = VirtualModule::Kind::Json;
  module.json = value;
  modules_[name] = std::move(module);
}

void VirtualModules::addAlias(const std::string& alias, const std::string& canonical) {
  aliases_[alias] = canonical;
}

bool VirtualModules::contains(const std::string& name) const {
  return canonical(name).has_value();
}

std::optional<std::string> VirtualModules::canonical(const std::string& name) const {
  auto alias = aliases_.find(name);
  if (alias != aliases_.end()) {
    if (modules_.find(alias->second) != modules_.end()) return alias->second;
    return std::nullopt;
  }
  if (modules_.find(name) != modules_.end()) return name;
  return std::nullopt;
}

const VirtualModule* VirtualModules::find(const std::string& canonical_name) const {
  auto it = modules_.find(canonical_name);
  return it == modules_.end() ? nullptr : &it->second;
}

std::vector<std::string> VirtualModules::names() const {
  std::vector<std::string> out;
  out.reserve(modules_.size());
  for (const auto& entry : modules_) out.push_back(entry.first);
  return out;
}

void VirtualModules::clear() {
  modules_.clear();
  aliases_.clear();
}

// ---------------------------------------------------------------------------
// JsModuleSystem
// ---------------------------------------------------------------------------
namespace {
bool isReservedCjsExportName(const std::string& name) {
  static const char* const kws[] = {
      "break", "case", "catch", "class", "const", "continue", "debugger", "default",
      "delete", "do", "else", "enum", "export", "extends", "false", "finally", "for",
      "function", "if", "import", "in", "instanceof", "new", "null", "return", "super",
      "switch", "this", "throw", "true", "try", "typeof", "var", "void", "while", "with",
      "yield", "let", "static", "implements", "interface", "package", "private",
      "protected", "public", "await", "arguments", "eval", "undefined", "NaN", "Infinity"};
  if (name.empty() || name == "__esModule") return true;
  for (const char* kw : kws) {
    if (name == kw) return true;
  }
  return false;
}

std::vector<std::string> collectCjsExportNames(const std::string& code) {
  std::vector<std::string> names;
  std::set<std::string> seen;
  try {
    static const std::regex patterns[] = {
        std::regex(R"((?:^|[^A-Za-z0-9_$])(?:module\s*\.\s*)?exports\s*\.\s*([A-Za-z_$][A-Za-z0-9_$]*)\s*=)"),
        std::regex(R"((?:^|[^A-Za-z0-9_$])(?:module\s*\.\s*)?exports\s*\[\s*["']([A-Za-z_$][A-Za-z0-9_$]*)["']\s*\]\s*=)"),
        std::regex(R"(Object\s*\.\s*defineProperty\s*\(\s*(?:module\s*\.\s*)?exports\s*,\s*["']([A-Za-z_$][A-Za-z0-9_$]*)["'])"),
    };
    for (const auto& re : patterns) {
      for (std::sregex_iterator it(code.begin(), code.end(), re), end; it != end; ++it) {
        const std::string name = (*it)[1].str();
        if (!isReservedCjsExportName(name) && seen.insert(name).second) names.push_back(name);
      }
    }
    // CommonJS `module.exports = { a, b, c: value }` object literal form.
    static const std::regex module_exports_object(
        R"(module\s*\.\s*exports\s*=\s*\{)");
    for (std::sregex_iterator it(code.begin(), code.end(), module_exports_object), end; it != end; ++it) {
      const size_t brace = static_cast<size_t>(it->position() + it->length() - 1);
      int depth = 0;
      char quote = 0;
      bool line_comment = false, block_comment = false;
      std::string body;
      for (size_t i = brace; i < code.size(); ++i) {
        const char c = code[i];
        if (line_comment) {
          if (c == '\n') line_comment = false;
          continue;
        }
        if (block_comment) {
          if (c == '*' && i + 1 < code.size() && code[i + 1] == '/') { block_comment = false; ++i; }
          continue;
        }
        if (quote) {
          if (c == '\\') { ++i; continue; }
          if (c == quote) quote = 0;
          body.push_back(c);
          continue;
        }
        if (c == '/' && i + 1 < code.size() && code[i + 1] == '/') { line_comment = true; ++i; continue; }
        if (c == '/' && i + 1 < code.size() && code[i + 1] == '*') { block_comment = true; ++i; continue; }
        if (c == '\'' || c == '"' || c == '`') { quote = c; body.push_back(c); continue; }
        if (c == '{') { ++depth; if (depth > 1) body.push_back(c); continue; }
        if (c == '}') { --depth; if (depth == 0) break; body.push_back(c); continue; }
        if (depth == 1) body.push_back(c);
      }
      if (body.empty()) continue;
      // Parse top-level keys: split on commas outside nested brackets.
      int nested = 0;
      std::string token;
      auto flush_token = [&]() {
        std::string t = token;
        token.clear();
        size_t start = 0;
        while (start < t.size() && std::isspace(static_cast<unsigned char>(t[start]))) ++start;
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
        if (start > 0) t.erase(0, start);
        if (t.empty()) return;
        if (t.rfind("...", 0) == 0) return;
        const size_t colon = t.find(':');
        const size_t eq = t.find('=');
        size_t end = t.size();
        if (colon != std::string::npos) end = std::min(end, colon);
        if (eq != std::string::npos) end = std::min(end, eq);
        t = t.substr(0, end);
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
        if (t.empty()) return;
        bool valid = std::isalpha(static_cast<unsigned char>(t[0])) || t[0] == '_' || t[0] == '$';
        for (size_t k = 1; k < t.size() && valid; ++k) {
          const unsigned char c = static_cast<unsigned char>(t[k]);
          if (!(std::isalnum(c) || c == '_' || c == '$')) valid = false;
        }
        if (valid && !isReservedCjsExportName(t) && seen.insert(t).second) names.push_back(t);
      };
      char q = 0;
      for (size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (q) {
          token.push_back(c);
          if (c == '\\' && i + 1 < body.size()) { token.push_back(body[++i]); continue; }
          if (c == q) q = 0;
          continue;
        }
        if (c == '\'' || c == '"' || c == '`') { q = c; token.push_back(c); continue; }
        if (c == '(' || c == '[' || c == '{') ++nested;
        if (c == ')' || c == ']' || c == '}') --nested;
        if (c == ',' && nested == 0) { flush_token(); continue; }
        token.push_back(c);
      }
      flush_token();
    }
  } catch (...) {
  }
  return names;
}
}  // namespace

JsModuleSystem::JsModuleSystem(JsRuntime& runtime, std::string cwd, std::string cache_dir)
    : runtime_(runtime),
      cwd_(cwd.empty() ? fs::current_path().generic_string() : normalizePath(cwd)),
      transpiler_(std::move(cache_dir)) {
  JSContext* ctx = runtime_.context();
  JSValue global = JS_GetGlobalObject(ctx);
  JSValue data[1];
  data[0] = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(this)));
  JSValue module_obj = JS_NewObject(ctx);
  JSValue load_fn = JS_NewCFunctionData(ctx, &JsModuleSystem::loadCjsCallback, 1, 0, 1, data);
  JS_FreeValue(ctx, data[0]);
  if (JS_IsException(load_fn) || JS_IsException(module_obj)) {
    JS_FreeValue(ctx, global);
    throw runtime_.takePendingException();
  }
  JS_SetPropertyStr(ctx, module_obj, "loadCjs", load_fn);
  JSValue req_data[1];
  req_data[0] = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(this)));
  JSValue require_from = JS_NewCFunctionData(ctx, &JsModuleSystem::requireFromCallback, 2, 0, 1, req_data);
  JS_FreeValue(ctx, req_data[0]);
  if (JS_IsException(require_from)) {
    JS_FreeValue(ctx, module_obj);
    JS_FreeValue(ctx, global);
    throw runtime_.takePendingException();
  }
  JS_SetPropertyStr(ctx, module_obj, "requireFrom", require_from);
  JSValue resolve_data[1];
  resolve_data[0] = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(this)));
  JSValue resolve_from = JS_NewCFunctionData(ctx, &JsModuleSystem::resolveFromCallback, 2, 0, 1, resolve_data);
  JS_FreeValue(ctx, resolve_data[0]);
  if (JS_IsException(resolve_from)) {
    JS_FreeValue(ctx, module_obj);
    JS_FreeValue(ctx, global);
    throw runtime_.takePendingException();
  }
  JS_SetPropertyStr(ctx, module_obj, "resolveFrom", resolve_from);
  JS_SetPropertyStr(ctx, global, "__pi_cpp_js_module", module_obj);
  JS_FreeValue(ctx, global);
  JS_SetModuleLoaderFunc(runtime_.runtime(), &JsModuleSystem::normalizeCallback,
                         &JsModuleSystem::loaderCallback, this);
}

JsModuleSystem::~JsModuleSystem() {
  JSContext* ctx = runtime_.context();
  JS_SetModuleLoaderFunc(runtime_.runtime(), nullptr, nullptr, nullptr);
  for (auto& entry : cjs_cache_) {
    JS_FreeValue(ctx, entry.second);
  }
  cjs_cache_.clear();
  JSValue global = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, global, "__pi_cpp_js_module", JS_UNDEFINED);
  JS_FreeValue(ctx, global);
}

void JsModuleSystem::setCwd(std::string cwd) {
  cwd_ = cwd.empty() ? fs::current_path().generic_string() : normalizePath(cwd);
}

std::string JsModuleSystem::normalizePath(const std::string& path) {
  if (path.empty()) return path;
  return fs::path(path).lexically_normal().generic_string();
}

std::string JsModuleSystem::quoteJsString(const std::string& value) {
  std::string out = "\"";
  static const char* hex = "0123456789abcdef";
  for (unsigned char c : value) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          out += "\\x";
          out.push_back(hex[(c >> 4) & 0xF]);
          out.push_back(hex[c & 0xF]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

std::string JsModuleSystem::embeddableSource(const std::string& source) {
  std::string out = source;
  if (out.size() >= 2 && out[0] == '#' && out[1] == '!') {
    out[0] = '/';
    out[1] = '/';
  }
  // Raw NUL bytes cannot appear in QuickJS source; drop/replace them (they are
  // invalid in JS source anyway).
  for (char& c : out) {
    if (c == '\0') c = ' ';
  }
  return out;
}

bool JsModuleSystem::hasEsmSyntax(const std::string& source) {
  const std::string& src = source;
  int brace_depth = 0;
  bool can_regex = true;
  size_t i = 0;
  auto ident_part = [](unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '$' || c >= 0x80;
  };
  auto skip_string = [&](char quote) {
    ++i;
    while (i < src.size()) {
      char c = src[i++];
      if (c == '\\') {
        if (i < src.size()) ++i;
      } else if (c == quote) {
        break;
      }
    }
  };
  auto skip_template = [&]() {
    ++i;
    while (i < src.size()) {
      char c = src[i++];
      if (c == '\\') {
        if (i < src.size()) ++i;
      } else if (c == '`') {
        break;
      }
    }
  };
  while (i < src.size()) {
    char c = src[i];
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
      i += 2;
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
      i = i + 1 < src.size() ? i + 2 : src.size();
      continue;
    }
    if (c == '\'' || c == '"') {
      skip_string(c);
      can_regex = false;
      continue;
    }
    if (c == '`') {
      skip_template();
      can_regex = false;
      continue;
    }
    if (c == '/' && can_regex) {
      ++i;
      bool in_class = false;
      while (i < src.size()) {
        char d = src[i++];
        if (d == '\\') {
          if (i < src.size()) ++i;
        } else if (d == '[') {
          in_class = true;
        } else if (d == ']') {
          in_class = false;
        } else if (d == '/' && !in_class) {
          break;
        }
      }
      while (i < src.size() && std::isalpha(static_cast<unsigned char>(src[i]))) ++i;
      can_regex = false;
      continue;
    }
    if (ident_part(static_cast<unsigned char>(c))) {
      const size_t start = i;
      while (i < src.size() && ident_part(static_cast<unsigned char>(src[i]))) ++i;
      const std::string ident = src.substr(start, i - start);
      if (brace_depth == 0) {
        if (ident == "export") return true;
        if (ident == "import") {
          size_t j = i;
          while (j < src.size() && (src[j] == ' ' || src[j] == '\t' || src[j] == '\r' ||
                                    src[j] == '\n')) {
            ++j;
          }
          if (j < src.size() && src[j] == '.') return true;  // import.meta
          if (j >= src.size() || src[j] != '(') return true;  // not dynamic import()
        }
      }
      static const char* const kw[] = {"return", "throw", "case", "delete", "void", "typeof",
                                       "new", "in", "of", "instanceof", "yield", "await",
                                       "else", "do"};
      can_regex = false;
      for (const char* k : kw) {
        if (ident == k) {
          can_regex = true;
          break;
        }
      }
      continue;
    }
    if (c == '{') {
      ++brace_depth;
      can_regex = true;
      ++i;
      continue;
    }
    if (c == '}') {
      if (brace_depth > 0) --brace_depth;
      can_regex = false;
      ++i;
      continue;
    }
    if (c == ')' || c == ']') can_regex = false;
    else if (!std::isspace(static_cast<unsigned char>(c))) can_regex = true;
    ++i;
  }
  return false;
}

std::string JsModuleSystem::baseForQuickJS(const std::string& from) const {
  if (from.empty()) {
    return normalizePath((fs::path(cwd_) / "__pi_cpp_entry__.js").generic_string());
  }
  std::error_code ec;
  if (fs::is_directory(from, ec)) {
    return normalizePath((fs::path(from) / "__pi_cpp_entry__.js").generic_string());
  }
  return from;
}

std::string JsModuleSystem::baseDirFor(const std::string& from) const {
  if (from.empty()) return cwd_;
  std::error_code ec;
  if (fs::is_directory(from, ec)) return normalizePath(from);
  const std::string dir = dirnameGeneric(from);
  return dir.empty() ? cwd_ : normalizePath(dir);
}

std::optional<std::string> JsModuleSystem::lookupVirtual(const std::string& name) const {
  auto canonical = virtuals_.canonical(name);
  if (!canonical) return std::nullopt;
  if (!virtuals_.find(*canonical)) return std::nullopt;
  return canonical;
}

std::optional<std::string> JsModuleSystem::probeVirtual(const std::string& candidate) const {
  const std::string normalized = normalizePath(candidate);
  if (auto found = lookupVirtual(normalized)) return found;
  for (const char* ext : kExtensions) {
    if (auto found = lookupVirtual(normalized + ext)) return found;
  }
  for (const auto& name : virtuals_.names()) {
    const std::string prefix = normalized + "/index";
    if (name.rfind(prefix, 0) == 0) {
      for (const char* ext : kExtensions) {
        if (name == prefix + ext) return name;
      }
    }
    if (name.rfind(normalized + "/", 0) == 0) {
      // A directory-like virtual prefix; handled by explicit index probing above.
    }
  }
  return std::nullopt;
}

bool JsModuleSystem::resolveExports(const pi::ai::Json& exports, const std::string& subpath,
                                    const std::string& package_dir, const std::string& from,
                                    std::string& out, bool prefer_require) const {
  if (exports.isString()) {
    if (subpath != "." && subpath != "") return false;
    return resolveExportValue(exports, package_dir, from, out, prefer_require);
  }
  if (exports.isArray()) {
    for (const auto& item : exports.asArray()) {
      if (resolveExportValue(item, package_dir, from, out, prefer_require)) return true;
    }
    return false;
  }
  if (!exports.isObject()) return false;
  bool has_dot_keys = false;
  for (const auto& entry : exports.asObject()) {
    if (!entry.first.empty() && entry.first[0] == '.') {
      has_dot_keys = true;
      break;
    }
  }
  if (has_dot_keys) {
    std::string wanted = subpath.empty() ? "." : subpath;
    const pi::ai::Json* value = exports.find(wanted);
    if (!value) {
      // Basic pattern support: "./*" matches "./sub".
      for (const auto& entry : exports.asObject()) {
        if (entry.first.size() > 2 && entry.first.rfind("./", 0) == 0 &&
            entry.first.find('*') != std::string::npos) {
          const size_t star = entry.first.find('*');
          const std::string prefix = entry.first.substr(0, star);
          const std::string suffix = entry.first.substr(star + 1);
          if (wanted.rfind(prefix, 0) == 0 && wanted.size() >= prefix.size() + suffix.size() &&
              wanted.compare(wanted.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const std::string matched = wanted.substr(
                prefix.size(), wanted.size() - prefix.size() - suffix.size());
            std::function<pi::ai::Json(const pi::ai::Json&)> replacePattern =
                [&](const pi::ai::Json& node) -> pi::ai::Json {
              if (node.isString()) {
                std::string target = node.asString();
                size_t pos = 0;
                while ((pos = target.find('*', pos)) != std::string::npos) {
                  target.replace(pos, 1, matched);
                  pos += matched.size();
                }
                return pi::ai::Json(target);
              }
              if (node.isArray()) {
                pi::ai::Json arr = pi::ai::Json::array();
                for (const auto& item : node.asArray()) arr.push(replacePattern(item));
                return arr;
              }
              if (node.isObject()) {
                pi::ai::Json obj = pi::ai::Json::object();
                for (const auto& kv : node.asObject()) obj.set(kv.first, replacePattern(kv.second));
                return obj;
              }
              return node;
                };
            pi::ai::Json replaced = replacePattern(entry.second);
            return resolveExportValue(replaced, package_dir, from, out, prefer_require);
          }
        }
      }
      return false;
    }
    return resolveExportValue(*value, package_dir, from, out, prefer_require);
  }
  if (subpath != "." && !subpath.empty()) return false;
  return resolveExportValue(exports, package_dir, from, out, prefer_require);
}

bool JsModuleSystem::resolveExportValue(const pi::ai::Json& value,
                                        const std::string& package_dir,
                                        const std::string& from,
                                        std::string& out, bool prefer_require) const {
  if (value.isString()) {
    const std::string target = value.asString();
    if (target.empty()) return false;
    const std::string joined =
        target[0] == '/' ? normalizePath(target) : normalizePath((fs::path(package_dir) / target).generic_string());
    return probeFile(joined, from, out, prefer_require);
  }
  if (value.isArray()) {
    for (const auto& item : value.asArray()) {
      if (resolveExportValue(item, package_dir, from, out, prefer_require)) return true;
    }
    return false;
  }
  if (value.isObject()) {
    static const char* const import_conditions[] = {"import", "node", "default", "require"};
    static const char* const require_conditions[] = {"require", "node", "default", "import"};
    const char* const* conditions = prefer_require ? require_conditions : import_conditions;
    for (int k = 0; k < 4; ++k) {
      const pi::ai::Json* candidate = value.find(conditions[k]);
      if (candidate && resolveExportValue(*candidate, package_dir, from, out, prefer_require)) {
        return true;
      }
    }
  }
  return false;
}

bool JsModuleSystem::resolvePackageDir(const std::string& package_dir,
                                       const std::string& subpath,
                                       const std::string& from, std::string& out,
                                       bool prefer_require) const {
  const fs::path dir(package_dir);
  const fs::path pkg_json = dir / "package.json";
  std::string pkg_text;
  if (fs::is_regular_file(pkg_json) && readFileText(pkg_json, pkg_text)) {
    std::string parse_error;
    auto parsed = pi::ai::Json::parse(pkg_text, &parse_error);
    if (parse_error.empty() && parsed.isObject()) {
      if (const auto* exports = parsed.find("exports")) {
        if (resolveExports(*exports, subpath.empty() ? "." : "./" + subpath, package_dir,
                           from, out, prefer_require)) {
          return true;
        }
      }
      if (subpath.empty()) {
        for (const char* field : {"module", "main"}) {
          if (const auto* value = parsed.find(field); value && value->isString()) {
            const std::string target =
                normalizePath((dir / value->asString()).generic_string());
            if (probeFile(target, from, out, prefer_require)) return true;
          }
        }
      }
    }
  }
  if (!subpath.empty()) {
    return probeFile(normalizePath((dir / subpath).generic_string()), from, out,
                     prefer_require);
  }
  for (const auto& ext : extensionOrder(from)) {
    const std::string index = normalizePath((dir / ("index" + ext)).generic_string());
    if (fs::is_regular_file(index)) {
      out = index;
      return true;
    }
  }
  return false;
}

bool JsModuleSystem::probeFile(const std::string& candidate, const std::string& from,
                               std::string& out, bool prefer_require) const {
  std::error_code ec;
  const fs::path path(candidate);
  if (fs::is_regular_file(path, ec)) {
    out = normalizePath(candidate);
    return true;
  }
  if (fs::is_directory(path, ec)) {
    if (resolvePackageDir(candidate, "", from, out, prefer_require)) return true;
  }
  // TypeScript NodeNext convention: source imports use the emitted .js/.mjs/.cjs
  // specifier while the file on disk is .ts/.mts/.cts.
  const std::string cand_str = path.generic_string();
  auto tryTsStem = [&](const std::string& suffix, std::initializer_list<const char*> repls) {
    if (cand_str.size() <= suffix.size() || cand_str.compare(cand_str.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
    const std::string stem = cand_str.substr(0, cand_str.size() - suffix.size());
    for (const char* repl : repls) {
      const fs::path alt(stem + repl);
      if (fs::is_regular_file(alt, ec)) {
        out = normalizePath(alt.generic_string());
        return true;
      }
    }
    return false;
  };
  if (tryTsStem(".js", {".ts", ".tsx", ".mts", ".cts"})) return true;
  if (tryTsStem(".mjs", {".mts", ".ts"})) return true;
  if (tryTsStem(".cjs", {".cts", ".ts"})) return true;
  if (!hasKnownExtension(candidate)) {
    for (const auto& ext : extensionOrder(from)) {
      const fs::path with_ext(candidate + ext);
      if (fs::is_regular_file(with_ext, ec)) {
        out = normalizePath(with_ext.generic_string());
        return true;
      }
    }
    for (const auto& ext : extensionOrder(from)) {
      const fs::path index = path / ("index" + ext);
      if (fs::is_regular_file(index, ec)) {
        out = normalizePath(index.generic_string());
        return true;
      }
    }
  }
  return false;
}

std::string JsModuleSystem::resolveSpecifier(const std::string& specifier,
                                             const std::string& from) const {
  return resolveSpecifierImpl(specifier, from, false);
}

std::string JsModuleSystem::resolveSpecifierForRequire(const std::string& specifier,
                                                       const std::string& from) const {
  return resolveSpecifierImpl(specifier, from, true);
}

std::string JsModuleSystem::resolveSpecifierImpl(const std::string& specifier,
                                                 const std::string& from,
                                                 bool prefer_require) const {
  if (specifier.empty()) throw JsError("Module specifier is empty");
  if (auto virtual_key = lookupVirtual(specifier)) return *virtual_key;

  if (!specifier.empty() && specifier[0] == '#') {
    std::string resolved_out;
    const std::string base_dir = baseDirFor(from);
    fs::path dir(base_dir);
    for (;;) {
      const fs::path pkg_json = dir / "package.json";
      std::error_code ec;
      if (fs::is_regular_file(pkg_json, ec)) {
        std::string text;
        if (readFileText(pkg_json, text)) {
          std::string parse_error;
          auto parsed = pi::ai::Json::parse(text, &parse_error);
          if (parse_error.empty() && parsed.isObject()) {
            if (const auto* imports = parsed.find("imports"); imports && imports->isObject()) {
              std::function<bool(const pi::ai::Json&)> resolve_import_value =
                  [&](const pi::ai::Json& value) -> bool {
                return resolveExportValue(value, dir.generic_string(), from, resolved_out, prefer_require);
              };
              if (const auto* exact = imports->find(specifier); exact && resolve_import_value(*exact)) {
                return resolved_out;
              }
              for (const auto& entry : imports->asObject()) {
                const std::string& pattern = entry.first;
                const size_t star = pattern.find('*');
                if (star == std::string::npos) continue;
                const std::string prefix = pattern.substr(0, star);
                const std::string suffix = pattern.substr(star + 1);
                if (specifier.size() < prefix.size() + suffix.size()) continue;
                if (specifier.compare(0, prefix.size(), prefix) != 0) continue;
                if (!suffix.empty() && specifier.compare(specifier.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
                const std::string matched = specifier.substr(prefix.size(), specifier.size() - prefix.size() - suffix.size());
                std::function<pi::ai::Json(const pi::ai::Json&)> replace_pattern =
                    [&](const pi::ai::Json& node) -> pi::ai::Json {
                  if (node.isString()) {
                    std::string target = node.asString();
                    size_t pos = 0;
                    while ((pos = target.find('*', pos)) != std::string::npos) {
                      target.replace(pos, 1, matched);
                      pos += matched.size();
                    }
                    return pi::ai::Json(target);
                  }
                  if (node.isArray()) {
                    pi::ai::Json arr = pi::ai::Json::array();
                    for (const auto& item : node.asArray()) arr.push(replace_pattern(item));
                    return arr;
                  }
                  if (node.isObject()) {
                    pi::ai::Json obj = pi::ai::Json::object();
                    for (const auto& kv : node.asObject()) obj.set(kv.first, replace_pattern(kv.second));
                    return obj;
                  }
                  return node;
                };
                pi::ai::Json replaced = replace_pattern(entry.second);
                if (resolve_import_value(replaced)) return resolved_out;
              }
            }
          }
        }
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir || parent.empty()) break;
      dir = parent;
    }
    throw JsError("Cannot find module '" + specifier + "' from '" +
                  (from.empty() ? cwd_ : from) + "'");
  }

  if (isPathLike(specifier)) {
    const std::string base_dir = baseDirFor(from);
    const std::string candidate =
        fs::path(specifier).is_absolute()
            ? normalizePath(specifier)
            : normalizePath((fs::path(base_dir) / specifier).generic_string());
    if (auto virtual_key = probeVirtual(candidate)) return *virtual_key;
    std::string file;
    if (probeFile(candidate, from, file, prefer_require)) return file;
    throw JsError("Cannot find module '" + specifier + "' from '" +
                  (from.empty() ? cwd_ : from) + "'");
  }

  if (specifier.rfind("node:", 0) == 0) {
    throw JsError("Cannot find module '" + specifier +
                  "': Node built-in modules are not available yet");
  }

  // Bare package specifier: search node_modules upward.
  const std::string base_dir = baseDirFor(from);
  std::string package_name;
  std::string subpath;
  if (!specifier.empty() && specifier[0] == '@') {
    const size_t first_slash = specifier.find('/');
    if (first_slash == std::string::npos) {
      package_name = specifier;
    } else {
      const size_t second_slash = specifier.find('/', first_slash + 1);
      if (second_slash == std::string::npos) {
        package_name = specifier;
      } else {
        package_name = specifier.substr(0, second_slash);
        subpath = specifier.substr(second_slash + 1);
      }
    }
  } else {
    const size_t slash = specifier.find('/');
    if (slash == std::string::npos) {
      package_name = specifier;
    } else {
      package_name = specifier.substr(0, slash);
      subpath = specifier.substr(slash + 1);
    }
  }

  // Package self-reference: resolve through the nearest package.json whose
  // "name" matches the requested package (Node "imports"/self-reference).
  {
    fs::path own_dir(base_dir);
    for (;;) {
      const fs::path pkg_json = own_dir / "package.json";
      std::error_code ec;
      if (fs::is_regular_file(pkg_json, ec)) {
        std::string own_text;
        if (readFileText(pkg_json, own_text)) {
          std::string parse_error;
          auto own_parsed = pi::ai::Json::parse(own_text, &parse_error);
          if (parse_error.empty() && own_parsed.isObject()) {
            const auto* name_value = own_parsed.find("name");
            if (name_value && name_value->isString() && name_value->asString() == package_name) {
              std::string own_resolved;
              if (resolvePackageDir(own_dir.generic_string(), subpath, from, own_resolved, prefer_require)) {
                return own_resolved;
              }
            }
          }
        }
      }
      const fs::path parent = own_dir.parent_path();
      if (parent == own_dir || parent.empty()) break;
      own_dir = parent;
    }
  }

  fs::path dir(base_dir);
  for (;;) {
    const fs::path pkg_dir = dir / "node_modules" / package_name;
    std::error_code ec;
    if (fs::is_directory(pkg_dir, ec)) {
      std::string resolved;
      if (resolvePackageDir(pkg_dir.generic_string(), subpath, from, resolved, prefer_require)) {
        return resolved;
      }
    }
    const fs::path parent = dir.parent_path();
    if (parent == dir || parent.empty()) break;
    dir = parent;
  }
  throw JsError("Cannot find module '" + specifier + "' from '" +
                (from.empty() ? cwd_ : from) + "'");
}

JsModuleSystem::LoadedModule JsModuleSystem::loadModule(const std::string& key) const {
  if (const VirtualModule* virtual_mod = virtuals_.find(key)) {
    LoadedModule loaded;
    if (virtual_mod->kind == VirtualModule::Kind::Source) {
      loaded.kind = ModuleKind::VirtualSource;
      loaded.code = virtual_mod->source;
    } else if (virtual_mod->kind == VirtualModule::Kind::Cjs) {
      loaded.kind = ModuleKind::Cjs;
      loaded.code = embeddableSource(virtual_mod->source);
    } else {
      loaded.kind = ModuleKind::VirtualJson;
      loaded.json_text = virtual_mod->json.dump();
    }
    return loaded;
  }

  std::string source;
  if (!readFileText(fs::path(key), source)) {
    throw JsError("Cannot read module file '" + key + "'");
  }
  LoadedModule loaded;
  const std::string ext = fs::path(key).extension().string();
  if (ext == ".node" || ext == ".so" || ext == ".dylib" || ext == ".dll") {
    throw JsError("ERR_PI_UNSUPPORTED: native addon '" + key +
                  "' cannot be loaded in the QuickJS runtime");
  }
  if (ext == ".json") {
    loaded.kind = ModuleKind::Json;
    loaded.json_text = source;
    return loaded;
  }
  const bool ts = isTsExtension(key);
  std::string original = source;
  std::string code;
  if (ts) {
    std::string diagnostics;
    const auto transpileStart = std::chrono::steady_clock::now();
    auto transpiled = const_cast<TsTranspiler&>(transpiler_).transpile(key, source, &diagnostics);
    transpile_ms_ += std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - transpileStart)
                         .count();
    if (!transpiled) {
      throw JsError(diagnostics.empty() ? ("Failed to transpile " + key) : diagnostics);
    }
    ++transpile_files_;
    if (transpiled->from_cache) ++transpile_cache_hits_;
    code = std::move(transpiled->code);
  } else {
    code = source;
  }
  code = embeddableSource(code);
  if (ext == ".cjs" || ext == ".cts") {
    loaded.kind = ModuleKind::Cjs;
  } else if (ext == ".mjs" || ext == ".mts") {
    loaded.kind = ModuleKind::Esm;
  } else {
    const bool esm = hasEsmSyntax(ts ? original : source);
    loaded.kind = esm ? ModuleKind::Esm : ModuleKind::Cjs;
  }
  loaded.code = std::move(code);
  return loaded;
}

JSValue JsModuleSystem::makeRequireFunction(const std::string& key) {
  JSContext* ctx = runtime_.context();
  JSValue data[2];
  data[0] = JS_NewString(ctx, key.c_str());
  data[1] = JS_NewInt64(ctx, static_cast<int64_t>(reinterpret_cast<intptr_t>(this)));
  JSValue fn = JS_NewCFunctionData(ctx, &JsModuleSystem::requireCallback, 1, 0, 2, data);
  JS_FreeValue(ctx, data[0]);
  JS_FreeValue(ctx, data[1]);
  return fn;
}

JSValue JsModuleSystem::loadCjsFile(const std::string& key) {
  JSContext* ctx = runtime_.context();
  auto cached = cjs_cache_.find(key);
  if (cached != cjs_cache_.end()) {
    return JS_GetPropertyStr(ctx, cached->second, "exports");
  }

  LoadedModule loaded;
  try {
    loaded = loadModule(key);
  } catch (const std::exception& error) {
    return JS_ThrowInternalError(ctx, "%s", error.what());
  }
  if (loaded.kind != ModuleKind::Cjs) {
    return JS_ThrowInternalError(ctx, "Module '%s' is not CommonJS", key.c_str());
  }

  JSValue module = JS_NewObject(ctx);
  if (JS_IsException(module)) return module;
  JSValue exports = JS_NewObject(ctx);
  if (JS_IsException(exports)) {
    JS_FreeValue(ctx, module);
    return exports;
  }
  JS_SetPropertyStr(ctx, module, "exports", exports);  // consumes exports

  cjs_cache_[key] = module;  // cache owns module for circular requires

  const std::string wrapper = "(function (exports, require, module, __filename, __dirname) { " +
                              loaded.code + "\n})";
  JSValue fn = JS_Eval(ctx, wrapper.c_str(), wrapper.size(), key.c_str(), JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(fn)) {
    cjs_cache_.erase(key);
    JS_FreeValue(ctx, module);
    return fn;
  }

  JSValue exports_arg = JS_GetPropertyStr(ctx, module, "exports");
  if (JS_IsException(exports_arg)) {
    JS_FreeValue(ctx, fn);
    cjs_cache_.erase(key);
    JS_FreeValue(ctx, module);
    return exports_arg;
  }
  JSValue require_fn = makeRequireFunction(key);
  if (JS_IsException(require_fn)) {
    JS_FreeValue(ctx, exports_arg);
    JS_FreeValue(ctx, fn);
    cjs_cache_.erase(key);
    JS_FreeValue(ctx, module);
    return require_fn;
  }
  JSValue filename = JS_NewString(ctx, key.c_str());
  const std::string dir = dirnameGeneric(key);
  JSValue dirname = JS_NewString(ctx, dir.c_str());
  JSValue argv[5] = {exports_arg, require_fn, module, filename, dirname};
  JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 5, argv);
  JS_FreeValue(ctx, exports_arg);
  JS_FreeValue(ctx, require_fn);
  JS_FreeValue(ctx, filename);
  JS_FreeValue(ctx, dirname);
  JS_FreeValue(ctx, fn);
  if (JS_IsException(ret)) {
    cjs_cache_.erase(key);
    JS_FreeValue(ctx, module);
    return ret;
  }
  JS_FreeValue(ctx, ret);
  return JS_GetPropertyStr(ctx, module, "exports");
}

namespace {
void setImportMetaUrl(JSContext* ctx, JSModuleDef* module, const std::string& key) {
  if (!module) return;
  JSValue meta = JS_GetImportMeta(ctx, module);
  if (JS_IsException(meta)) {
    JSValue exc = JS_GetException(ctx);
    JS_FreeValue(ctx, exc);
    return;
  }
  std::string url = key;
  if (!key.empty() && key[0] == '/') url = "file://" + key;
  JSValue value = JS_NewString(ctx, url.c_str());
  if (!JS_IsException(value)) JS_SetPropertyStr(ctx, meta, "url", value);
  else JS_FreeValue(ctx, JS_GetException(ctx));
  if (!key.empty() && key[0] == '/') {
    JS_SetPropertyStr(ctx, meta, "filename", JS_NewString(ctx, key.c_str()));
    const size_t slash = key.find_last_of('/');
    const std::string dirname = slash == std::string::npos ? "/" : (slash == 0 ? "/" : key.substr(0, slash));
    JS_SetPropertyStr(ctx, meta, "dirname", JS_NewString(ctx, dirname.c_str()));
  }
  {
    std::string escaped;
    escaped.reserve(key.size() + 8);
    for (char c : key) {
      if (c == '\\' || c == '"') escaped.push_back('\\');
      if (c == '\n') { escaped += "\\n"; continue; }
      if (c == '\r') { escaped += "\\r"; continue; }
      escaped.push_back(c);
    }
    const std::string code =
        "(function(specifier){var r=globalThis.__pi_cpp_js_module.resolveFrom(String(specifier),\"" +
        escaped + "\");return r.charAt(0)==='/'?'file://'+r:r;})";
    JSValue resolve_fn = JS_Eval(ctx, code.c_str(), code.size(), "<import.meta.resolve>", JS_EVAL_TYPE_GLOBAL);
    if (!JS_IsException(resolve_fn)) JS_SetPropertyStr(ctx, meta, "resolve", resolve_fn);
    else JS_FreeValue(ctx, JS_GetException(ctx));
  }
  JS_FreeValue(ctx, meta);
}
}  // namespace

JSModuleDef* JsModuleSystem::compileEsmModule(JSContext* ctx, const std::string& key) {
  LoadedModule loaded;
  try {
    loaded = loadModule(key);
  } catch (const std::exception& error) {
    const std::string message = error.what();
    JSValue err = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message.c_str()));
    if (message.find("Cannot find module") != std::string::npos || message.find("Cannot find package") != std::string::npos) {
      JS_SetPropertyStr(ctx, err, "code", JS_NewString(ctx, "ERR_MODULE_NOT_FOUND"));
    }
    JS_Throw(ctx, err);
    return nullptr;
  }
  std::string source;
  switch (loaded.kind) {
    case ModuleKind::Esm:
    case ModuleKind::VirtualSource:
      source = loaded.code;
      break;
    case ModuleKind::Json:
    case ModuleKind::VirtualJson:
      source = "const __pi_cpp_default = JSON.parse(" + quoteJsString(loaded.json_text) +
               ");\nexport default __pi_cpp_default;\n";
      break;
    case ModuleKind::Cjs: {
      source = "const __pi_cpp_default = globalThis.__pi_cpp_js_module.loadCjs(" +
               quoteJsString(key) + ");\n";
      const std::vector<std::string> names = collectCjsExportNames(loaded.code);
      int index = 0;
      for (const std::string& name : names) {
        const std::string local = "__pi_cpp_e" + std::to_string(index++);
        source += "const " + local + " = __pi_cpp_default == null ? undefined : __pi_cpp_default[" +
                  quoteJsString(name) + "];\n";
        source += "export { " + local + " as " + name + " };\n";
      }
      source += "export default __pi_cpp_default;\n";
      break;
    }
  }
  std::string cache_path;
  const std::string cache_dir = transpiler_.cacheDir();
  if (!cache_dir.empty()) {
    std::string cache_key = "pi-qjs-bytecode-v1";
    cache_key.push_back('\0');
    cache_key.append(key);
    cache_key.push_back('\0');
    cache_key.append(source);
    cache_path = (fs::path(cache_dir) / "bytecode" /
                  (pi::ai::sha256Hex(cache_key) + ".qjs")).string();
    std::ifstream cached_in(cache_path, std::ios::binary);
    if (cached_in) {
      std::string bytes((std::istreambuf_iterator<char>(cached_in)),
                        std::istreambuf_iterator<char>());
      if (!bytes.empty()) {
        JSValue obj = JS_ReadObject(ctx, reinterpret_cast<const uint8_t*>(bytes.data()),
                                    bytes.size(), JS_READ_OBJ_BYTECODE);
        if (!JS_IsException(obj) && JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE) {
          ++bytecode_cache_hits_;
          JSModuleDef* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(obj));
          setImportMetaUrl(ctx, module, key);
          return module;
        }
        if (JS_IsException(obj)) {
          JSValue exc = JS_GetException(ctx);
          JS_FreeValue(ctx, exc);
        } else {
          JS_FreeValue(ctx, obj);
        }
      }
    }
  }
  JSValue func_val = JS_Eval(ctx, source.c_str(), source.size(), key.c_str(),
                             JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(func_val)) return nullptr;
  if (!cache_path.empty()) {
    size_t bytecode_size = 0;
    uint8_t* bytecode = JS_WriteObject(ctx, &bytecode_size, func_val, JS_WRITE_OBJ_BYTECODE);
    if (bytecode) {
      std::error_code ec;
      fs::create_directories(fs::path(cache_path).parent_path(), ec);
      if (!ec) {
        const std::string tmp_path =
            cache_path + ".tmp." +
            std::to_string(static_cast<uint64_t>(std::chrono::steady_clock::now()
                                                     .time_since_epoch().count()));
        {
          std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
          if (out) {
            out.write(reinterpret_cast<const char*>(bytecode),
                      static_cast<std::streamsize>(bytecode_size));
            out.close();
          }
        }
        fs::rename(tmp_path, cache_path, ec);
        if (ec) {
          std::error_code remove_ec;
          fs::remove(tmp_path, remove_ec);
        } else {
          ++bytecode_cache_writes_;
        }
      }
      js_free(ctx, bytecode);
    } else if (JS_HasException(ctx)) {
      JSValue exc = JS_GetException(ctx);
      JS_FreeValue(ctx, exc);
    }
  }
  JSModuleDef* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val));
  setImportMetaUrl(ctx, module, key);
  return module;
}

char* JsModuleSystem::normalizeCallback(JSContext* ctx, const char* base, const char* name,
                                        void* opaque) {
  auto* system = static_cast<JsModuleSystem*>(opaque);
  if (!system) {
    JS_ThrowInternalError(ctx, "module loader is not initialized");
    return nullptr;
  }
  try {
    const std::string resolved = system->resolveSpecifier(name ? name : "",
                                                          base ? base : "");
    char* out = static_cast<char*>(js_malloc(ctx, resolved.size() + 1));
    if (!out) {
      JS_ThrowOutOfMemory(ctx);
      return nullptr;
    }
    std::memcpy(out, resolved.data(), resolved.size());
    out[resolved.size()] = '\0';
    return out;
  } catch (const std::exception& error) {
    const std::string message = error.what();
    JSValue err = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message.c_str()));
    JS_SetPropertyStr(ctx, err, "code", JS_NewString(ctx, "ERR_MODULE_NOT_FOUND"));
    JS_Throw(ctx, err);
    return nullptr;
  }
}

JSModuleDef* JsModuleSystem::loaderCallback(JSContext* ctx, const char* module_name,
                                            void* opaque) {
  auto* system = static_cast<JsModuleSystem*>(opaque);
  if (!system) {
    JS_ThrowInternalError(ctx, "module loader is not initialized");
    return nullptr;
  }
  return system->compileEsmModule(ctx, module_name ? module_name : "");
}

JSValue JsModuleSystem::loadCjsCallback(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv, int, JSValueConst* func_data) {
  if (argc < 1) {
    return JS_ThrowTypeError(ctx, "__pi_cpp_js_module.loadCjs requires a module key");
  }
  int64_t pointer = 0;
  if (JS_ToInt64(ctx, &pointer, func_data[0]) < 0) return JS_EXCEPTION;
  auto* system = reinterpret_cast<JsModuleSystem*>(static_cast<intptr_t>(pointer));
  if (!system) {
    return JS_ThrowInternalError(ctx, "module system is not available");
  }
  const std::string key = valueToString(ctx, argv[0]);
  if (key.empty() && JS_HasException(ctx)) return JS_EXCEPTION;
  try {
    return system->loadCjsFile(key);
  } catch (const std::exception& error) {
    return JS_ThrowInternalError(ctx, "%s", error.what());
  }
}

JSValue JsModuleSystem::requireFromCallback(JSContext* ctx, JSValueConst, int argc,
                                            JSValueConst* argv, int, JSValueConst* func_data) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "requireFrom requires a module specifier");
  int64_t pointer = 0;
  if (JS_ToInt64(ctx, &pointer, func_data[0]) < 0) return JS_EXCEPTION;
  auto* system = reinterpret_cast<JsModuleSystem*>(static_cast<intptr_t>(pointer));
  if (!system) return JS_ThrowInternalError(ctx, "module system is not available");
  const std::string specifier = valueToString(ctx, argv[0]);
  if (specifier.empty() && JS_HasException(ctx)) return JS_EXCEPTION;
  std::string from;
  if (argc >= 2) from = valueToString(ctx, argv[1]);
  if (from.empty() && JS_HasException(ctx)) return JS_EXCEPTION;
  try {
    JsValue result = system->require(specifier, from);
    return result.release();
  } catch (const JsError& error) {
    return JS_ThrowInternalError(ctx, "%s", error.what());
  } catch (const std::exception& error) {
    return JS_ThrowInternalError(ctx, "%s", error.what());
  }
}

JSValue JsModuleSystem::resolveFromCallback(JSContext* ctx, JSValueConst, int argc,
                                            JSValueConst* argv, int, JSValueConst* func_data) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "resolveFrom requires a module specifier");
  int64_t pointer = 0;
  if (JS_ToInt64(ctx, &pointer, func_data[0]) < 0) return JS_EXCEPTION;
  auto* system = reinterpret_cast<JsModuleSystem*>(static_cast<intptr_t>(pointer));
  if (!system) return JS_ThrowInternalError(ctx, "module system is not available");
  const std::string specifier = valueToString(ctx, argv[0]);
  if (specifier.empty() && JS_HasException(ctx)) return JS_EXCEPTION;
  std::string from;
  if (argc >= 2) from = valueToString(ctx, argv[1]);
  if (from.empty() && JS_HasException(ctx)) return JS_EXCEPTION;
  try {
    const std::string resolved = system->resolveSpecifierForRequire(specifier, from);
    return JS_NewString(ctx, resolved.c_str());
  } catch (const JsError& error) {
    const std::string message = error.what();
    JSValue err = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message.c_str()));
    JS_SetPropertyStr(ctx, err, "code", JS_NewString(ctx, "ERR_MODULE_NOT_FOUND"));
    JS_Throw(ctx, err);
    return JS_EXCEPTION;
  } catch (const std::exception& error) {
    const std::string message = error.what();
    JSValue err = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, err, "message", JS_NewString(ctx, message.c_str()));
    JS_SetPropertyStr(ctx, err, "code", JS_NewString(ctx, "ERR_MODULE_NOT_FOUND"));
    JS_Throw(ctx, err);
    return JS_EXCEPTION;
  }
}

JSValue JsModuleSystem::requireCallback(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv, int, JSValueConst* func_data) {
  if (argc < 1) {
    return JS_ThrowTypeError(ctx, "require() expects a module specifier");
  }
  int64_t pointer = 0;
  if (JS_ToInt64(ctx, &pointer, func_data[1]) < 0) return JS_EXCEPTION;
  auto* system = reinterpret_cast<JsModuleSystem*>(static_cast<intptr_t>(pointer));
  if (!system) {
    return JS_ThrowInternalError(ctx, "module system is not available");
  }
  const std::string specifier = valueToString(ctx, argv[0]);
  if (specifier.empty() && JS_HasException(ctx)) return JS_EXCEPTION;
  const std::string from = valueToString(ctx, func_data[0]);
  try {
    JsValue result = system->require(specifier, from);
    return result.release();
  } catch (const JsError& error) {
    return JS_ThrowInternalError(ctx, "%s", error.what());
  } catch (const std::exception& error) {
    return JS_ThrowInternalError(ctx, "%s", error.what());
  }
}

JsValue JsModuleSystem::importModule(const std::string& specifier, const std::string& from) {
  const std::string key = resolveSpecifier(specifier, from);
  JSContext* ctx = runtime_.context();
  const std::string base = baseForQuickJS(from);
  JSValue promise = JS_LoadModule(ctx, base.c_str(), key.c_str());
  if (JS_IsException(promise)) throw runtime_.takePendingException();

  for (int i = 0; i < 1000; ++i) {
    JSPromiseStateEnum state = JS_PromiseState(ctx, promise);
    if (state == JS_PROMISE_FULFILLED) {
      JSValue result = JS_PromiseResult(ctx, promise);
      JS_FreeValue(ctx, promise);
      return JsValue(ctx, result);
    }
    if (state == JS_PROMISE_REJECTED) {
      JSValue reason = JS_PromiseResult(ctx, promise);
      JS_FreeValue(ctx, promise);
      if (JS_IsException(reason)) throw runtime_.takePendingException();
      JS_Throw(ctx, reason);  // takes ownership of reason
      throw runtime_.takePendingException();
    }
    if (state == JS_PROMISE_NOT_A_PROMISE) {
      JS_FreeValue(ctx, promise);
      throw JsError("Module evaluation did not return a promise");
    }
    // Upstream quickjs-ng settles JS_LoadModule through a promise job, so
    // drain microtasks only. runUntilIdle() would also pump unrelated timers
    // (e.g. the worker_threads parentPort poll interval) and never finish.
    bool ran = false;
    try {
      ran = runtime_.runPendingJobs();
    } catch (...) {
      JS_FreeValue(ctx, promise);
      throw;
    }
    if (!ran) break;
  }
  JS_FreeValue(ctx, promise);
  throw JsError("Module '" + key + "' did not finish evaluating");
}

JsValue JsModuleSystem::require(const std::string& specifier, const std::string& from) {
  const std::string key = resolveSpecifierForRequire(specifier, from);
  LoadedModule loaded = loadModule(key);
  JSContext* ctx = runtime_.context();
  switch (loaded.kind) {
    case ModuleKind::Json: {
      JSValue value = JS_ParseJSON(ctx, loaded.json_text.data(), loaded.json_text.size(),
                                   key.c_str());
      if (JS_IsException(value)) throw runtime_.takePendingException();
      return JsValue(ctx, value);
    }
    case ModuleKind::VirtualJson: {
      return runtime_.fromJson(virtuals_.find(key)->json);
    }
    case ModuleKind::Cjs: {
      JSValue exports = loadCjsFile(key);
      if (JS_IsException(exports)) throw runtime_.takePendingException();
      return JsValue(ctx, exports);
    }
    case ModuleKind::Esm:
    case ModuleKind::VirtualSource: {
      // Upstream quickjs-ng has no synchronous require()-of-ESM helper, but
      // compileEsmModule() and JS_EvalFunction() can link and evaluate the
      // module synchronously (matching the old JS_RequireModule path).
      JSModuleDef* module = compileEsmModule(ctx, key);
      if (!module) throw runtime_.takePendingException();
      JSValue module_val = JS_DupValue(ctx, JS_MKPTR(JS_TAG_MODULE, module));
      if (JS_ResolveModule(ctx, module_val) < 0) {
        JS_FreeValue(ctx, module_val);
        throw runtime_.takePendingException();
      }
      JSValue eval_promise = JS_EvalFunction(ctx, module_val);  // consumes module_val
      if (JS_IsException(eval_promise)) throw runtime_.takePendingException();
      JS_PromiseMarkAsHandled(ctx, eval_promise);
      bool done = false;
      bool rejected = false;
      for (int i = 0; i < 1000; ++i) {
        JSPromiseStateEnum state = JS_PromiseState(ctx, eval_promise);
        if (state == JS_PROMISE_FULFILLED) {
          done = true;
          break;
        }
        if (state == JS_PROMISE_REJECTED) {
          rejected = true;
          break;
        }
        if (state == JS_PROMISE_NOT_A_PROMISE) break;
        std::size_t steps = 0;
        try {
          steps = runtime_.runUntilIdle(10000);
        } catch (...) {
          JS_FreeValue(ctx, eval_promise);
          throw;
        }
        if (steps == 0) break;
      }
      if (rejected) {
        JSValue reason = JS_PromiseResult(ctx, eval_promise);
        JS_FreeValue(ctx, eval_promise);
        if (JS_IsException(reason)) throw runtime_.takePendingException();
        JS_Throw(ctx, reason);  // takes ownership of reason
        throw runtime_.takePendingException();
      }
      JS_FreeValue(ctx, eval_promise);
      if (!done) {
        throw JsError("require() cannot load a module with top-level await");
      }
      JSValue ns = JS_GetModuleNamespace(ctx, module);
      if (JS_IsException(ns)) throw runtime_.takePendingException();
      if (loaded.kind == ModuleKind::VirtualSource) {
        JSValue def = JS_GetPropertyStr(ctx, ns, "default");
        if (JS_IsFunction(ctx, def)) {
          JS_FreeValue(ctx, ns);
          return JsValue(ctx, def);
        }
        JS_FreeValue(ctx, def);
      }
      return JsValue(ctx, ns);
    }
  }
  throw JsError("Unsupported module kind");
}

}  // namespace pi::runtime::js
