#!/usr/bin/env python3
"""Compare RPC record structure between `pi --mode rpc` and `pi-cpp --mode rpc`.

Run the same command sequence against both binaries, normalize records into
structural shapes (keys/types, volatile values redacted), and report diffs.
This is the executable acceptance gate for Phase 0 protocol alignment.

Usage:
  scripts/compare_rpc.py --pi-bin pi --pi-cpp-bin ./build/pi-cpp-runtime
  scripts/compare_rpc.py --scenario scenario.json --record baseline.json
  scripts/compare_rpc.py --baseline tests/fixtures/rpc-baseline/default.json \
      --pi-cpp-bin ./build/pi-cpp

`--baseline` compares pi-cpp against a recorded upstream baseline and needs no
`pi` executable, so the gate also runs offline. Record a baseline with
`scripts/install_pi_baseline.sh`.

Exit codes: 0 identical structure, 1 structural diff, 2 setup/execution error.
"""

from __future__ import annotations

import argparse
import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any

DEFAULT_COMMANDS = [
    {"id": "1", "type": "get_state"},
    {"id": "2", "type": "prompt", "message": "Reply with the single token: pong"},
    {"id": "3", "type": "abort"},
    {"id": "4", "type": "get_messages"},
    {"id": "5", "type": "set_model", "provider": "__nonexistent__", "modelId": "invalid"},
    {"id": "6", "type": "switch_session", "sessionPath": "/nonexistent/session.jsonl"},
]

# Values that vary per run and must not be diffed.
VOLATILE_KEYS = {
    "timestamp",
    "sessionId",
    "sessionFile",
    "messageId",
    "toolCallId",
    "id",
    "durationMs",
    "nonce",
    "cwd",
}

# Keys whose value is an arbitrary dictionary (model metadata, usage, etc.);
# diff only the key presence/type at this level.
OBJECT_SHAPE_KEYS = {"model", "usage", "cost", "arguments", "params", "data"}


def shape(value: Any, key: str | None = None) -> Any:
    if key in VOLATILE_KEYS:
        return f"<{type(value).__name__}>"
    if isinstance(value, dict):
        if key in OBJECT_SHAPE_KEYS:
            return {"__object__": sorted(value.keys())}
        return {k: shape(v, k) for k, v in sorted(value.items())}
    if isinstance(value, list):
        if not value:
            return []
        # Protocol arrays are homogeneous in practice; keep the first element
        # shape so long message histories stay diffable.
        return [shape(value[0], key)]
    if isinstance(value, bool):
        return "bool"
    if isinstance(value, (int, float)):
        return "number"
    if isinstance(value, str):
        if value in ("steer", "followUp", "handled", "queued", "started", "all", "one-at-a-time"):
            return value
        if value.startswith("agent_") or value.startswith("message_") or value.startswith("tool_") or value.startswith("turn_"):
            return value
        return "string"
    return type(value).__name__


PI_ISOLATION_ARGS = [
    "--no-extensions",
    "--no-skills",
    "--no-prompt-templates",
    "--no-mcp",
    "--no-context-files",
]


def collect_records(binary: list[str], commands: list[dict[str, Any]], cwd: str, timeout: float,
                    extra_args: list[str], base_args: list[str] | None = None) -> tuple[list[dict[str, Any]], list[str]]:
    proc = subprocess.Popen(
        binary + ["--mode", "rpc", "--no-session"] + list(base_args or []) + extra_args,
        cwd=cwd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        bufsize=0,
    )
    assert proc.stdin is not None and proc.stdout is not None
    sent = False
    records: list[dict[str, Any]] = []
    errors: list[str] = []

    def send_all() -> None:
        nonlocal sent
        if sent:
            return
        sent = True
        for command in commands:
            proc.stdin.write((json.dumps(command) + "\n").encode("utf-8"))
        proc.stdin.flush()

    # Give the process a moment to start before sending commands.
    time.sleep(0.3)
    send_all()

    # Read stdout on a background thread so waiting for agent events respects
    # the overall deadline on every platform (select() does not work on pipes
    # on Windows).
    lines: queue.Queue[bytes | None] = queue.Queue()

    def read_stdout() -> None:
        try:
            assert proc.stdout is not None
            for raw_line in proc.stdout:
                lines.put(raw_line)
        except Exception:  # noqa: BLE001
            pass
        finally:
            lines.put(None)

    threading.Thread(target=read_stdout, daemon=True).start()
    expected_ids = {c.get("id") for c in commands if "id" in c}
    has_prompt = any(c.get("type") == "prompt" for c in commands)
    has_abort = any(c.get("type") == "abort" for c in commands)
    settled_count = 0
    deadline = time.time() + timeout
    try:
        while time.time() < deadline:
            remaining = max(0.0, deadline - time.time())
            try:
                line = lines.get(timeout=min(0.2, remaining))
            except queue.Empty:
                continue
            if line is None:
                break
            try:
                record = json.loads(line.decode("utf-8"))
            except Exception as exc:  # noqa: BLE001
                errors.append(f"non-JSON stdout line: {exc}: {line[:200]!r}")
                continue
            if isinstance(record, dict):
                records.append(record)
                if record.get("type") == "agent_settled":
                    settled_count += 1
                # Stop after all command responses arrived and the prompted
                # run has settled (a trailing grace period lets follow-up
                # events flush). Without a prompt, only responses matter.
                answered = {r.get("id") for r in records if r.get("type") == "response"}
                if expected_ids and expected_ids.issubset(answered):
                    # Abort scenarios do not necessarily emit agent_settled
                    # (the prompt may fail before starting a run), so let the
                    # abort response finish the sequence after a short grace.
                    if not has_prompt or settled_count > 0 or has_abort:
                        time.sleep(0.2)
                        break
    finally:
        try:
            proc.stdin.close()
        except Exception:  # noqa: BLE001
            pass
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
        stderr = proc.stderr.read().decode("utf-8", errors="replace") if proc.stderr else ""
        if stderr.strip():
            errors.append("stderr: " + stderr.strip()[:2000])
    return records, errors


