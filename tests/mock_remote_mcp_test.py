#!/usr/bin/env python3
"""Independent integration test for pi-cpp remote MCP/OAuth against mock-remote-mcp.

Starts the extracted Node.js mock server on a random loopback port with
temporary log/state/agent directories, then exercises pi-cpp's MCP OAuth CLI
and RPC tool-call paths. Requires only Python 3 and Node.js (no npm deps).
"""

from __future__ import annotations

import argparse
import http.server
import json
import os
import queue
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from typing import Any, Callable

FAILURES: list[str] = []


def check(cond: bool, message: str) -> None:
    if not cond:
        FAILURES.append(message)
        print(f"CHECK FAILED: {message}", file=sys.stderr)


def content_text(content: Any) -> str:
    if isinstance(content, str):
        return content
    if isinstance(content, list):
        parts: list[str] = []
        for block in content:
            if isinstance(block, dict) and block.get("type") == "text":
                parts.append(str(block.get("text", "")))
        return "\n".join(parts)
    return ""


def find_free_port() -> int:
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    port = int(sock.getsockname()[1])
    sock.close()
    return port


def http_post(url: str, body: dict[str, Any] | None = None, headers: dict[str, str] | None = None) -> tuple[int, str]:
    data = b"" if body is None else json.dumps(body).encode("utf-8")
    req = urllib.request.Request(url, data=data, method="POST", headers={"Content-Type": "application/json", **(headers or {})})
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read().decode("utf-8", "replace")


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: D401
        return None


def http_get_no_redirect(url: str) -> tuple[int, dict[str, str], str]:
    opener = urllib.request.build_opener(NoRedirect)
    try:
        with opener.open(url, timeout=10) as resp:
            return resp.status, {k.lower(): v for k, v in resp.headers.items()}, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, {k.lower(): v for k, v in exc.headers.items()}, exc.read().decode("utf-8", "replace")


