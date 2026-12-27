#!/usr/bin/env python3
"""Audit imports from pi SDK virtual modules against pi-cpp's export table.

Usage:
  python3 scripts/audit_pi_ext_exports.py [--json] PATH [PATH ...]

PATH may be a JS/TS file, an extension directory, or an installed package.
The export tables are parsed from src/runtime/src/pi_ext/pi_ext_virtual_modules.cpp
so the audit stays in sync with the embedded shims used by both the QuickJS
and Node extension runtimes.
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
SDK_PREFIXES = ("@earendil-works/pi-", "@mariozechner/pi-")
SCAN_EXTS = {".ts", ".tsx", ".mts", ".cts", ".js", ".mjs", ".cjs"}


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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", help="files or directories to scan")
    parser.add_argument("--json", action="store_true", help="emit JSON")
    parser.add_argument("--virtual-source", default=str(VIRTUAL_SOURCE))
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
    report = {
        "files_scanned": len(files),
        "modules": len(sources),
        "findings": sorted(grouped.values(), key=lambda g: (g["module"], g["missing"][0])),
        "ok": not grouped,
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
    return 0 if not grouped else 1


if __name__ == "__main__":
    raise SystemExit(main())