def diff_shapes(a: Any, b: Any, path: str = "$") -> list[str]:
    diffs: list[str] = []
    if isinstance(a, dict) and isinstance(b, dict):
        a_keys, b_keys = set(a), set(b)
        for key in sorted(a_keys - b_keys):
            diffs.append(f"{path}.{key}: only in pi")
        for key in sorted(b_keys - a_keys):
            diffs.append(f"{path}.{key}: only in pi-cpp")
        for key in sorted(a_keys & b_keys):
            diffs.extend(diff_shapes(a[key], b[key], f"{path}.{key}"))
    elif isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            diffs.append(f"{path}: array shape length {len(a)} vs {len(b)}")
        elif a:
            diffs.extend(diff_shapes(a[0], b[0], f"{path}[0]"))
    elif a != b:
        diffs.append(f"{path}: {a!r} vs {b!r}")
    return diffs


IGNORED_EVENT_TYPES = {"extension_ui_request", "entry_appended"}


def index_by_type_and_id(records: list[dict[str, Any]], include_all: bool = False) -> list[tuple[str, Any]]:
    result = []
    for record in records:
        rtype = record.get("type", "?")
        if not include_all and rtype in IGNORED_EVENT_TYPES:
            continue
        if rtype == "response":
            label = f"response:{record.get('command', '?')}:{record.get('success', '?')}"
        else:
            label = rtype
        result.append((label, shape(record)))
    return result


def write_json(path: str, value: Any) -> None:
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(value, handle, indent=2)


