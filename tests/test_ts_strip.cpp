#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "ts_strip.hpp"

namespace {

bool is_ident_char(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$' || c >= 0x80;
}

// Removes JS comments while respecting strings, template literals and (best
// effort) regex literals, for whitespace/comment-insensitive differential
// comparison against tsc output.
std::string strip_comments(const std::string& src) {
  std::string out;
  out.reserve(src.size());
  bool can_regex = true;
  size_t i = 0;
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
      i = (i + 1 < src.size()) ? i + 2 : src.size();
      continue;
    }
    if (c == '\'' || c == '"') {
      char q = c;
      out.push_back(src[i++]);
      while (i < src.size()) {
        char d = src[i++];
        out.push_back(d);
        if (d == '\\' && i < src.size()) out.push_back(src[i++]);
        else if (d == q) break;
      }
      can_regex = false;
      continue;
    }
    if (c == '`') {
      out.push_back(src[i++]);
      while (i < src.size()) {
        char d = src[i++];
        out.push_back(d);
        if (d == '\\' && i < src.size()) out.push_back(src[i++]);
        else if (d == '`') break;
      }
      can_regex = false;
      continue;
    }
    if (c == '/' && can_regex) {
      out.push_back(src[i++]);
      bool in_class = false;
      while (i < src.size()) {
        char d = src[i++];
        out.push_back(d);
        if (d == '\\' && i < src.size()) out.push_back(src[i++]);
        else if (d == '[') in_class = true;
        else if (d == ']') in_class = false;
        else if (d == '/' && !in_class) break;
      }
      while (i < src.size() && std::isalpha(static_cast<unsigned char>(src[i]))) out.push_back(src[i++]);
      can_regex = false;
      continue;
    }
    if (is_ident_char(static_cast<unsigned char>(c))) {
      size_t start = i;
      while (i < src.size() && is_ident_char(static_cast<unsigned char>(src[i]))) ++i;
      std::string ident = src.substr(start, i - start);
      out += ident;
      static const char* const kw[] = {"return", "throw", "case", "delete", "void", "typeof",
                                       "new", "in", "of", "instanceof", "yield", "await",
                                       "else", "do"};
      bool regex_after = false;
      for (const char* k : kw) if (ident == k) regex_after = true;
      can_regex = regex_after;
      continue;
    }
    out.push_back(c);
    if (c == ')' || c == ']' || c == '}') can_regex = false;
    else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      // keep can_regex
    } else can_regex = true;
    ++i;
  }
  return out;
}

}  // namespace

using pi::ts_strip::StripResult;
using pi::ts_strip::strip;

