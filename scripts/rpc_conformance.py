#!/usr/bin/env python3
"""Run/record pi-cpp RPC conformance fixtures.

Fixtures live in tests/fixtures/rpc/*.json. Each fixture contains a command
sequence and the normalized protocol shapes expected for responses/events and
extension UI requests. Volatile values (ids, timestamps, paths) are normalized
to type markers so fixtures stay deterministic while still asserting every
field and enum value.

Usage:
  scripts/rpc_conformance.py --binary ./build/pi-cpp
  scripts/rpc_conformance.py --binary ./build/pi-cpp --record
  scripts/rpc_conformance.py --binary ./build/pi-cpp --filter state
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import shutil
import tempfile
import time
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
FIXTURE_DIR = ROOT / "tests" / "fixtures" / "rpc"

VOLATILE_KEYS = {
    "id", "sessionId", "sessionFile", "messageId", "toolCallId", "timestamp",
    "durationMs", "nonce", "cwd", "responseId",
}
VOLATILE_VALUES = {
    "steer", "followUp", "handled", "queued", "started", "all", "one-at-a-time",
    "off", "minimal", "low", "medium", "high", "xhigh", "max",
}
PRESERVE_KEYS = {"method", "notifyType", "widgetPlacement"}

UPSTREAM_RPC_COMMANDS = {
    "prompt", "steer", "follow_up", "abort", "clear_queue", "new_session",
    "get_state", "set_model", "cycle_model", "get_available_models",
    "set_thinking_level", "cycle_thinking_level", "get_available_thinking_levels",
    "set_steering_mode", "set_follow_up_mode", "compact", "set_auto_compaction",
    "set_auto_retry", "abort_retry", "bash", "abort_bash", "get_session_stats",
    "export_html", "switch_session", "fork", "clone", "get_fork_messages",
    "get_entries", "get_tree", "get_last_assistant_text", "set_session_name",
    "get_messages", "get_commands",
}


def load_rpc_test():
    spec = importlib.util.spec_from_file_location("rpc_test_helpers", ROOT / "tests" / "rpc_test.py")
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def normalize(value: Any, key: str | None = None) -> Any:
    if key in VOLATILE_KEYS and value is not None:
        return f"<{type(value).__name__}>"
    if isinstance(value, dict):
        return {k: normalize(v, k) for k, v in sorted(value.items())}
    if isinstance(value, list):
        if not value:
            return []
        return [normalize(value[0], key)]
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "bool"
    if isinstance(value, (int, float)):
        return "number"
    if isinstance(value, str):
        if key in PRESERVE_KEYS or value in VOLATILE_VALUES:
            return value
        return "string"
    return type(value).__name__


def diff_values(expected: Any, actual: Any, path: str = "$") -> list[str]:
    if isinstance(expected, dict) and isinstance(actual, dict):
        diffs: list[str] = []
        for key in sorted(set(expected) - set(actual)):
            diffs.append(f"{path}.{key}: missing in actual")
        for key in sorted(set(actual) - set(expected)):
            diffs.append(f"{path}.{key}: unexpected in actual")
        for key in sorted(set(expected) & set(actual)):
            diffs.extend(diff_values(expected[key], actual[key], f"{path}.{key}"))
        return diffs
    if isinstance(expected, list) and isinstance(actual, list):
        if len(expected) != len(actual):
            return [f"{path}: length {len(expected)} vs {len(actual)}"]
        diffs = []
        for idx, (exp, act) in enumerate(zip(expected, actual)):
            diffs.extend(diff_values(exp, act, f"{path}[{idx}]"))
        return diffs
    if expected != actual:
        return [f"{path}: {expected!r} vs {actual!r}"]
    return []


def run_fixture(rt, binary: str, server, fixture: dict[str, Any]) -> dict[str, Any]:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-conformance-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    rt.write_config(agent_dir, server.port)
    extension = fixture.get("extension")
    if extension:
        ext_src = FIXTURE_DIR / extension
        ext_dst = Path(work_dir) / ".pi-cpp" / "plugins" / "rpc-conformance"
        ext_dst.mkdir(parents=True, exist_ok=False)
        shutil.copyfile(ext_src, ext_dst / "index.js")

    timeout_title = fixture.get("ui_timeout_title")
    ui_responses = fixture.get("ui_responses", {})
    rpc = rt.RpcProc(binary, agent_dir, work_dir, no_session=True, extra_args=["--approve"])
    responses: list[dict[str, Any]] = []
    ui_records: list[dict[str, Any]] = []
    event_types: list[str] = []
    try:
        for command in fixture.get("commands", []):
            delay_ms = command.get("delay_before_ms")
            if delay_ms:
                time.sleep(float(delay_ms) / 1000.0)
            wait_event = command.get("wait_event")
            if wait_event:
                # Wait for a specific event before sending the command, so the
                # recorded event stream does not depend on how fast the provider
                # answers.
                deadline = time.time() + 10.0
                while time.time() < deadline:
                    record = rpc.next_record(max(0.5, deadline - time.time()))
                    rtype = record.get("type")
                    if rtype == "extension_ui_request":
                        continue
                    if rtype and rtype != "response":
                        event_types.append(str(rtype))
                    if rtype == wait_event.get("type"):
                        role = wait_event.get("role")
                        if not role or (record.get("message") or {}).get("role") == role:
                            break
                else:
                    raise AssertionError(
                        f"fixture {fixture.get('name')}: wait_event {wait_event!r} never arrived")
            rpc.send(command)
            request_id = command.get("id")
            is_prompt = command.get("type") == "prompt"
            wait_settle = bool(command.get("await_settle", is_prompt))
            response_record = None
            settled = not wait_settle
            deadline = time.time() + 10.0
            while time.time() < deadline:
                record = rpc.next_record(max(0.5, deadline - time.time()))
                rtype = record.get("type")
                if rtype == "extension_ui_request":
                    ui = {k: v for k, v in record.items() if k not in ("id", "type")}
                    ui_records.append(normalize(ui))
                    method = record.get("method")
                    title = record.get("title")
                    if title in ui_responses:
                        reply = {"type": "extension_ui_response", "id": record.get("id")}
                        reply.update(ui_responses[title])
                        rpc.send(reply)
                    elif method == "confirm" and title != timeout_title:
                        rpc.send({"type": "extension_ui_response", "id": record.get("id"),
                                  "confirmed": True, "cancelled": False})
                    elif method in ("select", "input", "editor") and title != timeout_title:
                        rpc.send({"type": "extension_ui_response", "id": record.get("id"),
                                  "value": "auto", "cancelled": False})
                    continue
                if rtype == "response" and record.get("id") == request_id:
                    response_record = record
                    if not wait_settle or not record.get("success"):
                        settled = True
                        # The pipe read may have delivered more records in the
                        # same chunk. Keep them, otherwise the recorded event
                        # stream depends on how the reads were split.
                        for pending in rpc.drain_buffered():
                            pending_type = pending.get("type")
                            if pending_type == "extension_ui_request":
                                continue
                            if pending_type and pending_type != "response":
                                event_types.append(str(pending_type))
                        break
                    if settled:
                        break
                    continue
                if rtype == "response":
                    continue
                if rtype:
                    event_types.append(str(rtype))
                if rtype == "agent_settled":
                    settled = True
                if settled and response_record is not None:
                    break
            if not settled:
                raise AssertionError(f"fixture {fixture.get('name')}: prompt did not settle for {command!r}")
            if response_record is None:
                raise AssertionError(f"fixture {fixture.get('name')}: no response for {command!r}")
            responses.append({
                "command": command.get("type"),
                "success": bool(response_record.get("success")),
                "shape": normalize(response_record),
            })
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)
    return {"responses": responses, "events": event_types, "ui": ui_records}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default=str(ROOT / "build" / "pi-cpp"))
    parser.add_argument("--fixtures", default=str(FIXTURE_DIR))
    parser.add_argument("--filter", default="")
    parser.add_argument("--record", action="store_true")
    args = parser.parse_args()

    binary = os.path.abspath(args.binary)
    if not os.path.exists(binary):
        print(f"error: binary not found: {binary}")
        return 2
    fixture_dir = Path(args.fixtures)
    all_paths = sorted(p for p in fixture_dir.glob("*.json") if p.name != "package.json")
    if not all_paths:
        print(f"error: no fixtures found in {fixture_dir}")
        return 2
    all_loaded = [(path, json.loads(path.read_text(encoding="utf-8"))) for path in all_paths]
    covered = {cmd.get("type") for _, fixture in all_loaded for cmd in fixture.get("commands", [])}
    missing = sorted(UPSTREAM_RPC_COMMANDS - covered)
    if missing:
        print("error: fixture suite misses RPC commands: " + ", ".join(missing))
        return 2
    loaded = [(path, fixture) for path, fixture in all_loaded
              if not args.filter or args.filter in path.name or args.filter in path.stem]
    if not loaded:
        print(f"error: no fixtures match filter {args.filter!r}")
        return 2
    rt = load_rpc_test()
    server = rt.MockServer()
    failures: list[str] = []
    try:
        for path, fixture in loaded:
            try:
                actual = run_fixture(rt, binary, server, fixture)
            except Exception as exc:  # noqa: BLE001
                failures.append(f"{path.name}: {exc}")
                print(f"FAIL {path.name}: {exc}")
                continue
            if args.record:
                fixture["expected"] = actual
                path.write_text(json.dumps(fixture, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
                print(f"RECORDED {path.name}: {len(actual['responses'])} responses, "
                      f"{len(actual['events'])} events, {len(actual['ui'])} ui requests")
                continue
            expected = fixture.get("expected")
            if not isinstance(expected, dict):
                failures.append(f"{path.name}: missing expected block; run --record")
                continue
            diffs = diff_values(expected, actual)
            if diffs:
                failures.append(f"{path.name}: " + "; ".join(diffs[:8]))
                print(f"FAIL {path.name}:")
                for diff in diffs[:20]:
                    print(f"  {diff}")
            else:
                print(f"PASS {path.name}: {len(actual['responses'])} responses, "
                      f"{len(actual['events'])} events, {len(actual['ui'])} ui requests")
    finally:
        server.close()
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
