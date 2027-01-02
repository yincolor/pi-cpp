#pragma once

#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "js_runtime.hpp"
#include "js_ts_transpile.hpp"
#include "pi/ai/json.hpp"

namespace pi::runtime::js {

struct VirtualModule {
  enum class Kind { Source, Cjs, Json };
  Kind kind = Kind::Source;
  std::string source;
  pi::ai::Json json;
};

// Registry of virtual modules (in-memory ESM sources or JSON values) and
// aliases (e.g. "@mariozechner/pi-ai" -> "@earendil-works/pi-ai").
class VirtualModules {
 public:
  void addSource(const std::string& name, const std::string& source);
  void addCjsSource(const std::string& name, const std::string& source);
  void addJson(const std::string& name, const pi::ai::Json& value);
  void addAlias(const std::string& alias, const std::string& canonical);
  bool contains(const std::string& name) const;
  std::optional<std::string> canonical(const std::string& name) const;
  const VirtualModule* find(const std::string& canonical) const;
  std::vector<std::string> names() const;
  const std::map<std::string, VirtualModule>& modules() const { return modules_; }
  const std::map<std::string, std::string>& aliases() const { return aliases_; }
  void clear();

 private:
  std::map<std::string, VirtualModule> modules_;
  std::map<std::string, std::string> aliases_;
};

// ES module + CommonJS + JSON + virtual module loading for one JsRuntime.
//
// Resolution supports:
//   - virtual modules (aliases, relative virtual paths, extension probing)
//   - relative/absolute file paths with extension probing
//   - node_modules package resolution (package.json exports/main/module, index)
// Module formats:
//   - .mjs/.mts and files with top-level import/export -> ESM
//   - .cjs/.cts and scripts without import/export -> CommonJS wrapper
//   - .json -> JSON (default export for import, parsed value for require)
// TypeScript files are transpiled through TsTranspiler (disk cache aware).
class JsModuleSystem {
 public:
  JsModuleSystem(JsRuntime& runtime, std::string cwd, std::string cache_dir = "");
  ~JsModuleSystem();

  JsModuleSystem(const JsModuleSystem&) = delete;
  JsModuleSystem& operator=(const JsModuleSystem&) = delete;

  VirtualModules& virtualModules() { return virtuals_; }
  const VirtualModules& virtualModules() const { return virtuals_; }

  void setCwd(std::string cwd);
  const std::string& cwd() const { return cwd_; }
  const std::string& cacheDir() const { return transpiler_.cacheDir(); }

  // Resolves a specifier relative to `from` (a file path or virtual module
  // key; empty means cwd). Returns the canonical module key (absolute path or
  // virtual module name). Throws JsError on failure.
  std::string resolveSpecifier(const std::string& specifier,
                               const std::string& from = "") const;
  std::string resolveSpecifierForRequire(const std::string& specifier,
                                         const std::string& from = "") const;

  // Loads/evaluates an ES module and returns its namespace object, pumping
  // promise jobs and timers until evaluation settles. Throws JsError on
  // failure.
  JsValue importModule(const std::string& specifier, const std::string& from = "");

  // Synchronous require() semantics: returns module.exports for CommonJS,
  // parsed value for JSON, or the namespace object for ESM. Throws JsError.
  JsValue require(const std::string& specifier, const std::string& from = "");

  // Bytecode cache stats (M5). Compiles ES modules to QuickJS bytecode in
  // <cache_dir>/bytecode and reuses it on subsequent loads in the same or a
  // later process.
  size_t bytecodeCacheHits() const { return bytecode_cache_hits_; }
  size_t bytecodeCacheWrites() const { return bytecode_cache_writes_; }

  // TypeScript stripping stats (extension load profiling): total time spent in
  // TsTranspiler::transpile, number of TypeScript files loaded, and how many of
  // those came from the on-disk transpile cache.
  double transpileMs() const { return transpile_ms_; }
  size_t transpileFiles() const { return transpile_files_; }
  size_t transpileCacheHits() const { return transpile_cache_hits_; }

 private:
  enum class ModuleKind { Esm, Cjs, Json, VirtualSource, VirtualJson };
  struct LoadedModule {
    ModuleKind kind = ModuleKind::Esm;
    std::string code;
    std::string json_text;
  };

  static char* normalizeCallback(JSContext* ctx, const char* base, const char* name,
                                 void* opaque);
  static JSModuleDef* loaderCallback(JSContext* ctx, const char* module_name, void* opaque);
  static JSValue loadCjsCallback(JSContext* ctx, JSValueConst this_val, int argc,
                                 JSValueConst* argv, int magic, JSValueConst* func_data);
  static JSValue requireCallback(JSContext* ctx, JSValueConst this_val, int argc,
                                 JSValueConst argv[], int magic, JSValueConst* func_data);
  static JSValue requireFromCallback(JSContext* ctx, JSValueConst this_val, int argc,
                                     JSValueConst* argv, int magic, JSValueConst* func_data);
  static JSValue resolveFromCallback(JSContext* ctx, JSValueConst this_val, int argc,
                                     JSValueConst* argv, int magic, JSValueConst* func_data);

  std::string baseForQuickJS(const std::string& from) const;
  std::string baseDirFor(const std::string& from) const;
  std::optional<std::string> lookupVirtual(const std::string& name) const;
  std::optional<std::string> probeVirtual(const std::string& candidate) const;
  std::string resolveSpecifierImpl(const std::string& specifier, const std::string& from,
                                   bool prefer_require) const;
  bool probeFile(const std::string& candidate, const std::string& from,
                 std::string& out, bool prefer_require = false) const;
  bool resolvePackageDir(const std::string& package_dir, const std::string& subpath,
                         const std::string& from, std::string& out,
                         bool prefer_require = false) const;
  bool resolveExports(const pi::ai::Json& exports, const std::string& subpath,
                      const std::string& package_dir, const std::string& from,
                      std::string& out, bool prefer_require) const;
  bool resolveExportValue(const pi::ai::Json& value, const std::string& package_dir,
                          const std::string& from, std::string& out,
                          bool prefer_require) const;
  LoadedModule loadModule(const std::string& key) const;
  JSValue loadCjsFile(const std::string& key);
  JSModuleDef* compileEsmModule(JSContext* ctx, const std::string& key);
  JSValue makeRequireFunction(const std::string& key);
  static std::string normalizePath(const std::string& path);
  static std::string quoteJsString(const std::string& value);
  static std::string embeddableSource(const std::string& source);
  static bool hasEsmSyntax(const std::string& source);

  JsRuntime& runtime_;
  std::string cwd_;
  TsTranspiler transpiler_;
  VirtualModules virtuals_;
  std::unordered_map<std::string, JSValue> cjs_cache_;
  mutable size_t bytecode_cache_hits_ = 0;
  mutable size_t bytecode_cache_writes_ = 0;
  mutable double transpile_ms_ = 0;
  mutable size_t transpile_files_ = 0;
  mutable size_t transpile_cache_hits_ = 0;
};

}  // namespace pi::runtime::js
