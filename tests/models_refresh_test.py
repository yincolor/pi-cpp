#!/usr/bin/env python3
"""Offline/mock tests for built-in catalog refresh (`pi-cpp update models`)."""
from __future__ import annotations

import http.server
import json
import os
import shutil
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


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, fmt: str, *args: Any) -> None:
        pass

    def _send_json(self, status: int, obj: Any, headers: dict[str, str] | None = None) -> None:
        payload = json.dumps(obj).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()

    def do_GET(self) -> None:
        server = self.server
        with server.lock:
            server.requests.append((self.path, dict(self.headers)))
        path = self.path.split("?", 1)[0]
        if path == "/api/models/providers/openai":
            if self.headers.get("If-None-Match") == '"openai-v1"':
                self.send_response(304)
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
                return
            models = [{
                "id": "remote-catalog-model",
                "name": "Remote Catalog Model",
                "api": "openai-responses",
                "type": "chat",
                "reasoning": True,
                "input": ["text", "image"],
                "cost": {"input": 1.0, "output": 2.0, "cacheRead": 0.1, "cacheWrite": 0},
                "contextWindow": 300000,
                "maxTokens": 64000,
            }]
            self._send_json(200, models, {
                "Last-Modified": "Wed, 01 Jan 2031 00:00:00 GMT",
                "ETag": '"openai-v1"',
            })
            return
        if path == "/api/models/providers/openrouter":
            self._send_json(200, [
                {
                    "id": "~deepseek/deepseek-flash-latest",
                    "name": "DeepSeek Remote",
                    "api": "openai-completions",
                    "type": "chat",
                    "reasoning": True,
                    "input": ["text"],
                    "cost": {"input": 0.1, "output": 0.2, "cacheRead": 0, "cacheWrite": 0},
                    "contextWindow": 100000,
                    "maxTokens": 1000,
                }
            ], {"Last-Modified": "Wed, 01 Jan 2031 00:00:00 GMT"})
            return
        if path == "/or/api/v1/models/user":
            if self.headers.get("Authorization") != "Bearer or-key":
                self._send_json(401, {"error": {"message": "bad auth"}})
                return
            self._send_json(200, {
                "data": [{
                    "id": "~deepseek/deepseek-flash-latest",
                    "context_length": 654321,
                    "top_provider": {"context_length": 654321, "max_completion_tokens": 12345},
                    "pricing": {
                        "prompt": "0.000001",
                        "completion": "0.000002",
                        "input_cache_read": "0.0000005",
                        "input_cache_write": "0",
                        "overrides": [{
                            "min_prompt_tokens": 100000,
                            "prompt": "0.000002",
                            "completion": "0.000003",
                        }],
                    },
                }]
            })
            return
        check(False, f"unexpected request path {self.path}")


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: models_refresh_test.py <pi-cpp-binary>", file=sys.stderr)
        return 2
    binary = os.path.abspath(sys.argv[1])
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.requests = []  # type: ignore[attr-defined]
    server.lock = threading.Lock()  # type: ignore[attr-defined]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    port = server.server_address[1]
    temp = tempfile.mkdtemp(prefix="pi-cpp-models-refresh-")
    agent = os.path.join(temp, "agent")
    work = os.path.join(temp, "work")
    os.makedirs(agent)
    os.makedirs(work)
    try:
        with open(os.path.join(agent, "models.json"), "w", encoding="utf-8") as fh:
            json.dump({"providers": {
                "openai": {"apiKey": "sk-test", "baseUrl": f"http://127.0.0.1:{port}/v1"},
                "openrouter": {
                    "apiKey": "or-key",
                    "baseUrl": f"http://127.0.0.1:{port}/or/api/v1",
                },
            }}, fh)
        env = dict(os.environ)
        env["HOME"] = temp
        env["PI_CATALOG_BASE_URL"] = f"http://127.0.0.1:{port}"
        for key in ("PI_MODELS_UPDATE_COMMAND", "PI_OFFLINE"):
            env.pop(key, None)

        def run(*args: str) -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                [binary, *args, "--agent-dir", agent],
                cwd=work,
                env=env,
                capture_output=True,
                text=True,
                timeout=30,
            )

        result = run("update", "models", "--json")
        check(result.returncode == 0, f"update models rc={result.returncode} err={result.stderr!r}")
        data = json.loads(result.stdout) if result.stdout.strip().startswith("{") else {}
        check(data.get("updated") is True and data.get("refreshed") == 2,
              f"update models json {data!r}")

        store_path = os.path.join(agent, "models-store.json")
        store = json.load(open(store_path, encoding="utf-8"))
        openai_entry = store.get("openai", {})
        check([m.get("id") for m in openai_entry.get("models", [])] == ["remote-catalog-model"],
              f"openai stored models {openai_entry!r}")
        check(openai_entry.get("etag") == '"openai-v1"', f"openai etag {openai_entry!r}")
        check(openai_entry.get("lastModified", 0) > 0, "openai lastModified")
        check(openai_entry.get("checkedAt", 0) > 0, "openai checkedAt")
        or_entry = store.get("openrouter", {})
        or_models = or_entry.get("models", [])
        ids = [m.get("id") for m in or_models if m.get("type", "chat") == "chat"]
        check(ids == ["~deepseek/deepseek-flash-latest"], f"openrouter personalized ids {ids!r}")
        check("lastModified" not in or_entry, f"openrouter personalized has no lastModified {or_entry!r}")
        allowed = next((m for m in or_models if m.get("id") == "~deepseek/deepseek-flash-latest"), {})
        check(allowed.get("contextWindow") == 654321, f"openrouter context {allowed!r}")
        check(allowed.get("maxTokens") == 12345, f"openrouter maxTokens {allowed!r}")
        cost = allowed.get("cost", {})
        check(abs(cost.get("input", 0) - 1.0) < 1e-6 and
              abs(cost.get("output", 0) - 2.0) < 1e-6 and
              abs(cost.get("cacheRead", 0) - 0.5) < 1e-6,
              f"openrouter cost {cost!r}")
        check(cost.get("tiers") and cost["tiers"][0].get("inputTokensAbove") == 100000,
              f"openrouter tiers {cost!r}")

        requests = list(server.requests)  # type: ignore[attr-defined]
        paths = [path.split("?", 1)[0] for path, _ in requests]
        check("/api/models/providers/openai" in paths, f"openai requested {paths!r}")
        check("/api/models/providers/openrouter" in paths, f"openrouter requested {paths!r}")
        check(not any("anthropic" in p for p in paths), f"unconfigured provider fetched {paths!r}")
        check(or_entry.get("checkedAt", 0) > 0, "openrouter checkedAt")

        listed = run("--list-models")
        check(listed.returncode == 0, f"list models rc={listed.returncode}")
        lines = listed.stdout.splitlines()
        check("openai/remote-catalog-model" in lines,
              f"remote openai model in list-models {lines!r}")
        check("openrouter/~deepseek/deepseek-flash-latest" in lines,
              f"openrouter personalized in list-models {lines!r}")
        check(not any(line.startswith("openrouter/~anthropic/") for line in lines),
              "openrouter disallowed models dropped")

        # Second run revalidates openai with If-None-Match and gets 304.
        before = len(server.requests)  # type: ignore[attr-defined]
        result2 = run("update", "models", "--json")
        check(result2.returncode == 0, f"second update models rc={result2.returncode} {result2.stderr!r}")
        new_requests = server.requests[before:]  # type: ignore[attr-defined]
        openai_reqs = [headers for path, headers in new_requests
                       if path.split("?", 1)[0] == "/api/models/providers/openai"]
        check(bool(openai_reqs) and openai_reqs[0].get("If-None-Match") == '"openai-v1"',
              f"openai conditional request {openai_reqs!r}")
        store2 = json.load(open(store_path, encoding="utf-8"))
        check(store2["openai"]["checkedAt"] >= openai_entry["checkedAt"],
              "checkedAt advanced on 304")
        check(store2["openai"]["etag"] == '"openai-v1"', "etag preserved on 304")

        # `--offline` maps to PI_OFFLINE=1: no catalog request leaves the process.
        before_offline = len(server.requests)  # type: ignore[attr-defined]
        offline = run("update", "models", "--json", "--offline")
        check(offline.returncode == 0, f"offline update models rc={offline.returncode} {offline.stderr!r}")
        offline_data = json.loads(offline.stdout) if offline.stdout.strip().startswith("{") else {}
        check(offline_data.get("refreshed") == 0, f"offline update models json {offline_data!r}")
        check(len(server.requests) == before_offline,  # type: ignore[attr-defined]
              f"offline update models sent requests {server.requests[before_offline:]!r}")  # type: ignore[attr-defined]
    finally:
        server.shutdown()
        server.server_close()
        shutil.rmtree(temp, ignore_errors=True)
    if FAILURES:
        for failure in FAILURES:
            print("CHECK FAILED:", failure, file=sys.stderr)
        return 1
    print("models refresh tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
