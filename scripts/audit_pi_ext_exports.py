#!/usr/bin/env python3
"""Audit imports from pi SDK virtual modules against pi-cpp's export table.

Usage:
  python3 scripts/audit_pi_ext_exports.py [--json] [--stubs] [--fail-on-stubs] PATH [PATH ...]

PATH may be a JS/TS file, an extension directory, or an installed package.
The export tables are parsed from src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp
so the audit stays in sync with the embedded shims used by both the QuickJS
and Node extension runtimes.

Besides missing export names, the audit reports stub exports: modules whose
exported symbol only throws (e.g. "... is not supported in pi-cpp") or mentions
an unsupported capability. Stubs are informational by default; pass
--fail-on-stubs to make them fail the run.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VIRTUAL_SOURCE = ROOT / "src" / "runtime" / "src" / "pi_ext" / "pi_ext_virtual_modules.cpp"
CATALOG_DATA = ROOT / "src" / "runtime" / "src" / "builtin_catalog_data.inc"
SDK_PREFIXES = ("@earendil-works/pi-", "@mariozechner/pi-")
SCAN_EXTS = {".ts", ".tsx", ".mts", ".cts", ".js", ".mjs", ".cjs"}
# Provider factory modules with dedicated shims (they export extra values).
DEDICATED_PROVIDER_MODULES = {"anthropic", "openai", "openrouter"}


def provider_export_name(provider_id: str) -> str:
    """Mirror providerFactoryExportName() in pi_ext_virtual_modules.cpp."""
    special = {
        "cloudflare-ai-gateway": "cloudflareAIGatewayProvider",
        "cloudflare-workers-ai": "cloudflareWorkersAIProvider",
        "vercel-ai-gateway": "vercelAIGatewayProvider",
    }
    if provider_id in special:
        return special[provider_id]
    head, *rest = provider_id.split("-")
    return head + "".join(part[:1].upper() + part[1:] for part in rest) + "Provider"


def generated_provider_modules() -> dict[str, str]:
    """`providers/<id>` modules are generated from the model catalog at runtime."""
    if not CATALOG_DATA.exists():
        return {}
    match = re.search(r'R"PI_CATALOG\((.*)\)PI_CATALOG"', CATALOG_DATA.read_text(encoding="utf-8"), re.S)
    if not match:
        return {}
    catalog = json.loads(match.group(1))
    modules: dict[str, str] = {}
    for provider_id in (catalog.get("providers") or {}):
        if provider_id in DEDICATED_PROVIDER_MODULES:
            continue
        export_name = provider_export_name(provider_id)
        modules[f"@earendil-works/pi-ai/providers/{provider_id}"] = (
            f"export function {export_name}() {{ return undefined; }}\n"
            f"export default {{ {export_name} }};\n"
        )
    return modules


def parse_cpp_string_literals(text: str, start: int) -> tuple[str, int]:
    """Parse C++ adjacent string literals starting at `start`."""
    pieces: list[str] = []
    i = start
    n = len(text)
    while i < n:
        while i < n and text[i].isspace():
            i += 1
        if i >= n:
            break
        if text.startswith('R"PIJS(', i):
            end = text.find(')PIJS"', i + 7)
            if end < 0:
                raise ValueError("unterminated raw string")
            pieces.append(text[i + 7:end])
            i = end + 6
        elif text[i] == '"':
            j = i + 1
            raw = ['"']
            while j < n:
                ch = text[j]
                raw.append(ch)
                if ch == "\\" and j + 1 < n:
                    j += 1
                    raw.append(text[j])
                elif ch == '"':
                    j += 1
                    break
                j += 1
            literal = "".join(raw)
            try:
                pieces.append(json.loads(literal))
            except Exception:
                pieces.append(bytes(literal[1:-1], "utf-8").decode("unicode_escape"))
            i = j
        elif text.startswith('R"(', i):
            end = text.find(')"', i + 3)
            if end < 0:
                raise ValueError("unterminated raw string")
            pieces.append(text[i + 3:end])
            i = end + 2
        else:
            break
        j = i
        while j < n and text[j].isspace():
            j += 1
        if j < n and text[j] == '"':
            i = j
            continue
        if j < n and text.startswith('R"', j):
            i = j
            continue
        break
    return "".join(pieces), i


def load_virtual_modules(cpp_path: Path = VIRTUAL_SOURCE):
    text = cpp_path.read_text(encoding="utf-8")
    consts: dict[str, str] = {}
    for m in re.finditer(r"const\s+char\s*\*\s*(\w+)\s*=\s*", text):
        name = m.group(1)
        try:
            value, _ = parse_cpp_string_literals(text, m.end())
        except Exception:
            continue
        consts[name] = value

    sources: dict[str, str] = {}
    aliases: dict[str, str] = {}
    for m in re.finditer(r'modules\.addSource\(\s*"([^"]+)"\s*,\s*(\w+)\s*\)', text):
        mod, ident = m.group(1), m.group(2)
        sources[mod] = consts.get(ident, "")
    for m in re.finditer(r'modules\.addSource\(\s*"([^"]+)"\s*,\s*"((?:\\.|[^"\\])*)"\s*\)', text):
        mod = m.group(1)
        try:
            sources[mod] = json.loads('"' + m.group(2) + '"')
        except Exception:
            sources[mod] = ""
    for m in re.finditer(r'modules\.addAlias\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*\)', text):
        aliases[m.group(1)] = m.group(2)
    for module_name, source in generated_provider_modules().items():
        sources.setdefault(module_name, source)
        aliases.setdefault(
            module_name.replace("@earendil-works/pi-ai/", "@mariozechner/pi-ai/"),
            module_name,
        )
    return sources, aliases


EXPORT_DECL_RE = re.compile(
    r"^[ \t]*export[ \t]+(?:async[ \t]+)?(?:function\s*\*?|class|const|let|var)[ \t]+([A-Za-z_$][\w$]*)",
    re.MULTILINE,
)
EXPORT_LIST_RE = re.compile(r"^[ \t]*export[ \t]*\{([^}]*)\}[ \t]*(?:from[ \t]*['\"]([^'\"]+)['\"])?", re.MULTILINE | re.DOTALL)
EXPORT_STAR_RE = re.compile(r"^[ \t]*export[ \t]*\*[ \t]*(?:as[ \t]+([A-Za-z_$][\w$]*)[ \t]*)?from[ \t]*['\"]([^'\"]+)['\"]", re.MULTILINE)
EXPORT_DEFAULT_RE = re.compile(r"^[ \t]*export[ \t]+default\b", re.MULTILINE)


def strip_type_specifiers(spec: str) -> list[str]:
    names: list[str] = []
    for part in spec.split(","):
        part = part.strip()
        if not part:
            continue
        if re.match(r"^type\s+", part):
            continue
        # `X as Y` means runtime export X must exist.
        local = re.split(r"\s+as\s+", part, maxsplit=1)[0].strip()
        local = re.sub(r"^type\s+", "", local)
        if re.match(r"^[A-Za-z_$][\w$]*$", local):
            names.append(local)
    return names


def module_exports(module: str, sources: dict[str, str], aliases: dict[str, str],
                   cache: dict[str, set[str]], stack: set[str]) -> set[str]:
    module = aliases.get(module, module)
    if module in cache:
        return cache[module]
    if module in stack or module not in sources:
        return set()
    stack = set(stack)
    stack.add(module)
    source = sources.get(module, "")
    exports: set[str] = set()
    for m in EXPORT_DECL_RE.finditer(source):
        exports.add(m.group(1))
    for m in EXPORT_LIST_RE.finditer(source):
        names = strip_type_specifiers(m.group(1))
        source_mod = m.group(2)
        if source_mod:
            target_exports = module_exports(source_mod, sources, aliases, cache, stack)
            for name in names:
                if name in target_exports:
                    exports.add(name)
        else:
            exports.update(names)
    for m in EXPORT_STAR_RE.finditer(source):
        alias_name, source_mod = m.group(1), m.group(2)
        target_exports = module_exports(source_mod, sources, aliases, cache, stack)
        if alias_name:
            if target_exports:
                exports.add(alias_name)
        else:
            exports.update(n for n in target_exports if n != "default")
    if EXPORT_DEFAULT_RE.search(source):
        exports.add("default")
    cache[module] = exports
    return exports


IMPORT_RE = re.compile(
    r"(?:^|[;\n])[ \t]*(?:import|export)[ \t]+(type[ \t]+)?([^;'\"()]*?)\bfrom[ \t]*['\"]([^'\"]+)['\"]",
    re.MULTILINE | re.DOTALL,
)
SIDE_IMPORT_RE = re.compile(r"(?:^|[;\n])[ \t]*import[ \t]*['\"]([^'\"]+)['\"]", re.MULTILINE)
DYNAMIC_IMPORT_RE = re.compile(r"import\([ \t]*['\"]([^'\"]+)['\"]")
DESTRUCTURE_REQ_RE = re.compile(
    r"(?:const|let|var)[ \t]*\{([^}]*)\}[ \t]*=[ \t]*(?:await[ \t]+)?(?:require|import)\([ \t]*['\"]([^'\"]+)['\"]"
)


def parse_named_list(spec: str) -> list[str]:
    return strip_type_specifiers(spec)


def parse_import_clause(clause: str, source: str, line: int):
    """Yield (local_name, imported_name, kind) from an import/export clause."""
    clause = clause.strip()
    if clause.startswith("type "):
        return
    # default import before comma
    default_part = clause
    brace_idx = clause.find("{")
    if brace_idx >= 0:
        prefix = clause[:brace_idx].strip().rstrip(",").strip()
        if prefix and not prefix.startswith("*"):
            for part in prefix.split(","):
                name = part.strip()
                if name and name != "type":
                    yield (name, "default", name)
        inner = clause[brace_idx + 1: clause.rfind("}") if "}" in clause else len(clause)]
        for local in strip_type_specifiers(inner):
            # keep original local/imported via regex on inner entries
            pass
        for part in inner.split(","):
            part = part.strip()
            if not part or re.match(r"^type\s+", part):
                continue
            m = re.match(r"^([A-Za-z_$][\w$]*)(?:\s+as\s+([A-Za-z_$][\w$]*))?$", part)
            if m:
                imported = m.group(1)
                local = m.group(2) or imported
                yield (local, imported, local)
        ns = re.search(r"\*\s+as\s+([A-Za-z_$][\w$]*)", clause)
        if ns:
            yield (ns.group(1), "*", ns.group(1))
    else:
        # `import defaultName from` or namespace
        part = clause.split(",")[0].strip()
        if part == "*":
            return
        ns = re.match(r"^\*\s+as\s+([A-Za-z_$][\w$]*)", part)
        if ns:
            yield (ns.group(1), "*", ns.group(1))
        elif re.match(r"^[A-Za-z_$][\w$]*$", part):
            yield (part, "default", part)


def scan_file(path: Path, sources: dict[str, str], aliases: dict[str, str],
              cache: dict[str, set[str]], findings: list[dict]) -> None:
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return
    line_starts = [0]
    for m in re.finditer("\n", text):
        line_starts.append(m.end())

    def line_of(pos: int) -> int:
        lo, hi = 0, len(line_starts) - 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if line_starts[mid] <= pos:
                lo = mid + 1
            else:
                hi = mid - 1
        return max(1, lo)

    def add(module: str, imported: str, pos: int, kind: str = "import") -> None:
        if not module.startswith(SDK_PREFIXES):
            return
        canonical = aliases.get(module, module)
        if canonical not in sources:
            findings.append({
                "file": str(path), "line": line_of(pos), "module": module,
                "missing": ["<module>"], "kind": "unknown_module",
            })
            return
        available = module_exports(canonical, sources, aliases, cache, set())
        if imported == "*":
            return
        if imported not in available:
            findings.append({
                "file": str(path), "line": line_of(pos), "module": module,
                "missing": [imported], "kind": kind,
            })

    for m in IMPORT_RE.finditer(text):
        if m.group(1):
            continue
        module = m.group(3)
        if not module.startswith(SDK_PREFIXES):
            continue
        for local, imported, _ in parse_import_clause(m.group(2), text, line_of(m.start())):
            add(module, imported, m.start(), "import")
    for m in DESTRUCTURE_REQ_RE.finditer(text):
        module = m.group(2)
        if not module.startswith(SDK_PREFIXES):
            continue
        for name in parse_named_list(m.group(1)):
            add(module, name, m.start(), "require")
    for m in DYNAMIC_IMPORT_RE.finditer(text):
        module = m.group(1)
        if module.startswith(SDK_PREFIXES):
            add(module, "*", m.start(), "dynamic")


def is_declaration_file(path: Path) -> bool:
    name = path.name.lower()
    return name.endswith(".d.ts") or name.endswith(".d.mts") or name.endswith(".d.cts")
def gather_files(paths):
    files: list[Path] = []
    for raw in paths:
        p = Path(raw)
        if p.is_file():
            if p.suffix.lower() in SCAN_EXTS and not is_declaration_file(p):
                files.append(p)
            continue
        if not p.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(p):
            dirnames[:] = [d for d in dirnames if d not in ("node_modules", ".git", ".pi", "cache")]
            for name in filenames:
                fp = Path(dirpath) / name
                if fp.suffix.lower() in SCAN_EXTS and not is_declaration_file(fp):
                    files.append(fp)
    # dedupe
    seen = set()
    out = []
    for f in files:
        key = str(f.resolve())
        if key not in seen:
            seen.add(key)
            out.append(f)
    return out


EXPORT_FUNC_BODY_RE = re.compile(
    r"^[ \t]*export[ \t]+(?:async[ \t]+)?function[ \t]+([A-Za-z_$][\w$]*)[ \t]*\(", re.MULTILINE
)
UNSUPPORTED_MARKER_RE = re.compile(
    r"not supported|not available in pi-cpp|ERR_PI_UNSUPPORTED|not_supported|not implemented",
    re.IGNORECASE,
)


def _function_body(source: str, open_paren: int) -> str:
    """Return the `{...}` body text that follows a function parameter list."""
    depth = 0
    start = -1
    i = open_paren
    while i < len(source):
        ch = source[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                start = i
                break
        i += 1
    if start < 0:
        return ""
    brace = source.find("{", start)
    if brace < 0:
        return ""
    depth = 0
    i = brace
    while i < len(source):
        ch = source[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:i]
        i += 1
    return source[brace + 1:]


def _strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", "", text)


JS_KEYWORDS = {
    "if", "for", "while", "switch", "catch", "else", "do", "try", "function",
    "return", "new", "throw", "typeof", "delete", "void", "in", "of", "await",
    "with", "class", "extends", "super", "this", "yield", "case", "default",
}
MEMBER_MODIFIER_RE = re.compile(r"(?:(?:static|async|get|set)\s+|\*\s*)*")
MEMBER_NAME_RE = re.compile(r"[A-Za-z_$][\w$]*")


def _find_matching(source: str, open_idx: int, open_ch: str, close_ch: str) -> int:
    """Return the index of the delimiter matching `source[open_idx]`, skipping JS strings/comments."""
    depth = 0
    i = open_idx
    n = len(source)
    while i < n:
        ch = source[i]
        if ch in "'\"`":
            quote = ch
            i += 1
            while i < n:
                if source[i] == "\\":
                    i += 2
                    continue
                if source[i] == quote:
                    break
                i += 1
        elif ch == "/" and i + 1 < n and source[i + 1] == "/":
            newline = source.find("\n", i)
            if newline < 0:
                return -1
            i = newline
        elif ch == "/" and i + 1 < n and source[i + 1] == "*":
            end = source.find("*/", i + 2)
            if end < 0:
                return -1
            i = end + 1
        elif ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _skip_balanced(source: str, start: int, end: int) -> int:
    """Skip one property value up to the next `,` or `;` at nesting depth 0."""
    depth = 0
    i = start
    while i < end:
        ch = source[i]
        if ch in "'\"`":
            quote = ch
            i += 1
            while i < end:
                if source[i] == "\\":
                    i += 2
                    continue
                if source[i] == quote:
                    break
                i += 1
        elif ch in "([{":
            depth += 1
        elif ch in ")]}":
            if depth == 0:
                return i
            depth -= 1
        elif ch in ",;" and depth == 0:
            return i + 1
        i += 1
    return end


def _iter_member_methods(source: str, open_brace: int, close_brace: int, owner: str):
    """Yield `(owner, name, body)` for class/object methods in `{...}` at member depth."""
    i = open_brace + 1
    end = close_brace
    while i < end:
        ch = source[i]
        if ch.isspace() or ch in ",;":
            i += 1
            continue
        if ch == "/" and i + 1 < end and source[i + 1] == "/":
            newline = source.find("\n", i)
            i = end if newline < 0 or newline > end else newline + 1
            continue
        if ch == "/" and i + 1 < end and source[i + 1] == "*":
            close = source.find("*/", i + 2)
            i = end if close < 0 else close + 2
            continue
        # `static { ... }` static initialization block.
        static_block = re.match(r"static\s*\{", source[i:end])
        if static_block:
            brace = i + static_block.end() - 1
            close = _find_matching(source, brace, "{", "}")
            if close < 0:
                return
            i = close + 1
            continue
        j = MEMBER_MODIFIER_RE.match(source, i, end).end()
        name_match = MEMBER_NAME_RE.match(source, j, end)
        if not name_match:
            i += 1
            continue
        name = name_match.group(0)
        if name in JS_KEYWORDS:
            i = name_match.end()
            continue
        k = name_match.end()
        while k < end and source[k] in " \t":
            k += 1
        if k < end and source[k] == "(":
            close_paren = _find_matching(source, k, "(", ")")
            if close_paren < 0:
                return
            body_at = close_paren + 1
            while body_at < end and source[body_at] in " \t\r\n":
                body_at += 1
            if body_at < end and source[body_at] == "{":
                close_body = _find_matching(source, body_at, "{", "}")
                if close_body < 0:
                    return
                yield owner, name, source[body_at + 1:close_body]
                i = close_body + 1
                continue
            # Method signature without a body (e.g. class field arrow function):
            # skip the remainder of the member.
            i = _skip_balanced(source, close_paren + 1, end)
            continue
        # Property or field: skip to the next member separator.
        i = _skip_balanced(source, k, end)


def _enclosing_exported_function(source: str, position: int) -> str | None:
    """Best-effort owner name for object literals returned from an exported function."""
    head = source[:position]
    matches = list(re.finditer(
        r"^[ \t]*export[ \t]+(?:async[ \t]+)?function[ \t]+([A-Za-z_$][\w$]*)", head, re.MULTILINE
    ))
    if not matches:
        return None
    return matches[-1].group(1)


def _method_stub_report(module: str, source: str) -> list[dict]:
    """Find class/object-literal methods that only throw or declare an unsupported capability."""
    stubs: list[dict] = []
    containers: list[tuple[int, int, str]] = []
    for m in re.finditer(r"\bclass[ \t]+([A-Za-z_$][\w$]*)\b", source):
        owner = m.group(1)
        brace = source.find("{", m.end())
        if brace < 0:
            continue
        close = _find_matching(source, brace, "{", "}")
        if close > 0:
            containers.append((brace, close, owner))
    for m in re.finditer(
        r"^[ \t]*(?:export[ \t]+)?(?:const|let|var)[ \t]+([A-Za-z_$][\w$]*)[ \t]*=\s*\{",
        source, re.MULTILINE,
    ):
        owner = m.group(1)
        brace = source.find("{", m.end() - 1)
        close = _find_matching(source, brace, "{", "}")
        if close > 0:
            containers.append((brace, close, owner))
    for m in re.finditer(r"^[ \t]*export[ \t]+default[ \t]*\{", source, re.MULTILINE):
        brace = source.find("{", m.end() - 1)
        close = _find_matching(source, brace, "{", "}")
        if close > 0:
            containers.append((brace, close, "default"))
    for m in re.finditer(r"\breturn[ \t]*\{", source):
        owner = _enclosing_exported_function(source, m.start())
        if not owner:
            continue
        brace = source.find("{", m.end() - 1)
        close = _find_matching(source, brace, "{", "}")
        if close > 0:
            containers.append((brace, close, owner))

    seen_ranges: set[tuple[int, int]] = set()
    for brace, close, owner in containers:
        if (brace, close) in seen_ranges:
            continue
        seen_ranges.add((brace, close))
        for method_owner, name, raw_body in _iter_member_methods(source, brace, close, owner):
            body = _strip_comments(raw_body).strip()
            if not body:
                continue
            qualified = f"{method_owner}.{name}" if method_owner else name
            only_throws = re.sub(r"throw[^;]*;?", "", body).strip() == ""
            if only_throws:
                stubs.append({
                    "module": module, "export": qualified, "name": name, "owner": method_owner,
                    "kind": "stub", "symbol": "method",
                    "reason": " ".join(body.split())[:160],
                })
                continue
            marker = UNSUPPORTED_MARKER_RE.search(body)
            if marker:
                stubs.append({
                    "module": module, "export": qualified, "name": name, "owner": method_owner,
                    "kind": "partial", "symbol": "method",
                    "reason": "mentions " + repr(marker.group(0)),
                })
    return stubs


def stub_report(sources: dict[str, str], aliases: dict[str, str]) -> list[dict]:
    """Find modules whose exports exist but only throw / are marked unsupported.

    Scans exported functions and class/object-literal methods. Method entries carry
    `symbol: "method"` and `owner` (the enclosing class or object-literal name).
    """
    stubs: list[dict] = []
    seen: set[tuple[str, str, str, str]] = set()
    for module, source in sources.items():
        for m in EXPORT_FUNC_BODY_RE.finditer(source):
            name = m.group(1)
            body = _strip_comments(_function_body(source, m.end() - 1)).strip()
            if not body:
                continue
            # Unambiguous stub: the body does nothing but throw.
            only_throws = re.sub(r"throw[^;]*;?", "", body).strip() == ""
            if only_throws:
                key = (module, name, "stub", "function")
                if key not in seen:
                    seen.add(key)
                    stubs.append({
                        "module": module, "export": name, "kind": "stub", "symbol": "function",
                        "reason": " ".join(body.split())[:160],
                    })
                continue
            # Partial stub: the export advertises an unsupported capability.
            marker = UNSUPPORTED_MARKER_RE.search(body)
            if marker:
                key = (module, name, "partial", "function")
                if key not in seen:
                    seen.add(key)
                    stubs.append({
                        "module": module, "export": name, "kind": "partial", "symbol": "function",
                        "reason": "mentions " + repr(marker.group(0)),
                    })
        for item in _method_stub_report(module, source):
            key = (module, item["export"], item["kind"], "method")
            if key not in seen:
                seen.add(key)
                stubs.append(item)
    return sorted(stubs, key=lambda s: (s["module"], s["export"], s["kind"], s["symbol"]))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", help="files or directories to scan")
    parser.add_argument("--json", action="store_true", help="emit JSON")
    parser.add_argument("--virtual-source", default=str(VIRTUAL_SOURCE))
    parser.add_argument("--fail-on-stubs", action="store_true",
                        help="exit non-zero when an exported symbol only throws / is unsupported")
    parser.add_argument("--stubs", action="store_true", help="list stub exports even when clean")
    args = parser.parse_args()
    paths = args.paths or [str(ROOT / "examples")]
    sources, aliases = load_virtual_modules(Path(args.virtual_source))
    cache: dict[str, set[str]] = {}
    findings: list[dict] = []
    files = gather_files(paths)
    for f in files:
        scan_file(f, sources, aliases, cache, findings)
    # aggregate findings
    grouped: dict[tuple[str, str], dict] = {}
    for item in findings:
        key = (item["module"], item["missing"][0])
        if key not in grouped:
            grouped[key] = {
                "module": item["module"],
                "missing": [item["missing"][0]],
                "kind": item["kind"],
                "count": 0,
                "examples": [],
            }
        g = grouped[key]
        g["count"] += 1
        if len(g["examples"]) < 3:
            g["examples"].append(f"{item['file']}:{item['line']}")
    stubs = stub_report(sources, aliases)
    report = {
        "files_scanned": len(files),
        "modules": len(sources),
        "findings": sorted(grouped.values(), key=lambda g: (g["module"], g["missing"][0])),
        "ok": not grouped,
        "stubs": stubs,
        "stubs_ok": not stubs,
    }
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print(f"scanned {len(files)} files against {len(sources)} virtual modules")
        if not grouped:
            print("OK: no missing pi SDK exports")
        else:
            for g in report["findings"]:
                print(f"MISSING {g['module']}: {', '.join(g['missing'])} ({g['kind']}, {g['count']}x)")
                for ex in g["examples"]:
                    print(f"  {ex}")
        if stubs:
            hard = sum(1 for s in stubs if s["kind"] == "stub")
            functions = sum(1 for s in stubs if s.get("symbol", "function") == "function")
            methods = sum(1 for s in stubs if s.get("symbol") == "method")
            print(f"STUBS: {len(stubs)} symbol(s) throw or are unsupported "
                  f"(functions: {functions}, methods: {methods}, hard: {hard})")
            for s in stubs:
                symbol = "method" if s.get("symbol") == "method" else "function"
                print(f"  {s['kind'].upper()} {symbol} {s['module']}: {s['export']} — {s['reason']}")
        elif args.stubs:
            print("OK: no throw-only / unsupported exports (functions: 0, methods: 0)")
    if grouped:
        return 1
    if args.fail_on_stubs and stubs:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