def start_mock_server(node: str, fixture_dir: str, tmp: str) -> tuple[subprocess.Popen[str], int, str]:
    port = find_free_port()
    log_dir = os.path.join(tmp, "server-logs")
    state_dir = os.path.join(tmp, "server-state")
    proc = subprocess.Popen(
        [
            node,
            os.path.join(fixture_dir, "src", "server.js"),
            "--port",
            str(port),
            "--no-tls",
            "--log-dir",
            log_dir,
            "--state-dir",
            state_dir,
        ],
        cwd=fixture_dir,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    port_file = os.path.join(state_dir, "http_port.txt")
    deadline = time.time() + 15
    actual_port = None
    while time.time() < deadline:
        if proc.poll() is not None:
            break
        if os.path.exists(port_file):
            raw = open(port_file, encoding="utf-8").read().strip()
            if raw:
                actual_port = int(raw)
                break
        time.sleep(0.05)
    if actual_port is None:
        out = ""
        try:
            proc.kill()
            out = proc.communicate(timeout=3)[0] or ""
        except Exception:  # noqa: BLE001
            pass
        raise RuntimeError(f"mock-remote-mcp failed to start: {out[-1000:]}")
    return proc, actual_port, os.path.join(log_dir, "mock-remote-mcp.log")


def stop_mock_server(proc: subprocess.Popen[str]) -> None:
    if proc.poll() is not None:
        return
    try:
        proc.terminate()
        proc.wait(timeout=5)
    except Exception:  # noqa: BLE001
        try:
            proc.kill()
            proc.wait(timeout=3)
        except Exception:  # noqa: BLE001
            pass


def mcp_list(binary: str, agent_dir: str, timeout: float = 20.0) -> tuple[int, dict[str, Any], str]:
    result = subprocess.run(
        [binary, "mcp", "list", "--json", "--agent-dir", agent_dir],
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    data: dict[str, Any] = {}
    try:
        data = json.loads(result.stdout)
    except Exception:  # noqa: BLE001
        data = {}
    return result.returncode, data, result.stderr


def run_login(binary: str, agent_dir: str, expected_scope_contains: str | None = None) -> str:
    """Drive `pi-cpp mcp login ... --no-browser` by approving the mock URL."""
    proc = subprocess.Popen(
        [binary, "mcp", "login", "remote", "--no-browser", "--agent-dir", agent_dir],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    lines: queue.Queue[str | None] = queue.Queue()
    collected: list[str] = []

    def reader() -> None:
        try:
            assert proc.stdout is not None
            for line in proc.stdout:
                lines.put(line.rstrip("\n"))
        finally:
            lines.put(None)

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()
    auth_url = None
    deadline = time.time() + 12
    while time.time() < deadline:
        try:
            line = lines.get(timeout=max(0.05, min(0.5, deadline - time.time())))
        except queue.Empty:
            if proc.poll() is not None:
                break
            continue
        if line is None:
            break
        collected.append(line)
        if line.startswith("http://") or line.startswith("https://"):
            if "/authorize" in line:
                auth_url = line.strip()
                break
    check(auth_url is not None, f"mcp login printed authorization URL: {collected!r}")
    if auth_url is not None:
        parsed = urllib.parse.urlparse(auth_url)
        query = urllib.parse.parse_qs(parsed.query)
        check(query.get("response_type") == ["code"], f"login response_type {query!r}")
        check(query.get("code_challenge_method") == ["S256"], f"login PKCE {query!r}")
        check(bool(query.get("state", [""])[0]), "login state present")
        if expected_scope_contains:
            scope = " ".join(query.get("scope", []))
            check(expected_scope_contains in scope,
                  f"login scope should contain {expected_scope_contains!r}, got {scope!r}")
        # Fetch the Approve page then hit /authorize/approve to obtain the loopback redirect.
        origin = f"{parsed.scheme}://{parsed.netloc}"
        status, _, html = http_get_no_redirect(auth_url)
        check(status == 200 and "Approve" in html, f"authorize page status/html {status} {html[:200]!r}")
        status, headers, _ = http_get_no_redirect(f"{origin}/authorize/approve?{parsed.query}")
        location = headers.get("location", "")
        check(status == 302 and "code=" in location, f"approve redirect {status} {location!r}")
        if location:
            assert proc.stdin is not None
            proc.stdin.write(location + "\n")
            proc.stdin.flush()
    try:
        proc.wait(timeout=15)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=3)
    thread.join(timeout=2)
    while True:
        try:
            line = lines.get_nowait()
        except queue.Empty:
            break
        if line is not None:
            collected.append(line)
    stderr = proc.stderr.read() if proc.stderr is not None else ""
    check(proc.returncode == 0, f"mcp login exit {proc.returncode}: {collected!r} / {stderr!r}")
    return auth_url or ""


class RpcProc:
    def __init__(self, binary: str, agent_dir: str, cwd: str) -> None:
        self.proc = subprocess.Popen(
            [binary, "--mode", "rpc", "--agent-dir", agent_dir, "--cwd", cwd, "--no-session"],
            cwd=cwd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
        )
        self.buffer = b""

    def send(self, obj: dict[str, Any]) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write((json.dumps(obj) + "\n").encode("utf-8"))
        self.proc.stdin.flush()

    def next_record(self, timeout: float = 10.0) -> dict[str, Any]:
        deadline = time.time() + timeout
        while True:
            idx = self.buffer.find(b"\n")
            if idx != -1:
                line = self.buffer[:idx].rstrip(b"\r")
                self.buffer = self.buffer[idx + 1 :]
                if not line.strip():
                    continue
                return json.loads(line.decode("utf-8"))
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError("timed out waiting for RPC record")
            assert self.proc.stdout is not None
            ready, _, _ = select.select([self.proc.stdout], [], [], remaining)
            if not ready:
                raise TimeoutError("timed out waiting for RPC record")
            chunk = os.read(self.proc.stdout.fileno(), 4096)
            if not chunk:
                raise EOFError("pi-cpp stdout closed")
            self.buffer += chunk

    def wait_response(self, response_id: str, timeout: float = 10.0) -> dict[str, Any]:
        deadline = time.time() + timeout
        while True:
            record = self.next_record(max(0.01, deadline - time.time()))
            if record.get("type") == "response" and record.get("id") == response_id:
                return record

    def prompt(self, response_id: str, text: str) -> list[dict[str, Any]]:
        self.send({"id": response_id, "type": "prompt", "message": text})
        response = self.wait_response(response_id)
        check(response.get("success") is True, f"RPC prompt {response_id} accepted: {response!r}")
        events: list[dict[str, Any]] = []
        deadline = time.time() + 15
        while time.time() < deadline:
            record = self.next_record(max(0.01, deadline - time.time()))
            events.append(record)
            if record.get("type") == "agent_settled":
                break
        return events

    def close(self) -> None:
        try:
            if self.proc.stdin is not None:
                self.proc.stdin.close()
        except Exception:  # noqa: BLE001
            pass
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=3)


def sse_chunk(obj: dict[str, Any]) -> bytes:
    return ("data: " + json.dumps(obj, separators=(",", ":")) + "\n\n").encode("utf-8")


class ModelHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
        return

    def do_POST(self) -> None:  # noqa: N802
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length else b"{}"
        body = json.loads(raw.decode("utf-8"))
        messages = body.get("messages", [])
        last_user = ""
        last_user_index = -1
        for idx in range(len(messages) - 1, -1, -1):
            message = messages[idx]
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = content_text(message.get("content"))
                last_user_index = idx
                break
        tool_messages = [
            m for m in messages[last_user_index + 1 :]
            if isinstance(m, dict) and m.get("role") == "tool"
        ]
        tools = []
        for item in body.get("tools", []):
            if not isinstance(item, dict):
                continue
            fn = item.get("function") if isinstance(item.get("function"), dict) else {}
            name = fn.get("name") or item.get("name")
            if isinstance(name, str):
                tools.append(name)

        def tool_name(suffix: str) -> str:
            for name in tools:
                if name.startswith("mcp__remote__") and name.endswith("__" + suffix):
                    return name
            self.server.failures.append(f"missing tool suffix {suffix}: {tools!r}")  # type: ignore[attr-defined]
            return f"mcp__remote__{suffix}"

        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True

        def send_tool_call(call_id: str, name: str, arguments: dict[str, Any]) -> None:
            self.wfile.write(
                sse_chunk(
                    {
                        "id": "mock-model-1",
                        "choices": [
                            {
                                "index": 0,
                                "delta": {
                                    "tool_calls": [
                                        {
                                            "index": 0,
                                            "id": call_id,
                                            "type": "function",
                                            "function": {
                                                "name": name,
                                                "arguments": json.dumps(arguments, separators=(",", ":")),
                                            },
                                        }
                                    ]
                                },
                            }
                        ],
                    }
                )
            )
            self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]}))
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()

        def send_text(text: str) -> None:
            self.wfile.write(
                sse_chunk({"id": "mock-model-2", "choices": [{"index": 0, "delta": {"content": text}, "finish_reason": None}]})
            )
            self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}))
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()

        self.server.models.append(last_user)  # type: ignore[attr-defined]
        if "MCP_REMOTE_WRITE" in last_user:
            if not tool_messages:
                send_tool_call("call_write", tool_name("write_note"), {"value": last_user.replace("MCP_REMOTE_WRITE", "").strip() or "hello"})
            else:
                self.server.tool_results.append(content_text(tool_messages[-1].get("content")).strip())  # type: ignore[attr-defined]
                send_text("write done")
            return
        if "MCP_REMOTE_FAIL" in last_user:
            if not tool_messages:
                send_tool_call("call_fail", tool_name("fail_tool"), {})
            else:
                self.server.tool_results.append(content_text(tool_messages[-1].get("content")).strip())  # type: ignore[attr-defined]
                send_text("fail done")
            return
        if "MCP_REMOTE_ECHO" in last_user:
            if not tool_messages:
                send_tool_call("call_echo", tool_name("echo"), {"text": "hi"})
            else:
                self.server.tool_results.append(content_text(tool_messages[-1].get("content")).strip())  # type: ignore[attr-defined]
                send_text("echo done")
            return
        send_text("ok")