def compare_against_baseline(args: argparse.Namespace) -> int:
    """Compare pi-cpp against a recorded upstream baseline (no pi needed)."""
    with open(args.baseline, "r", encoding="utf-8") as handle:
        baseline = json.load(handle)

    commands = baseline.get("commands") or DEFAULT_COMMANDS
    recorded = baseline.get("pi")
    if not isinstance(recorded, list) or not recorded:
        print(f"error: baseline has no recorded upstream shapes: {args.baseline}", file=sys.stderr)
        return 2

    pi_cpp_bin = args.pi_cpp_bin
    if not os.path.exists(pi_cpp_bin) and os.sep in pi_cpp_bin:
        print(f"error: pi-cpp binary not found: {pi_cpp_bin}", file=sys.stderr)
        return 2

    print(f"running pi-cpp: {pi_cpp_bin}")
    # The parity baseline was recorded against a controlled empty agent
    # profile. Do not inherit the developer's ~/.pi models/settings here:
    # CI has no default model, so get_state/prompt shapes would otherwise
    # differ from the recorded upstream baseline.
    with tempfile.TemporaryDirectory(prefix="pi-cpp-rpc-parity-") as agent_dir:
        provider = {
            "name": "Mock",
            "baseUrl": "http://127.0.0.1:9/v1",
            "api": "openai-completions",
            "authScheme": "bearer",
            "models": [{
                "id": "mock-model",
                "name": "Mock Model",
                "api": "openai-completions",
                "reasoning": False,
                "contextWindow": 200000,
                "maxTokens": 1000,
                "input": ["text"],
                "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                "type": "chat",
            }],
        }
        write_json(os.path.join(agent_dir, "models.json"), {"providers": {"mock": provider}})
        write_json(os.path.join(agent_dir, "auth.json"), {
            "mock": {"type": "api_key", "key": "test-key"},
        })
        write_json(os.path.join(agent_dir, "settings.json"), {
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "steeringMode": "one-at-a-time",
        })
        cpp_records, cpp_errors = collect_records(
            [pi_cpp_bin], commands, args.cwd, args.timeout,
            PI_ISOLATION_ARGS + ["--agent-dir", agent_dir] + args.extra_arg)
    for error in cpp_errors:
        print(f"[pi-cpp] {error}", file=sys.stderr)
    if not cpp_records:
        print("error: pi-cpp produced no RPC records; check binary/args", file=sys.stderr)
        return 2

    cpp_shapes = index_by_type_and_id(cpp_records, args.include_extension_events)
    recorded_shapes = [(entry["label"], entry["shape"]) for entry in recorded]

    def grouped(items: list[tuple[str, Any]]) -> dict[str, list[Any]]:
        out: dict[str, list[Any]] = {}
        for label, value in items:
            out.setdefault(label, []).append(value)
        return out

    base_grouped = grouped(recorded_shapes)
    cpp_grouped = grouped(cpp_shapes)
    diffs: list[str] = []
    for label in sorted(set(base_grouped) | set(cpp_grouped)):
        a = base_grouped.get(label, [])
        b = cpp_grouped.get(label, [])
        if len(a) != len(b):
            diffs.append(f"{label}: record count {len(a)} (pi) vs {len(b)} (pi-cpp)")
        for i in range(min(len(a), len(b))):
            diffs.extend(diff_shapes(a[i], b[i], f"{label}[{i}]"))

    if diffs:
        print(f"FAIL: {len(diffs)} structural difference(s):")
        for diff in diffs:
            print("  " + diff)
        return 1
    print(f"OK: {len(cpp_records)} records compared against baseline "
          f"{os.path.basename(args.baseline)}, structures match")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pi-bin", default="pi", help="ground-truth pi executable")
    parser.add_argument("--pi-cpp-bin", default="./build/pi-cpp",
                        help="pi-cpp executable (P0-5)")
    parser.add_argument("--scenario", help="JSON file containing a command list")
    parser.add_argument("--record", help="write normalized records to this JSON file")
    parser.add_argument("--baseline",
                        help="recorded upstream baseline JSON; compares pi-cpp only "
                             "(no pi executable required)")
    parser.add_argument("--cwd", default=os.getcwd())
    parser.add_argument("--timeout", type=float, default=20.0)
    parser.add_argument("--extra-arg", action="append", default=[],
                        help="extra CLI arg passed to both binaries")
    parser.add_argument("--pi-extra-arg", action="append", default=[],
                        help="extra CLI arg passed only to pi")
    parser.add_argument("--no-isolate-pi", action="store_true",
                        help="do not pass --no-extensions/--no-skills/... to pi")
    parser.add_argument("--include-extension-events", action="store_true",
                        help="also compare extension_ui_request/entry_appended records")
    args = parser.parse_args()

    if args.baseline:
        return compare_against_baseline(args)

    commands = DEFAULT_COMMANDS
    if args.scenario:
        with open(args.scenario, "r", encoding="utf-8") as handle:
            commands = json.load(handle)

    pi_bin = args.pi_bin
    pi_cpp_bin = args.pi_cpp_bin
    if not os.path.exists(pi_cpp_bin) and os.sep in pi_cpp_bin:
        print(f"error: pi-cpp binary not found: {pi_cpp_bin}", file=sys.stderr)
        return 2

    print(f"running pi: {pi_bin}")
    pi_base_args = [] if args.no_isolate_pi else PI_ISOLATION_ARGS
    pi_records, pi_errors = collect_records(
        [pi_bin], commands, args.cwd, args.timeout, args.extra_arg + args.pi_extra_arg, pi_base_args
    )
    for error in pi_errors:
        print(f"[pi] {error}", file=sys.stderr)

    print(f"running pi-cpp: {pi_cpp_bin}")
    cpp_records, cpp_errors = collect_records([pi_cpp_bin], commands, args.cwd, args.timeout, args.extra_arg)
    for error in cpp_errors:
        print(f"[pi-cpp] {error}", file=sys.stderr)

    if not pi_records:
        print("error: pi produced no RPC records; check binary/args", file=sys.stderr)
        return 2

    pi_shapes = index_by_type_and_id(pi_records, args.include_extension_events)
    cpp_shapes = index_by_type_and_id(cpp_records, args.include_extension_events)

    if args.record:
        with open(args.record, "w", encoding="utf-8") as handle:
            json.dump(
                {
                    "commands": commands,
                    "pi": [{"label": label, "shape": shape} for label, shape in pi_shapes],
                    "pi_cpp": [{"label": label, "shape": shape} for label, shape in cpp_shapes],
                },
                handle,
                indent=2,
                sort_keys=True,
            )

    # Pair records by occurrence order of their labels.
    def grouped(items: list[tuple[str, Any]]) -> dict[str, list[Any]]:
        out: dict[str, list[Any]] = {}
        for label, value in items:
            out.setdefault(label, []).append(value)
        return out

    pi_grouped = grouped(pi_shapes)
    cpp_grouped = grouped(cpp_shapes)
    diffs: list[str] = []
    for label in sorted(set(pi_grouped) | set(cpp_grouped)):
        a = pi_grouped.get(label, [])
        b = cpp_grouped.get(label, [])
        if len(a) != len(b):
            diffs.append(f"{label}: record count {len(a)} (pi) vs {len(b)} (pi-cpp)")
        for i in range(min(len(a), len(b))):
            diffs.extend(diff_shapes(a[i], b[i], f"{label}[{i}]"))

    if diffs:
        print(f"FAIL: {len(diffs)} structural difference(s):")
        for diff in diffs:
            print("  " + diff)
        return 1
    print(f"OK: {len(pi_records)} records compared, structures match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
