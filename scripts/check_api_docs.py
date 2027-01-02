#!/usr/bin/env python3
"""Guard against API documentation drift.

Compares the public API surface implemented in C++/JS with the shareable
reference (docs/api-reference.md) and README.md:

* RPC commands    <- src/runtime/src/rpc.cpp (handleLine dispatch)
* CLI subcommands <- src/runtime/src/rpc.cpp (runCli dispatch + package aliases)
* Plugin API      <- resources/plugins/modules/PiCpp.js (createOwnApi / createContext)

Exit status is non-zero when a documented entry is missing or a documented
entry no longer exists in code. Requires only the Python standard library.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def section(text: str, start: str, end: str) -> str:
    i = text.index(start)
    j = text.index(end, i) if end else len(text)
    return text[i:j]


def backticked(text: str) -> set[str]:
    return set(re.findall(r"`([A-Za-z_][A-Za-z0-9_./:-]*)`", text))


def extract_rpc_commands(src: str) -> set[str]:
    block = section(src, "void handleLine(const std::string& line)", "Unknown command: ")
    cmds = set(re.findall(r'type == "([a-z_]+)"', block))
    cmds.discard("extension_ui_response")
    return cmds


def extract_cli_commands(src: str) -> tuple[set[str], set[str]]:
    block = section(src, "int runCli(int argc, char** argv)", "detail::CliOptions options = detail::parseCli")
    commands = set(re.findall(r'std::string\(argv\[1\]\) == "([a-z]+)"', block))
    # "extensions" is a removed alias that only prints a migration error.
    commands.discard("extensions")
    aliases = set()
    m = re.search(r"kPackageAliases\s*=\s*\{(.*?)\};", block, re.S)
    if m:
        aliases = set(re.findall(r'\{"([a-z]+)"\s*,', m.group(1)))
    return commands, aliases


def extract_plugin_api(js: str) -> tuple[set[str], dict[str, set[str]]]:
    api_block = section(js, "const api = {", "return api;")
    methods = set(re.findall(r"^    (?:async\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*[:(]", api_block, re.M))
    methods.discard("plugin")
    methods.discard("cwd")

    ctx_block = section(js, "const ctx = {", "return ctx;")
    groups: dict[str, set[str]] = {}
    # Top-level ctx members (properties and callable methods) at 4-space indent.
    for name in re.findall(r"^    (?:async\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*[:(]", ctx_block, re.M):
        groups.setdefault(name, set())
    # Nested object members (ui/fs/env/session/models/http) at 6-space indent.
    for group in ("fs", "env", "models", "session", "http", "ui"):
        m = re.search(r"^    %s:\s*\{(.*?)^    \}," % group, ctx_block, re.M | re.S)
        if not m:
            continue
        body = m.group(1)
        members = set(re.findall(r"^      (?:async\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*[:(]", body, re.M))
        if group == "http":
            members = {x for x in members if x == "fetch"}
        if group == "models":
            # helper local consts are declared at 6-space indent with '=' not ':'/'('; drop nothing.
            pass
        groups[group] = members
    return methods, groups


def extract_markdown_slash_commands(docs: str) -> set[str]:
    block = section(docs, "## 3. 内建斜杠命令", "## 4. Agent 工具")
    names = {c.lstrip("/") for c in re.findall(r"^\| `/([a-z-]+)", block, re.M)}
    names.discard("skill")  # /skill:<name> meta command
    return names


def main() -> int:
    rpc_src = read("src/runtime/src/rpc.cpp")
    js_src = read("resources/plugins/modules/PiCpp.js")
    api_ref = read("docs/api-reference.md")
    readme = read("README.md")

    rpc_code = extract_rpc_commands(rpc_src)
    cli_code, aliases_code = extract_cli_commands(rpc_src)
    api_methods, ctx_groups = extract_plugin_api(js_src)

    failures: list[str] = []

    # --- RPC commands -------------------------------------------------------
    rpc_doc = section(api_ref, "### 1.2 命令清单", "### 1.3 事件流")
    # Only the first table column is a command name; other backticks are field names.
    rpc_listed = set(re.findall(r"^\| `([a-z_]+)`", rpc_doc, re.M))
    for cmd in sorted(rpc_code - rpc_listed):
        failures.append(f"docs/api-reference.md missing RPC command: {cmd}")
    for cmd in sorted(rpc_listed - rpc_code):
        failures.append(f"docs/api-reference.md lists unknown RPC command: {cmd}")

    readme_rpc = section(readme, "**RPC 命令**", "事件流包含")
    readme_listed = backticked(readme_rpc)
    for cmd in sorted(rpc_code - readme_listed):
        failures.append(f"README.md missing RPC command: {cmd}")
    for cmd in sorted(readme_listed - rpc_code - {"extension_ui_response"}):
        failures.append(f"README.md lists unknown RPC command: {cmd}")

    # --- CLI subcommands ----------------------------------------------------
    cli_doc = section(api_ref, "### 2.1 子命令", "### 2.2 运行选项")
    cli_table = set(re.findall(r"^\| `([a-z]+)`", cli_doc, re.M))
    for cmd in sorted(cli_code - cli_table):
        failures.append(f"docs/api-reference.md missing CLI subcommand: {cmd}")
    for cmd in sorted(cli_table - cli_code):
        failures.append(f"docs/api-reference.md lists unknown CLI subcommand: {cmd}")
    for alias in sorted(aliases_code):
        if f"`{alias}`" not in cli_doc:
            failures.append(f"docs/api-reference.md missing package alias: {alias}")
    readme_cli = section(readme, "| CLI 子命令 |", "\n")
    for cmd in sorted(cli_code):
        if f"`{cmd}`" not in readme_cli:
            failures.append(f"README.md missing CLI subcommand: {cmd}")

    # --- Plugin API ---------------------------------------------------------
    plugin_ref = section(api_ref, "### 5.2 `api`", "### 5.4 插件事件")
    ref_names = set(re.findall(r"`api\.([A-Za-z_][A-Za-z0-9_]*)(?:\(|`)", plugin_ref))
    ref_names.discard("plugin")
    ref_names.discard("cwd")
    for method in sorted(api_methods - ref_names):
        failures.append(f"docs/api-reference.md missing plugin api method: api.{method}")
    for method in sorted(ref_names - api_methods):
        failures.append(f"docs/api-reference.md lists unknown plugin api method: api.{method}")

    readme_plugin = section(readme, "**插件 API**", "**环境变量（常用）**")
    readme_api = set(re.findall(r"`api\.([A-Za-z_][A-Za-z0-9_]*)(?:\(|`)", readme_plugin))
    readme_api -= {"plugin", "cwd"}
    for method in sorted(api_methods - readme_api):
        failures.append(f"README.md missing plugin api method: api.{method}")
    for method in sorted(readme_api - api_methods):
        failures.append(f"README.md lists unknown plugin api method: api.{method}")

    ctx_ref = section(api_ref, "### 5.3 `ctx`", "### 5.4 插件事件")
    for group, members in sorted(ctx_groups.items()):
        if group in {"cwd", "plugin", "signal", "toolCallId", "exec", "executeTool", "log", "update"}:
            if group in {"exec", "executeTool", "log", "update"} and f"{group}(" not in ctx_ref and f"ctx.{group}" not in ctx_ref:
                failures.append(f"docs/api-reference.md missing ctx member: ctx.{group}")
            continue
        if group not in {"fs", "env", "http", "models", "ui", "session"}:
            continue
        # Find the ctx.<group> row and inspect only that row.
        row = next((line for line in ctx_ref.splitlines() if f"`ctx.{group}`" in line), "")
        for member in sorted(members):
            if member not in row:
                failures.append(f"docs/api-reference.md missing ctx.{group}.{member}")
    # README lists ctx groups in one compact bullet; check each member token.
    readme_ctx = section(readme, "宿主能力：", "事件（21 个映射名）")
    for group, members in sorted(ctx_groups.items()):
        if group not in {"fs", "env", "http", "models", "ui", "session"}:
            continue
        m = re.search(r"`ctx\.%s`（([^）]*)）" % re.escape(group), readme_ctx)
        listed = set()
        if m:
            listed = set(re.findall(r"`([A-Za-z_][A-Za-z0-9_]*)`", m.group(1)))
        # README also writes direct member paths such as `ctx.env.get` / `ctx.http.fetch`.
        listed |= set(re.findall(r"`ctx\.%s\.([A-Za-z_][A-Za-z0-9_]*)" % re.escape(group), readme_ctx))
        if not m and not listed:
            failures.append(f"README.md missing ctx group: ctx.{group}")
            continue
        for member in sorted(members):
            if member not in listed:
                failures.append(f"README.md missing ctx.{group}.{member}")

    # --- Slash commands (README vs api-reference) ---------------------------
    slash_names = extract_markdown_slash_commands(api_ref)
    readme_slash_block = section(readme, "**内建斜杠命令**", "**插件 API**")
    readme_slash = {c.lstrip("/") for c in re.findall(r"`(/[a-z-]+)`", readme_slash_block)}
    readme_slash.discard("skill")
    for name in sorted(slash_names - readme_slash):
        failures.append(f"README.md missing slash command: /{name}")
    for name in sorted(readme_slash - slash_names):
        failures.append(f"README.md lists unknown slash command: /{name}")

    if failures:
        print("API documentation drift detected:", file=sys.stderr)
        for item in failures:
            print("  - " + item, file=sys.stderr)
        return 1
    print(
        "API docs in sync: "
        f"{len(rpc_code)} RPC commands, {len(cli_code)} CLI subcommands "
        f"(+{len(aliases_code)} aliases), {len(api_methods)} plugin api methods, "
        f"{sum(len(v) for v in ctx_groups.values())} ctx members, "
        f"{len(slash_names)} slash commands"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
