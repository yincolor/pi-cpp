#!/usr/bin/env python3
"""Cross-check phase-0 RPC command/response fields against the Python SDK types.

The authoritative schema is tmp/pi-1.11.0/packages/coding-agent/docs/rpc.md and
rpc-commands.md (pi 1.11.0). The installed pi-agent-python-sdk (0.4.0, wire
annotations for Pi 1.5.0) is used as an independent second opinion.
"""

from __future__ import annotations

import sys
from typing import get_type_hints

try:
    import pi_agent.types as sdk_types
except Exception as exc:  # noqa: BLE001
    print(f"error: cannot import pi_agent.types ({exc})", file=sys.stderr)
    print("hint: run with .venv/bin/python", file=sys.stderr)
    sys.exit(2)

# Fields required by the Phase 0 command subset, from pi 1.11.0 rpc-types.ts.
EXPECTED_COMMANDS = {
    "get_state": {"type", "id?"},
    "prompt": {"type", "id?", "message", "images?", "streamingBehavior?"},
    "steer": {"type", "id?", "message", "images?"},
    "follow_up": {"type", "id?", "message", "images?"},
    "abort": {"type", "id?"},
    "set_steering_mode": {"type", "id?", "mode"},
    "get_messages": {"type", "id?"},
    "set_model": {"type", "id?", "provider", "modelId"},
    "switch_session": {"type", "id?", "sessionPath"},
}

# TypedDict classes that describe each command in the SDK.
SDK_COMMAND_CLASSES = {
    "prompt": "PromptCommand",
    "steer": "QueueMessageCommand",
    "follow_up": "QueueMessageCommand",
    "abort": "EmptyCommand",
    "get_state": "EmptyCommand",
    "get_messages": "EmptyCommand",
    "set_steering_mode": "SetQueueModeCommand",
    "set_model": "SetModelCommand",
    "switch_session": "SwitchSessionCommand",
}


def command_fields_from_sdk(command: str) -> set[str]:
    class_name = SDK_COMMAND_CLASSES[command]
    cls = getattr(sdk_types, class_name, None)
    if cls is None:
        return set()
    hints = get_type_hints(cls, include_extras=False)
    fields = set()
    for name in hints:
        # `NotRequired` detection works on annotations; fall back to required
        # when typing introspection does not expose it cleanly.
        annotation = hints[name]
        text = str(annotation)
        fields.add(name + ("?" if "NotRequired" in text else ""))
    # TypedDict __required_keys__/__optional_keys__ is authoritative when present.
    required = getattr(cls, "__required_keys__", None)
    optional = getattr(cls, "__optional_keys__", None)
    if required is not None and optional is not None:
        result = set()
        for name in set(required) | set(optional):
            if name in optional and name not in required:
                result.add(name + "?")
            else:
                result.add(name)
        return result
    return fields


def normalize(fields: set[str]) -> set[str]:
    # A command implemented via a shared class may carry extra discriminator
    # fields; report them as informational rather than failing.
    return fields


def main() -> int:
    status = 0
    print(f"SDK module: {sdk_types.__file__}")
    for command, expected in EXPECTED_COMMANDS.items():
        sdk_fields = command_fields_from_sdk(command)
        missing = {f for f in expected if f not in sdk_fields and f.rstrip("?") not in {s.rstrip("?") for s in sdk_fields}}
        if missing:
            print(f"[WARN] {command}: fields in pi 1.11.0 but missing from SDK type: {sorted(missing)}")
        else:
            print(f"[OK]   {command}: {sorted(expected)}")
    print()
    print("Note: SDK 0.4.0 targets Pi 1.5.0; pi 1.11.0 docs/source remain authoritative.")
    print("Known intentional delta: switch_session is accepted in the command table,")
    print("but Phase 0 pi-cpp returns an explicit failure for it.")
    return status


if __name__ == "__main__":
    sys.exit(main())
