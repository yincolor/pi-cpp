#!/usr/bin/env python3
"""Repeatable end-to-end smoke for pi-mcp-adapter under pi-cpp QuickJS.

Starts a local stdio MCP mock server and an OpenAI-compatible SSE mock model,
then drives a pi-cpp RPC prompt that calls the adapter's `mcp` proxy tool.
Requires an installed pi-mcp-adapter package directory (with dependencies):

  python3 scripts/smoke_pi_mcp_runtime.py --package-dir /path/to/pi-mcp-adapter

Use --dry-run to validate the binary and print the planned smoke configuration
without requiring the package directory, network access, or credentials:

  python3 scripts/smoke_pi_mcp_runtime.py --pi-cpp ./build/pi-cpp --dry-run
"""
import argparse
import http.server
import json
import os
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

_orig_getaddrinfo = socket.getaddrinfo


def _ipv4_preferred_getaddrinfo(host, port, family=0, type=0, proto=0, flags=0):
    if family in (0, socket.AF_UNSPEC):
        try:
            infos = _orig_getaddrinfo(host, port, socket.AF_INET, type, proto, flags)
            if infos:
                return infos
        except OSError:
            pass
    return _orig_getaddrinfo(host, port, family, type, proto, flags)


socket.getaddrinfo = _ipv4_preferred_getaddrinfo

MOCK_MCP = r'''import json, os, sys
LOG = os.environ.get("MOCK_MCP_LOG", "")
def log(msg):
    if LOG:
        with open(LOG, "a", encoding="utf-8") as f:
            f.write(msg + "\n")
for raw in sys.stdin:
    line = raw.strip()
    if not line:
        continue
    try:
        req = json.loads(line)
    except Exception:
        continue
    method = req.get("method") or ""
    log("REQ " + json.dumps(req, separators=(",", ":")))
    if "id" not in req:
        continue
    rid = req.get("id")
    params = req.get("params") or {}
    if method == "initialize":
        result = {
            "protocolVersion": params.get("protocolVersion") or "2024-11-05",
            "capabilities": {"tools": {"listChanged": False}, "resources": {}, "prompts": {}},
            "serverInfo": {"name": "mock-mcp", "version": "1.0.0"},
        }
    elif method == "tools/list":
        result = {"tools": [{
            "name": "echo", "description": "Echo text back",
            "inputSchema": {"type": "object", "properties": {"text": {"type": "string"}}, "required": ["text"]},
        }]}
    elif method == "resources/list":
        result = {"resources": []}
    elif method == "prompts/list":
        result = {"prompts": []}
    elif method == "tools/call":
        name = params.get("name")
        args = params.get("arguments") or {}
        text = args.get("text", "")
        if name == "echo":
            result = {"content": [{"type": "text", "text": "echo:" + str(text)}], "isError": False}
        else:
            result = {"content": [{"type": "text", "text": "unknown tool: " + str(name)}], "isError": True}
    elif method == "ping":
        result = {}
    else:
        result = {}
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", "id": rid, "result": result}) + "\n")
    sys.stdout.flush()
'''

MOCK_MODEL = r'''import http.server, json, sys

LOG = sys.argv[1]
PORT_FILE = sys.argv[2]

def log(msg):
    with open(LOG, "a", encoding="utf-8") as f:
        f.write(msg + "\n")

def sse(obj):
    return ("data: " + json.dumps(obj) + "\n\n").encode()

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *args):
        pass
    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0") or 0)
        raw = self.rfile.read(n)
        try:
            body = json.loads(raw)
        except Exception:
            body = {}
        messages = body.get("messages", [])
        tool_messages = [m for m in messages if isinstance(m, dict) and m.get("role") == "tool"]
        log("MODEL tools=" + json.dumps([(t.get("function") or {}).get("name") for t in body.get("tools", [])]) + " tool_results=" + str(len(tool_messages)))
        if not tool_messages:
            arguments = json.dumps({"tool": "echo", "args": {"text": "mcp-hi"}})
            out = b"".join([
                sse({"id": "m1", "choices": [{"index": 0, "delta": {"tool_calls": [{"index": 0, "id": "call_mcp_1", "type": "function", "function": {"name": "mcp", "arguments": arguments}}]}}]}),
                sse({"id": "m1", "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]}),
                b"data: [DONE]\n\n",
            ])
        else:
            content = tool_messages[-1].get("content")
            log("TOOLRESULT " + json.dumps(content)[:1500])
            out = b"".join([
                sse({"id": "m2", "choices": [{"index": 0, "delta": {"content": "mcp done"}, "finish_reason": None}]}),
                sse({"id": "m2", "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}),
                b"data: [DONE]\n\n",
            ])
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.send_header("Content-Length", str(len(out)))
        self.end_headers()
        self.wfile.write(out)
        self.wfile.flush()

server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
with open(PORT_FILE, "w") as f:
    f.write(str(server.server_address[1]))
server.serve_forever()
'''


