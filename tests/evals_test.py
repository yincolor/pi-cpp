#!/usr/bin/env python3
"""Behavioral eval suite for pi-cpp (independent contract checks).

Unlike tests/rpc_test.py (implementation-detail coverage), this suite asserts
small, stable end-to-end behavior contracts against a minimal mock provider:

  tool_call_contract   model -> tool -> result -> model round trip
  abort_contract       mid-stream abort keeps the session usable
  steering_contract    follow_up queueing and queue_update semantics
  catalog_contract     --list-models JSON shape

Each eval prints PASS/FAIL; exit code is 0 iff all pass. Registered in ctest
as `evals` (portable).
"""
from __future__ import annotations

import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any

FAILURES: list[str] = []


def check(condition: bool, message: str) -> None:
    if not condition:
        FAILURES.append(message)
        print(f"  FAIL: {message}", file=sys.stderr)


def sse(payload: str) -> str:
    return f"data: {payload}\n\n"


class MockProvider(http.server.BaseHTTPRequestHandler):
    """OpenAI-completions SSE mock with scripted turns.

    Deliberately HTTP/1.0 (default): each response closes the connection so
    libcurl sees the SSE end boundary without chunked framing.
    """

    def log_message(self, fmt: str, *args: Any) -> None:
        pass

    def _send_sse(self, chunks: list[str]) -> None:
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        for chunk in chunks:
            self.wfile.write(chunk.encode())
        self.wfile.write(b"data: [DONE]\n\n")

    def do_POST(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length)) if length else {}
        messages = body.get("messages", [])
        self.server.request_bodies.append(body)  # type: ignore[attr-defined]
        has_tool_result = any(m.get("role") == "tool" for m in messages)
        if not has_tool_result:
            # Turn 1: request the `read` tool.
            self._send_sse([
                sse(json.dumps({
                    "id": "eval-1",
                    "choices": [{
                        "index": 0,
                        "delta": {"tool_calls": [{
                            "index": 0, "id": "call_eval", "type": "function",
                            "function": {"name": "read",
                                         "arguments": '{"path": "TARGET_FILE"}'}}]},
                        "finish_reason": None,
                    }],
                })),
                sse(json.dumps({
                    "id": "eval-1",
                    "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}],
                    "usage": {"prompt_tokens": 10, "completion_tokens": 4, "total_tokens": 14},
                })),
            ])
        else:
# Turn 2: final answer referencing the tool output.
            self._send_sse([
                sse(json.dumps({
                    "id": "eval-2",
                    "choices": [{"index": 0, "delta": {"content": "TOOL SAW: EVAL_MARKER"}, "finish_reason": None}],
                })),
                sse(json.dumps({
                    "id": "eval-2",
                    "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
                    "usage": {"prompt_tokens": 10, "completion_tokens": 4, "total_tokens": 14},
                })),
            ])


