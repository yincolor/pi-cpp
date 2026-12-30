#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "js_module.hpp"
#include "js_ts_transpile.hpp"
#include "pi/ai/json.hpp"

namespace fs = std::filesystem;
using pi::ai::Json;
using pi::runtime::js::JsError;
using pi::runtime::js::JsModuleSystem;
using pi::runtime::js::JsRuntime;
using pi::runtime::js::JsValue;
using pi::runtime::js::TsTranspiler;

static bool g_ok = true;
static void check(bool cond, const std::string& label) {
  if (!cond) {
    std::cerr << "js_module check failed: " << label << "\n";
    g_ok = false;
  }
}

static void writeFile(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

int main() {
  const fs::path temp = fs::temp_directory_path() /
                        ("pi_cpp_js_module_test_" +
                         std::to_string(static_cast<long long>(
                             std::chrono::steady_clock::now().time_since_epoch().count())));
  const fs::path work = temp / "work";
  const fs::path cache = temp / "cache";
  fs::create_directories(work);

  try {
    // --- TsTranspiler cache tests ---
    {
      TsTranspiler transpiler(cache.generic_string());
      const std::string ts = "export interface X { n: number }\nexport const n: number = 42;\n";
      std::string diag;
      auto first = transpiler.transpile("mod.ts", ts, &diag);
      check(first.has_value(), "ts transpile first ok: " + diag);
      check(first && !first->from_cache, "ts first not from cache");
      check(first && first->code.size() == ts.size(), "ts output preserves length");
      check(first && first->code.find("number") == std::string::npos, "ts types stripped");
      size_t files = 0;
      for (const auto& entry : fs::directory_iterator(cache)) {
        if (entry.path().extension() == ".js") ++files;
      }
      check(files == 1, "ts cache wrote one entry");
      auto second = transpiler.transpile("mod.ts", ts, &diag);
      check(second && second->from_cache, "ts second from cache");
      check(second && first && second->code == first->code, "ts cache same code");
      auto other = transpiler.transpile("mod.ts", "export const n: number = 43;\n", &diag);
      check(other && !other->from_cache, "ts different source not cache");
      files = 0;
      for (const auto& entry : fs::directory_iterator(cache)) {
        if (entry.path().extension() == ".js") ++files;
      }
      check(files == 2, "ts cache second entry");
      auto plain = transpiler.transpile("mod.js", "const x = 1;", &diag);
      check(plain && plain->code == "const x = 1;" && !plain->from_cache, "js passthrough");
      auto bad = transpiler.transpile("bad.ts", "@dec class C {}", &diag);
      check(!bad.has_value() && diag.find("bad.ts") != std::string::npos &&
                diag.find("decorator") != std::string::npos,
            "ts error diagnostics: " + diag);
    }

    // --- Module system tests ---
    JsRuntime rt;
    JsModuleSystem modules(rt, work.generic_string(), cache.generic_string());

    // Virtual modules, alias, relative imports between virtual modules.
    const std::string virt_math_key = (work / "virt" / "lib.js").generic_string();
    modules.virtualModules().addSource("virtual:math", "export const answer = 40 + 2; export default answer;");
    modules.virtualModules().addSource(virt_math_key, "export const v = 7;");
    modules.virtualModules().addSource(
        "virtual:consumer",
        "import { answer } from 'virtual:math'; export const doubled = answer * 2;");
    modules.virtualModules().addAlias("alias:math", "virtual:math");
    modules.virtualModules().addCjsSource("virtual:cjs", "exports.answer = 42; exports.add = (a, b) => a + b;");
    modules.virtualModules().addCjsSource("virtual:cjs-dep", "module.exports = require('virtual:cjs');");
    modules.virtualModules().addCjsSource(
        "virtual:cjs-dir/index.js",
        "const dep = require('./sub.js'); exports.value = dep.value + 1;");
    modules.virtualModules().addCjsSource("virtual:cjs-dir/sub.js", "exports.value = 9;");
    modules.virtualModules().addSource(
        "virtual:cjs-esm",
        "import cjs from 'virtual:cjs'; import { answer } from 'virtual:cjs'; export const total = cjs.add(answer, 1);");
    modules.virtualModules().addJson("virtual:config", Json::parse(R"({"name":"pi","n":5})"));
    check(modules.virtualModules().contains("alias:math"), "virtual alias contains");
    check(modules.virtualModules().find("virtual:math") != nullptr, "virtual canonical find");

    Json ns = rt.toJson(modules.importModule("virtual:math"));
    check(ns.isObject() && ns.at("answer").asInt() == 42 && ns.at("default").asInt() == 42,
          "virtual module namespace");
    check(rt.toJson(modules.importModule("alias:math")).at("answer").asInt() == 42,
          "virtual alias import");
    check(rt.toJson(modules.importModule("virtual:consumer")).at("doubled").asInt() == 84,
          "virtual relative imports");
    check(rt.toJson(modules.require("virtual:cjs")).at("answer").asInt() == 42,
          "virtual cjs require");
    check(rt.toJson(modules.require("virtual:cjs-dep")).at("answer").asInt() == 42,
          "virtual cjs nested bare/self require");
    check(rt.toJson(modules.require("virtual:cjs-dir/index.js")).at("value").asInt() == 10,
          "virtual cjs relative require");
    check(rt.toJson(modules.importModule("virtual:cjs-esm")).at("total").asInt() == 43,
          "virtual cjs default/named import from esm");
    Json cfg_ns = rt.toJson(modules.importModule("virtual:config"));
    check(cfg_ns.at("default").at("name").asString() == "pi", "virtual json import");
    Json cfg_require = rt.toJson(modules.require("virtual:config"));
    check(cfg_require.at("n").asInt() == 5, "virtual json require");

    // Relative virtual path from a file module.
    writeFile(work / "entry.js",
              "import { v } from './virt/lib.js';\n"
              "import { answer } from 'virtual:math';\n"
              "export const total = v + answer;\n");
    Json entry_ns = rt.toJson(modules.importModule("./entry.js"));
    check(entry_ns.at("total").asInt() == 49, "file import of relative virtual + virtual");
    Json entry_ns2 = rt.toJson(modules.importModule("./entry.js", work.generic_string()));
    check(entry_ns2.at("total").asInt() == 49, "relative import from work dir");

    // TypeScript ESM module with interfaces/types/generics and cache.
    writeFile(work / "math.ts",
              "export interface Shape { n: number }\n"
              "export type Doubler = (x: number) => number;\n"
              "export function twice(n: number): number { return n * 2; }\n"
              "export const value: number = twice(21);\n");
    Json math_ns = rt.toJson(modules.importModule("./math.ts"));
    check(math_ns.at("value").asInt() == 42, "ts module value");
    size_t ts_cache_files = 0;
    for (const auto& entry : fs::directory_iterator(cache)) {
      if (entry.path().extension() == ".js") ++ts_cache_files;
    }
    check(ts_cache_files >= 3, "ts module used cache");

    // enum / runtime namespace code generation executes in QuickJS.
    writeFile(work / "gen.ts",
              "export enum Color { Red, Green = 5 }\n"
              "export namespace N { export const x: number = 1; "
              "export function f(): number { return x; } }\n"
              "export const probe: number = N.f() + Color.Green;\n");
    Json gen_ns = rt.toJson(modules.importModule("./gen.ts"));
    check(gen_ns.at("probe").asInt() == 6, "enum/namespace runtime value");
    check(gen_ns.at("Color").at("Red").asInt() == 0, "enum runtime member");
    check(gen_ns.at("Color").at("Green").asInt() == 5, "enum runtime member value");
    check(gen_ns.at("N").at("x").asInt() == 1, "namespace runtime member");

    // JSON import default + require parsed value.
    writeFile(work / "data.json", R"({"name":"pi","nums":[1,2]})");
    Json data_ns = rt.toJson(modules.importModule("./data.json"));
    check(data_ns.at("default").at("name").asString() == "pi", "json esm default import");
    Json data_req = rt.toJson(modules.require("./data.json"));
    check(data_req.at("nums").asArray().size() == 2, "json require");

    // CommonJS basic, nested require, ESM default import of CJS.
    writeFile(work / "dep.cjs", "module.exports = { a: 3, b: 4 };\n");
    writeFile(work / "cjs.cjs",
              "const lib = require('./dep.cjs');\n"
              "exports.sum = lib.a + lib.b;\n"
              "module.exports.kind = 'cjs';\n"
              "module.exports.__filename = __filename;\n"
              "module.exports.__dirname = __dirname;\n");
    Json cjs_exports = rt.toJson(modules.require("./cjs.cjs"));
    check(cjs_exports.at("sum").asInt() == 7 && cjs_exports.at("kind").asString() == "cjs",
          "cjs require exports");
    check(cjs_exports.at("__filename").asString() == (work / "cjs.cjs").generic_string(),
          "cjs __filename");
    check(cjs_exports.at("__dirname").asString() == work.generic_string(), "cjs __dirname");
    // require cache returns same exports (mutation visible across require calls).
    {
      JsValue again = modules.require("./cjs.cjs");
      check(rt.toJson(again).at("sum").asInt() == 7, "cjs require cache");
    }
    writeFile(work / "use-cjs.js",
              "import cjs from './cjs.cjs';\n"
              "export const combined = cjs.sum + cjs.kind;\n");
    Json use_cjs_ns = rt.toJson(modules.importModule("./use-cjs.js"));
    check(use_cjs_ns.at("combined").asString() == "7cjs", "esm imports cjs default");
    writeFile(work / "cjs-named.cjs",
              "exports.parse = (v) => 'p:' + v; exports.named = 7; module.exports['bracket'] = 8;\n"
              "Object.defineProperty(exports, 'defined', { value: 9 });\n");
    writeFile(work / "use-cjs-named.js",
              "import { parse, named, bracket, defined } from './cjs-named.cjs';\n"
              "export const result = parse('x') + named + bracket + defined;\n");
    check(rt.toJson(modules.importModule("./use-cjs-named.js")).at("result").asString() == "p:x789",
          "esm named imports from cjs facade");
    // Plain .js without import/export is CommonJS.
    writeFile(work / "plain.js", "module.exports = 9;\n");
    check(rt.toJson(modules.require("./plain.js")).asInt() == 9, "plain js defaults cjs");
    writeFile(work / "plain-esm.js", "export const nine = 9;\n");
    check(rt.toJson(modules.importModule("./plain-esm.js")).at("nine").asInt() == 9,
          "plain js with export is esm");

    // CJS require of ESM, JSON, and circular requires.
    writeFile(work / "esm-mod.mjs", "export const x = 5;\n");
    writeFile(work / "req-esm.cjs", "const m = require('./esm-mod.mjs'); module.exports = m.x + 1;\n");
    check(rt.toJson(modules.require("./req-esm.cjs")).asInt() == 6, "cjs require esm");
    writeFile(work / "req-json.cjs", "const data = require('./data.json'); module.exports = data.name;\n");
    check(rt.toJson(modules.require("./req-json.cjs")).asString() == "pi", "cjs require json");
    writeFile(work / "circ-a.cjs",
              "exports.a = 1;\n"
              "const b = require('./circ-b.cjs');\n"
              "exports.bSeen = b.b;\n");
    writeFile(work / "circ-b.cjs",
              "const a = require('./circ-a.cjs');\n"
              "exports.b = 2;\n"
              "exports.aSeen = a.a;\n");
    Json circ_a = rt.toJson(modules.require("./circ-a.cjs"));
    check(circ_a.at("a").asInt() == 1 && circ_a.at("bSeen").asInt() == 2,
          "cjs circular require");
    writeFile(work / "circ-b-probe.cjs", "const a = require('./circ-a.cjs'); module.exports = a.bSeen;\n");

    // ESM importing JSON.
    writeFile(work / "use-json.js",
              "import data from './data.json';\nexport const name = data.name;\n");
    check(rt.toJson(modules.importModule("./use-json.js")).at("name").asString() == "pi",
          "esm default import json");

    // Node package resolution: exports + subpath, module/main/index.
    const fs::path pkg = work / "node_modules" / "demo-pkg";
    writeFile(pkg / "package.json",
              R"({"name":"demo-pkg","exports":{".":{"import":"./index.mjs","default":"./index.cjs"},"./sub":"./sub.js"}})"
              "\n");
    writeFile(pkg / "index.mjs", "export const pkg = 'demo-esm';\n");
    writeFile(pkg / "index.cjs", "module.exports = { pkg: 'demo-cjs' };\n");
    writeFile(pkg / "sub.js", "export const sub = 'yes';\n");
    check(rt.toJson(modules.importModule("demo-pkg")).at("pkg").asString() == "demo-esm",
          "package exports import condition");
    check(rt.toJson(modules.importModule("demo-pkg/sub")).at("sub").asString() == "yes",
          "package subpath export");
    check(rt.toJson(modules.require("demo-pkg")).at("pkg").asString() == "demo-cjs",
          "package default condition via require");

    const fs::path main_pkg = work / "node_modules" / "main-pkg";
    writeFile(main_pkg / "package.json", R"({"name":"main-pkg","main":"lib/main.cjs"})" "\n");
    writeFile(main_pkg / "lib" / "main.cjs", "module.exports = 'main-ok';\n");
    check(rt.toJson(modules.require("main-pkg")).asString() == "main-ok", "package main field");

    const fs::path index_pkg = work / "node_modules" / "index-pkg";
    writeFile(index_pkg / "index.js", "module.exports = 'index-ok';\n");
    check(rt.toJson(modules.require("index-pkg")).asString() == "index-ok", "package index fallback");

    const fs::path nested_pkg = work / "src" / "nested";
    fs::create_directories(nested_pkg);
    writeFile(nested_pkg / "consumer.js", "import { pkg } from 'demo-pkg'; export const got = pkg;\n");
    check(rt.toJson(modules.importModule((nested_pkg / "consumer.js").generic_string())).at("got").asString() ==
              "demo-esm",
          "node_modules upward lookup");

    // Extension probing and index resolution.
    writeFile(work / "extless.ts", "export const ext = 11;\n");
    check(rt.toJson(modules.importModule("./extless")).at("ext").asInt() == 11,
          "extension probing .ts");
    writeFile(work / "dirindex" / "index.js", "export const dir = 'idx';\n");
    check(rt.toJson(modules.importModule("./dirindex")).at("dir").asString() == "idx",
          "directory index resolution");

    // Package with type module? .js defaults CJS unless export/import syntax.
    writeFile(work / "esm-syntax.js", "import { answer } from 'virtual:math'; export const a = answer;\n");
    check(rt.toJson(modules.importModule("./esm-syntax.js")).at("a").asInt() == 42,
          "js with import is esm");

    // Top-level await ESM import.
    writeFile(work / "tla.js", "export const v = await Promise.resolve(9);\n");
    check(rt.toJson(modules.importModule("./tla.js")).at("v").asInt() == 9,
          "top-level await esm import");

    // Error cases.
    bool threw = false;
    try {
      modules.importModule("./does-not-exist.js");
    } catch (const JsError& e) {
      threw = std::string(e.what()).find("Cannot find module") != std::string::npos;
    }
    check(threw, "missing module error");

    threw = false;
    try {
      modules.require("./does-not-exist.js");
    } catch (const JsError& e) {
      threw = std::string(e.what()).find("Cannot find module") != std::string::npos;
    }
    check(threw, "missing require error");

    writeFile(work / "bad.ts", "@dec class C {}\n");
    threw = false;
    try {
      modules.importModule("./bad.ts");
    } catch (const JsError& e) {
      threw = std::string(e.what()).find("decorator") != std::string::npos;
    }
    check(threw, "ts transpile error propagates");

    writeFile(work / "throws.js", "throw new Error('module boom');\n");
    threw = false;
    try {
      modules.importModule("./throws.js");
    } catch (const JsError& e) {
      threw = std::string(e.what()).find("module boom") != std::string::npos;
    }
    check(threw, "esm evaluation rejection propagates");

    writeFile(work / "cjs-throws.cjs", "throw new Error('cjs boom');\n");
    threw = false;
    try {
      modules.require("./cjs-throws.cjs");
    } catch (const JsError& e) {
      threw = std::string(e.what()).find("cjs boom") != std::string::npos;
    }
    check(threw, "cjs evaluation exception propagates");

    writeFile(work / "syntax.js", "export const = ;\n");
    threw = false;
    try {
      modules.importModule("./syntax.js");
    } catch (const JsError&) {
      threw = true;
    }
    check(threw, "esm syntax error propagates");

    // Module system with a separate runtime + JsLoop smoke test.
    check(rt.toJson(rt.eval("1 + 1")).asInt() == 2, "runtime still usable at end");
  } catch (const std::exception& e) {
    std::cerr << "js_module test unexpected exception: " << e.what() << "\n";
    fs::remove_all(temp);
    return 1;
  }

  fs::remove_all(temp);
  if (!g_ok) {
    std::cerr << "js_module tests failed\n";
    return 1;
  }
  std::cout << "js_module tests passed\n";
  return 0;
}