class ModelServer:
    def __init__(self) -> None:
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), ModelHandler)
        self.server.daemon_threads = True
        self.server.failures = []  # type: ignore[attr-defined]
        self.server.models = []  # type: ignore[attr-defined]
        self.server.tool_results = []  # type: ignore[attr-defined]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    @property
    def port(self) -> int:
        return int(self.server.server_address[1])

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()


def write_rpc_config(agent_dir: str, model_port: int, mcp_url: str, oauth_scope: str = "mcp:read") -> None:
    os.makedirs(agent_dir, exist_ok=True)
    models = {
        "providers": {
            "mock": {
                "name": "Mock",
                "baseUrl": f"http://127.0.0.1:{model_port}/v1",
                "api": "openai-completions",
                "authScheme": "bearer",
                "models": [
                    {
                        "id": "mock-model",
                        "name": "Mock Model",
                        "api": "openai-completions",
                        "reasoning": False,
                        "contextWindow": 200000,
                        "maxTokens": 1000,
                        "input": ["text"],
                        "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                        "type": "chat",
                    }
                ],
            }
        }
    }
    json.dump(models, open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8"))
    json.dump({"mock": {"type": "api_key", "key": "test-key"}}, open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8"))
    json.dump(
        {"defaultProvider": "mock", "defaultModel": "mock-model", "steeringMode": "one-at-a-time"},
        open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8"),
    )
    json.dump(
        {
            "mcpServers": {
                "remote": {
                    "url": mcp_url,
                    "timeout": 10,
                    "exposure": "direct",
                    "oauth": {"scope": oauth_scope},
                }
            }
        },
        open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8"),
    )


def tool_end_events(events: list[dict[str, Any]]) -> list[dict[str, Any]]:
    return [e for e in events if e.get("type") == "tool_execution_end"]


def run_test(binary: str, node: str) -> None:
    script_dir = os.path.dirname(os.path.abspath(__file__))
    fixture_dir = os.path.join(script_dir, "mock-remote-mcp")
    tmp = tempfile.mkdtemp(prefix="pi-cpp-mock-remote-mcp-")
    server_proc: subprocess.Popen[str] | None = None
    model_server: ModelServer | None = None
    rpc: RpcProc | None = None
    try:
        server_proc, port, log_path = start_mock_server(node, fixture_dir, tmp)
        origin = f"http://127.0.0.1:{port}"
        mcp_url = f"{origin}/mcp"

        # 1. No credentials -> needs-auth with clear diagnostic, no crash.
        agent1 = os.path.join(tmp, "agent-oauth")
        os.makedirs(agent1)
        json.dump(
            {"mcpServers": {"remote": {"url": mcp_url, "timeout": 10, "exposure": "direct", "oauth": {"scope": "mcp:read"}}}},
            open(os.path.join(agent1, "mcp.json"), "w", encoding="utf-8"),
        )
        rc, data, _ = mcp_list(binary, agent1)
        servers = data.get("servers", [])
        check(rc == 1 and len(servers) == 1 and servers[0].get("state") == "needs-auth",
              f"unauthenticated mcp list: rc={rc} data={data!r}")
        check("requires OAuth sign-in" in str(servers[0].get("error", "")) if servers else False,
              f"needs-auth error diagnostic: {servers!r}")

        # 2. DCR + PKCE login with configured read-only scope, auth file permissions/shape.
        auth_url = run_login(binary, agent1, expected_scope_contains="mcp:read")
        query = urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query)
        check(query.get("scope") == ["mcp:read"], f"initial login requested read-only scope: {query!r}")
        auth_path = os.path.join(agent1, "mcp-auth.json")
        check(os.path.exists(auth_path), "mcp-auth.json created")
        auth_state = json.load(open(auth_path, encoding="utf-8"))
        auth_key = f"mcp__remote|{mcp_url}"
        check(auth_key in auth_state, f"mcp-auth key stored: {list(auth_state)}")
        entry = auth_state.get(auth_key, {})
        check(entry.get("tokens", {}).get("access_token", "").startswith("mock-access-"),
              f"stored access token: {entry.get('tokens')!r}")
        check(bool(entry.get("tokens", {}).get("refresh_token")), "stored refresh token")
        check("clientInformation" in entry and "oauthState" not in entry and "codeVerifier" not in entry,
              f"mcp-auth state cleanup: {entry!r}")
        if os.name != "nt":
            check((os.stat(auth_path).st_mode & 0o777) == 0o600, "mcp-auth.json mode 0600")

        rc, data, _ = mcp_list(binary, agent1)
        servers = data.get("servers", [])
        check(rc == 0 and servers and servers[0].get("state") == "connected",
              f"oauth mcp list connected: rc={rc} data={data!r}")
        tools = servers[0].get("tools", []) if servers else []
        for name in ("echo", "whoami", "write_note", "fail_tool", "image_tool"):
            check(name in tools, f"pagination tools/list contains {name}: {tools!r}")
        check(servers and servers[0].get("resources") is True, f"resources capability: {servers!r}")

        # 3. Static Bearer header mode.
        agent_static = os.path.join(tmp, "agent-static")
        os.makedirs(agent_static)
        json.dump(
            {
                "mcpServers": {
                    "remote": {
                        "url": mcp_url,
                        "timeout": 10,
                        "exposure": "direct",
                        "headers": {"Authorization": "Bearer static-test-token"},
                    }
                }
            },
            open(os.path.join(agent_static, "mcp.json"), "w", encoding="utf-8"),
        )
        rc, data, _ = mcp_list(binary, agent_static)
        servers = data.get("servers", [])
        check(rc == 0 and servers and servers[0].get("state") == "connected",
              f"static bearer mcp list connected: rc={rc} data={data!r}")
        log_text = open(log_path, encoding="utf-8", errors="replace").read()
        check("authKind=static" in log_text, "mock server observed static bearer auth")

        # 4. Access-token revocation triggers refresh + retry with stored refresh token.
        old_access = json.load(open(auth_path, encoding="utf-8"))[auth_key]["tokens"]["access_token"]
        status, _ = http_post(f"{origin}/_test/revoke_access", {})
        check(status == 200, f"revoke_access endpoint status {status}")
        rc, data, _ = mcp_list(binary, agent1)
        servers = data.get("servers", [])
        check(rc == 0 and servers and servers[0].get("state") == "connected",
              f"refresh after revoke_access: rc={rc} data={data!r}")
        new_access = json.load(open(auth_path, encoding="utf-8"))[auth_key]["tokens"]["access_token"]
        check(new_access != old_access, "refresh rotated access token")
        log_text = open(log_path, encoding="utf-8", errors="replace").read()
        check("grant=refresh_token" in log_text, "mock server observed refresh_token grant")

        # 5. Step-up + tool calls through RPC with a minimal mock model server.
        model_server = ModelServer()
        agent_rpc = os.path.join(tmp, "agent-rpc")
        write_rpc_config(agent_rpc, model_server.port, mcp_url, oauth_scope="mcp:read")
        run_login(binary, agent_rpc, expected_scope_contains="mcp:read")
        work_dir = os.path.join(tmp, "work")
        os.makedirs(work_dir)
        rpc = RpcProc(binary, agent_rpc, work_dir)
        events = rpc.prompt("step1", "MCP_REMOTE_WRITE")
        ends = tool_end_events(events)
        check(len(ends) == 1, f"step-up tool end count: {ends!r}")
        if ends:
            text = content_text(ends[0].get("result", {}).get("content"))
            check(ends[0].get("isError") is True and
                  ("additional scope required" in text or "insufficient_scope" in text),
                  f"step-up initial 403 result: isError={ends[0].get('isError')} text={text!r}")
        step_state = json.load(open(os.path.join(agent_rpc, "mcp-auth.json"), encoding="utf-8"))
        step_entry = step_state.get(auth_key, {})
        challenge = step_entry.get("lastChallenge", {})
        check(challenge.get("error") == "insufficient_scope" and challenge.get("scope") == "mcp:write",
              f"stored lastChallenge: {challenge!r}")
        # External step-up login while RPC session is alive; next prompt reconnects automatically.
        step_url = run_login(binary, agent_rpc, expected_scope_contains="mcp:write")
        step_query = urllib.parse.parse_qs(urllib.parse.urlparse(step_url).query)
        check("mcp:write" in " ".join(step_query.get("scope", [])), f"step-up login scope: {step_query!r}")
        step_state = json.load(open(os.path.join(agent_rpc, "mcp-auth.json"), encoding="utf-8"))
        step_entry = step_state.get(auth_key, {})
        check("mcp:write" in str(step_entry.get("tokens", {}).get("scope", "")),
              f"step-up token scope merged: {step_entry.get('tokens')!r}")
        check("lastChallenge" not in step_entry, "step-up cleared lastChallenge")

        events = rpc.prompt("step2", "MCP_REMOTE_WRITE2")
        ends = tool_end_events(events)
        check(len(ends) == 1, f"step-up retry tool end count: {ends!r}")
        if ends:
            text = content_text(ends[0].get("result", {}).get("content")).strip()
            check(ends[0].get("isError") is False and text.startswith("note:"),
                  f"step-up write_note success: isError={ends[0].get('isError')} text={text!r}")
        check(any(t.startswith("note:") for t in model_server.server.tool_results),
              f"mock model observed write_note result: {model_server.server.tool_results!r}")

        # fail_tool isError and echo success through the same MCP connection.
        events = rpc.prompt("fail1", "MCP_REMOTE_FAIL")
        ends = tool_end_events(events)
        check(len(ends) == 1, f"fail_tool end count: {ends!r}")
        if ends:
            text = content_text(ends[0].get("result", {}).get("content"))
            check(ends[0].get("isError") is True and "expected failure" in text,
                  f"fail_tool isError/content: isError={ends[0].get('isError')} text={text!r}")
        events = rpc.prompt("echo1", "MCP_REMOTE_ECHO")
        ends = tool_end_events(events)
        check(len(ends) == 1, f"echo end count: {ends!r}")
        if ends:
            text = content_text(ends[0].get("result", {}).get("content")).strip()
            check(ends[0].get("isError") is False and text == "remote-echo:hi",
                  f"echo result: isError={ends[0].get('isError')} text={text!r}")
        rpc.close()
        rpc = None

        # 6. revoke_all invalidates OAuth state; client reports needs-auth then re-login recovers.
        status, _ = http_post(f"{origin}/_test/revoke_all", {})
        check(status == 200, f"revoke_all endpoint status {status}")
        rc, data, _ = mcp_list(binary, agent1)
        servers = data.get("servers", [])
        check(rc == 1 and servers and servers[0].get("state") in ("needs-auth", "error"),
              f"after revoke_all mcp list reports sign-in needed: rc={rc} data={data!r}")
        run_login(binary, agent1, expected_scope_contains="mcp:read")
        rc, data, _ = mcp_list(binary, agent1)
        servers = data.get("servers", [])
        check(rc == 0 and servers and servers[0].get("state") == "connected",
              f"re-login after revoke_all recovers: rc={rc} data={data!r}")
    finally:
        if rpc is not None:
            rpc.close()
        if model_server is not None:
            model_server.close()
        if server_proc is not None:
            stop_mock_server(server_proc)
        shutil.rmtree(tmp, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default=os.path.join(os.path.dirname(__file__), "..", "build", "pi-cpp"))
    parser.add_argument("--node", default=shutil.which("node") or "node")
    args = parser.parse_args()
    binary = os.path.abspath(args.binary)
    if not os.path.exists(binary):
        print(f"pi-cpp binary not found: {binary}", file=sys.stderr)
        return 2
    if shutil.which(args.node) is None and not os.path.exists(args.node):
        print(f"node executable not found: {args.node}", file=sys.stderr)
        return 2
    try:
        run_test(binary, args.node)
    except Exception as exc:  # noqa: BLE001
        check(False, f"unexpected exception: {exc!r}")
        import traceback

        traceback.print_exc()
    if FAILURES:
        print(f"{len(FAILURES)} check(s) failed", file=sys.stderr)
        return 1
    print("mock-remote-mcp integration tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