int main(int argc, char** argv) {
  bool ok = true;
  auto check = [&](bool cond, const char* label) {
    if (!cond) {
      std::cerr << "ts_strip check failed: " << label << "\n";
      ok = false;
    }
  };
  auto compact = [](const std::string& text) {
    const std::string no_comments = strip_comments(text);
    std::string raw;
    for (char c : no_comments) {
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') raw.push_back(c);
    }
    // tsc removes trailing commas before closing delimiters; normalize both
    // sides for the differential comparison.
    std::string out;
    for (size_t i = 0; i < raw.size(); ++i) {
      if (raw[i] == ',' && i + 1 < raw.size() &&
          (raw[i + 1] == ')' || raw[i + 1] == ']' || raw[i + 1] == '}')) {
        continue;
      }
      out.push_back(raw[i]);
    }
    return out;
  };
  auto expect_compact = [&](const std::string& src, const std::string& expected_compact,
                            const char* label) {
    StripResult r = strip(src);
    if (!r.ok) {
      std::cerr << "ts_strip failed (" << label << "): " << r.diagnostics << "\n";
      ok = false;
      return;
    }
    if (r.code.size() != src.size()) {
      std::cerr << "ts_strip length changed (" << label << ")\n";
      ok = false;
    }
    if (compact(r.code) != expected_compact) {
      std::cerr << "ts_strip mismatch (" << label << ")\n--- got ---\n"
                << r.code << "\n--- compact ---\n" << compact(r.code)
                << "\n--- expected compact ---\n" << expected_compact << "\n---\n";
      ok = false;
    }
  };

  expect_compact("const x: number = 1;", "constx=1;", "variable annotation");
  expect_compact("function f(a: string, b?: number): void { return; }",
                 "functionf(a,b){return;}", "function params/return");
  expect_compact("const f = (x: number): string => String(x);",
                 "constf=(x)=>String(x);", "arrow params/return");
  expect_compact("const g = <T>(x: T): T => x;",
                 "constg=(x)=>x;", "generic arrow");
  expect_compact("function f(this: Foo, x: number) {}", "functionf(x){}",
                 "this parameter removed");
  expect_compact("type A = { x: string };", "", "type alias blanked");
  expect_compact("interface Foo extends Bar { x: number; }\nconst a = 1;",
                 "consta=1;", "interface blanked");
  expect_compact("let x = y as string;", "letx=y;", "as expression");
  expect_compact("let x = y satisfies Foo;", "letx=y;", "satisfies expression");
  expect_compact("const a = [1] as const satisfies readonly number[];", "consta=[1];",
                 "as const satisfies chain");
  expect_compact("let x = y!;", "letx=y;", "non-null");
  expect_compact("let x = foo<string>(1);", "letx=foo(1);", "call type args");
  expect_compact("import { type A, B } from 'm';", "import{B}from'm';", "inline import type");
  expect_compact("import type { A } from 'm';\nconst y = 1;", "consty=1;", "import type statement");
  expect_compact("class C<T> extends B<T> implements I { private x: number = 1; public m(a: T): void {} }",
                 "classCextendsB{x=1;m(a){}}", "class");
  expect_compact("declare const x: number;\nconst y = 2;", "consty=2;", "declare");
  expect_compact("const f = async (x: number) => x;", "constf=async(x)=>x;", "async arrow");
  expect_compact("const h = async x => x;", "consth=asyncx=>x;", "async single arrow");
  expect_compact("const z = <number>y;", "constz=y;", "angle type assertion");
  expect_compact("const a = { m(x: number): void {} };", "consta={m(x){}};", "object method");
  expect_compact("try { f(); } catch (e: unknown) { g(); }", "try{f();}catch(e){g();}", "catch annotation");
  expect_compact("const x: (a: A) => B = f;", "constx=f;", "function type annotation");
  expect_compact("for (let i: number = 0; i < 3; i++) {}", "for(leti=0;i<3;i++){}", "for var annotation");
  expect_compact("let x = 1! + 2;", "letx=1+2;", "postfix non-null");
  expect_compact("if (x) !y;", "if(x)!y;", "prefix not preserved");
  expect_compact("const namespace = 1; const x = `${namespace}__`;",
                 "constnamespace=1;constx=`${namespace}__`;", "namespace identifier in template");
  expect_compact("const x = new WeakMap<A, (b: B) => C>();", "constx=newWeakMap();",
                 "new nested generic/arrow type args");
  expect_compact("const o = { get<T>(x: T): T { return x; } };",
                 "consto={get(x){returnx;}};", "object generic method");
  expect_compact("class C { readonly #x: number = 1; }", "classC{#x=1;}",
                 "private field with readonly");
  expect_compact("const x = raw.type as NonNullable<Foo>;", "constx=raw.type;",
                 "as after property access");
  expect_compact("const x = (v)!\nif (x) f();", "constx=(v)if(x)f();",
                 "non-null before newline");
  expect_compact("const c = text[i]!\nif (c === \"x\") { i++; }",
                 "constc=text[i]if(c===\"x\"){i++;}", "non-null before if block");
  {
    StripResult r = strip("const f = async (\n  kind: \"a\" | \"b\",\n): Promise<\n  | { x: A }\n  | { y: B }\n> => { return kind; };\n");
    check(r.ok && r.code.find(")=>") != std::string::npos,
          "multiline arrow return type valid");
  }
  {
    StripResult r = strip("function f(v: string) { return `'${v.replace(/'/g, `'\\\\''`)}'`; }");
    check(r.ok && r.code.find("replace(/'/g") != std::string::npos,
          "regex with quote and nested template in template expression");
  }

  {
    StripResult r = strip("enum Color { Red }");
    check(r.ok && compact(r.code) ==
                    "varColor;(function(Color){Color[Color[\"Red\"]=0]=\"Red\";})"
                    "(Color||(Color={}));",
          "enum codegen");
  }
  {
    StripResult r = strip("export enum Color { Red, Green = 5, Blue }");
    check(r.ok && compact(r.code) ==
                    "exportvarColor;(function(Color){Color[Color[\"Red\"]=0]=\"Red\";"
                    "Color[Color[\"Green\"]=5]=\"Green\";Color[Color[\"Blue\"]=6]=\"Blue\";})"
                    "(Color||(Color={}));",
          "exported enum codegen");
  }
  {
    StripResult r = strip("enum Mode { Off = \"off\", On = \"on\" }");
    check(r.ok && compact(r.code) ==
                    "varMode;(function(Mode){Mode[\"Off\"]=\"off\";Mode[\"On\"]=\"on\";})"
                    "(Mode||(Mode={}));",
          "string enum codegen");
  }
  {
    StripResult r = strip("enum Expr { A = 1 << 2, B = A + 1, C = -1 }");
    check(r.ok && compact(r.code) ==
                    "varExpr;(function(Expr){Expr[Expr[\"A\"]=4]=\"A\";Expr[Expr[\"B\"]=5]=\"B\";"
                    "Expr[Expr[\"C\"]=-1]=\"C\";})(Expr||(Expr={}));",
          "enum constant folding");
  }
  {
    StripResult r = strip("namespace N { export const x = 1; }");
    check(r.ok && compact(r.code) == "varN;(function(N){N.x=1;})(N||(N={}));",
          "namespace codegen");
  }
  {
    StripResult r = strip(
        "namespace N { export function f() { return 1; } export class C { m() { return 1; } } }");
    check(r.ok && compact(r.code) ==
                    "varN;(function(N){functionf(){return1;}N.f=f;classC{m(){return1;}}N.C=C;})"
                    "(N||(N={}));",
          "namespace function and class exports");
  }
  {
    StripResult r = strip("namespace N { export const flag = true; export const v = flag ? 1 : 2; }");
    check(r.ok && compact(r.code) ==
                    "varN;(function(N){N.flag=true;N.v=N.flag?1:2;})(N||(N={}));",
          "namespace reference rewriting");
  }
  {
    StripResult r = strip("namespace N { export const flag = true; export const obj = { flag }; }");
    check(r.ok && compact(r.code) ==
                    "varN;(function(N){N.flag=true;N.obj={flag:N.flag};})(N||(N={}));",
          "namespace shorthand property");
  }
  {
    StripResult r = strip("namespace N { export const obj = { flag }; }");
    check(r.ok && compact(r.code) == "varN;(function(N){N.obj={flag};})(N||(N={}));",
          "namespace keeps undeclared shorthand property");
  }
  {
    StripResult r = strip("namespace A.B.C { export const v = 1; }");
    check(r.ok && compact(r.code) ==
                    "varA;(function(A){varB;(function(B){varC;(function(C){C.v=1;})"
                    "(C=B.C||(B.C={}));})(B=A.B||(A.B={}));})(A||(A={}));",
          "dotted namespace codegen");
  }
  {
    StripResult r = strip("namespace N { export const x = 1; function f(x: number) { return x; } }");
    check(!r.ok && r.diagnostics.find("shadowed") != std::string::npos,
          "shadowed namespace export rejected");
  }
  {
    StripResult r = strip("class C { constructor(private x: number) {} }");
    check(r.ok && compact(r.code) == "classC{constructor(x){this.x=x;}}",
          "parameter property codegen");
  }
  {
    StripResult r = strip("function f(@dec x: number) {}");
    check(!r.ok && r.diagnostics.find("decorator") != std::string::npos, "decorator rejected");
  }

  // Differential corpus: each *.ts has a tsc-emitted *.expected.js. Compare
  // compact (whitespace-independent) outputs; whitespace/length preservation
  // is checked separately.
  //
  // The first directory holds type-only sources, where the stripper must
  // preserve the byte length and the newline count. The second directory holds
  // sources that require code generation (`enum`, runtime `namespace`), where
  // the emitted code differs in size from the input and only the structural
  // comparison applies.
  auto run_corpus = [&](const std::string& dir, bool strict) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
      if (entry.path().extension() == ".ts") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& path : files) {
      std::ifstream ts_in(path, std::ios::binary);
      std::ostringstream ts_buf;
      ts_buf << ts_in.rdbuf();
      const std::string src = ts_buf.str();
      fs::path expected_path = path;
      expected_path.replace_extension(".expected.js");
      std::ifstream js_in(expected_path, std::ios::binary);
      if (!js_in) {
        std::cerr << "ts_strip corpus missing expected: " << expected_path << "\n";
        ok = false;
        continue;
      }
      std::ostringstream js_buf;
      js_buf << js_in.rdbuf();
      const std::string expected = js_buf.str();
      StripResult r = strip(src);
      if (!r.ok) {
        std::cerr << "ts_strip corpus failed: " << path.filename().string() << ": "
                  << r.diagnostics << "\n";
        ok = false;
        continue;
      }
      if (strict && r.code.size() != src.size()) {
        std::cerr << "ts_strip corpus length changed: " << path.filename().string() << "\n";
        ok = false;
      }
      if (strict && std::count(r.code.begin(), r.code.end(), '\n') !=
                        std::count(src.begin(), src.end(), '\n')) {
        std::cerr << "ts_strip corpus newline count changed: " << path.filename().string() << "\n";
        ok = false;
      }
      if (compact(r.code) != compact(expected)) {
        const std::string got_c = compact(r.code);
        const std::string exp_c = compact(expected);
        size_t pos = 0;
        while (pos < got_c.size() && pos < exp_c.size() && got_c[pos] == exp_c[pos]) ++pos;
        std::cerr << "ts_strip corpus mismatch: " << path.filename().string()
                  << " at compact offset " << pos << "\n  got: "
                  << got_c.substr(pos, 80) << "\n  exp: " << exp_c.substr(pos, 80) << "\n";
        ok = false;
      }
    }
  };
  if (argc > 1) run_corpus(argv[1], true);
  if (argc > 2) run_corpus(argv[2], false);

  if (!ok) {
    std::cerr << "ts_strip tests failed\n";
    return 1;
  }
  std::cout << "ts_strip tests passed\n";
  return 0;
}