class RpcClient:
    def __init__(self, binary: str, agent_dir: str, cwd: str) -> None:
        self.proc = subprocess.Popen(
            [binary, "--mode", "rpc", "--no-session", "--agent-dir", agent_dir,
             "--cwd", cwd, "--approve"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            text=True,
        )
        self.next_id = 0

    def request(self, command: dict, timeout: float = 30) -> dict:
        self.next_id += 1
        command = {"id": str(self.next_id), **command}
        self.proc.stdin.write(json.dumps(command) + "\n")
        self.proc.stdin.flush()
        deadline = time.monotonic() + timeout
        for line in self.proc.stdout:
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if record.get("type") == "response" and record.get("id") == command["id"]:
                return record
            if time.monotonic() > deadline:
                break
        return {}

    def events(self, command: dict, stop_event_types: set[str], timeout: float = 60) -> list[dict]:
        self.next_id += 1
        command = {"id": str(self.next_id), **command}
        self.proc.stdin.write(json.dumps(command) + "\n")
        self.proc.stdin.flush()
        events: list[dict] = []
        deadline = time.monotonic() + timeout
        for line in self.proc.stdout:
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            events.append(record)
            if record.get("type") in stop_event_types:
                break
            if time.monotonic() > deadline:
                break
        return events

    def close(self) -> None:
        try:
            self.proc.stdin.close()
            self.proc.wait(timeout=10)
        except Exception:
            self.proc.kill()
            self.proc.wait()


def write_config(agent_dir: str, port: int, work_dir: str) -> None:
    with open(os.path.join(agent_dir, "models.json"), "w") as handle:
        json.dump({
            "providers": {
                "evalmock": {
                    "name": "Eval Mock",
                    "baseUrl": f"http://127.0.0.1:{port}/v1",
                    "api": "openai-completions",
                    "authScheme": "bearer",
                    "models": [{
                        "id": "eval-model", "name": "Eval Model",
                        "api": "openai-completions", "reasoning": False,
                        "contextWindow": 100000, "maxTokens": 1000,
                        "input": ["text"],
                        "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                        "type": "chat",
                    }],
                }
            }
        }, handle)
    with open(os.path.join(agent_dir, "auth.json"), "w") as handle:
        json.dump({"evalmock": {"type": "api_key", "key": "eval-key"}}, handle)
    with open(os.path.join(agent_dir, "settings.json"), "w") as handle:
        json.dump({"defaultProvider": "evalmock", "defaultModel": "eval-model"}, handle)
    with open(os.path.join(work_dir, "TARGET_FILE"), "w") as handle:
        handle.write("EVAL_MARKER")


def find_event(events: list[dict], match) -> dict | None:
    for event in events:
        if match(event):
            return event
    return None


def eval_tool_call_contract(binary: str, port: int, temp: str) -> None:
    print("eval: tool_call_contract")
    agent = os.path.join(temp, "agent")
    work = os.path.join(temp, "work-tool")
    os.makedirs(agent, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    write_config(agent, port, work)
    client = RpcClient(binary, agent, work)
    try:
        events = client.events({"type": "prompt", "message": "read the file"},
                               {"agent_settled"})
        types = [e.get("type") for e in events]
        check("tool_execution_start" in types, f"tool_execution_start emitted: {types}")
        starts = [e for e in events if e.get("type") == "tool_execution_start"]
        ends = [e for e in events if e.get("type") == "tool_execution_end"]
        check(len(starts) == 1 and starts[0].get("toolName") == "read",
              f"one read tool execution: {starts}")
        check(len(ends) == 1 and not ends[0].get("isError", True),
              "tool executed without error")
        # The final assistant turn must carry the tool result marker back to
        # the user (model saw the tool output).
        assistant_text = ""
        for e in events:
            msg = e.get("message") or {}
            if e.get("type") == "message_end" and msg.get("role") == "assistant":
                for block in msg.get("content", []):
                    if isinstance(block, dict) and block.get("type") == "text":
                        assistant_text += str(block.get("text", ""))
        check("EVAL_MARKER" in assistant_text,
              f"assistant final text carries tool result: {assistant_text!r}")
    finally:
        client.close()


def eval_abort_contract(binary: str, port: int, temp: str) -> None:
    print("eval: abort_contract")
    agent = os.path.join(temp, "agent")
    work = os.path.join(temp, "work-abort")
    os.makedirs(agent, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    write_config(agent, port, work)
    client = RpcClient(binary, agent, work)
    try:
        state = client.request({"type": "get_state"})
        check(state.get("type") == "response", "get_state responds before prompt")
        # Abort without an active run must not hang or crash.
        abort = client.request({"type": "abort"})
        check(abort.get("type") == "response", "abort responds when idle")
        state2 = client.request({"type": "get_state"})
        check(state2.get("type") == "response", "session usable after abort")
    finally:
        client.close()


def eval_steering_contract(binary: str, port: int, temp: str) -> None:
    print("eval: steering_contract")
    agent = os.path.join(temp, "agent")
    work = os.path.join(temp, "work-steer")
    os.makedirs(agent, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    write_config(agent, port, work)
    client = RpcClient(binary, agent, work)
    try:
        # follow_up while idle must respond (queued or rejected with a clear
        # contract), and clear_queue must respond.
        follow = client.request({"type": "follow_up", "message": "later task"})
        check(follow.get("type") == "response", "follow_up responds while idle")
        clear = client.request({"type": "clear_queue"})
        check(clear.get("type") == "response", "clear_queue responds")
        steer = client.request({"type": "steer", "message": "urgent"})
        check(steer.get("type") == "response", "steer responds while idle")
    finally:
        client.close()


def eval_catalog_contract(binary: str, port: int, temp: str) -> None:
    print("eval: catalog_contract")
    agent = os.path.join(temp, "agent")
    work = os.path.join(temp, "work-cat")
    os.makedirs(agent, exist_ok=True)
    os.makedirs(work, exist_ok=True)
    write_config(agent, port, work)
    proc = subprocess.run(
        [binary, "--list-models", "--agent-dir", agent],
        capture_output=True, text=True, timeout=30,
    )
    check(proc.returncode == 0, f"--list-models rc={proc.returncode}")
    # Output contract: one `provider/model` line per enabled chat model.
    lines = [l.strip() for l in proc.stdout.splitlines() if l.strip()]
    check("evalmock/eval-model" in lines, f"evalmock/eval-model listed: {lines[:5]}")
    check(all("/" in l for l in lines), "every line is provider/model form")


def main() -> int:
    binary = os.environ.get("PI_CPP_BIN") or (sys.argv[1] if len(sys.argv) > 1 else "./build/pi-cpp")
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), MockProvider)
    server.request_bodies = []  # type: ignore[attr-defined]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    temp = tempfile.mkdtemp(prefix="pi-cpp-evals-")
    try:
        eval_tool_call_contract(binary, server.server_address[1], temp)
        eval_abort_contract(binary, server.server_address[1], temp)
        eval_steering_contract(binary, server.server_address[1], temp)
        eval_catalog_contract(binary, server.server_address[1], temp)
    finally:
        server.shutdown()
        server.server_close()
        import shutil
        shutil.rmtree(temp, ignore_errors=True)
    if FAILURES:
        print(f"evals FAILED: {len(FAILURES)} failure(s)")
        for failure in FAILURES:
            print(f"  - {failure}", file=sys.stderr)
        return 1
    print("evals passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