def free_port_file_wait(port_file: str, proc: subprocess.Popen, timeout: float = 10.0) -> int:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(port_file):
            text = open(port_file, encoding="utf-8").read().strip()
            if text:
                return int(text)
        if proc.poll() is not None:
            raise RuntimeError("mock model exited early")
        time.sleep(0.05)
    raise RuntimeError("mock model did not report a port")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pi-cpp", default="./build/pi-cpp")
    ap.add_argument("--package-dir", default="", help="installed pi-mcp-adapter package directory (required unless --dry-run)")
    ap.add_argument("--runtime", default="quickjs", choices=["quickjs", "node", "auto"])
    ap.add_argument("--timeout", type=int, default=30)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--dry-run", action="store_true",
                    help="validate inputs and print the planned smoke configuration without running")
    args = ap.parse_args()

    pi_cpp = os.path.abspath(args.pi_cpp)
    if not os.path.isfile(pi_cpp):
        print(f"pi-cpp binary not found: {pi_cpp}", file=sys.stderr)
        return 2
    package_dir = os.path.abspath(args.package_dir) if args.package_dir else ""
    if package_dir and not os.path.isdir(package_dir):
        print(f"package dir not found: {package_dir}", file=sys.stderr)
        return 2
    if args.dry_run:
        print(json.dumps({
            "ok": True,
            "dryRun": True,
            "pi_cpp": pi_cpp,
            "package_dir": package_dir or None,
            "runtime": args.runtime,
            "timeout": args.timeout,
            "steps": [
                "start local stdio MCP mock server",
                "start local OpenAI-compatible SSE mock model",
                "run RPC prompt calling mcp proxy tool",
                "verify tool result echo:mcp-hi and final reply mcp done",
            ],
            "checks": {
                "binary_exists": True,
                "package_dir_exists": bool(package_dir),
            },
        }, ensure_ascii=False, indent=2))
        return 0
    if not package_dir:
        print("error: --package-dir is required unless --dry-run is used", file=sys.stderr)
        return 2

    root = tempfile.mkdtemp(prefix="pi-cpp-mcp-smoke-")
    work = os.path.join(root, "work")
    agent = os.path.join(root, "agent")
    home = os.path.join(root, "home")
    ext_root = os.path.join(work, ".pi", "extensions")
    os.makedirs(ext_root, exist_ok=True)
    os.makedirs(agent, exist_ok=True)
    os.makedirs(home, exist_ok=True)
    ext_link = os.path.join(ext_root, "pi-mcp-adapter")
    os.symlink(package_dir, ext_link)

    mock_mcp_path = os.path.join(root, "mock_mcp.py")
    mock_model_path = os.path.join(root, "mock_model.py")
    mcp_log = os.path.join(root, "mock_mcp.log")
    model_log = os.path.join(root, "mock_model.log")
    port_file = os.path.join(root, "model.port")
    with open(mock_mcp_path, "w", encoding="utf-8") as f:
        f.write(MOCK_MCP)
    with open(mock_model_path, "w", encoding="utf-8") as f:
        f.write(MOCK_MODEL)

    model_proc = subprocess.Popen([sys.executable, mock_model_path, model_log, port_file],
                                  stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    rpc = None
    try:
        port = free_port_file_wait(port_file, model_proc)
        models = {"providers": {"mock": {
            "name": "Mock", "baseUrl": f"http://127.0.0.1:{port}/v1", "api": "openai-completions",
            "authScheme": "bearer", "models": [{
                "id": "mock-model", "name": "Mock Model", "api": "openai-completions",
                "reasoning": False, "contextWindow": 200000, "maxTokens": 1000, "input": ["text"],
                "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0}, "type": "chat",
            }],
        }}}
        with open(os.path.join(agent, "models.json"), "w", encoding="utf-8") as f:
            json.dump(models, f)
        with open(os.path.join(agent, "auth.json"), "w", encoding="utf-8") as f:
            json.dump({"mock": {"type": "api_key", "key": "test-key"}}, f)
        with open(os.path.join(agent, "settings.json"), "w", encoding="utf-8") as f:
            json.dump({"defaultProvider": "mock", "defaultModel": "mock-model", "steeringMode": "one-at-a-time"}, f)
        with open(os.path.join(agent, "mcp-adapter.json"), "w", encoding="utf-8") as f:
            json.dump({"mcpServers": {"demo": {
                "command": sys.executable, "args": [mock_mcp_path], "env": {"MOCK_MCP_LOG": mcp_log},
            }}}, f)

        env = dict(os.environ)
        env["HOME"] = home
        env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
        env["PI_CODING_AGENT_DIR"] = agent
        env.pop("PI_PACKAGE_DIR", None)
        rpc = subprocess.Popen(
            [pi_cpp, "--mode", "rpc", "--cwd", work, "--agent-dir", agent,
             "--approve", "--no-session", "--extension-runtime", args.runtime],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, cwd=work, env=env,
        )
        rpc.stdin.write('{"id":"1","type":"prompt","message":"please call the mcp tool"}\n')
        rpc.stdin.flush()

        tool_result = ""
        final_text = ""
        stderr_text = ""
        deadline = time.time() + args.timeout
        settled = False
        while time.time() < deadline:
            ready, _, _ = select.select([rpc.stdout], [], [], 0.25)
            if not ready:
                if rpc.poll() is not None:
                    break
                continue
            line = rpc.stdout.readline()
            if not line:
                break
            try:
                rec = json.loads(line)
            except json.JSONDecodeError:
                continue
            if rec.get("type") == "tool_execution_end" and rec.get("toolName") == "mcp":
                result = rec.get("result") or {}
                tool_result = "".join(
                    block.get("text", "") for block in result.get("content", []) if isinstance(block, dict)
                )
            elif rec.get("type") == "message_end":
                message = rec.get("message") or {}
                if message.get("role") == "assistant":
                    final_text = "".join(
                        block.get("text", "") for block in message.get("content", [])
                        if isinstance(block, dict) and block.get("type") == "text"
                    )
            elif rec.get("type") in ("agent_end", "agent_settled"):
                settled = True
                break
        try:
            rpc.stdin.close()
        except Exception:
            pass
        rpc.stdin = None
        try:
            stderr_text = rpc.communicate(timeout=5)[1] or ""
        except subprocess.TimeoutExpired:
            rpc.kill()
            stderr_text = rpc.communicate(timeout=5)[1] or ""

        mcp_log_text = open(mcp_log, encoding="utf-8").read() if os.path.exists(mcp_log) else ""
        model_log_text = open(model_log, encoding="utf-8").read() if os.path.exists(model_log) else ""
        checks = {
            "agent_settled": settled,
            "tool_result_echo": tool_result == "echo:mcp-hi",
            "final_reply": final_text == "mcp done",
            "mcp_initialize": '"method":"initialize"' in mcp_log_text or '"method": "initialize"' in mcp_log_text,
            "mcp_tools_call": '"method":"tools/call"' in mcp_log_text or '"method": "tools/call"' in mcp_log_text,
            "no_stderr": not stderr_text.strip(),
        }
        print(json.dumps({
            "ok": all(checks.values()), "checks": checks, "tool_result": tool_result,
            "final_text": final_text, "stderr": stderr_text.strip()[:1000],
        }, ensure_ascii=False, indent=2))
        return 0 if all(checks.values()) else 1
    finally:
        if rpc and rpc.poll() is None:
            rpc.kill()
        if model_proc.poll() is None:
            model_proc.terminate()
            try:
                model_proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                model_proc.kill()
        if args.keep:
            print(f"kept temp dir: {root}", file=sys.stderr)
        else:
            shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
