#pragma once

#include <optional>
#include <string>

namespace pi::ts_strip {

struct StripResult {
  bool ok = false;
  std::string code;
  std::string diagnostics;
};

// Strip TypeScript-only syntax from `source`, preserving byte length, line
// breaks and column positions by replacing removed ranges with spaces.
// Supports TypeScript 5 type syntax used by pi extensions (annotations,
// interfaces, type aliases, declare statements, generics, `as`/`satisfies`,
// non-null assertions, import/export type specifiers, class modifiers,
// `this` parameters). Constructs that require code generation are emitted
// with the same shape as `tsc`: `enum` declarations (numeric, string and
// heterogeneous members, including `const enum`), runtime `namespace`
// declarations (nested and dotted) with their exported members hoisted onto
// the namespace object, and parameter properties. Decorators, JSX and
// import-equals still produce a diagnostic and fail.
StripResult strip(const std::string& source);

std::optional<std::string> strip(const std::string& source, std::string& diagnostics);

}  // namespace pi::ts_strip
