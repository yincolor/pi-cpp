#!/usr/bin/env python3
"""End-to-end RPC test for pi-cpp --mode rpc against a local mock SSE server."""

from __future__ import annotations

import base64
import fcntl
import http.server
import json
import os
import queue
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import zlib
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
        parts = []
        for block in content:
            if isinstance(block, dict) and block.get("type") == "text":
                parts.append(str(block.get("text", "")))
        return "\n".join(parts)
    return ""


def sse_chunk(obj: dict[str, Any]) -> bytes:
    return ("data: " + json.dumps(obj, separators=(",", ":")) + "\n\n").encode("utf-8")


def eventstream_frame(event_type: str, payload_obj: dict[str, Any]) -> bytes:
    payload = json.dumps(payload_obj, separators=(",", ":")).encode("utf-8")
    headers = b""
    for name, value in ((":message-type", "event"), (":event-type", event_type), (":content-type", "application/json")):
        name_bytes = name.encode("utf-8")
        value_bytes = value.encode("utf-8")
        headers += bytes([len(name_bytes)]) + name_bytes + bytes([7]) + struct.pack(">H", len(value_bytes)) + value_bytes
    total = 16 + len(headers) + len(payload)
    prelude = struct.pack(">II", total, len(headers))
    prelude_crc = zlib.crc32(prelude) & 0xFFFFFFFF
    message = prelude + struct.pack(">I", prelude_crc) + headers + payload
    message_crc = zlib.crc32(message) & 0xFFFFFFFF
    return message + struct.pack(">I", message_crc)


class MockHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
        return

    def do_POST(self) -> None:  # noqa: N802
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length) if length else b"{}"
        try:
            body = json.loads(raw.decode("utf-8"))
        except Exception:  # noqa: BLE001
            body = {}
        with self.server.request_lock:
            self.server.request_bodies.append(body)
        if self.path == "/pi-echo":
            payload = b"echo:" + raw
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        if self.path == "/api/stream":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Connection", "close")
            self.end_headers()
            usage = {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0,
                     "totalTokens": 0, "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0, "total": 0}}
            events = [
                {"type": "start"},
                {"type": "text_start", "contentIndex": 0},
                {"type": "text_delta", "contentIndex": 0, "delta": "hello"},
                {"type": "text_delta", "contentIndex": 0, "delta": "world"},
                {"type": "text_end", "contentIndex": 0, "content": "helloworld"},
                {"type": "done", "reason": "stop", "usage": usage},
            ]
            for event in events:
                self.wfile.write(("data: " + json.dumps(event) + "\n\n").encode("utf-8"))
                self.wfile.flush()
                time.sleep(0.08)
            self.close_connection = True
            return
        if self.path == "/sts":
            self.handle_sts(raw.decode("utf-8"))
            return
        if self.path.startswith("/bedrock-profile/"):
            self.handle_bedrock_profile(body)
            return
        if self.path.startswith("/gcp/"):
            self.handle_gcp_token(raw.decode("utf-8"))
            return
        if self.path.startswith("/google-vertex-adc/") or self.path.startswith("/google-vertex-sa/"):
            self.handle_vertex_adc(body)
            return
        if self.path.startswith("/oauth/google/"):
            self.handle_google_oauth(raw)
            return
        if self.path.startswith("/oauth/anthropic/"):
            self.handle_anthropic_oauth(raw)
            return
        if self.path.startswith("/oauth/github/"):
            self.handle_github_oauth_post(raw)
            return
        if self.path.startswith("/oauth/openai/"):
            self.handle_openai_oauth(raw)
            return
        if self.path.startswith("/oauth/openrouter/"):
            self.handle_openrouter_oauth(raw)
            return
        if self.path.startswith("/oauth/kimi/"):
            self.handle_kimi_oauth(raw)
            return
        if self.path.startswith("/oauth/meta/"):
            self.handle_meta_oauth(raw)
            return
        if self.path.startswith("/oauth/xai/"):
            self.handle_xai_oauth(raw)
            return
        if self.path.startswith("/v1/oauth"):
            self.handle_radius_oauth_post(raw)
            return
        if self.path.startswith("/mcp-oauth"):
            self.handle_mcp_oauth_post(raw, body)
            return
        if self.path == "/mcp":
            self.handle_mcp(body)
            return
        if self.path == "/mcp-res":
            self.handle_mcp_res(body)
            return
        if self.path == "/cfgprov/v1/chat/completions":
            self.handle_cfgprov(body)
            return
        if self.path == "/pi-messages/messages":
            self.handle_pi_messages(body)
            return
        if self.path == "/cachewarm/v1/chat/completions":
            self.handle_cache_warm_chat(body)
            return
        if self.path == "/azure-chat/v1/chat/completions":
            self.handle_azure_chat(body)
            return
        if self.path == "/azure-entra-chat/v1/chat/completions":
            self.handle_azure_entra_chat(body)
            return
        if self.path.startswith("/cf/"):
            self.handle_cloudflare(body)
            return
        if self.path == "/llama/v1/chat/completions":
            self.handle_llama_chat(body)
            return
        if self.path.startswith("/retry/"):
            self.handle_retry_chat(body)
            return
        if self.path == "/compacttest/v1/chat/completions":
            self.handle_compacttest(body)
            return
        if self.path == "/compactfail/v1/chat/completions":
            self.handle_compactfail(body)
            return
        if self.path == "/compactslow/v1/chat/completions":
            self.handle_compactslow(body)
            return
        if self.path == "/compactretry/v1/chat/completions":
            self.handle_compactretry(body)
            return
        if self.path == "/media/image":
            self.handle_media_image(body)
            return
        if self.path == "/media/decision":
            self.handle_media_decision(body)
            return
        auth = self.headers.get("Authorization", "")
        if auth != "Bearer test-key":
            self.server.failures.append(f"bad auth header: {auth!r}")

        if not self.path.endswith("/chat/completions"):
            self.send_response(404)
            self.end_headers()
            return

        messages = body.get("messages", [])
        last_user = ""
        last_user_index = -1
        for index in range(len(messages) - 1, -1, -1):
            message = messages[index]
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = content_text(message.get("content"))
                last_user_index = index
                break

        self.send_response(200)
        if getattr(self.server, "general_credit_pool", ""):
            self.send_header("x-radius-credit-pool", self.server.general_credit_pool)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True

        def send_tool_call(call_id: str, name: str, arguments: dict[str, Any]) -> None:
            self.wfile.write(
                sse_chunk(
                    {
                        "id": "ext-1",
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
            self.wfile.write(
                sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]})
            )
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()

        def send_text(text: str) -> None:
            self.wfile.write(
                sse_chunk({"id": "ext-2", "choices": [{"index": 0, "delta": {"content": text}, "finish_reason": None}]})
            )
            self.wfile.write(
                sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]})
            )
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()

        try:
            if "P03_MSG" in last_user:
                send_text("MSG_ORIG")
                return
            if "BOUNDARY_NOTE" in last_user:
                send_text("TURN_SECOND")
                return
            if "P03_TURN" in last_user:
                send_text("TURN_FIRST")
                return
            if "TOOLSEARCHPERSIST" in last_user:
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if "ext_deferred" not in tool_names:
                    self.server.failures.append(f"tool search persist missing ext_deferred: {tool_names!r}")
                send_text("persist ok")
                return
            if "ADV_PREP" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_adv_prep", "adv_prep", {"value": "x"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "prep:x!":
                        self.server.failures.append(f"adv prep result: {text!r}")
                    send_text("adv prep done")
                return
            if "ADV_NESTED" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_adv_nested", "adv_nested", {})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "nested:echo:nested":
                        self.server.failures.append(f"adv nested result: {text!r}")
                    send_text("adv nested done")
                return
            if "NESTEDCALLS" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_nest_parent", "nest_parent", {})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "parent:leaf:a|leaf:b":
                        self.server.failures.append(f"nested parent result: {text!r}")
                    send_text("nested done")
                return
            if "ADV_WRAP" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_adv_wrap", "bash", {"command": "echo prehook"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "ADV_RESULT posthook":
                        self.server.failures.append(f"adv wrap result: {text!r}")
                    send_text("adv wrap done")
                return
            if "ADV_BLOCK" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_adv_block", "bash", {"command": "echo BLOCKADV"})
                else:
                    text = content_text(tool_messages[-1].get("content"))
                    if "adv blocked" not in text:
                        self.server.failures.append(f"adv block result: {text!r}")
                    send_text("adv block done")
                return
            if "TRANSFORMEDINPUT" in last_user:
                send_text("input hook done")
                return
            if "ADV_PROVIDER" in last_user:
                if body.get("max_tokens") != 777 and body.get("max_completion_tokens") != 777:
                    self.server.failures.append(f"adv provider max_tokens: {body.get('max_tokens')!r}/{body.get('max_completion_tokens')!r}")
                if self.headers.get("X-Adv-Header") != "1":
                    self.server.failures.append(f"adv provider header: {self.headers.get('X-Adv-Header')!r}")
                send_text("provider hook done")
                return
            if "ROUTE_TEST" in last_user:
                if body.get("model") != "mock-model":
                    self.server.failures.append(f"virtual route physical model: {body.get('model')!r}")
                send_text("route ok")
                return
            if "EXT_SENT_MSG" in last_user:
                send_text("sent message done")
                return
            if "TUI_MEDIA" in last_user:
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if isinstance(t, dict):
                        fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                        tool_names.append(fn.get("name") or t.get("name"))
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    if "generate_images" not in tool_names or "classify" not in tool_names:
                        self.server.failures.append(
                            f"tui media tools missing: {tool_names!r}")
                    send_tool_call("call_tui_img", "generate_images", {
                        "prompt": "TUI_IMAGE",
                        "model": "media-image",
                    })
                elif len(tool_messages) == 1:
                    if "tui image caption" not in content_text(tool_messages[0].get("content")):
                        self.server.failures.append(
                            f"tui media image tool result: {tool_messages[0]!r}")
                    send_tool_call("call_tui_cls", "classify", {
                        "model": "media-classifier",
                        "state": {"message": "great"},
                        "questions": {
                            "cat": {
                                "type": "choice",
                                "instructions": "Approval?",
                                "criteria": {"approval": "Positive",
                                             "correction": "Negative"},
                            },
                            "sat": {
                                "type": "score",
                                "instructions": "Satisfaction",
                                "criteria": ["low", "medium", "high"],
                            },
                            "ok": {
                                "type": "bool",
                                "instructions": "Acceptable?",
                                "criteria": {"true": "Yes", "false": "No"},
                            },
                        },
                    })
                else:
                    text = content_text(tool_messages[-1].get("content"))
                    if "media-dec-1" not in text or "approval" not in text:
                        self.server.failures.append(
                            f"tui media classify tool result: {text!r}")
                    send_text("tui media done")
                return
            if "MEDIA_TOOLS" in last_user:
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    if "generate_images" not in tool_names or "classify" not in tool_names:
                        self.server.failures.append(f"media tools missing: {tool_names!r}")
                    send_tool_call("call_media_img", "generate_images", {
                        "prompt": "draw a cat",
                        "model": "media-image",
                        "aspectRatio": "1:1",
                        "size": "1K",
                    })
                elif len(tool_messages) == 1:
                    if "media caption" not in json.dumps(tool_messages[0]):
                        self.server.failures.append(
                            f"media image tool result: {tool_messages[0]!r}")
                    send_tool_call("call_media_cls", "classify", {
                        "model": "media-classifier",
                        "state": {"message": "great"},
                        "images": [{"type": "image", "data": "aW1n", "mimeType": "image/png"}],
                        "questions": {
                            "cat": {
                                "type": "choice",
                                "instructions": "Is this approval or correction?",
                                "criteria": {"approval": "Positive", "correction": "Negative"},
                            },
                            "sat": {
                                "type": "score",
                                "instructions": "Satisfaction",
                                "criteria": ["low", "medium", "high"],
                            },
                            "ok": {
                                "type": "bool",
                                "instructions": "Acceptable?",
                                "criteria": {"true": "Yes", "false": "No"},
                            },
                        },
                    })
                else:
                    text = content_text(tool_messages[-1].get("content"))
                    if "media-dec-1" not in text or "approval" not in text:
                        self.server.failures.append(
                            f"media classify tool result: {text!r}")
                    send_text("media tools done")
                return
            if "TUI_MULTILINE" in last_user:
                if "TUI_MULTILINE\nSECOND" not in last_user:
                    self.server.failures.append(f"tui multiline: {last_user!r}")
                send_text("multiline ok")
                return
            if "TUI_SHIFT_A" in last_user:
                if "TUI_SHIFT_A\nTUI_SHIFT_B" not in last_user:
                    self.server.failures.append(f"tui shift newline: {last_user!r}")
                send_text("shift newline ok")
                return
            if "TUI_PASTE" in last_user:
                if "TUI_PASTE\nLINE2" not in last_user:
                    self.server.failures.append(f"tui paste: {last_user!r}")
                send_text("paste ok")
                return
            if "TUI_MARKDOWN" in last_user:
                send_text(
                    "# Markdown Heading\n\n"
                    "- bullet item\n"
                    "  - nested bullet\n"
                    "1. ordered one\n\n"
                    "> quoted text\n\n"
                    "```\ncode sample\n```\n\n"
                    "*italic* and **bold** and `inline`\n\n"
                    "[OpenAI](https://example.com/docs)\n\n"
                    "| Name | Value |\n| --- | --- |\n| Alpha | Beta |"
                )
                return
            if "CFG_TOOL_PROBE" in last_user:
                send_text("cfg probe done")
                return
            if "CWD_TOOL_PROBE" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    send_tool_call("call_cwd_probe", "bash", {"command": "cat cwd_marker.txt"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if "CWD_MARKER_W2" not in text:
                        self.server.failures.append(f"session cwd tool result: {text!r}")
                    send_text("cwd probe done")
                return
            if "RELOADEXT" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    send_tool_call("call_reload_ext", "ext_echo", {"text": "reloaded"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "echo:reloaded":
                        self.server.failures.append(f"reload extension result: {text!r}")
                    send_text("reload ext done")
                return
            if "EXTRAEXT" in last_user:
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if "ext_echo" not in tool_names:
                    self.server.failures.append(f"settings extension extra path missing: {tool_names!r}")
                if "bad_extra" in tool_names:
                    self.server.failures.append(f"settings extension excluded path loaded: {tool_names!r}")
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    send_tool_call("call_extra", "ext_echo", {"text": "extra"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "echo:extra":
                        self.server.failures.append(f"settings extension result: {text!r}")
                    send_text("extra done")
                return
            if "PIEXT_TOOL" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if not tool_messages:
                    if "pi_ext_echo" not in tool_names:
                        self.server.failures.append(
                            f"pi_ext tool missing from request tools: {tool_names!r}")
                    send_tool_call("call_pi_ext_1", "pi_ext_echo", {"text": "hello"})
                else:
                    text = content_text(tool_messages[-1].get("content"))
                    if not text.strip().startswith("call_pi_ext_1:hello:"):
                        self.server.failures.append(
                            f"pi_ext tool result: {text!r}")
                    send_text("pi ext tool done")
                return
            if "M2B_EXTRA" in last_user or "REPLACED_CONTEXT" in str(messages):
                last_content = ""
                for item in messages:
                    if isinstance(item, dict) and item.get("role") == "user":
                        last_content = content_text(item.get("content"))
                all_text = json.dumps(messages)
                tools = body.get("tools", [])
                if "REPLACED_CONTEXT" not in all_text:
                    self.server.failures.append(f"m2b context replacement missing: {messages!r}")
                if tools:
                    self.server.failures.append(f"m2b tools replacement empty expected: {tools!r}")
                if "EXTRA_SYSTEM" not in all_text:
                    self.server.failures.append(
                        f"m2b before_agent_start system prompt missing: {messages!r}")
                send_text("extra ok")
                return
            if "CORECM" in last_user or "MCPCM" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if "CORECM_STORE" in last_user:
                    expected = "STORE:1" if "STORE1" in last_user else "STORE:2"
                    if not tool_messages:
                        if "codemode" not in tool_names:
                            self.server.failures.append(
                                f"core codemode tool missing from request tools: {tool_names!r}")
                        send_tool_call(
                            "core_cm_store_" + ("1" if "STORE1" in last_user else "2"),
                            "codemode",
                            {"code": "store.count = (store.count || 0) + 1; return 'STORE:' + store.count;"},
                        )
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if "Script completed" not in text or expected not in text:
                            self.server.failures.append(
                                f"core codemode store result expected {expected!r}: {text!r}")
                        send_text("core codemode store done")
                    return
                if "CORECM" in last_user:
                    if not tool_messages:
                        if "codemode" not in tool_names:
                            self.server.failures.append(
                                f"core codemode tool missing from request tools: {tool_names!r}")
                        if "mcp__test_srv__echo" in tool_names:
                            self.server.failures.append(
                                f"mcp codemode-exposed tool leaked into direct tools: {tool_names!r}")
                        if "tool_search" in tool_names:
                            self.server.failures.append(
                                f"codemode should not auto enable tool_search: {tool_names!r}")
                        system_text = json.dumps(messages, ensure_ascii=False)
                        if "<codemode>" not in system_text:
                            self.server.failures.append("core codemode prompt section missing")
                        if "<mcp_servers>" not in system_text:
                            self.server.failures.append("mcp_servers prompt section missing")
                        send_tool_call("core_cm_1", "codemode", {
                            "code": "const t = await tools.read({ path: 'demo.txt' }); return 'CORE_CM:' + String(t).trim();"
                        })
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if "Script completed" not in text or "CORE_CM:CMDEMO" not in text:
                            self.server.failures.append(f"core codemode result: {text!r}")
                        send_text("core codemode done")
                else:
                    if not tool_messages:
                        if "codemode" not in tool_names:
                            self.server.failures.append(
                                f"mcp codemode auto activation missing: {tool_names!r}")
                        send_tool_call("mcp_cm_1", "codemode", {
                            "code": "const out = await tools.mcp__test_srv.echo({ text: 'via-codemode' }); return 'MCP_CM:' + String(out).trim();"
                        })
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if "Script completed" not in text or "MCP_CM:" not in text or "via-codemode" not in text:
                            self.server.failures.append(f"mcp codemode result: {text!r}")
                        send_text("mcp codemode done")
                return
            if "M2C_TOOL" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if not tool_messages:
                    if "m2c_tool" not in tool_names:
                        self.server.failures.append(
                            f"m2c tool missing from request tools: {tool_names!r}")
                    send_tool_call("call_m2c_1", "m2c_tool", {"x": "node"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "ok:node":
                        self.server.failures.append(f"m2c tool result: {text!r}")
                    send_text("m2c tool done")
                return
            if "EXTTEST" in last_user or "WRAPTEST" in last_user or "DENYTEST" in last_user or "NOEXT" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if "EXTTEST" in last_user:
                    if not tool_messages:
                        if "ext_echo" not in tool_names:
                            self.server.failures.append("ext_tool: ext_echo missing from request tools")
                        send_tool_call("call_ext_1", "ext_echo", {"text": "hello"})
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if text.strip() != "echo:hello":
                            self.server.failures.append(
                                f"ext_tool: unexpected tool result {text!r}"
                            )
                        send_text("extension done")
                    return
                if "WRAPTEST" in last_user:
                    if not tool_messages:
                        send_tool_call("call_wrap_1", "bash", {"command": "echo original"})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "RESULT: modified":
                            self.server.failures.append(
                                f"wrap: unexpected tool result {text!r}"
                            )
                        send_text("wrap done")
                    return
                if "DENYTEST" in last_user:
                    if not tool_messages:
                        send_tool_call("call_deny_1", "bash", {"command": "echo DENY"})
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if "blocked by test wrapper" not in text:
                            self.server.failures.append(
                                f"deny: unexpected tool result {text!r}"
                            )
                        send_text("deny done")
                    return
                if "NOEXT" in last_user:
                    if not tool_messages:
                        send_tool_call("call_noext_1", "ext_echo", {"text": "hello"})
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if "not found" not in text:
                            self.server.failures.append(
                                f"noext: unexpected tool result {text!r}"
                            )
                        send_text("noext done")
                    return

            if "LOOPFOREVER" in last_user:
                send_tool_call("call_loop", "bash", {"command": "true"})
                return
            if "SCHEMAOK" in last_user:
                send_text('{"answer":42}')
                return
            if "SCHEMABAD" in last_user:
                send_text("not json")
                return
            if "SQUEEZETEST" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    send_tool_call("call_squeeze_1", "bash",
                                   {"command": "printf 'alpha   beta\\n\\n\\n\\ngamma  gamma\\n'"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "alpha beta\ngamma gamma":
                        self.server.failures.append(f"squeeze: unexpected result {text!r}")
                    send_text("squeeze done")
                return

            if any(tag in last_user for tag in ("TOOLSEARCH", "TOOLSEARCH2", "TOOLSEARCHOFF")):
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                if "TOOLSEARCHOFF" in last_user:
                    if "tool_search" in tool_names:
                        self.server.failures.append(f"toolsearchoff: tool_search still present {tool_names!r}")
                    for forbidden in ("mcp__test_srv__echo", "ext_deferred", "ext_hidden"):
                        if forbidden in tool_names:
                            self.server.failures.append(f"toolsearchoff: unexpected tool {forbidden} in {tool_names!r}")
                    if "ext_direct" not in tool_names:
                        self.server.failures.append(f"toolsearchoff: ext_direct missing {tool_names!r}")
                    send_text("search off done")
                    return
                if "tool_search" not in tool_names:
                    self.server.failures.append(f"toolsearch: tool_search missing {tool_names!r}")
                if "ext_direct" not in tool_names:
                    self.server.failures.append(f"toolsearch: ext_direct missing {tool_names!r}")
                for forbidden in ("ext_hidden",):
                    if forbidden in tool_names:
                        self.server.failures.append(f"toolsearch: hidden tool declared {forbidden}")
                if "TOOLSEARCH2" in last_user:
                    if len(tool_messages) == 0:
                        if "ext_deferred" in tool_names:
                            self.server.failures.append("toolsearch2: deferred tool declared before search")
                        send_tool_call("ts2", "tool_search", {"query": "extension deferred"})
                    elif len(tool_messages) == 1:
                        text = content_text(tool_messages[0].get("content"))
                        if "Loaded 1 tool" not in text or "ext_deferred" not in text:
                            self.server.failures.append(f"toolsearch2: search result {text!r}")
                        if "ext_deferred" not in tool_names:
                            self.server.failures.append(f"toolsearch2: loaded tool not declared next call {tool_names!r}")
                        send_tool_call("ts2call", "ext_deferred", {})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "deferred ok":
                            self.server.failures.append(f"toolsearch2: tool result {text!r}")
                        send_text("search2 done")
                    return
                if len(tool_messages) == 0:
                    if "mcp__test_srv__echo" in tool_names:
                        self.server.failures.append("toolsearch: deferred mcp tool declared before search")
                    if "ext_deferred" in tool_names:
                        self.server.failures.append("toolsearch: deferred extension tool declared before search")
                    send_tool_call("ts1", "tool_search", {"query": "echo"})
                elif len(tool_messages) == 1:
                    text = content_text(tool_messages[0].get("content"))
                    if "Loaded 1 tool" not in text or "mcp__test_srv__echo" not in text:
                        self.server.failures.append(f"toolsearch: search result {text!r}")
                    if "mcp__test_srv__echo" not in tool_names:
                        self.server.failures.append(f"toolsearch: loaded mcp tool not declared next call {tool_names!r}")
                    send_tool_call("ts1call", "mcp__test_srv__echo", {"text": "deferred"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "mcp:deferred":
                        self.server.failures.append(f"toolsearch: tool result {text!r}")
                    send_text("search done")
                return

            if any(tag in last_user for tag in ("MCPRESLIST", "MCPRESTMPL", "MCPRESREAD", "MCPRESPING")):
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                for required in ("list_mcp_resources", "list_mcp_resource_templates", "read_mcp_resource"):
                    if required not in tool_names:
                        self.server.failures.append(f"mcp res: missing tool {required} in {tool_names!r}")
                if "MCPRESLIST" in last_user:
                    if not tool_messages:
                        send_tool_call("call_res_list", "list_mcp_resources", {})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        try:
                            payload = json.loads(text)
                        except Exception:  # noqa: BLE001
                            self.server.failures.append(f"mcp res list: invalid JSON {text!r}")
                            payload = {}
                        resources = payload.get("resources", []) if isinstance(payload, dict) else []
                        uris = [r.get("uri") for r in resources if isinstance(r, dict)]
                        if uris != ["file:///hello.txt", "file:///second.txt"]:
                            self.server.failures.append(f"mcp res list: uris {uris!r}")
                        for r in resources:
                            if not isinstance(r, dict) or r.get("server") != "res-srv":
                                self.server.failures.append(f"mcp res list: bad server {r!r}")
                            if "_meta" in r or "icons" in r:
                                self.server.failures.append(f"mcp res list: leaked fields {r!r}")
                        send_text("mcp res list done")
                    return
                if "MCPRESTMPL" in last_user:
                    if not tool_messages:
                        send_tool_call("call_res_tmpl", "list_mcp_resource_templates", {})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        try:
                            payload = json.loads(text)
                        except Exception:  # noqa: BLE001
                            self.server.failures.append(f"mcp res tmpl: invalid JSON {text!r}")
                            payload = {}
                        templates = payload.get("resourceTemplates", []) if isinstance(payload, dict) else []
                        names = [t.get("name") for t in templates if isinstance(t, dict)]
                        if names != ["file"]:
                            self.server.failures.append(f"mcp res tmpl: names {names!r}")
                        if templates and ("icons" in templates[0] or "server" not in templates[0]):
                            self.server.failures.append(f"mcp res tmpl: bad item {templates[0]!r}")
                        send_text("mcp res tmpl done")
                    return
                if "MCPRESREAD" in last_user:
                    if not tool_messages:
                        send_tool_call("call_res_read", "read_mcp_resource",
                                       {"server": "res-srv", "uri": "file:///hello.txt"})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "hello resource":
                            self.server.failures.append(f"mcp res read: content {text!r}")
                        send_text("mcp res read done")
                    return
                if "MCPRESPING" in last_user:
                    if not tool_messages:
                        echo_tool = "mcp__local_srv__echo"
                        for name in tool_names:
                            if isinstance(name, str) and name.startswith("mcp__") and name.endswith("__echo"):
                                echo_tool = name
                                break
                        if echo_tool not in tool_names:
                            self.server.failures.append(f"mcp res ping: missing echo tool in {tool_names!r}")
                        send_tool_call("call_res_echo", echo_tool, {"text": "hi"})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "res:hi":
                            self.server.failures.append(f"mcp res ping: content {text!r}")
                        send_text("mcp res ping done")
                    return

            if "MCPSTEP2" in last_user or "MCPSTEP" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                target = next((name for name in tool_names
                               if isinstance(name, str) and name.startswith("mcp__step_srv__") and name.endswith("__write")),
                              "mcp__step_srv__write")
                if "MCPSTEP2" in last_user:
                    if not tool_messages:
                        send_tool_call("call_step_write2", target, {})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "step:ok":
                            self.server.failures.append(f"mcp step retry result: {text!r} tools={tool_names!r}")
                        send_text("step retry done")
                    return
                if not tool_messages:
                    send_tool_call("call_step_write1", target, {})
                else:
                    send_text("step initial done")
                return
            if "MCPRESERVED" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                reserved_name = "mcp__res_ext__echo"
                hashed = [n for n in tool_names if isinstance(n, str) and n.startswith(reserved_name + "_")]
                if not tool_messages:
                    if reserved_name not in tool_names:
                        self.server.failures.append(f"mcp reserved: extension tool missing {tool_names!r}")
                    if not hashed:
                        self.server.failures.append(f"mcp reserved: MCP tool not hashed around reserved name {tool_names!r}")
                    send_tool_call("call_reserved_tool", reserved_name, {})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "reserved:ok":
                        self.server.failures.append(f"mcp reserved result: {text!r}")
                    send_text("reserved ok")
                return
            if "MCPNORES" in last_user:
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                for forbidden in ("list_mcp_resources", "list_mcp_resource_templates", "read_mcp_resource"):
                    if forbidden in tool_names:
                        self.server.failures.append(f"mcp nores: resource tool remains {forbidden}: {tool_names!r}")
                for name in tool_names:
                    if isinstance(name, str) and name.startswith("mcp__res_ext__echo_"):
                        self.server.failures.append(f"mcp nores: MCP tool remains {name}: {tool_names!r}")
                if "mcp__res_ext__echo" not in tool_names:
                    self.server.failures.append(f"mcp nores: reserved extension tool lost {tool_names!r}")
                send_text("nores ok")
                return
            if "MCPTEST" in last_user or "MCPADD" in last_user or "MCPFAIL" in last_user or "MCPNOEXT" in last_user or "MCPOAUTH" in last_user:
                tool_messages = [
                    m for m in messages[last_user_index + 1:]
                    if isinstance(m, dict) and m.get("role") == "tool"
                ]
                tools = body.get("tools", [])
                tool_names = []
                for t in tools:
                    if not isinstance(t, dict):
                        continue
                    fn = t.get("function") if isinstance(t.get("function"), dict) else {}
                    tool_names.append(fn.get("name") or t.get("name"))
                def mcp_tool(suffix: str) -> str:
                    for name in tool_names:
                        if isinstance(name, str) and name.startswith("mcp__") and name.endswith("__" + suffix):
                            return name
                    return "mcp__test_srv__" + suffix

                if "MCPTEST" in last_user:
                    if not tool_messages:
                        for suffix in ("echo", "add", "fail"):
                            expected = mcp_tool(suffix)
                            if expected not in tool_names:
                                self.server.failures.append(f"mcp: missing tool {expected} in {tool_names!r}")
                        send_tool_call("call_mcp_echo", mcp_tool("echo"), {"text": "hi"})
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if text.strip() != "mcp:hi":
                            self.server.failures.append(f"mcp echo: unexpected result {text!r}")
                        send_text("mcp done")
                    return
                if "MCPADD" in last_user:
                    if not tool_messages:
                        send_tool_call("call_mcp_add", mcp_tool("add"), {"a": 2, "b": 3})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "sum:5":
                            self.server.failures.append(f"mcp add: unexpected result {text!r}")
                        send_text("mcp add done")
                    return
                if "MCPFAIL" in last_user:
                    if not tool_messages:
                        send_tool_call("call_mcp_fail", mcp_tool("fail"), {})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "tool failed":
                            self.server.failures.append(f"mcp fail: unexpected result {text!r}")
                        send_text("mcp fail done")
                    return
                if "MCPOAUTH" in last_user:
                    if not tool_messages:
                        send_tool_call("call_mcp_oauth_echo", mcp_tool("echo"), {"text": "hi"})
                    else:
                        text = content_text(tool_messages[-1].get("content")).strip()
                        if text != "oauth:hi":
                            self.server.failures.append(f"mcp oauth echo: unexpected result {text!r}")
                        send_text("mcp oauth done")
                    return
                if "MCPNOEXT" in last_user:
                    if not tool_messages:
                        if any(name and name.startswith("mcp__") for name in tool_names):
                            self.server.failures.append(f"mcp no-mcp: mcp tools still present {tool_names!r}")
                        send_tool_call("call_mcp_noext", "mcp__test_srv__echo", {"text": "hi"})
                    else:
                        text = content_text(tool_messages[-1].get("content"))
                        if "not found" not in text:
                            self.server.failures.append(f"mcp no-mcp: unexpected result {text!r}")
                        send_text("mcp no-mcp done")
                    return

            if "SDK_HOOK_PROMPT" in last_user:
                if self.headers.get("User-Agent") != "acme-hook/2.0":
                    self.server.failures.append(f"SDK hook identity User-Agent: {self.headers.get('User-Agent')!r}")
                if body.get("max_tokens") != 777 and body.get("max_completion_tokens") != 777:
                    self.server.failures.append(f"SDK hook payload max_tokens: {body.get('max_tokens')!r}/{body.get('max_completion_tokens')!r}")
                if body.get("top_p") != 0.42:
                    self.server.failures.append(f"SDK hook samplingParams top_p: {body.get('top_p')!r}")
                send_text("hooked")
                return
            if "SDK_STREAM_PROMPT" in last_user:
                for chunk in ("part1", "part2"):
                    self.wfile.write(
                        sse_chunk({
                            "id": "sdk-stream-1",
                            "choices": [{"index": 0, "delta": {"content": chunk}, "finish_reason": None}],
                        })
                    )
                    self.wfile.flush()
                    time.sleep(0.08)
                self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}))
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()
                return
            if "SDK_ABORT_PROMPT" in last_user:
                for chunk in ("first", "second"):
                    self.wfile.write(
                        sse_chunk({
                            "id": "sdk-abort-1",
                            "choices": [{"index": 0, "delta": {"content": chunk}, "finish_reason": None}],
                        })
                    )
                    self.wfile.flush()
                    time.sleep(0.35)
                self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}))
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()
                return
            if last_user == "EXT_ORDER_BASE":
                # Keep the first turn open so the pipelined steer is handled
                # while the run is active on slower CI runners.
                time.sleep(0.5)
            if "SLOW" in last_user:
                # Delay the first chunk so the queued commands of the
                # async-queue fixture are handled before the stream starts.
                time.sleep(2.0)
                try:
                    self.wfile.write(
                        sse_chunk(
                            {
                                "id": "slow-1",
                                "choices": [
                                    {"index": 0, "delta": {"content": "slow "}, "finish_reason": None}
                                ],
                            }
                        )
                    )
                    self.wfile.flush()
                    # Keep the stream open long enough that abort always wins;
                    # the client closes the socket on abort, ending the loop quickly.
                    for _ in range(400):
                        time.sleep(0.05)
                        self.wfile.write(b": ping\n\n")
                        self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, OSError):
                    return
                return

            if "TOOLBADARGS" in last_user:
                tool_messages = [
                    m for m in messages if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if not tool_messages:
                    self.wfile.write(
                        sse_chunk({
                            "id": "bad-1",
                            "choices": [{
                                "index": 0,
                                "delta": {"tool_calls": [{
                                    "index": 0,
                                    "id": "call_bad_args",
                                    "type": "function",
                                    "function": {"name": "read", "arguments": "{}"},
                                }]},
                            }],
                        })
                    )
                    self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}]}))
                    self.wfile.write(b"data: [DONE]\n\n")
                    self.wfile.flush()
                    return
                tool_content = content_text(tool_messages[-1].get("content"))
                if 'Validation failed for tool "read"' not in tool_content or "path" not in tool_content:
                    self.server.failures.append(f"tool validation error missing: {tool_content!r}")
                self.wfile.write(sse_chunk({
                    "id": "bad-2",
                    "choices": [{"index": 0, "delta": {"content": "validated"}, "finish_reason": None}],
                }))
                self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}))
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()
                return

            if "TOOL" in last_user:
                has_tool_result = any(
                    isinstance(m, dict) and m.get("role") == "tool" for m in messages
                )
                if not has_tool_result:
                    self.wfile.write(
                        sse_chunk(
                            {
                                "id": "tool-1",
                                "choices": [
                                    {
                                        "index": 0,
                                        "delta": {
                                            "tool_calls": [
                                                {
                                                    "index": 0,
                                                    "id": "call_rpc_1",
                                                    "type": "function",
                                                    "function": {
                                                        "name": "read",
                                                        "arguments": '{"path":"demo.txt"}',
                                                    },
                                                }
                                            ]
                                        },
                                    }
                                ],
                            }
                        )
                    )
                    self.wfile.write(
                        sse_chunk(
                            {
                                "choices": [
                                    {"index": 0, "delta": {}, "finish_reason": "tool_calls"}
                                ]
                            }
                        )
                    )
                    self.wfile.write(b"data: [DONE]\n\n")
                    self.wfile.flush()
                    return
                tool_messages = [
                    m for m in messages if isinstance(m, dict) and m.get("role") == "tool"
                ]
                if tool_messages:
                    tool_content = content_text(tool_messages[-1].get("content"))
                    if tool_content.strip() != "demo contents":
                        self.server.failures.append(
                            f"unexpected tool result content: {tool_content!r}"
                        )
                self.wfile.write(
                    sse_chunk(
                        {
                            "id": "tool-2",
                            "choices": [
                                {"index": 0, "delta": {"content": "read done"}, "finish_reason": None}
                            ],
                        }
                    )
                )
                self.wfile.write(
                    sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]})
                )
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()
                return

            system_text = ""
            for msg in messages:
                if isinstance(msg, dict) and msg.get("role") == "system":
                    system_text = content_text(msg.get("content"))
                    break
            if "context summarization assistant" in system_text or "<conversation>" in last_user:
                summary_reply = "## Goal\nCompacted conversation summary"
                if "trigger compaction please" in last_user:
                    summary_reply += " including trigger compaction please"
                self.wfile.write(
                    sse_chunk(
                        {
                            "id": "summary-1",
                            "choices": [
                                {"index": 0, "delta": {"content": summary_reply}, "finish_reason": None}
                            ],
                        }
                    )
                )
                self.wfile.write(
                    sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]})
                )
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()
                return
            if "MCPP5REFRESH" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_refresh", "mcp__p5_srv__mutate", {})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "mutated":
                        self.server.failures.append(f"p5 mutate result: {text!r}")
                    send_text("p5 refresh done")
                return
            if "MCPP5PROMPT" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_prompt", "get_mcp_prompt", {"server": "p5-srv", "name": "greet", "arguments": {"name": "Ada"}})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if "hello Ada" not in text:
                        self.server.failures.append(f"p5 prompt result: {text!r}")
                    send_text("p5 prompt done")
                return
            if "MCPP5SAMPLE" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_sample", "mcp__p5_srv__sample", {})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "sampled:pong":
                        self.server.failures.append(f"p5 sample result: {text!r}")
                    send_text("p5 sample done")
                return
            if "MCPP5ELICIT" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_elicit", "mcp__p5_srv__elicit", {})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "elicit:decline":
                        self.server.failures.append(f"p5 elicit result: {text!r}")
                    send_text("p5 elicit done")
                return
            if "MCPP5DIE" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_die", "mcp__p5_srv__die", {})
                else:
                    send_text("p5 die handled")
                return
            if "MCPP5ECHO" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_echo", "mcp__p5_srv__echo", {"text": "after"})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "mcp:after":
                        self.server.failures.append(f"p5 reconnect echo: {text!r}")
                    send_text("p5 echo done")
                return
            if "MCPP5LAZY" in last_user:
                tool_messages = [m for m in messages[last_user_index + 1:] if isinstance(m, dict) and m.get("role") == "tool"]
                if not tool_messages:
                    send_tool_call("call_p5_lazy", "list_mcp_servers", {})
                elif len(tool_messages) == 1:
                    send_tool_call("call_p5_lazy2", "call_mcp_tool", {"server": "p5-lazy", "name": "echo", "arguments": {"text": "lazy"}})
                else:
                    text = content_text(tool_messages[-1].get("content")).strip()
                    if text != "mcp:lazy":
                        self.server.failures.append(f"p5 lazy call: {text!r}")
                    send_text("p5 lazy done")
                return
            self.wfile.write(
                sse_chunk(
                    {
                        "id": "pong-1",
                        "choices": [
                            {"index": 0, "delta": {"content": "pong"}, "finish_reason": None}
                        ],
                    }
                )
            )
            self.wfile.write(
                sse_chunk(
                    {
                        "choices": [
                            {"index": 0, "delta": {}, "finish_reason": "stop"}
                        ],
                        "usage": {"prompt_tokens": 10, "completion_tokens": 2},
                    }
                )
            )
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, OSError):
            return


    def handle_sts(self, raw_text: str) -> None:
        from urllib.parse import parse_qs
        form = {k: v[0] for k, v in parse_qs(raw_text, keep_blank_values=True).items()}
        if form.get("Action") != "AssumeRole" or form.get("RoleArn") != "arn:aws:iam::123:role/app":
            self.server.failures.append(f"sts: unexpected form {form!r}")
        if form.get("ExternalId") != "ext 1" or not form.get("RoleSessionName"):
            self.server.failures.append(f"sts: bad assume role form {form!r}")
        auth = self.headers.get("Authorization", "")
        if not auth.startswith("AWS4-HMAC-SHA256 Credential=AKIABASE/") or "/eu-west-1/sts/aws4_request" not in auth:
            self.server.failures.append(f"sts: bad auth {auth!r}")
        xml = (
            "<AssumeRoleResponse><AssumeRoleResult><Credentials>"
            "<AccessKeyId>ASIAROLE</AccessKeyId>"
            "<SecretAccessKey>role&amp;secret</SecretAccessKey>"
            "<SessionToken>role-token</SessionToken>"
            "<Expiration>2099-01-01T00:00:00Z</Expiration>"
            "</Credentials></AssumeRoleResult></AssumeRoleResponse>"
        ).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/xml")
        self.send_header("Content-Length", str(len(xml)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(xml)
        self.wfile.flush()
        self.close_connection = True

    def handle_bedrock_profile(self, body: dict[str, Any]) -> None:
        auth = self.headers.get("Authorization", "")
        if "Credential=ASIAROLE/" not in auth or "/eu-west-1/bedrock/aws4_request" not in auth:
            self.server.failures.append(f"bedrock profile: bad auth {auth!r}")
        if self.headers.get("x-amz-security-token") != "role-token":
            self.server.failures.append(f"bedrock profile: bad session token {self.headers.get('x-amz-security-token')!r}")
        frames = [
            eventstream_frame("messageStart", {"role": "assistant"}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 0, "delta": {"text": "profile ok"}}),
            eventstream_frame("contentBlockStop", {"contentBlockIndex": 0}),
            eventstream_frame("messageStop", {"stopReason": "end_turn"}),
            eventstream_frame("metadata", {"usage": {"inputTokens": 2, "outputTokens": 1, "totalTokens": 3}}),
        ]
        payload = b"".join(frames)
        self.send_response(200)
        self.send_header("Content-Type", "application/vnd.amazon.eventstream")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def do_GET(self) -> None:  # noqa: N802
        path = self.path.split("?", 1)[0]
        if path == "/pi-fetch":
            payload = b"fetch-ok"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("X-Test", "yes")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        if path.startswith("/llama"):
            self._handle_llama_get(path)
            return
        if self.path.startswith("/oauth/github/"):
            self.handle_github_oauth_get()
            return
        if path == "/v1/oauth":
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Connection", "close")
            payload = json.dumps({
                "authorizationEndpoint": f"http://127.0.0.1:{self.server.server_port}/radius/authorize",
            }, separators=(",", ":")).encode("utf-8")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        if self.path.startswith("/.well-known/oauth-"):
            self.handle_mcp_oauth_metadata(path)
            return
        if path.startswith("/mcp-oauth-") and path.endswith("/metadata"):
            self.handle_mcp_oauth_metadata(path)
            return
        self.send_response(404)
        self.end_headers()

    def _handle_llama_get(self, path: str) -> None:
        from urllib.parse import parse_qs, urlparse

        def send_json(obj: dict[str, Any], status: int = 200) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        auth = self.headers.get("Authorization")
        if auth not in (None, "Bearer llama-key", "Bearer local"):
            self.server.failures.append(f"llama get: bad auth {auth!r}")
        parsed = urlparse(self.path)
        query = parse_qs(parsed.query)
        if path in ("/llama/models", "/llama-autoload/models"):
            if path == "/llama-autoload/models":
                data = [{
                    "id": "qwen-unloaded",
                    "status": {"value": "unloaded"},
                    "architecture": {"input_modalities": ["text"], "output_modalities": ["text"]},
                    "context_length": 32768,
                }]
            else:
                data = [
                    {
                        "id": "qwen-effort",
                        "status": {"value": "loaded", "args": ["--ctx-size", "8192"]},
                        "architecture": {"input_modalities": ["text", "image"], "output_modalities": ["text"]},
                        "meta": {"n_ctx_train": 4096},
                    },
                    {"id": "qwen-simple", "status": {"value": "sleeping"}},
                    {"id": "qwen-unloaded", "status": {"value": "unloaded"}, "context_length": 32768},
                    {"id": "failed-model", "status": {"value": "unloaded", "failed": True}, "context_length": 4096},
                    {"id": "decision-only", "status": {"value": "loaded"},
                     "architecture": {"output_modalities": ["decisions"]}},
                ]
            send_json({"object": "list", "data": data})
            return
        if path == "/llama/props":
            model = (query.get("model") or [""])[0]
            if not model:
                send_json({"models_autoload": False})
            elif model == "qwen-effort":
                send_json({
                    "chat_template_caps": {"reasoning_effort_levels": ["none", "low", "medium", "high"]},
                    "chat_template": "{% if enable_thinking %}...{% endif %}",
                })
            elif model == "qwen-simple":
                send_json({"chat_template": "{% if enable_thinking %}think{% endif %}"})
            else:
                send_json({})
            return
        if path == "/llama-autoload/props":
            model = (query.get("model") or [""])[0]
            if not model:
                send_json({"models_autoload": True})
            else:
                send_json({"chat_template": "{% if enable_thinking %}think{% endif %}"})
            return
        if path == "/llama-bad/models":
            send_json({"data": [{"id": 5}]})
            return
        send_json({"error": {"message": "unknown llama path"}}, 404)

    def _handle_llama_chat(self, data: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer llama-key":
            self.server.failures.append(f"llama chat: bad auth {self.headers.get('Authorization')!r}")
        if data.get("stream") is not True:
            self.server.failures.append(f"llama chat: stream {data.get('stream')!r}")
        if data.get("model") != "qwen-effort":
            self.server.failures.append(f"llama chat: model {data.get('model')!r}")
        if data.get("max_tokens") != 8192:
            self.server.failures.append(f"llama chat: max_tokens {data.get('max_tokens')!r}")
        messages = data.get("messages", [])
        last = ""
        if messages:
            content = messages[-1].get("content")
            if isinstance(content, str):
                last = content
            elif isinstance(content, list):
                last = "".join(part.get("text", "") for part in content if isinstance(part, dict))
        kwargs = data.get("chat_template_kwargs")
        if "LLAMAHIGH" in last:
            expected = {"enable_thinking": True, "reasoning_effort": "high"}
        else:
            expected = {"enable_thinking": False, "reasoning_effort": "none"}
        if kwargs != expected:
            self.server.failures.append(f"llama chat: chat_template_kwargs {kwargs!r} != {expected!r}")
        reply = "llama ok high" if "LLAMAHIGH" in last else "llama ok off"
        self._send_sse([
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ])

    def handle_compacttest(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer test-key":
            self.server.failures.append(f"compacttest auth {self.headers.get('Authorization')!r}")
        messages = body.get("messages", [])
        system_text = ""
        for msg in messages:
            if isinstance(msg, dict) and msg.get("role") == "system":
                system_text = content_text(msg.get("content"))
                break
        last_user = ""
        for msg in reversed(messages):
            if isinstance(msg, dict) and msg.get("role") == "user":
                last_user = content_text(msg.get("content"))
                break
        is_summary = "context summarization assistant" in system_text or "<conversation>" in last_user
        if is_summary:
            self.server.compact_summary_requests += 1
            self.server.compact_summary_prompts.append(last_user)
            self.server.compact_summary_systems.append(system_text)
            self.server.compact_summary_tools.append("tools" in body)
            if self.server.compact_overflow_pending:
                self.server.compact_overflow_pending = False
                self.server.compact_overflow_ready = True
            reply = "## Goal\nLLM SUMMARY\n\n## Critical Context\n- marker-123"
            events = [
                "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
                "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}], "usage": {"prompt_tokens": 30, "completion_tokens": 5, "total_tokens": 35}}) + "\n\n",
                "data: [DONE]\n\n",
            ]
            self._write_sse_events(events)
            return
        if "OVERFLOW_TRIGGER" in last_user:
            self.server.compact_overflow_requests += 1
            self.server.compact_overflow_pending = True
            payload = json.dumps({"error": {"message": "prompt is too long: 300 tokens > 100 maximum"}}, separators=(",", ":")).encode("utf-8")
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True
            return
        if self.server.compact_overflow_ready:
            self.server.compact_overflow_ready = False
            self._write_sse_events([
                "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "overflow recovered"}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
                "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
                "data: [DONE]\n\n",
            ])
            return
        self._write_sse_events([
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "pong"}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ])

    def handle_compactfail(self, body: dict[str, Any]) -> None:
        messages = body.get("messages", [])
        system_text = ""
        for msg in messages:
            if isinstance(msg, dict) and msg.get("role") == "system":
                system_text = content_text(msg.get("content"))
                break
        if "context summarization assistant" in system_text:
            payload = json.dumps({"error": {"message": "summary exploded"}}, separators=(",", ":")).encode("utf-8")
            self.send_response(500)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True
            return
        reply = "pong"
        last_user = ""
        for msg in reversed(messages):
            if isinstance(msg, dict) and msg.get("role") == "user":
                last_user = content_text(msg.get("content"))
                break
        if "P03_MSG" in last_user:
            reply = "MSG_ORIG"
        elif "BOUNDARY_NOTE" in last_user:
            reply = "TURN_SECOND"
        elif "P03_TURN" in last_user:
            reply = "TURN_FIRST"
        if "ORDER_BASE" in last_user:
            # Give the pipelined steer command time to be handled before the
            # first turn ends, so the second request deterministically carries it.
            time.sleep(0.25)
        self._write_sse_events([
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ])

    def handle_compactslow(self, body: dict[str, Any]) -> None:
        messages = body.get("messages", [])
        system_text = ""
        for msg in messages:
            if isinstance(msg, dict) and msg.get("role") == "system":
                system_text = content_text(msg.get("content"))
                break
        if "context summarization assistant" in system_text:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(b": waiting\n\n")
            self.wfile.flush()
            time.sleep(1.5)
            try:
                self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {"content": "SLOW SUMMARY"}, "finish_reason": "stop"}]}))
                self.wfile.write(b"data: [DONE]\n\n")
                self.wfile.flush()
            except Exception:
                pass
            self.close_connection = True
            return
        self._write_sse_events([
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "pong"}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ])

    def handle_compactretry(self, body: dict[str, Any]) -> None:
        messages = body.get("messages", [])
        system_text = ""
        for msg in messages:
            if isinstance(msg, dict) and msg.get("role") == "system":
                system_text = content_text(msg.get("content"))
                break
        if "context summarization assistant" in system_text:
            count = getattr(self.server, "compact_retry_count", 0) + 1
            self.server.compact_retry_count = count
            if count == 1:
                payload = json.dumps({"error": {"message": "HTTP 500 temporary failure"}}, separators=(",", ":")).encode("utf-8")
                self.send_response(500)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(payload)
                self.wfile.flush()
                self.close_connection = True
                return
            self._write_sse_events([
                "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "RETRY SUMMARY"}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
                "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
                "data: [DONE]\n\n",
            ])
            return
        self._write_sse_events([
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "pong"}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ])

    def _write_sse_events(self, events: list[str]) -> None:
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        for event in events:
            self.wfile.write(event.encode("utf-8"))
        self.wfile.flush()
        self.close_connection = True

    def handle_retry_chat(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer test-key":
            self.server.failures.append(f"retry chat auth {self.headers.get('Authorization')!r}")

        def send_status_json(status: int, message: str) -> None:
            payload = json.dumps({"error": {"message": message}}, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        def send_reply(text: str) -> None:
            payload = b"".join([
                sse_chunk({"id": "retry-ok-1",
                           "choices": [{"index": 0, "delta": {"content": text}, "finish_reason": None}]}),
                sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}),
                b"data: [DONE]\n\n",
            ])
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        messages = body.get("messages", [])
        last_user = ""
        for index in range(len(messages) - 1, -1, -1):
            message = messages[index]
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = content_text(message.get("content"))
                break
        with self.server.request_lock:
            count = self.server.retry_calls.get(last_user, 0) + 1
            self.server.retry_calls[last_user] = count
        if "RETRY_OK" in last_user or "RETRY_ONE" in last_user or "RETRY_CONTEXT" in last_user:
            if count <= 2:
                send_status_json(503, "503 overloaded")
                return
            send_reply("retry ok")
            return
        if "RETRY_EXHAUST" in last_user or "RETRY_ABORT" in last_user or "RETRY_DISABLED" in last_user:
            send_status_json(503, "503 overloaded")
            return
        if "RETRY_NONRETRY" in last_user:
            send_status_json(400, "invalid model")
            return
        send_status_json(500, "unknown retry test")

    def _oauth_send_json(self, obj: dict[str, Any], status: int = 200) -> None:
        payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def _oauth_form(self, raw: bytes) -> dict[str, str]:
        from urllib.parse import parse_qs
        return {k: v[-1] for k, v in parse_qs(raw.decode("utf-8"), keep_blank_values=True).items()}

    def handle_openrouter_oauth(self, raw: bytes) -> None:
        if self.path != "/oauth/openrouter/token":
            self._oauth_send_json({"error": "not_found"}, 404)
            return
        try:
            body = json.loads(raw.decode("utf-8"))
        except Exception:
            body = {}
        if (body.get("code") not in ("or-code", "or-callback-code") or
                not body.get("code_verifier") or
                body.get("code_challenge_method") != "S256"):
            self.server.failures.append(f"openrouter exchange body {body!r}")
            self._oauth_send_json({"error": "invalid_request"}, 400)
            return
        self._oauth_send_json({"key": "or-key-" + str(body.get("code"))})

    def handle_kimi_oauth(self, raw: bytes) -> None:
        form = self._oauth_form(raw)
        if (self.path == "/oauth/kimi/api/oauth/device_authorization" and
                form.get("client_id") == "17e5f671-d194-4dfb-9706-5516cb48c098"):
            self._oauth_send_json({
                "device_code": "kimi-device",
                "user_code": "KIMI-CODE",
                "verification_uri": f"http://127.0.0.1:{self.server.server_port}/oauth/kimi/verify",
                "verification_uri_complete": f"http://127.0.0.1:{self.server.server_port}/oauth/kimi/verify?code=KIMI-CODE",
                "interval": 1,
                "expires_in": 60,
            })
            return
        if self.path == "/oauth/kimi/api/oauth/token":
            if form.get("grant_type") == "urn:ietf:params:oauth:grant-type:device_code":
                if form.get("client_id") != "17e5f671-d194-4dfb-9706-5516cb48c098" or form.get("device_code") != "kimi-device":
                    self.server.failures.append(f"kimi device token form {form!r}")
                self.server.kimi_poll_calls += 1
                if self.server.kimi_poll_calls == 1:
                    self._oauth_send_json({"error": "authorization_pending"}, 400)
                else:
                    self._oauth_send_json({
                        "access_token": "kimi-access-1",
                        "refresh_token": "kimi-refresh-1",
                        "expires_in": 3600,
                    })
                return
            if form.get("grant_type") == "refresh_token":
                if form.get("client_id") != "17e5f671-d194-4dfb-9706-5516cb48c098" or form.get("refresh_token") != "kimi-refresh-1":
                    self.server.failures.append(f"kimi refresh form {form!r}")
                self.server.kimi_refresh_calls += 1
                if self.server.kimi_refresh_fail_once and self.server.kimi_refresh_calls == 1:
                    self._oauth_send_json({"error": "server_error"}, 500)
                    return
                self._oauth_send_json({
                    "access_token": "kimi-access-refresh-" + str(self.server.kimi_refresh_calls),
                    "refresh_token": "kimi-refresh-2",
                    "expires_in": 7200,
                })
                return
        self._oauth_send_json({"error": "not_found"}, 404)

    def handle_meta_oauth(self, raw: bytes) -> None:
        form = self._oauth_form(raw)
        if (self.path == "/oauth/meta/device/authorization/" and
                form.get("client_id") == "1031625952748946"):
            self._oauth_send_json({
                "device_code": "meta-device",
                "user_code": "META-CODE",
                "verification_uri": f"http://127.0.0.1:{self.server.server_port}/oauth/meta/verify",
                "verification_uri_complete": f"http://127.0.0.1:{self.server.server_port}/oauth/meta/verify?code=META-CODE",
                "interval": 1,
                "expires_in": 60,
            })
            return
        if self.path == "/oauth/meta/device/token/":
            if (form.get("grant_type") != "urn:ietf:params:oauth:grant-type:device_code" or
                    form.get("device_code") != "meta-device" or
                    form.get("client_id") != "1031625952748946"):
                self.server.failures.append(f"meta device token form {form!r}")
            self.server.meta_poll_calls += 1
            if self.server.meta_poll_calls == 1:
                self._oauth_send_json({"error": "authorization_pending"}, 400)
            else:
                self._oauth_send_json({"access_token": "meta-identity-1"})
            return
        if self.path == "/oauth/meta/key":
            self.server.meta_key_calls += 1
            if (self.headers.get("x-api-version") != "1.0.0" or
                    self.headers.get("Content-Type") != "application/json" or
                    raw != b"{}"):
                self.server.failures.append(
                    f"meta key request headers={dict(self.headers)!r} raw={raw!r}")
            auth = self.headers.get("Authorization", "")
            identity = auth[len("Bearer "):] if auth.startswith("Bearer ") else ""
            if identity == "meta-identity-1":
                self._oauth_send_json({"api_key": "meta-api-1"})
            elif identity == "meta-identity-2":
                self._oauth_send_json({"api_key": "meta-api-2"})
            elif identity == "meta-bad":
                self._oauth_send_json({"error": "invalid_token", "error_description": "identity expired"}, 401)
            elif identity == "meta-setup":
                self._oauth_send_json({
                    "action_url": f"http://127.0.0.1:{self.server.server_port}/oauth/meta/setup",
                })
            else:
                self._oauth_send_json({"error": "unexpected_identity"}, 400)
            return
        self._oauth_send_json({"error": "not_found"}, 404)

    def handle_xai_oauth(self, raw: bytes) -> None:
        form = self._oauth_form(raw)
        if self.path == "/oauth/xai/device/code":
            if (form.get("client_id") != "b1a00492-073a-47ea-816f-4c329264a828" or
                    form.get("scope") != "openid profile email offline_access grok-cli:access api:access" or
                    form.get("referrer") != "pi"):
                self.server.failures.append(f"xai device code form {form!r}")
            verification = "http://accounts.x.ai/device" if self.server.xai_untrusted else "https://accounts.x.ai/device"
            self._oauth_send_json({
                "device_code": "xai-device",
                "user_code": "XAI-CODE",
                "verification_uri": verification,
                "verification_uri_complete": verification + "?code=XAI-CODE",
                "interval": 1,
                "expires_in": 120,
            })
            return
        if self.path == "/oauth/xai/token":
            if form.get("grant_type") == "urn:ietf:params:oauth:grant-type:device_code":
                if form.get("client_id") != "b1a00492-073a-47ea-816f-4c329264a828" or form.get("device_code") != "xai-device":
                    self.server.failures.append(f"xai device token form {form!r}")
                self.server.xai_poll_calls += 1
                if self.server.xai_poll_calls == 1:
                    self._oauth_send_json({"error": "authorization_pending"}, 400)
                else:
                    self._oauth_send_json({
                        "access_token": "xai-access-1",
                        "refresh_token": "xai-refresh-1",
                        "expires_in": 3600,
                    })
                return
            if form.get("grant_type") == "refresh_token":
                if form.get("client_id") != "b1a00492-073a-47ea-816f-4c329264a828" or form.get("refresh_token") != "xai-refresh-1":
                    self.server.failures.append(f"xai refresh form {form!r}")
                self._oauth_send_json({"access_token": "xai-access-refreshed"})
                return
        self._oauth_send_json({"error": "not_found"}, 404)

    def handle_radius_oauth_post(self, raw: bytes) -> None:
        form = self._oauth_form(raw)
        base = f"http://127.0.0.1:{self.server.server_port}"
        if self.path == "/v1/oauth/device":
            if form.get("client_id") != "pi-gateway" or form.get("scope") != "gateway offline_access":
                self.server.failures.append(f"radius device form {form!r}")
            self._oauth_send_json({
                "device_code": "radius-device",
                "user_code": "RADIUS-CODE",
                "verification_uri": base + "/radius/verify",
                "verification_uri_complete": base + "/radius/verify?code=RADIUS-CODE",
                "interval": 1,
                "expires_in": 60,
            })
            return
        if self.path == "/v1/oauth/token":
            grant = form.get("grant_type")
            if grant == "authorization_code":
                if (form.get("client_id") != "pi-gateway" or form.get("code") != "radius-code" or
                        not form.get("redirect_uri", "").startswith("http://127.0.0.1:") or
                        not form.get("code_verifier")):
                    self.server.failures.append(f"radius browser token form {form!r}")
                self._oauth_send_json({
                    "access_token": "radius-access-browser",
                    "refresh_token": "radius-refresh-browser",
                    "expires_in": 3600,
                    "scope": "gateway offline_access",
                })
                return
            if grant == "urn:ietf:params:oauth:grant-type:device_code":
                if form.get("client_id") != "pi-gateway" or form.get("device_code") != "radius-device":
                    self.server.failures.append(f"radius device token form {form!r}")
                self.server.radius_poll_calls += 1
                if self.server.radius_poll_calls == 1:
                    self._oauth_send_json({"error": "authorization_pending"}, 400)
                else:
                    self._oauth_send_json({
                        "access_token": "radius-access-device",
                        "refresh_token": "radius-refresh-device",
                        "expires_in": 3600,
                        "scope": "gateway offline_access",
                    })
                return
            if grant == "refresh_token":
                if form.get("client_id") != "pi-gateway" or form.get("refresh_token") not in ("radius-refresh-browser", "radius-refresh-1"):
                    self.server.failures.append(f"radius refresh form {form!r}")
                self.server.radius_refresh_calls += 1
                self._oauth_send_json({
                    "access_token": "radius-access-refresh-" + str(self.server.radius_refresh_calls),
                    "refresh_token": "radius-refresh-" + str(self.server.radius_refresh_calls),
                    "expires_in": 7200,
                    "scope": "gateway offline_access",
                })
                return
        self._oauth_send_json({"error": "not_found"}, 404)

    def handle_google_oauth(self, raw: bytes) -> None:
        import base64
        import hashlib
        from urllib.parse import parse_qs

        def send_json(obj: dict[str, Any], status: int = 200,
                      extra_headers: dict[str, str] | None = None) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            for key, value in (extra_headers or {}).items():
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        def b64url_decode(text: str) -> bytes:
            padded = text + "=" * (-len(text) % 4)
            return base64.urlsafe_b64decode(padded.encode("ascii"))

        def b64url_encode(data: bytes) -> str:
            return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")

        P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
        A = P - 3
        B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
        N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
        G = (0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
             0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5)

        def point_add(p1, p2):
            if p1 is None:
                return p2
            if p2 is None:
                return p1
            x1, y1 = p1
            x2, y2 = p2
            if x1 == x2 and (y1 + y2) % P == 0:
                return None
            if p1 == p2:
                lam = (3 * x1 * x1 + A) * pow(2 * y1, -1, P) % P
            else:
                lam = (y2 - y1) * pow(x2 - x1, -1, P) % P
            x3 = (lam * lam - x1 - x2) % P
            y3 = (lam * (x1 - x3) - y1) % P
            return (x3, y3)

        def point_mul(k, point):
            result = None
            addend = point
            while k:
                if k & 1:
                    result = point_add(result, addend)
                addend = point_add(addend, addend)
                k >>= 1
            return result

        def verify_es256(x: int, y: int, message: bytes, signature: bytes) -> bool:
            if not (0 <= x < P and 0 <= y < P):
                return False
            if (y * y - (x * x * x + A * x + B)) % P != 0:
                return False
            if len(signature) != 64:
                return False
            r = int.from_bytes(signature[:32], "big")
            s = int.from_bytes(signature[32:], "big")
            if not (1 <= r < N and 1 <= s < N):
                return False
            z = int.from_bytes(hashlib.sha256(message).digest(), "big")
            w = pow(s, -1, N)
            u1 = z * w % N
            u2 = r * w % N
            point = point_add(point_mul(u1, G), point_mul(u2, (x, y)))
            return point is not None and point[0] % N == r

        def verify_dpop(expected_htu: str) -> tuple[bool, dict[str, Any]]:
            proof = self.headers.get("DPoP", "")
            parts = proof.split(".")
            if len(parts) != 3:
                self.server.failures.append(f"google DPoP malformed {proof!r}")
                return False, {}
            try:
                header = json.loads(b64url_decode(parts[0]))
                payload = json.loads(b64url_decode(parts[1]))
                signature = b64url_decode(parts[2])
            except Exception as error:  # noqa: BLE001
                self.server.failures.append(f"google DPoP decode error {error}")
                return False, {}
            if header.get("typ") != "dpop+jwt" or header.get("alg") != "ES256":
                self.server.failures.append(f"google DPoP header {header!r}")
                return False, {}
            jwk = header.get("jwk", {})
            if jwk.get("kty") != "EC" or jwk.get("crv") != "P-256" or "d" in jwk:
                self.server.failures.append(f"google DPoP jwk {jwk!r}")
                return False, {}
            try:
                x = int.from_bytes(b64url_decode(jwk["x"]), "big")
                y = int.from_bytes(b64url_decode(jwk["y"]), "big")
            except Exception as error:  # noqa: BLE001
                self.server.failures.append(f"google DPoP jwk decode error {error}")
                return False, {}
            signing_input = (parts[0] + "." + parts[1]).encode("ascii")
            if not verify_es256(x, y, signing_input, signature):
                self.server.failures.append("google DPoP signature failed verification")
                return False, {}
            if payload.get("htm") != "POST" or payload.get("htu") != expected_htu:
                self.server.failures.append(f"google DPoP htm/htu {payload!r}")
                return False, {}
            if not isinstance(payload.get("iat"), int) or not payload.get("jti"):
                self.server.failures.append(f"google DPoP iat/jti {payload!r}")
                return False, {}
            return True, payload

        if self.path != "/oauth/google/token":
            send_json({"error": "not_found"}, status=404)
            return
        form = {k: v[-1] for k, v in parse_qs(raw.decode("utf-8"), keep_blank_values=True).items()}
        if form.get("client_id") != "test-google-client" or form.get("client_secret") != "test-google-secret":
            self.server.failures.append(f"google token client {form!r}")
        token_url = f"http://127.0.0.1:{self.server.server_port}/oauth/google/token"
        grant = form.get("grant_type")
        if grant == "authorization_code":
            ok, payload = verify_dpop(token_url)
            code = form.get("code", "")
            if code != "google-code":
                self.server.failures.append(f"google token code {code!r}")
            expected_jti = b64url_encode(hashlib.sha256(code.encode()).digest())
            if ok and (payload.get("jti") != expected_jti or "nonce" in payload):
                self.server.failures.append(f"google auth DPoP claims {payload!r}")
            if not form.get("code_verifier"):
                self.server.failures.append("google token missing code_verifier")
            redirect = form.get("redirect_uri", "")
            if not (redirect.startswith("http://127.0.0.1:") and redirect.endswith("/oauth2callback")):
                self.server.failures.append(f"google redirect_uri {redirect!r}")
            nonce = getattr(self.server, "google_expected_nonce", "")
            now = int(time.time())
            header = b64url_encode(json.dumps({"alg": "none"}).encode())
            claims = b64url_encode(json.dumps({
                "iss": "https://accounts.google.com",
                "aud": "test-google-client",
                "nonce": nonce,
                "exp": now + 3600,
            }).encode())
            send_json({
                "access_token": "google-access-1",
                "refresh_token": "google-refresh-1",
                "expires_in": 3600,
                "scope": "openid email profile https://www.googleapis.com/auth/generative-language.peruserquota",
                "id_token": header + "." + claims + ".sig",
            })
            return
        if grant == "refresh_token":
            if form.get("refresh_token") != "google-refresh-1":
                self.server.failures.append(f"google refresh token {form.get('refresh_token')!r}")
            self.server.google_refresh_attempts += 1
            attempt = self.server.google_refresh_attempts
            ok, payload = verify_dpop(token_url)
            if attempt == 1:
                if ok and "nonce" in payload:
                    self.server.failures.append(f"google refresh first proof had nonce {payload!r}")
                send_json({"error": "use_dpop_nonce"}, status=400,
                          extra_headers={"DPoP-Nonce": "nonce-1"})
                return
            if attempt == 2:
                if ok and payload.get("nonce") != "nonce-1":
                    self.server.failures.append(f"google refresh second proof nonce {payload!r}")
                send_json({"error": "invalid_dpop_proof"}, status=400,
                          extra_headers={"Date": "Wed, 25 Nov 2026 12:00:00 GMT"})
                return
            if ok and payload.get("nonce") != "nonce-1":
                self.server.failures.append(f"google refresh third proof nonce {payload!r}")
            if ok and payload.get("iat") != 1795608000:
                self.server.failures.append(f"google refresh third proof iat {payload!r}")
            send_json({
                "access_token": "google-access-2",
                "expires_in": 3599,
                "scope": "openid email profile https://www.googleapis.com/auth/generative-language.peruserquota",
            }, extra_headers={"DPoP-Nonce": "nonce-2"})
            return
        send_json({"error": "invalid_request"}, status=400)

    def handle_anthropic_oauth(self, raw: bytes) -> None:
        from urllib.parse import parse_qs, urlparse

        def send_json(obj: dict[str, Any], status: int = 200) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        try:
            body = json.loads(raw.decode("utf-8"))
        except Exception:  # noqa: BLE001
            body = {}
        if self.path != "/oauth/anthropic/token":
            send_json({"error": "not_found"}, status=404)
            return
        client_id = "9d1c250a-e61b-44d9-88ed-5944d1962f5e"
        if body.get("client_id") != client_id:
            self.server.failures.append(f"anthropic token client {body!r}")
        grant = body.get("grant_type")
        if grant == "authorization_code":
            code = str(body.get("code", ""))
            state = str(body.get("state", ""))
            verifier = str(body.get("code_verifier", ""))
            redirect = str(body.get("redirect_uri", ""))
            if not state or state != verifier:
                self.server.failures.append(f"anthropic token state/verifier {body!r}")
            parsed = urlparse(redirect)
            if code == "copy-code":
                if redirect != "https://platform.claude.com/oauth/code/callback":
                    self.server.failures.append(f"anthropic copy redirect {redirect!r}")
            elif code == "callback-code":
                if parsed.hostname != "localhost" or parsed.path != "/callback":
                    self.server.failures.append(f"anthropic callback redirect {redirect!r}")
                if not parsed.port:
                    self.server.failures.append(f"anthropic callback port {redirect!r}")
            else:
                self.server.failures.append(f"anthropic unknown code {code!r}")
            suffix = code.replace("-", "_")
            send_json({
                "access_token": "access-" + suffix,
                "refresh_token": "refresh-" + suffix,
                "expires_in": 3600,
            })
            return
        if grant == "refresh_token":
            if "scope" in body:
                self.server.failures.append(f"anthropic refresh should omit scope: {body!r}")
            if body.get("refresh_token") not in ("refresh-copy_code", "refresh-callback_code"):
                self.server.failures.append(f"anthropic refresh token {body!r}")
            send_json({
                "access_token": "access-refreshed",
                "refresh_token": "refresh-refreshed",
                "expires_in": 7200,
            })
            return
        send_json({"error": "invalid_request"}, status=400)

    def handle_github_oauth_post(self, raw: bytes) -> None:
        from urllib.parse import parse_qs

        def send_json(obj: dict[str, Any], status: int = 200) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        if self.path == "/oauth/github/device/code":
            form = {k: v[-1] for k, v in parse_qs(raw.decode("utf-8"), keep_blank_values=True).items()}
            if form.get("client_id") != "Iv1.b507a08c87ecfe98" or form.get("scope") != "read:user":
                self.server.failures.append(f"github device code form {form!r}")
            if self.headers.get("User-Agent") != "GitHubCopilotChat/0.35.0":
                self.server.failures.append(f"github device UA {self.headers.get('User-Agent')!r}")
            send_json({
                "device_code": "gh-device-code",
                "user_code": "ABCD-EFGH",
                "verification_uri": f"http://127.0.0.1:{self.server.server_port}/oauth/github/verify",
                "interval": 1,
                "expires_in": 900,
            })
            return
        if self.path == "/oauth/github/access_token":
            form = {k: v[-1] for k, v in parse_qs(raw.decode("utf-8"), keep_blank_values=True).items()}
            if form.get("client_id") != "Iv1.b507a08c87ecfe98" or form.get("device_code") != "gh-device-code" or form.get("grant_type") != "urn:ietf:params:oauth:grant-type:device_code":
                self.server.failures.append(f"github access token form {form!r}")
            send_json({"access_token": "ghu_refresh_token"})
            return
        if self.path.startswith("/oauth/github/models/") and self.path.endswith("/policy"):
            model_id = self.path[len("/oauth/github/models/"):-len("/policy")]
            body = json.loads(raw.decode("utf-8"))
            if body.get("state") != "enabled":
                self.server.failures.append(f"github policy body {body!r}")
            auth = self.headers.get("Authorization", "")
            if not auth.startswith("Bearer tid=test;"):
                self.server.failures.append(f"github policy auth {auth!r}")
            if (self.headers.get("openai-intent") != "chat-policy" or
                    self.headers.get("x-interaction-type") != "chat-policy"):
                self.server.failures.append("github policy intent headers missing")
            self.server.github_policy_enabled.append(model_id)
            send_json({})
            return
        send_json({"error": "not_found"}, status=404)

    def handle_github_oauth_get(self) -> None:
        def send_json(obj: dict[str, Any], status: int = 200) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        copilot_token = "tid=test;exp=9999999999;proxy-ep=proxy.individual.githubcopilot.com;"
        if self.path == "/oauth/github/copilot_token":
            if self.headers.get("Authorization") != "Bearer ghu_refresh_token":
                self.server.failures.append(f"github copilot token auth {self.headers.get('Authorization')!r}")
            for name, value in (
                ("User-Agent", "GitHubCopilotChat/0.35.0"),
                ("Editor-Version", "vscode/1.107.0"),
                ("Editor-Plugin-Version", "copilot-chat/0.35.0"),
                ("Copilot-Integration-Id", "vscode-chat"),
            ):
                if self.headers.get(name) != value:
                    self.server.failures.append(f"github copilot header {name}={self.headers.get(name)!r}")
            self.server.github_copilot_token_calls += 1
            send_json({"token": copilot_token, "expires_at": 9999999999})
            return
        if self.path == "/oauth/github/models":
            if self.headers.get("Authorization") != "Bearer " + copilot_token:
                self.server.failures.append(f"github models auth {self.headers.get('Authorization')!r}")
            if self.headers.get("X-GitHub-Api-Version") != "2026-06-01":
                self.server.failures.append(f"github models api version {self.headers.get('X-GitHub-Api-Version')!r}")
            self.server.github_models_calls += 1
            send_json({
                "data": [
                    {
                        "id": "gpt-4.1",
                        "model_picker_enabled": True,
                        "policy": {"state": "enabled"},
                        "capabilities": {"type": "chat", "supports": {"tool_calls": True}},
                    },
                    {
                        "id": "claude-sonnet-4.6",
                        "model_picker_enabled": True,
                        "policy": {"state": "unconfigured"},
                        "capabilities": {"type": "chat", "supports": {"tool_calls": True}},
                    },
                    {
                        "id": "gpt-6-luna-decisions",
                        "model_picker_enabled": False,
                        "capabilities": {"type": "decisions", "supports": {}},
                    },
                    {
                        "id": "disabled-model",
                        "model_picker_enabled": True,
                        "policy": {"state": "disabled"},
                        "capabilities": {"type": "chat", "supports": {"tool_calls": True}},
                    },
                    {
                        "id": "no-tools",
                        "model_picker_enabled": True,
                        "policy": {"state": "enabled"},
                        "capabilities": {"type": "chat", "supports": {"tool_calls": False}},
                    },
                ]
            })
            return
        send_json({"error": "not_found"}, status=404)

    def handle_openai_oauth(self, raw: bytes) -> None:
        from urllib.parse import parse_qs, urlparse

        def send_json(obj: dict[str, Any], status: int = 200) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        def make_jwt(account_id: str) -> str:
            import base64
            header = base64.urlsafe_b64encode(json.dumps({"alg": "none"}).encode()).rstrip(b"=")
            payload = base64.urlsafe_b64encode(json.dumps({
                "https://api.openai.com/auth": {"chatgpt_account_id": account_id}
            }).encode()).rstrip(b"=")
            return header.decode() + "." + payload.decode() + ".signature"

        path = self.path
        if path in ("/oauth/openai/token", "/oauth/openai/codex/token"):
            form = {k: v[-1] for k, v in parse_qs(raw.decode("utf-8"), keep_blank_values=True).items()}
            if path == "/oauth/openai/token":
                if form.get("grant_type") == "authorization_code":
                    expected_client = "oaiapp_issued" if form.get("code") == "code-123" else "manual-client"
                    if form.get("client_id") != expected_client:
                        self.server.failures.append(f"openai token client_id {form.get('client_id')!r}")
                    if form.get("code") not in ("code-123", "manual-code"):
                        self.server.failures.append(f"openai token code {form.get('code')!r}")
                    if not form.get("code_verifier"):
                        self.server.failures.append("openai token missing code_verifier")
                    if not str(form.get("redirect_uri", "")).startswith("http://127.0.0.1:"):
                        self.server.failures.append(f"openai token redirect_uri {form.get('redirect_uri')!r}")
                    if form.get("resource") != "https://api.openai.com/v1":
                        self.server.failures.append(f"openai token resource {form.get('resource')!r}")
                    suffix = "1" if form.get("code") == "code-123" else "manual"
                    send_json({
                        "access_token": "access-" + suffix,
                        "refresh_token": "refresh-" + suffix,
                        "expires_in": 3600,
                        "id_token": "id-token",
                        "scope": "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct",
                    })
                    return
                if form.get("grant_type") == "refresh_token":
                    if form.get("client_id") != "oaiapp_issued" or form.get("refresh_token") != "refresh-1":
                        self.server.failures.append(f"openai refresh form {form!r}")
                    if form.get("resource") != "https://api.openai.com/v1":
                        self.server.failures.append(f"openai refresh resource {form.get('resource')!r}")
                    send_json({
                        "access_token": "access-2",
                        "refresh_token": "refresh-2",
                        "expires_in": 7200,
                        "scope": "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct",
                    })
                    return
                send_json({"error": "invalid_request", "error_description": "bad form"}, status=400)
                return
            # Codex token endpoint
            if form.get("grant_type") == "authorization_code":
                if form.get("client_id") != "app_EMoamEEZ73f0CkXaXp7hrann":
                    self.server.failures.append(f"codex token client {form.get('client_id')!r}")
                if form.get("code") == "device-code":
                    if form.get("redirect_uri") != "https://auth.openai.com/deviceauth/callback":
                        self.server.failures.append(f"codex device redirect {form.get('redirect_uri')!r}")
                    if form.get("code_verifier") != "device-verifier":
                        self.server.failures.append(f"codex device verifier {form.get('code_verifier')!r}")
                    account, refresh = "acct-device", "refresh-device"
                elif form.get("code") == "browser-code":
                    redirect = str(form.get("redirect_uri", ""))
                    parsed = urlparse(redirect)
                    if parsed.hostname != "localhost" or parsed.path != "/auth/callback":
                        self.server.failures.append(f"codex browser redirect {redirect!r}")
                    if not form.get("code_verifier"):
                        self.server.failures.append("codex browser missing verifier")
                    account, refresh = "acct-browser", "refresh-browser"
                else:
                    self.server.failures.append(f"codex unknown code {form.get('code')!r}")
                    account, refresh = "acct-unknown", "refresh-unknown"
                send_json({
                    "access_token": make_jwt(account),
                    "refresh_token": refresh,
                    "expires_in": 3600,
                })
                return
            if form.get("grant_type") == "refresh_token":
                if form.get("client_id") != "app_EMoamEEZ73f0CkXaXp7hrann":
                    self.server.failures.append(f"codex refresh client {form.get('client_id')!r}")
                if form.get("refresh_token") not in ("refresh-device", "refresh-browser"):
                    self.server.failures.append(f"codex refresh token {form.get('refresh_token')!r}")
                send_json({
                    "access_token": make_jwt("acct-refreshed"),
                    "refresh_token": "refresh-new",
                    "expires_in": 7200,
                })
                return
            send_json({"error": "invalid_request"}, status=400)
            return
        if path == "/oauth/openai/codex/device/usercode":
            body = json.loads(raw.decode("utf-8"))
            if body.get("client_id") != "app_EMoamEEZ73f0CkXaXp7hrann":
                self.server.failures.append(f"codex device usercode client {body!r}")
            send_json({"device_auth_id": "dev-1", "user_code": "ABCD-1234", "interval": "0"})
            return
        if path == "/oauth/openai/codex/device/token":
            body = json.loads(raw.decode("utf-8"))
            if body.get("device_auth_id") != "dev-1" or body.get("user_code") != "ABCD-1234":
                self.server.failures.append(f"codex device token body {body!r}")
            send_json({
                "authorization_code": "device-code",
                "code_verifier": "device-verifier",
            })
            return
        self.send_response(404)
        self.end_headers()

    def handle_cloudflare(self, body: dict[str, Any]) -> None:
        def emit_text(text: str) -> None:
            payload = b"".join([
                sse_chunk({"id": "cf-1", "choices": [{"index": 0, "delta": {"content": text}, "finish_reason": None}]}),
                sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}),
                b"data: [DONE]\n\n",
            ])
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        gateway_path = self.path == "/cf/v1/acct-123/gw-456/compat/chat/completions"
        workers_path = self.path == "/cf/v1/accounts/acct-789/ai/v1/chat/completions"
        if gateway_path:
            if self.headers.get("cf-aig-authorization") != "Bearer cf-gateway-key":
                self.server.failures.append(
                    f"cf gateway auth {self.headers.get('cf-aig-authorization')!r}")
            if self.headers.get("Authorization") is not None:
                self.server.failures.append("cf gateway must not send Authorization")
            if self.headers.get("x-api-key") is not None:
                self.server.failures.append("cf gateway must not send x-api-key")
            session_id = self.headers.get("session_id")
            if not session_id or self.headers.get("x-client-request-id") != session_id or \
                    self.headers.get("x-session-affinity") != session_id:
                self.server.failures.append(
                    f"cf gateway session headers {dict(self.headers)!r}")
            if body.get("model") != "workers-ai/@cf/zai-org/glm-5.3":
                self.server.failures.append(f"cf gateway model {body.get('model')!r}")
            if "max_tokens" not in body or "max_completion_tokens" in body:
                self.server.failures.append(f"cf gateway max tokens fields {body!r}")
            if "reasoning_effort" in body:
                self.server.failures.append("cf gateway should omit reasoning_effort")
            messages = body.get("messages", [])
            if not messages or messages[0].get("role") != "system":
                self.server.failures.append(f"cf gateway messages {messages!r}")
            emit_text("cf gateway ok")
            return
        if workers_path:
            if self.headers.get("Authorization") != "Bearer cf-workers-key":
                self.server.failures.append(
                    f"cf workers auth {self.headers.get('Authorization')!r}")
            if self.headers.get("cf-aig-authorization") is not None:
                self.server.failures.append("cf workers must not send cf-aig-authorization")
            if not self.headers.get("x-session-affinity"):
                self.server.failures.append("cf workers missing x-session-affinity")
            if body.get("model") != "@cf/zai-org/glm-5.3":
                self.server.failures.append(f"cf workers model {body.get('model')!r}")
            if "max_completion_tokens" not in body or "max_tokens" in body:
                self.server.failures.append(f"cf workers max tokens fields {body!r}")
            messages = body.get("messages", [])
            if not messages or messages[0].get("role") != "system":
                self.server.failures.append(f"cf workers messages {messages!r}")
            emit_text("cf workers ok")
            return
        self.server.failures.append(f"unexpected cloudflare path {self.path!r}")
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.end_headers()
        self.close_connection = True

    def handle_gcp_token(self, raw: str) -> None:
        import base64
        from urllib.parse import parse_qs

        form = {k: v[0] for k, v in parse_qs(raw, keep_blank_values=True).items()}
        if form.get("grant_type") == "refresh_token":
            if form.get("client_id") != "cid" or form.get("client_secret") != "csecret" or form.get("refresh_token") != "r1":
                self.server.failures.append(f"gcp token: bad authorized_user form {form!r}")
            payload = b'{"access_token":"adc-token","expires_in":3600,"token_type":"Bearer"}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.close_connection = True
            return
        if form.get("grant_type") == "urn:ietf:params:oauth:grant-type:jwt-bearer":
            assertion = form.get("assertion", "")
            parts = assertion.split(".")
            if len(parts) != 3:
                self.server.failures.append(f"gcp token: bad assertion {assertion!r}")
            else:
                def decode(segment: str) -> Any:
                    pad = "=" * (-len(segment) % 4)
                    return json.loads(base64.urlsafe_b64decode(segment + pad))
                header = decode(parts[0])
                claims = decode(parts[1])
                if header != {"alg": "RS256"}:
                    self.server.failures.append(f"gcp token: bad jwt header {header!r}")
                if claims.get("iss") != "bot@p.iam.gserviceaccount.com" or \
                        claims.get("scope") != "https://www.googleapis.com/auth/cloud-platform" or \
                        claims.get("aud") != f"http://127.0.0.1:{self.server.server_port}/gcp/token" or \
                        claims.get("exp", 0) - claims.get("iat", 0) != 3600:
                    self.server.failures.append(f"gcp token: bad jwt claims {claims!r}")
                if len(base64.urlsafe_b64decode(parts[2] + "=" * (-len(parts[2]) % 4))) != 256:
                    self.server.failures.append("gcp token: bad signature length")
            payload = b'{"access_token":"sa-token","expires_in":3600,"token_type":"Bearer"}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.close_connection = True
            return
        self.server.failures.append(f"gcp token: unexpected form {form!r}")
        self.send_response(400)
        self.send_header("Content-Length", "0")
        self.end_headers()
        self.close_connection = True

    def handle_vertex_adc(self, data: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer adc-token":
            self.server.failures.append(f"vertex adc: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("x-goog-api-key") is not None:
            self.server.failures.append("vertex adc: x-goog-api-key must not be sent")
        if self.headers.get("x-goog-user-project") != "billing-q":
            self.server.failures.append(f"vertex adc: bad quota {self.headers.get('x-goog-user-project')!r}")
        if "alt=sse" not in self.path:
            self.server.failures.append(f"vertex adc: missing alt=sse {self.path!r}")
        contents = data.get("contents")
        if not isinstance(contents, list) or not contents or \
                contents[0].get("parts", [{}])[0].get("text") != "hi":
            self.server.failures.append(f"vertex adc: contents {contents!r}")
        payload = b'data: {"responseId":"resp-vertex-adc","candidates":[{"content":{"parts":[{"text":"vertex adc ok"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":3,"candidatesTokenCount":2,"totalTokenCount":5}}\n\n'
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def handle_llama_chat(self, data: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer llama-key":
            self.server.failures.append(f"llama chat: bad auth {self.headers.get('Authorization')!r}")
        if data.get("stream") is not True:
            self.server.failures.append(f"llama chat: stream {data.get('stream')!r}")
        if data.get("model") != "qwen-effort":
            self.server.failures.append(f"llama chat: model {data.get('model')!r}")
        if data.get("max_tokens") != 8192:
            self.server.failures.append(f"llama chat: max_tokens {data.get('max_tokens')!r}")
        messages = data.get("messages", [])
        last = content_text(messages[-1].get("content")) if messages else ""
        kwargs = data.get("chat_template_kwargs")
        if "LLAMAHIGH" in last:
            expected = {"enable_thinking": True, "reasoning_effort": "high"}
            reply = "llama ok high"
        else:
            expected = {"enable_thinking": False, "reasoning_effort": "none"}
            reply = "llama ok off"
        if kwargs != expected:
            self.server.failures.append(f"llama chat: chat_template_kwargs {kwargs!r} != {expected!r}")
        payload = b"".join([
            sse_chunk({"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": None}]}),
            sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}),
            b"data: [DONE]\n\n",
        ])
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def handle_mcp_oauth_metadata(self, path: str) -> None:
        origin = f"http://{self.headers.get('Host', '127.0.0.1')}"
        resource_paths = {
            "/.well-known/oauth-protected-resource/mcp-oauth/mcp": "/mcp-oauth/mcp",
            "/.well-known/oauth-protected-resource/mcp-oauth-proactive/mcp": "/mcp-oauth-proactive/mcp",
            "/.well-known/oauth-protected-resource/mcp-oauth-cimd/mcp": "/mcp-oauth-cimd/mcp",
            "/.well-known/oauth-protected-resource/mcp-oauth-cimd-iss/mcp": "/mcp-oauth-cimd-iss/mcp",
            "/.well-known/oauth-protected-resource/mcp-oauth-nocimd/mcp": "/mcp-oauth-nocimd/mcp",
            "/.well-known/oauth-protected-resource/mcp-oauth-step/mcp": "/mcp-oauth-step/mcp",
        }
        if path in resource_paths:
            resource_path = resource_paths[path]
            payload = {
                "resource": origin + resource_path,
                "authorization_servers": [origin],
                "scopes_supported": ["read"] if resource_path == "/mcp-oauth-step/mcp" else ["mcp:tools"],
            }
        elif path in ("/.well-known/oauth-authorization-server", "/mcp-oauth-nocimd/metadata"):
            payload = {
                "issuer": origin,
                "authorization_endpoint": origin + "/mcp-oauth/authorize",
                "token_endpoint": origin + "/mcp-oauth/token",
                "registration_endpoint": origin + "/mcp-oauth/register",
                "response_types_supported": ["code"],
                "grant_types_supported": ["authorization_code", "refresh_token"],
                "token_endpoint_auth_methods_supported": ["none", "client_secret_post"],
                "code_challenge_methods_supported": ["S256"],
            }
        elif path in ("/mcp-oauth-cimd/metadata", "/mcp-oauth-cimd-iss/metadata"):
            payload = {
                "issuer": origin,
                "authorization_endpoint": origin + "/mcp-oauth/authorize",
                "token_endpoint": origin + "/mcp-oauth/token",
                "registration_endpoint": origin + "/mcp-oauth/register",
                "response_types_supported": ["code"],
                "grant_types_supported": ["authorization_code", "refresh_token"],
                "token_endpoint_auth_methods_supported": ["none"],
                "code_challenge_methods_supported": ["S256"],
                "client_id_metadata_document_supported": True,
            }
            if path.endswith("cimd-iss/metadata"):
                payload["authorization_response_iss_parameter_supported"] = True
        else:
            self.server.failures.append(f"mcp oauth metadata: unexpected path {path!r}")
            self.send_response(404)
            self.end_headers()
            return
        data = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.wfile.flush()
        self.close_connection = True

    def handle_mcp_oauth_post(self, raw: bytes, body: dict[str, Any]) -> None:
        from urllib.parse import parse_qs

        path = self.path.split("?", 1)[0]
        origin = f"http://{self.headers.get('Host', '127.0.0.1')}"

        def send_json(obj: dict[str, Any], status: int = 200,
                      extra_headers: dict[str, str] | None = None) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            for key, value in (extra_headers or {}).items():
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        def send_empty(status: int) -> None:
            self.send_response(status)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True

        if path == "/mcp-oauth/register":
            self.server.mcp_oauth_registrations += 1
            if body.get("client_name") != "pi-cpp":
                self.server.failures.append(f"mcp oauth register: client_name {body.get('client_name')!r}")
            redirects = body.get("redirect_uris", [])
            if not isinstance(redirects, list) or len(redirects) != 1 or not str(redirects[0]).startswith("http://127.0.0.1:") or not str(redirects[0]).endswith("/callback"):
                self.server.failures.append(f"mcp oauth register: redirect_uris {redirects!r}")
            if body.get("grant_types") != ["authorization_code", "refresh_token"]:
                self.server.failures.append(f"mcp oauth register: grant_types {body.get('grant_types')!r}")
            if body.get("response_types") != ["code"]:
                self.server.failures.append(f"mcp oauth register: response_types {body.get('response_types')!r}")
            if body.get("token_endpoint_auth_method") != "none":
                self.server.failures.append(f"mcp oauth register: auth method {body.get('token_endpoint_auth_method')!r}")
            send_json({"client_id": "mcp-client-id", "redirect_uris": redirects,
                       "token_endpoint_auth_method": "none"}, status=201)
            return
        if path == "/mcp-oauth/token":
            form = {k: v[0] for k, v in parse_qs(raw.decode("utf-8"), keep_blank_values=True).items()}
            with self.server.request_lock:
                self.server.mcp_oauth_token_forms.append(form)
            grant = form.get("grant_type")
            client_id = form.get("client_id")
            resource = form.get("resource", "")
            if grant == "authorization_code" and resource.endswith("/mcp-oauth-step/mcp"):
                if client_id != "mcp-client-id" or form.get("code") != "step-code":
                    self.server.failures.append(f"mcp step token: bad request {form!r}")
                    send_json({"error": "invalid_grant"}, status=400)
                    return
                if not str(form.get("redirect_uri", "")).startswith("http://127.0.0.1:") or "/callback" not in str(form.get("redirect_uri", "")):
                    self.server.failures.append(f"mcp step token: bad redirect {form!r}")
                    send_json({"error": "invalid_request"}, status=400)
                    return
                send_json({"access_token": "step-access-2", "refresh_token": "step-refresh-2",
                           "token_type": "Bearer", "expires_in": 3600})
                return
            if resource.endswith(("/mcp-oauth-cimd/mcp", "/mcp-oauth-cimd-iss/mcp")):
                if not str(client_id or "").startswith("https://pi.dev/oauth/"):
                    self.server.failures.append(f"mcp cimd token: bad client_id {client_id!r} form={form!r}")
                    send_json({"error": "invalid_client"}, status=400)
                    return
                if grant == "authorization_code":
                    if form.get("code") != "cimd-code":
                        self.server.failures.append(f"mcp cimd token: bad code {form.get('code')!r}")
                        send_json({"error": "invalid_grant"}, status=400)
                        return
                    redirect = str(form.get("redirect_uri", ""))
                    if not redirect.startswith("http://127.0.0.1:") or "/callback" not in redirect:
                        self.server.failures.append(f"mcp cimd token: bad redirect {redirect!r}")
                        send_json({"error": "invalid_request"}, status=400)
                        return
                    send_json({"access_token": "cimd-access-1", "refresh_token": "cimd-refresh-1",
                               "token_type": "Bearer", "expires_in": 3600, "scope": "mcp:tools"})
                    return
                if grant == "refresh_token" and form.get("refresh_token") == "cimd-refresh-1":
                    send_json({"access_token": "cimd-access-2", "refresh_token": "cimd-refresh-2",
                               "token_type": "Bearer", "expires_in": 3600, "scope": "mcp:tools"})
                    return
                self.server.failures.append(f"mcp cimd token: bad grant/form {form!r}")
                send_json({"error": "unsupported_grant_type"}, status=400)
                return
            if grant == "authorization_code":
                if client_id == "pre-client":
                    if form.get("client_secret") != "pre-secret":
                        self.server.failures.append(f"mcp oauth token: bad pre-client secret {form!r}")
                elif client_id != "mcp-client-id":
                    self.server.failures.append(f"mcp oauth token: unexpected client_id {client_id!r}")
                    send_json({"error": "invalid_client"}, status=400)
                    return
                if form.get("code") not in ("oauth-code", "oauth-code-2"):
                    self.server.failures.append(f"mcp oauth token: bad code {form.get('code')!r}")
                    send_json({"error": "invalid_grant", "error_description": "bad code"}, status=400)
                    return
                if not form.get("code_verifier"):
                    self.server.failures.append("mcp oauth token: missing code_verifier")
                    send_json({"error": "invalid_request"}, status=400)
                    return
                if not str(form.get("redirect_uri", "")).startswith("http://127.0.0.1:") or not str(form.get("redirect_uri", "")).endswith("/callback"):
                    self.server.failures.append(f"mcp oauth token: bad redirect_uri {form.get('redirect_uri')!r}")
                    send_json({"error": "invalid_request"}, status=400)
                    return
                send_json({"access_token": "mcp-access-1", "refresh_token": "mcp-refresh-1",
                           "token_type": "Bearer", "expires_in": 3600, "scope": "mcp:tools"})
                return
            if grant == "refresh_token":
                refresh = form.get("refresh_token")
                if refresh == "proactive-refresh":
                    send_json({"access_token": "mcp-proactive-token", "refresh_token": "proactive-refresh-2",
                               "token_type": "Bearer", "expires_in": 3600, "scope": "mcp:tools"})
                    return
                if refresh in ("mcp-refresh-1", "mcp-refresh-2"):
                    send_json({"access_token": "mcp-refreshed-token", "refresh_token": "mcp-refresh-2",
                               "token_type": "Bearer", "expires_in": 3600, "scope": "mcp:tools"})
                    return
                self.server.failures.append(f"mcp oauth token: bad refresh token {refresh!r}")
                send_json({"error": "invalid_grant"}, status=400)
                return
            self.server.failures.append(f"mcp oauth token: bad grant {form!r}")
            send_json({"error": "unsupported_grant_type"}, status=400)
            return
        if path == "/mcp-oauth-step/mcp":
            auth = self.headers.get("Authorization", "")
            with self.server.request_lock:
                self.server.mcp_oauth_auth_headers.append((path, auth))
            if auth not in ("Bearer step-access-1", "Bearer step-access-2"):
                self.send_response(401)
                self.send_header("WWW-Authenticate",
                                 f'Bearer scope="read", resource_metadata="{origin}/.well-known/oauth-protected-resource{path}"')
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
                self.close_connection = True
                return
            method = body.get("method")
            rid = body.get("id")
            if method is None:
                send_empty(202)
                return
            if method == "initialize":
                send_json({"jsonrpc": "2.0", "id": rid, "result": {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "step-mock", "version": "1.0.0"},
                }})
                return
            if method == "notifications/initialized":
                send_empty(202)
                return
            if method == "tools/list":
                send_json({
                    "jsonrpc": "2.0", "id": rid,
                    "result": {"tools": [{
                        "name": "write",
                        "description": "Write needing extra scope",
                        "inputSchema": {"type": "object", "properties": {}},
                    }]},
                })
                return
            if method == "tools/call":
                if auth == "Bearer step-access-1":
                    # Real servers return HTTP 403 with a JSON-RPC error body plus an
                    # OAuth insufficient_scope challenge. The challenge must be handled
                    # before the JSON-RPC error is surfaced.
                    payload = json.dumps({"jsonrpc": "2.0", "id": rid, "error": {
                        "code": -32003, "message": "Insufficient scope"}}).encode()
                    self.send_response(403)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("WWW-Authenticate",
                                     f'Bearer error="insufficient_scope", scope="write", resource_metadata="{origin}/.well-known/oauth-protected-resource{path}"')
                    self.send_header("Content-Length", str(len(payload)))
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(payload)
                    self.close_connection = True
                    return
                send_json({"jsonrpc": "2.0", "id": rid, "result": {
                    "content": [{"type": "text", "text": "step:ok"}]}})
                return
            send_json({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "Method not found"}})
            return
        if path in ("/mcp-oauth/mcp", "/mcp-oauth-proactive/mcp"):
            auth = self.headers.get("Authorization", "")
            with self.server.request_lock:
                self.server.mcp_oauth_auth_headers.append((path, auth))
            accepted = {"Bearer mcp-access-1", "Bearer mcp-refreshed-token"} if path == "/mcp-oauth/mcp" else {"Bearer mcp-proactive-token"}
            if auth not in accepted:
                self.send_response(401)
                self.send_header("WWW-Authenticate",
                                 f'Bearer scope="mcp:tools", resource_metadata="{origin}/.well-known/oauth-protected-resource{path}"')
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
                self.close_connection = True
                return
            method = body.get("method")
            rid = body.get("id")
            if method is None:
                send_empty(202)
                return
            if method == "initialize":
                send_json({"jsonrpc": "2.0", "id": rid, "result": {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "oauth-mock", "version": "1.0.0"},
                }})
                return
            if method == "notifications/initialized":
                send_empty(202)
                return
            if method == "tools/list":
                send_json({"jsonrpc": "2.0", "id": rid, "result": {"tools": [{
                    "name": "echo", "description": "Echo OAuth", "inputSchema": {
                        "type": "object", "properties": {"text": {"type": "string"}}, "required": ["text"]}}]}})
                return
            if method == "tools/call":
                args = body.get("params", {}).get("arguments", {})
                send_json({"jsonrpc": "2.0", "id": rid, "result": {
                    "content": [{"type": "text", "text": "oauth:" + str(args.get("text", ""))}]}})
                return
            send_json({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "Method not found"}})
            return
        send_json({"error": "not found"}, status=404)

    def handle_mcp_res(self, body: dict[str, Any]) -> None:
        def send_json(obj: dict[str, Any], status: int = 200) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        def send_empty(status: int) -> None:
            self.send_response(status)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True

        if self.headers.get("X-Res-Test") != "ok":
            self.server.failures.append(
                f"mcp res: bad X-Res-Test {self.headers.get('X-Res-Test')!r} for {body.get('method')}"
            )
        method = body.get("method")
        rid = body.get("id")
        if method is None:
            send_empty(202)
            return
        if method == "initialize":
            send_json({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {"tools": {}, "resources": {}},
                    "serverInfo": {"name": "mock-res-mcp", "version": "1.0.0"},
                },
            })
            return
        if method == "notifications/initialized":
            send_empty(202)
            return
        if method == "tools/list":
            send_json({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "tools": [{
                        "name": "echo",
                        "description": "Echo text",
                        "inputSchema": {
                            "type": "object",
                            "properties": {"text": {"type": "string"}},
                            "required": ["text"],
                        },
                    }]
                },
            })
            return
        if method == "tools/call":
            params = body.get("params", {})
            if params.get("name") != "echo":
                send_json({"jsonrpc": "2.0", "id": rid, "error": {"code": -32602, "message": "unknown tool"}})
                return
            text = str(params.get("arguments", {}).get("text", ""))
            send_json({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {"content": [{"type": "text", "text": "res:" + text}]},
            })
            return
        if method == "resources/list":
            cursor = body.get("params", {}).get("cursor")
            if cursor == "p2":
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "result": {
                        "resources": [{
                            "uri": "file:///second.txt",
                            "name": "second",
                            "mimeType": "text/plain",
                        }]
                    },
                })
            else:
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "result": {
                        "resources": [
                            {
                                "uri": "file:///hello.txt",
                                "name": "hello",
                                "description": "Greeting resource",
                                "mimeType": "text/plain",
                                "icons": [{"src": "x"}],
                                "_meta": {"secret": True},
                            },
                            {
                                "uri": "ui://widget",
                                "name": "app",
                                "mimeType": "text/html;profile=mcp-app",
                            },
                        ],
                        "nextCursor": "p2",
                    },
                })
            return
        if method == "resources/templates/list":
            send_json({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "resourceTemplates": [
                        {
                            "uriTemplate": "file:///{name}",
                            "name": "file",
                            "mimeType": "text/plain",
                            "icons": [{"src": "x"}],
                        },
                        {"uriTemplate": "ui://{id}", "name": "app"},
                    ]
                },
            })
            return
        if method == "resources/read":
            uri = body.get("params", {}).get("uri")
            if uri == "file:///hello.txt":
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "result": {
                        "contents": [{
                            "uri": uri,
                            "mimeType": "text/plain",
                            "text": "hello resource",
                            "_meta": {"ignored": True},
                        }]
                    },
                })
            elif uri == "image://pic":
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "result": {
                        "contents": [{
                            "uri": uri,
                            "mimeType": "image/png",
                            "blob": "aGVsbG8=",
                        }]
                    },
                })
            else:
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "error": {"code": -32002, "message": "Resource not found"},
                })
            return
        send_json({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "Method not found"}})

    def handle_mcp(self, body: dict[str, Any]) -> None:
        def send_json(obj: dict[str, Any], status: int = 200,
                      extra_headers: dict[str, str] | None = None) -> None:
            payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            for key, value in (extra_headers or {}).items():
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(payload)
            self.wfile.flush()
            self.close_connection = True

        def send_empty(status: int) -> None:
            self.send_response(status)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True

        method = body.get("method")
        rid = body.get("id")
        if method is None:
            # Response from client to a server-initiated request.
            if rid == "srv-ping-1":
                if body.get("result") == {} and self.headers.get("Mcp-Session-Id") == "sess-123":
                    self.server.mcp_ping_replies += 1
                else:
                    self.server.failures.append(f"mcp http bad ping reply: {body!r} / {self.headers.get('Mcp-Session-Id')!r}")
            send_empty(202)
            return
        if method == "initialize":
            if self.headers.get("Authorization") != "Bearer test-key":
                self.server.failures.append(f"mcp http bad auth: {self.headers.get('Authorization')!r}")
            if self.headers.get("X-MCP-Test") != "headerok":
                self.server.failures.append(f"mcp http missing custom header: {self.headers.get('X-MCP-Test')!r}")
            if self.headers.get("X-MCP-Env") != "hdr-secret":
                self.server.failures.append(f"mcp http bad env header: {self.headers.get('X-MCP-Env')!r}")
            params = body.get("params", {})
            if not isinstance(params.get("clientInfo"), dict) or params["clientInfo"].get("name") != "pi-cpp":
                self.server.failures.append(f"mcp http bad initialize: {body!r}")
            send_json({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "mock-http-mcp", "version": "1.0.0"},
                },
            }, extra_headers={"Mcp-Session-Id": "sess-123"})
            return
        if method == "notifications/initialized":
            if self.headers.get("Mcp-Session-Id") != "sess-123":
                self.server.failures.append("mcp http initialized missing session header")
            if self.headers.get("MCP-Protocol-Version") != "2025-11-25":
                self.server.failures.append(
                    f"mcp http bad protocol header: {self.headers.get('MCP-Protocol-Version')!r}"
                )
            send_empty(202)
            return
        if self.headers.get("Mcp-Session-Id") != "sess-123":
            self.server.failures.append(f"mcp http missing session on {method}")
        if method == "tools/list":
            cursor = body.get("params", {}).get("cursor")
            if cursor == "p2":
                tools = [{
                    "name": "add",
                    "description": "Add two numbers",
                    "inputSchema": {
                        "type": "object",
                        "properties": {"a": {"type": "number"}, "b": {"type": "number"}},
                        "required": ["a", "b"],
                    },
                }]
                send_json({"jsonrpc": "2.0", "id": rid, "result": {"tools": tools}})
            else:
                tools = [
                    {
                        "name": "echo",
                        "description": "Echo text",
                        "inputSchema": {
                            "type": "object",
                            "properties": {"text": {"type": "string"}},
                            "required": ["text"],
                        },
                    },
                    {
                        "name": "fail",
                        "description": "Always fail",
                        "inputSchema": {"type": "object"},
                    },
                ]
                send_json({"jsonrpc": "2.0", "id": rid, "result": {"tools": tools, "nextCursor": "p2"}})
            return
        if method == "tools/call":
            params = body.get("params", {})
            name = params.get("name")
            args = params.get("arguments", {})
            if name == "echo":
                frames = [
                    {
                        "jsonrpc": "2.0",
                        "method": "notifications/message",
                        "params": {"level": "info", "logger": "http-mock", "data": "calling echo"},
                    },
                    {"jsonrpc": "2.0", "id": "srv-ping-1", "method": "ping"},
                    {
                        "jsonrpc": "2.0",
                        "id": rid,
                        "result": {
                            "content": [{"type": "text", "text": "mcp:" + str(args.get("text", ""))}]
                        },
                    },
                ]
                payload = b"".join(
                    b"event: message\ndata: " + json.dumps(f, separators=(",", ":")).encode("utf-8") + b"\n\n"
                    for f in frames
                )
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Content-Length", str(len(payload)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(payload)
                self.wfile.flush()
                self.close_connection = True
                return
            if name == "add":
                self.server.mcp_add_attempts += 1
                if self.server.mcp_add_attempts == 1:
                    send_json({"message": "temporary overload"}, status=503)
                    return
                total = args.get("a", 0) + args.get("b", 0)
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "result": {
                        "content": [
                            {"type": "text", "text": "sum:" + str(total)},
                            {"type": "image", "data": "aGVsbG8=", "mimeType": "image/png"},
                        ]
                    },
                })
                return
            if name == "fail":
                send_json({
                    "jsonrpc": "2.0",
                    "id": rid,
                    "result": {"content": [{"type": "text", "text": "tool failed"}], "isError": True},
                })
                return
            send_json({"jsonrpc": "2.0", "id": rid, "error": {"code": -32602, "message": "unknown tool"}})
            return
        send_json({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "Method not found"}})


    def handle_cache_warm_chat(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer test-key":
            self.server.failures.append(
                f"cachewarm bad auth: {self.headers.get('Authorization')!r}")
        with self.server.request_lock:
            self.server.cache_warm_requests.append(body)
        is_warm = body.get("max_tokens") == 1 or body.get("max_completion_tokens") == 1
        last_user = ""
        for message in reversed(body.get("messages") or []):
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = content_text(message.get("content"))
                break
        if is_warm:
            cached = 100000
        elif "CACHEMISS_A" in last_user:
            cached = 50000
        else:
            cached = 0
        usage: dict[str, Any] = {
            "prompt_tokens": 100000,
            "completion_tokens": 1,
            "total_tokens": 100001,
        }
        if cached:
            usage["prompt_tokens_details"] = {"cached_tokens": cached}
        events = [
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "warm reply"},
                                                "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}],
                                   "usage": usage}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ]
        self._write_sse_events(events)

    def handle_pi_messages(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer test-pi-messages-key":
            self.server.failures.append(
                f"pi-messages bad auth: {self.headers.get('Authorization')!r}")
        if self.headers.get("accept") != "text/event-stream":
            self.server.failures.append(
                f"pi-messages bad accept: {self.headers.get('accept')!r}")
        status = getattr(self.server, "pi_messages_status", 200)
        if status != 200:
            payload = b'{"error":{"message":"mock pi-messages error"}}'
            self.send_response(status)
            pool = getattr(self.server, "pi_messages_credit_pool", "")
            if pool:
                self.send_header("x-radius-credit-pool", pool)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            self.close_connection = True
            return
        if body.get("model") != "clef-chat":
            self.server.failures.append(f"pi-messages bad model: {body.get('model')!r}")
        options = body.get("options") or {}
        if options.get("maxTokens") != 1000:
            self.server.failures.append(
                f"pi-messages bad maxTokens: {options.get('maxTokens')!r}")
        messages = (body.get("context") or {}).get("messages") or []
        if not messages or messages[0].get("role") != "system":
            self.server.failures.append(f"pi-messages messages: {messages!r}")
        elif not any(block.get("type") == "text" and "PIMESSAGES_E2E" in block.get("text", "")
                     for block in messages[-1].get("content") or []):
            self.server.failures.append(f"pi-messages user prompt: {messages[-1]!r}")
        self.send_response(200)
        pool = getattr(self.server, "pi_messages_credit_pool", "")
        if pool:
            self.send_header("x-radius-credit-pool", pool)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        usage = {"input": 3, "output": 2, "cacheRead": 0, "cacheWrite": 0, "totalTokens": 5}
        for event in (
            {"type": "start"},
            {"type": "text_start", "contentIndex": 0},
            {"type": "text_delta", "contentIndex": 0, "delta": "hello "},
            {"type": "text_delta", "contentIndex": 0, "delta": "radius"},
            {"type": "text_end", "contentIndex": 0, "content": "hello radius"},
            {"type": "done", "reason": "stop", "usage": usage, "responseId": "resp-e2e"},
        ):
            self.wfile.write(sse_chunk(event))
            self.wfile.flush()

    def handle_cfgprov(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer cmd-key":
            self.server.failures.append(f"cfgprov bad auth: {self.headers.get('Authorization')!r}")
        if self.headers.get("X-Prov-Cmd") != "hdr-val":
            self.server.failures.append(f"cfgprov bad provider command header: {self.headers.get('X-Prov-Cmd')!r}")
        if self.headers.get("X-Model-Cmd") != "model-val":
            self.server.failures.append(f"cfgprov bad model command header: {self.headers.get('X-Model-Cmd')!r}")
        if self.headers.get("X-Prov-Env") != "env-val":
            self.server.failures.append(f"cfgprov bad env header: {self.headers.get('X-Prov-Env')!r}")
        if self.headers.get("X-Prov-Override") != "from-model":
            self.server.failures.append(
                f"cfgprov bad header override: {self.headers.get('X-Prov-Override')!r}"
            )
        if body.get("model") != "m1":
            self.server.failures.append(f"cfgprov bad model: {body.get('model')!r}")
        frames = [
            {"id": "cfg-1", "choices": [{"index": 0, "delta": {"content": "cfg ok"}, "finish_reason": None}]},
            {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
        ]
        payload = b"".join(sse_chunk(f) for f in frames) + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True


    def handle_azure_entra_chat(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer entra-token":
            self.server.failures.append(f"azure entra: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("api-key") is not None:
            self.server.failures.append("azure entra: api-key header must not be sent")
        if body.get("model") != "deepseek-prod":
            self.server.failures.append(f"azure entra: bad model {body.get('model')!r}")
        frames = [
            {"id": "azure-entra-1", "choices": [{"index": 0, "delta": {"content": "azure entra ok"}, "finish_reason": None}]},
            {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
        ]
        payload = b"".join(sse_chunk(f) for f in frames) + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def handle_azure_chat(self, body: dict[str, Any]) -> None:
        def fail(message: str) -> None:
            self.server.failures.append(message)

        if self.headers.get("Authorization") != "Bearer azure-chat-key":
            fail(f"azure chat: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("api-key") is not None:
            fail("azure chat: api-key header must not be sent")
        if body.get("model") != "deepseek-prod":
            fail(f"azure chat: bad model {body.get('model')!r}")
        if body.get("stream") is not True:
            fail("azure chat: stream must be true")
        if "prompt_cache_key" in body or "prompt_cache_retention" in body:
            fail("azure chat: prompt cache params must be omitted")
        messages = body.get("messages", [])
        for message in messages:
            if message.get("role") == "developer":
                fail(f"azure chat: developer role used {messages!r}")
        last_user = ""
        for message in reversed(messages):
            if isinstance(message, dict) and message.get("role") == "user":
                last_user = content_text(message.get("content"))
                break
        if "AZURE_RPC_HIGH" in last_user and body.get("reasoning_effort") != "high":
            fail(f"azure chat: high effort {body.get('reasoning_effort')!r}")
        if "AZURE_RPC_OFF" in last_user and "reasoning_effort" in body:
            fail(f"azure chat: off effort present {body.get('reasoning_effort')!r}")
        frames = [
            {"id": "azure-chat-1", "choices": [{"index": 0, "delta": {"content": "azure chat ok"}, "finish_reason": None}]},
            {"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]},
        ]
        payload = b"".join(sse_chunk(f) for f in frames) + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def send_mock_json(self, obj: dict[str, Any], status: int = 200) -> None:
        payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()
        self.close_connection = True

    def handle_media_image(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer test-key":
            self.server.failures.append(
                f"media image: bad auth {self.headers.get('Authorization')!r}")
        if body.get("model") != "media-image":
            self.server.failures.append(f"media image: bad model {body.get('model')!r}")
        inputs = body.get("context", {}).get("input", [])
        tui_image = any(
            isinstance(block, dict) and block.get("type") == "text" and
            block.get("text") == "TUI_IMAGE" for block in inputs
        )
        image_data = ("iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEklEQVR4nGP4z8DwHwyBNBgAAEnICff5q7YNAAAAAElFTkSuQmCC"
                      if tui_image else "aGVsbG8=")
        self.send_mock_json({
            "responseId": "media-img-1",
            "output": [
                {"type": "text", "text": "tui image caption" if tui_image else "media caption"},
                {"type": "image", "data": image_data, "mimeType": "image/png"},
            ],
            "usage": {
                "input": 10, "output": 20, "cacheRead": 0, "cacheWrite": 0,
                "totalTokens": 30,
                "cost": {"total": 0.25, "totalFromProvider": True},
            },
        })

    def handle_media_decision(self, body: dict[str, Any]) -> None:
        if self.headers.get("Authorization") != "Bearer test-key":
            self.server.failures.append(
                f"media decision: bad auth {self.headers.get('Authorization')!r}")
        if body.get("model") != "media-classifier":
            self.server.failures.append(
                f"media decision: bad model {body.get('model')!r}")
        self.send_mock_json({
            "responseId": "media-dec-1",
            "answers": {
                "cat": {"type": "choice", "choice": "approval",
                        "probabilities": {"approval": 0.8, "correction": 0.2},
                        "confidence": 0.6},
                "sat": {"type": "score", "score": 1.5, "confidence": 0.7},
                "ok": {"type": "bool", "probability": 0.9},
            },
            "usage": {"input": 11, "output": 3, "cacheRead": 1, "cacheWrite": 0,
                      "totalTokens": 15},
        })


class MockServer:
    def __init__(self) -> None:
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), MockHandler)
        self.httpd.daemon_threads = True
        self.httpd.failures = []  # type: ignore[attr-defined]
        self.httpd.request_bodies = []  # type: ignore[attr-defined]
        self.httpd.request_lock = threading.Lock()  # type: ignore[attr-defined]
        self.httpd.mcp_ping_replies = 0  # type: ignore[attr-defined]
        self.httpd.github_policy_enabled = []  # type: ignore[attr-defined]
        self.httpd.github_copilot_token_calls = 0  # type: ignore[attr-defined]
        self.httpd.github_models_calls = 0  # type: ignore[attr-defined]
        self.httpd.google_expected_nonce = ""  # type: ignore[attr-defined]
        self.httpd.google_refresh_attempts = 0  # type: ignore[attr-defined]
        self.httpd.mcp_add_attempts = 0  # type: ignore[attr-defined]
        self.httpd.retry_calls = {}  # type: ignore[attr-defined]
        self.httpd.compact_summary_requests = 0  # type: ignore[attr-defined]
        self.httpd.compact_summary_prompts = []  # type: ignore[attr-defined]
        self.httpd.compact_summary_systems = []  # type: ignore[attr-defined]
        self.httpd.compact_summary_tools = []  # type: ignore[attr-defined]
        self.httpd.compact_overflow_requests = 0  # type: ignore[attr-defined]
        self.httpd.compact_overflow_pending = False  # type: ignore[attr-defined]
        self.httpd.compact_overflow_ready = False  # type: ignore[attr-defined]
        self.httpd.mcp_oauth_registrations = 0  # type: ignore[attr-defined]
        self.httpd.mcp_oauth_token_forms = []  # type: ignore[attr-defined]
        self.httpd.mcp_oauth_auth_headers = []  # type: ignore[attr-defined]
        self.httpd.kimi_poll_calls = 0  # type: ignore[attr-defined]
        self.httpd.kimi_refresh_calls = 0  # type: ignore[attr-defined]
        self.httpd.kimi_refresh_fail_once = False  # type: ignore[attr-defined]
        self.httpd.meta_poll_calls = 0  # type: ignore[attr-defined]
        self.httpd.meta_key_calls = 0  # type: ignore[attr-defined]
        self.httpd.xai_poll_calls = 0  # type: ignore[attr-defined]
        self.httpd.xai_untrusted = False  # type: ignore[attr-defined]
        self.httpd.radius_poll_calls = 0  # type: ignore[attr-defined]
        self.httpd.radius_refresh_calls = 0  # type: ignore[attr-defined]
        self.httpd.cache_warm_requests = []  # type: ignore[attr-defined]
        self.httpd.pi_messages_credit_pool = ""  # type: ignore[attr-defined]
        self.httpd.pi_messages_status = 200  # type: ignore[attr-defined]
        self.httpd.general_credit_pool = ""  # type: ignore[attr-defined]
        self.failures: list[str] = self.httpd.failures  # type: ignore[attr-defined]
        self.request_bodies: list[dict[str, Any]] = self.httpd.request_bodies  # type: ignore[attr-defined]
        self.cache_warm_requests: list[dict[str, Any]] = self.httpd.cache_warm_requests  # type: ignore[attr-defined]
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def close(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()


class RpcProc:
    STDERR_TAIL_LIMIT = 64 * 1024

    def __init__(self, binary: str, agent_dir: str, cwd: str, no_session: bool = True,
                 extra_args: list[str] | None = None, env: dict[str, str] | None = None) -> None:
        command = [binary, "--mode", "rpc", "--agent-dir", agent_dir]
        if no_session:
            command.append("--no-session")
        if extra_args:
            command.extend(extra_args)
        self.proc = subprocess.Popen(
            command,
            cwd=cwd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            bufsize=0,
        )
        assert self.proc.stdin is not None and self.proc.stdout is not None
        self.buffer = b""
        self._stderr_tail = bytearray()
        self._stderr_lock = threading.Lock()
        self._stderr_thread: threading.Thread | None = None
        if self.proc.stderr is not None:
            self._stderr_thread = threading.Thread(target=self._drain_stderr, daemon=True)
            self._stderr_thread.start()

    def _drain_stderr(self) -> None:
        """Drain stderr continuously to avoid blocking pi-cpp on a full pipe."""
        stderr = self.proc.stderr
        if stderr is None:
            return
        try:
            fd = stderr.fileno()
            while True:
                chunk = os.read(fd, 4096)
                if not chunk:
                    return
                with self._stderr_lock:
                    self._stderr_tail.extend(chunk)
                    if len(self._stderr_tail) > self.STDERR_TAIL_LIMIT:
                        del self._stderr_tail[:-self.STDERR_TAIL_LIMIT]
        except (OSError, ValueError):
            return

    def stderr_text(self) -> str:
        if self._stderr_thread is not None:
            self._stderr_thread.join(timeout=2.0)
        with self._stderr_lock:
            return bytes(self._stderr_tail).decode("utf-8", errors="replace")

    def send_raw(self, data: bytes) -> None:
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def send(self, obj: dict[str, Any]) -> None:
        self.send_raw((json.dumps(obj) + "\n").encode("utf-8"))

    def next_record(self, timeout: float = 8.0) -> dict[str, Any]:
        deadline = time.time() + timeout
        while True:
            idx = self.buffer.find(b"\n")
            if idx != -1:
                line = self.buffer[:idx]
                self.buffer = self.buffer[idx + 1 :]
                if line.endswith(b"\r"):
                    line = line[:-1]
                return json.loads(line.decode("utf-8"))
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError("timed out waiting for RPC record")
            ready, _, _ = select.select([self.proc.stdout], [], [], remaining)
            if not ready:
                raise TimeoutError("timed out waiting for RPC record")
            chunk = os.read(self.proc.stdout.fileno(), 4096)
            if not chunk:
                raise EOFError("pi-cpp stdout closed")
            self.buffer += chunk

    def drain_buffered(self) -> list[dict[str, Any]]:
        """Returns the records that were read from stdout but not consumed yet.

        `next_record` reads from the pipe in chunks, so a single read can pick
        up several records. A caller that stops at a response would otherwise
        drop the events that arrived in the same chunk.
        """
        records: list[dict[str, Any]] = []
        while True:
            idx = self.buffer.find(b"\n")
            if idx == -1:
                break
            line = self.buffer[:idx]
            self.buffer = self.buffer[idx + 1 :]
            if line.endswith(b"\r"):
                line = line[:-1]
            if not line.strip():
                continue
            records.append(json.loads(line.decode("utf-8")))
        return records

    def wait_for(self, predicate: Callable[[dict[str, Any]], bool], timeout: float = 8.0):
        records = []
        deadline = time.time() + timeout
        while True:
            remaining = max(0.01, deadline - time.time())
            record = self.next_record(remaining)
            records.append(record)
            if predicate(record):
                return record, records

    def wait_response(self, response_id: str, timeout: float = 8.0):
        return self.wait_for(
            lambda r: r.get("type") == "response" and r.get("id") == response_id, timeout
        )

    def wait_event(self, event_type: str, timeout: float = 8.0):
        return self.wait_for(lambda r: r.get("type") == event_type, timeout)

    def close(self) -> None:
        try:
            self.proc.stdin.close()
        except Exception:  # noqa: BLE001
            pass
        try:
            self.proc.wait(timeout=4)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=2)
        if self._stderr_thread is not None:
            self._stderr_thread.join(timeout=2.0)


def write_config(agent_dir: str, port: int, context_window: int = 200000,
                 compaction: dict[str, Any] | None = None,
                 retry: dict[str, Any] | None = None) -> None:
    models = {
        "providers": {
            "mock": {
                "name": "Mock",
                "baseUrl": f"http://127.0.0.1:{port}/v1",
                "api": "openai-completions",
                "authScheme": "bearer",
                "models": [
                    {
                        "id": "mock-model",
                        "name": "Mock Model",
                        "api": "openai-completions",
                        "reasoning": False,
                        "contextWindow": context_window,
                        "maxTokens": 1000,
                        "input": ["text"],
                        "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                        "type": "chat",
                    }
                ],
            }
        }
    }
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
        json.dump({"mock": {"type": "api_key", "key": "test-key"}}, handle)
    settings: dict[str, Any] = {
        "defaultProvider": "mock",
        "defaultModel": "mock-model",
        "steeringMode": "one-at-a-time",
    }
    if compaction is not None:
        settings["compaction"] = compaction
    if retry is not None:
        settings["retry"] = retry
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(settings, handle)


def test_basic_rpc(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(work_dir, "demo.txt"), "w", encoding="utf-8") as handle:
        handle.write("demo contents")

    rpc = RpcProc(binary, agent_dir, work_dir)
    try:
        # No ready frame: the first record is the get_state response.
        rpc.send({"id": "1", "type": "get_state"})
        response, records = rpc.wait_response("1")
        check(records[0].get("type") == "response", "first record must be get_state response (no ready frame)")
        check(response.get("success") is True, "get_state success")
        data = response.get("data", {})
        expected_keys = {
            "model",
            "thinkingLevel",
            "isStreaming",
            "isCompacting",
            "steeringMode",
            "followUpMode",
            "sessionId",
            "autoCompactionEnabled",
            "messageCount",
            "pendingMessageCount",
        }
        check(set(data.keys()) == expected_keys, f"get_state keys: {sorted(data.keys())}")
        model = data.get("model", {})
        for key in ("id", "name", "api", "baseUrl", "provider", "reasoning", "input", "cost",
                    "contextWindow", "maxTokens"):
            check(key in model, f"get_state model missing key {key}")
        # Upstream's `Model.type` is optional and chat models do not carry one.
        check("type" not in model, f"get_state chat model should not carry a type: {model!r}")
        check(model.get("id") == "mock-model", "get_state model id")
        check(data.get("isStreaming") is False, "get_state not streaming")
        check(data.get("messageCount") == 0, "get_state messageCount 0")
        check(data.get("steeringMode") == "one-at-a-time", "get_state steeringMode")

        rpc.send({"id": "2", "type": "get_messages"})
        response, _ = rpc.wait_response("2")
        check(response.get("data", {}).get("messages") == [], "get_messages empty")

        rpc.send({"id": "3", "type": "set_model", "provider": "nope", "modelId": "x"})
        response, _ = rpc.wait_response("3")
        check(response.get("success") is False, "set_model invalid fails")
        check("Model not found: nope/x" in response.get("error", ""), "set_model error text")

        rpc.send({"id": "4", "type": "set_model", "provider": "mock", "modelId": "mock-model"})
        response, _ = rpc.wait_response("4")
        check(response.get("success") is True, "set_model valid succeeds")
        check(response.get("data", {}).get("id") == "mock-model", "set_model returns model")

        rpc.send({"id": "5", "type": "set_steering_mode", "mode": "all"})
        response, _ = rpc.wait_response("5")
        check(response.get("success") is True, "set_steering_mode success")
        rpc.send({"id": "6", "type": "get_state"})
        response, _ = rpc.wait_response("6")
        check(response.get("data", {}).get("steeringMode") == "all", "steeringMode changed")
        rpc.send({"id": "7", "type": "set_steering_mode", "mode": "one-at-a-time"})
        rpc.wait_response("7")

        rpc.send({"id": "8", "type": "switch_session", "sessionPath": "/nonexistent.jsonl"})
        response, _ = rpc.wait_response("8")
        check(response.get("success") is True, "switch_session nonexistent creates fresh session (pi parity)")
        check(response.get("data", {}).get("cancelled") is False, "switch_session cancelled false")

        # Normal prompt: response first, then agent events and agent_settled.
        rpc.send({"id": "9", "type": "prompt", "message": "hello"})
        prompt_response, prompt_records = rpc.wait_response("9")
        check(prompt_response.get("success") is True, "prompt success")
        check(prompt_response.get("data", {}).get("disposition") == "started", "prompt disposition started")
        events = []
        while True:
            record = rpc.next_record(8.0)
            events.append(record)
            if record.get("type") == "agent_settled":
                break
        event_types = [e.get("type") for e in events]
        check(event_types[0] == "agent_start", f"first event agent_start, got {event_types[:3]}")
        check("turn_start" in event_types, "turn_start present")
        check("message_start" in event_types and "message_end" in event_types, "message events present")
        check("turn_end" in event_types, "turn_end present")
        check("agent_end" in event_types, "agent_end present")
        check(event_types[-1] == "agent_settled", "last event agent_settled")
        agent_end = next(e for e in events if e.get("type") == "agent_end")
        check(agent_end.get("willRetry") is False, "agent_end willRetry false")
        settled = events[-1]
        check(settled.get("aborted") is False, "agent_settled aborted false")

        updates = [e for e in events if e.get("type") == "message_update"]
        check(len(updates) >= 1, "message_update events present")
        if updates:
            update = updates[0]
            check(set(update.keys()) == {"type", "usage", "assistantMessageEvent"},
                  f"message_update wire keys: {sorted(update.keys())}")
            inner = update["assistantMessageEvent"]
            check("partial" not in inner, "message_update assistant event has no partial")
            check(inner.get("type") in ("text_start", "text_delta", "text_end"),
                  f"unexpected inner type {inner.get('type')}")
        text_deltas = [
            e["assistantMessageEvent"].get("delta", "")
            for e in updates
            if e["assistantMessageEvent"].get("type") == "text_delta"
        ]
        check("".join(text_deltas) == "pong", f"streamed deltas pong, got {text_deltas!r}")

        assistant_ends = [
            e for e in events
            if e.get("type") == "message_end" and e.get("message", {}).get("role") == "assistant"
        ]
        check(len(assistant_ends) == 1, "one assistant message_end")
        if assistant_ends:
            msg = assistant_ends[0]["message"]
            check(msg.get("stopReason") == "stop", "assistant stopReason stop")
            check(content_text(msg.get("content")) == "pong", "assistant final content pong")

        rpc.send({"id": "10", "type": "get_messages"})
        response, _ = rpc.wait_response("10")
        messages = response.get("data", {}).get("messages", [])
        check(len(messages) == 3, f"get_messages count 3 (with system), got {len(messages)}")
        if len(messages) == 3:
            check(messages[0].get("role") == "system", "message 0 system")
            check(messages[1].get("role") == "user", "message 1 user")
            check(content_text(messages[1].get("content")) == "hello", "message 1 content")
            check(messages[2].get("role") == "assistant", "message 2 assistant")
            check(content_text(messages[2].get("content")) == "pong", "message 2 content")

        # Strict framing: CRLF is accepted, malformed JSON gets parse response.
        rpc.send_raw(b'{"id":"crlf","type":"get_state"}\r\n')
        response, _ = rpc.wait_response("crlf")
        check(response.get("success") is True, "CRLF command accepted")

        rpc.send_raw(b"{not json}\n")
        response, _ = rpc.wait_for(
            lambda r: r.get("type") == "response" and r.get("command") == "parse"
        )
        check(response.get("success") is False, "parse error response")
        check(response.get("command") == "parse", "parse error command")
        check("id" not in response, "parse error has no id")

        # U+2028 / U+2029 inside a JSON string stay on one line and are not split.
        tricky = "keep \u2028 and \u2029 inside one record"
        line = (
            '{"id":"u2028","type":"prompt","message":'
            + json.dumps(tricky, ensure_ascii=False)
            + "}"
        ).encode("utf-8") + b"\r\n"
        rpc.send_raw(line)
        response, _ = rpc.wait_response("u2028")
        check(response.get("success") is True, "U+2028 message accepted as one command")
        events = []
        while True:
            record = rpc.next_record(8.0)
            events.append(record)
            if record.get("type") == "agent_settled":
                break
        user_starts = [
            e for e in events
            if e.get("type") == "message_start" and e.get("message", {}).get("role") == "user"
        ]
        check(len(user_starts) == 1, "one user message_start for U+2028 prompt")
        if user_starts:
            check(
                content_text(user_starts[0]["message"].get("content")) == tricky,
                "U+2028/U+2029 preserved",
            )

        # Tool loop over RPC: model -> read tool -> model -> final response.
        rpc.send({"id": "11", "type": "prompt", "message": "TOOL read demo.txt"})
        response, _ = rpc.wait_response("11")
        check(response.get("success") is True, "tool prompt accepted")
        events = []
        while True:
            record = rpc.next_record(8.0)
            events.append(record)
            if record.get("type") == "agent_settled":
                break
        tool_starts = [e for e in events if e.get("type") == "tool_execution_start"]
        tool_ends = [e for e in events if e.get("type") == "tool_execution_end"]
        check(len(tool_starts) == 1, "one tool_execution_start")
        check(len(tool_ends) == 1, "one tool_execution_end")
        if tool_starts and tool_ends:
            check(tool_starts[0].get("toolName") == "read", "tool name read")
            check(tool_starts[0].get("args", {}).get("path") == "demo.txt", "tool args path")
            end = tool_ends[0]
            check(end.get("isError") is False, "tool execution no error")
            check(content_text(end.get("result", {}).get("content")) == "demo contents",
                  "tool result content")
        assistant_ends = [
            e for e in events
            if e.get("type") == "message_end" and e.get("message", {}).get("role") == "assistant"
        ]
        check(len(assistant_ends) == 2, "two assistant messages in tool loop")
        if assistant_ends:
            check(content_text(assistant_ends[-1]["message"].get("content")) == "read done",
                  "final assistant content read done")
        rpc.send({"id": "12", "type": "get_messages"})
        response, _ = rpc.wait_response("12")
        messages = response.get("data", {}).get("messages", [])
        check(len(messages) == 9, f"get_messages after tool loop 9, got {len(messages)}")

        # Pipelined prompt + abort: upstream cannot stop a run from starting, it
        # only cancels the request that is already in flight. The run therefore
        # still announces itself and the prompt stays in the transcript. Send
        # both lines in one write so the ordering is deterministic.
        rpc.send_raw((
            json.dumps({"id": "13", "type": "prompt", "message": "hello"}) + "\n" +
            json.dumps({"id": "14", "type": "abort"}) + "\n"
        ).encode("utf-8"))
        response, records = rpc.wait_response("14")
        check(response.get("success") is True, "pipelined abort success")
        deadline = time.time() + 5.0
        settled = [r for r in records if r.get("type") == "agent_settled"]
        while not settled and time.time() < deadline:
            record = rpc.next_record(max(0.05, deadline - time.time()))
            records.append(record)
            if record.get("type") == "agent_settled":
                settled = [record]
        check(
            any(r.get("type") == "agent_start" for r in records),
            "pipelined abort did not stop the run from starting",
        )
        check(
            len(settled) == 1 and settled[0].get("aborted") is False,
            f"pipelined abort run settled normally: {settled!r}",
        )
        rpc.send({"id": "15", "type": "get_messages"})
        response, _ = rpc.wait_response("15")
        messages = response.get("data", {}).get("messages", [])
        check(
            any(content_text(m.get("content")) == "hello" for m in messages),
            f"pipelined prompt was appended to the transcript: {len(messages)} messages",
        )
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_prompt_initial_steering_order(binary: str, server: MockServer) -> None:
    """The run's initial steering poll stays ahead of the next RPC command."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-initial-steering-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    # 1) Pipelined prompt + steer in one write: the steer is handled only after
    #    the run reached its first model request, so the first request excludes
    #    it and the initial poll cannot have swallowed it.
    rpc = RpcProc(
        binary, agent_dir, work_dir, no_session=True,
        extra_args=["--approve", "--no-plugins", "--no-mcp"],
    )
    try:
        before = len(server.request_bodies)
        started = time.time()
        rpc.send_raw((
            json.dumps({"id": "order-p", "type": "prompt", "message": "ORDER_BASE"}) + "\n" +
            json.dumps({"id": "order-s", "type": "steer", "message": "ORDER_STEER"}) + "\n"
        ).encode("utf-8"))
        records: list[dict[str, Any]] = []
        agent_start_at = None
        deadline = time.time() + 5.0
        saw_settled = False
        while time.time() < deadline and not (saw_settled and any(
            r.get("type") == "response" and r.get("id") == "order-s" for r in records
        )):
            record = rpc.next_record(max(0.05, deadline - time.time()))
            if record.get("type") == "agent_start" and agent_start_at is None:
                agent_start_at = time.time() - started
            records.append(record)
            if record.get("type") == "agent_settled":
                saw_settled = True
        check(any(
            r.get("type") == "response" and r.get("id") == "order-p"
            and r.get("success") is True and r.get("data", {}).get("disposition") == "started"
            for r in records
        ), f"prompt response missing: {records!r}")
        check(agent_start_at is not None, f"agent_start missing: {records!r}")
        if agent_start_at is not None:
            check(agent_start_at < 2.0,
                  f"prompt run start delayed {agent_start_at:.2f}s (expected no 5s wait)")
        check(saw_settled, f"agent_settled missing: {records!r}")

        def index_of(predicate) -> int:
            return next((i for i, r in enumerate(records) if predicate(r)), -1)

        prompt_response_at = index_of(
            lambda r: r.get("type") == "response" and r.get("id") == "order-p")
        agent_start_index = index_of(lambda r: r.get("type") == "agent_start")
        steer_response_at = index_of(
            lambda r: r.get("type") == "response" and r.get("id") == "order-s")
        queue_update_at = index_of(
            lambda r: r.get("type") == "queue_update"
            and "ORDER_STEER" in (r.get("steering") or []))
        check(prompt_response_at >= 0 and agent_start_index > prompt_response_at,
              f"prompt response must precede agent_start: {records!r}")
        check(agent_start_index >= 0 and steer_response_at < agent_start_index,
              f"steer response must precede run start: {records!r}")
        check(agent_start_index >= 0 and queue_update_at < agent_start_index,
              f"steer queue_update must precede run start: {records!r}")

        bodies = server.request_bodies[before:]
        user_texts = [
            [content_text(m.get("content")) for m in body.get("messages", [])
             if isinstance(m, dict) and m.get("role") == "user"]
            for body in bodies
        ]
        check(len(user_texts) == 1, f"expected one model request, got {user_texts!r}")
        if user_texts:
            check(user_texts[0] == ["ORDER_BASE", "ORDER_STEER"],
                  f"first request must include pipelined steer: {user_texts[0]!r}")
    finally:
        rpc.close()

    # 2) Pipelined prompt + abort in one write: the abort is handled while the
    #    run is still idle, so it is a no-op. The run starts normally and needs
    #    a later abort to stop it.
    rpc = RpcProc(
        binary, agent_dir, work_dir, no_session=True,
        extra_args=["--approve", "--no-plugins", "--no-mcp"],
    )
    try:
        started = time.time()
        rpc.send_raw((
            json.dumps({"id": "abort-p", "type": "prompt", "message": "SLOW ORDER_ABORT"}) + "\n" +
            json.dumps({"id": "abort-a", "type": "abort"}) + "\n"
        ).encode("utf-8"))
        records = []
        deadline = time.time() + 5.0
        while time.time() < deadline and not (
            any(r.get("type") == "response" and r.get("id") == "abort-a" for r in records)
            and any(r.get("type") == "response" and r.get("id") == "abort-p" for r in records)
            and any(r.get("type") == "agent_start" for r in records)
        ):
            records.append(rpc.next_record(max(0.05, deadline - time.time())))
        check(time.time() - started < 4.0,
              "pipelined prompt + abort waited on a timeout window")
        check(any(
            r.get("type") == "response" and r.get("id") == "abort-p"
            and r.get("success") is True
            for r in records
        ), f"prompt response missing: {records!r}")
        check(any(r.get("type") == "agent_start" for r in records),
              f"pipelined abort run did not emit agent_start: {records!r}")
        check(not any(r.get("type") == "agent_settled" for r in records),
              f"pipelined abort should be a no-op: {records!r}")
        check(any(
            r.get("type") == "response" and r.get("id") == "abort-a"
            and r.get("success") is True
            for r in records
        ), f"abort response missing: {records!r}")

        rpc.send({"id": "abort-b", "type": "abort"})
        deadline = time.time() + 5.0
        settled = []
        while time.time() < deadline and not (
            settled and any(
                r.get("type") == "response" and r.get("id") == "abort-b"
                for r in records
            )
        ):
            record = rpc.next_record(max(0.05, deadline - time.time()))
            records.append(record)
            if record.get("type") == "agent_settled":
                settled.append(record)
        check(len(settled) == 1 and settled[0].get("aborted") is True,
              f"follow-up abort did not settle run as aborted: {settled!r}")
        check(any(
            r.get("type") == "response" and r.get("id") == "abort-b"
            and r.get("success") is True
            for r in records
        ), f"follow-up abort response missing: {records!r}")

        rpc.send({"id": "abort-m", "type": "get_messages"})
        response, _ = rpc.wait_response("abort-m")
        messages = response.get("data", {}).get("messages", [])
        check(any(content_text(m.get("content")) == "SLOW ORDER_ABORT" for m in messages),
              f"aborted run transcript missing prompt: {messages!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_streaming_abort_and_queues(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-slow-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    rpc = RpcProc(binary, agent_dir, work_dir)
    try:
        rpc.send({"id": "s1", "type": "prompt", "message": "SLOW start"})
        response, _ = rpc.wait_response("s1")
        check(response.get("success") is True, "slow prompt accepted")
        response, records = rpc.wait_for(
            lambda r: r.get("type") == "message_update"
            and r.get("assistantMessageEvent", {}).get("type") == "text_delta",
            8.0,
        )
        check(response["assistantMessageEvent"].get("delta") == "slow ",
              "slow first text_delta is slow ")

        # Prompt while streaming without streamingBehavior must fail.
        rpc.send({"id": "s2", "type": "prompt", "message": "no behavior"})
        response, _ = rpc.wait_response("s2")
        check(response.get("success") is False, "prompt while streaming without behavior fails")
        check("streamingBehavior" in response.get("error", ""), "error mentions streamingBehavior")

        # Prompt while streaming with steer is queued and emits queue_update.
        rpc.send({"id": "s3", "type": "prompt", "message": "queue me",
                  "streamingBehavior": "steer"})
        got_response = None
        got_queue = None
        records = []
        deadline = time.time() + 5.0
        while (got_response is None or got_queue is None) and time.time() < deadline:
            record = rpc.next_record(max(0.05, deadline - time.time()))
            records.append(record)
            if record.get("type") == "response" and record.get("id") == "s3":
                got_response = record
            if record.get("type") == "queue_update" and record.get("steering") == ["queue me"]:
                got_queue = record
        check(got_response is not None and got_response.get("success") is True,
              "steer prompt response success")
        if got_response:
            check(got_response.get("data", {}).get("disposition") == "queued",
                  "steer prompt disposition queued")
        check(got_queue is not None, "queue_update emitted with steering message")

        # Abort active streaming run: agent_settled aborted true, abort response success.
        rpc.send({"id": "s4", "type": "abort"})
        got_abort_response = None
        got_settled = None
        got_message_end = None
        records = []
        deadline = time.time() + 8.0
        while time.time() < deadline and (got_abort_response is None or got_settled is None):
            record = rpc.next_record(max(0.05, deadline - time.time()))
            records.append(record)
            if record.get("type") == "response" and record.get("id") == "s4":
                got_abort_response = record
            if record.get("type") == "agent_settled":
                got_settled = record
            if record.get("type") == "message_end":
                got_message_end = record
        check(got_abort_response is not None and got_abort_response.get("success") is True,
              "abort response success")
        check(got_settled is not None and got_settled.get("aborted") is True,
              "agent_settled aborted true")
        if got_message_end is not None:
            check(got_message_end.get("message", {}).get("stopReason") == "aborted",
                  "aborted assistant message stopReason aborted")

        rpc.send({"id": "s5", "type": "get_state"})
        response, _ = rpc.wait_response("s5")
        check(response.get("data", {}).get("isStreaming") is False,
              "isStreaming false after abort")
        rpc.send({"id": "s6", "type": "get_messages"})
        response, _ = rpc.wait_response("s6")
        messages = response.get("data", {}).get("messages", [])
        check(any(m.get("role") == "assistant" and m.get("stopReason") == "aborted"
                  for m in messages), "aborted assistant message persisted")

        # steer / follow_up commands queue messages and emit queue_update, even when idle.
        rpc.send({"id": "s7", "type": "steer", "message": "idle steer"})
        response, records = rpc.wait_response("s7")
        check(response.get("success") is True, "idle steer response success")
        check(response.get("data", {}).get("disposition") == "queued", "idle steer disposition")
        check(any(r.get("type") == "queue_update" for r in records), "steer queue_update emitted")

        rpc.send({"id": "s8", "type": "follow_up", "message": "idle follow"})
        response, records = rpc.wait_response("s8")
        check(response.get("success") is True, "idle follow_up response success")
        check(response.get("data", {}).get("disposition") == "queued", "follow_up disposition")
        queue_events = [r for r in records if r.get("type") == "queue_update"]
        check(bool(queue_events), "follow_up queue_update emitted")
        rpc.send({"id": "s9", "type": "get_state"})
        response, _ = rpc.wait_response("s9")
        check(response.get("data", {}).get("pendingMessageCount") == 3,
              f"pendingMessageCount 3 (1 leftover + 2 idle), got {response.get('data', {}).get('pendingMessageCount')}")
        rpc.send({"id": "s10", "type": "get_messages"})
        response, _ = rpc.wait_response("s10")
        check(
            not any(
                content_text(m.get("content")) == "idle steer"
                for m in response.get("data", {}).get("messages", [])
            ),
            "queued steer not in get_messages before delivery",
        )
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_session_persistence_and_skill(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-session-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(os.path.join(work_dir, ".pi-cpp", "skills", "demo"))
    write_config(agent_dir, server.port)
    skill_path = os.path.join(work_dir, ".pi-cpp", "skills", "demo", "SKILL.md")
    with open(skill_path, "w", encoding="utf-8") as handle:
        handle.write(
            "---\n"
            "name: demo\n"
            "description: Demo skill for testing.\n"
            "whenToUse: When demo testing is requested.\n"
            "---\n"
            "# Demo Skill\n"
            "Follow these demo instructions.\n"
        )

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                  extra_args=["--approve"])
    session_path = ""
    session_id = ""
    try:
        rpc.send({"id": "p1", "type": "get_state"})
        response, _ = rpc.wait_response("p1")
        data = response.get("data", {})
        check(response.get("success") is True, "get_state with session success")
        check(isinstance(data.get("sessionFile"), str) and len(data["sessionFile"]) > 0,
              "get_state includes sessionFile")
        session_id = data.get("sessionId", "")
        session_path = data.get("sessionFile", "")
        check(len(session_id) > 0, "sessionId present")
        check("sessionName" not in data, "sessionName absent by default")

        # Invoke skill explicitly; prompt is expanded into a <skill> block.
        rpc.send({"id": "p2", "type": "prompt", "message": "/skill:demo do the thing"})
        response, _ = rpc.wait_response("p2")
        check(response.get("success") is True, "skill prompt accepted")
        events = []
        while True:
            record = rpc.next_record(8.0)
            events.append(record)
            if record.get("type") == "agent_settled":
                break
        system_starts = [
            e for e in events
            if e.get("type") == "message_start" and e.get("message", {}).get("role") == "system"
        ]
        check(len(system_starts) == 1, "one system message start")
        if system_starts:
            sections = system_starts[0]["message"].get("sections", {})
            check("skills" in sections, "system sections include skills")
            check("demo" in sections.get("skills", ""), "skills index includes demo")
            check("Demo skill for testing." in sections.get("skills", ""), "skills index description")
            check("When demo testing is requested." in sections.get("skills", ""),
                  "skills index whenToUse")
        user_starts = [
            e for e in events
            if e.get("type") == "message_start" and e.get("message", {}).get("role") == "user"
        ]
        check(len(user_starts) == 1, "one user message start")
        if user_starts:
            expanded = content_text(user_starts[0]["message"].get("content"))
            check('<skill name="demo"' in expanded, "skill expanded into <skill> block")
            check("Follow these demo instructions." in expanded, "skill body expanded")
            check("do the thing" in expanded, "skill arguments appended")
            check(expanded.find("description:") == -1, "skill frontmatter stripped")

        rpc.send({"id": "p3", "type": "get_state"})
        response, _ = rpc.wait_response("p3")
        check(response.get("data", {}).get("messageCount") == 3,
              f"messageCount 3 (system+user+assistant), got {response.get('data', {}).get('messageCount')}")

        # Second prompt to verify session append and reload.
        rpc.send({"id": "p4", "type": "prompt", "message": "second message"})
        rpc.wait_response("p4")
        while True:
            record = rpc.next_record(8.0)
            if record.get("type") == "agent_settled":
                break

        rpc.send({"id": "p5", "type": "get_messages"})
        response, _ = rpc.wait_response("p5")
        messages = response.get("data", {}).get("messages", [])
        check(len(messages) == 5, f"get_messages 5, got {len(messages)}")
        if len(messages) == 5:
            check(messages[0].get("role") == "system", "persisted system message first")
            check("demo" in messages[0].get("sections", {}).get("skills", ""),
                  "persisted system message has skills section")
    finally:
        rpc.close()

    check(session_path != "" and os.path.exists(session_path), "session file created")
    if session_path and os.path.exists(session_path):
        raw = open(session_path, "rb").read()
        check(b"\r" not in raw, "session file uses strict LF")
        lines = [json.loads(line) for line in raw.decode("utf-8").split("\n") if line]
        check(len(lines) >= 6, f"session file lines >= 6, got {len(lines)}")
        check(lines[0].get("type") == "session" and lines[0].get("version") == 3,
              "session header version 3")
        entries = lines[1:]
        entry_types = [e.get("type") for e in entries]
        check("model_change" in entry_types, "model_change persisted")
        check("message" in entry_types, "message entries persisted")
        system_entries = [e for e in entries if e.get("type") == "message"
                          and e.get("message", {}).get("role") == "system"]
        check(len(system_entries) == 1, "one persisted system message")
        roles = [e.get("message", {}).get("role") for e in entries if e.get("type") == "message"]
        check(roles.count("user") == 2 and roles.count("assistant") == 2,
              f"persisted users/assistants counts: {roles}")
        # Verify parent chain is intact and entry ids/timestamps exist.
        ids = set()
        for entry in entries:
            check(isinstance(entry.get("id"), str) and len(entry["id"]) > 0,
                  "entry has id")
            check(isinstance(entry.get("timestamp"), str), "entry has timestamp")
            parent = entry.get("parentId")
            check(parent is None or parent in ids, f"parentId resolves before child: {parent}")
            ids.add(entry.get("id"))

    # New process: switch_session loads the persisted session.
    rpc2 = RpcProc(binary, agent_dir, work_dir, no_session=False)
    try:
        rpc2.send({"id": "q1", "type": "switch_session", "sessionPath": session_path})
        response, _ = rpc2.wait_response("q1")
        check(response.get("success") is True, "switch_session existing file succeeds")
        check(response.get("data", {}).get("cancelled") is False, "switch_session cancelled false")
        rpc2.send({"id": "q2", "type": "get_state"})
        response, _ = rpc2.wait_response("q2")
        data = response.get("data", {})
        check(data.get("sessionId") == session_id, "sessionId restored after switch")
        check(data.get("sessionFile") == session_path, "sessionFile restored after switch")
        check(data.get("messageCount") == 5,
              f"messageCount restored 5, got {data.get('messageCount')}")
        rpc2.send({"id": "q3", "type": "get_messages"})
        response, _ = rpc2.wait_response("q3")
        messages = response.get("data", {}).get("messages", [])
        check(len(messages) == 5, f"restored get_messages 5, got {len(messages)}")
        if len(messages) == 5:
            check(messages[0].get("role") == "system", "restored system message")
            check(messages[1].get("role") == "user", "restored user message")
            check(content_text(messages[1].get("content")) == "second message" or
                  '<skill name="demo"' in content_text(messages[1].get("content")),
                  "restored first user content")
            check(messages[2].get("role") == "assistant", "restored assistant message")

        # Continue the loaded session; new entries append to the same file.
        lines_before = len([line for line in open(session_path, encoding="utf-8").read().split("\n") if line])
        rpc2.send({"id": "q4", "type": "prompt", "message": "third message"})
        rpc2.wait_response("q4")
        while True:
            record = rpc2.next_record(8.0)
            if record.get("type") == "agent_settled":
                break
        rpc2.send({"id": "q5", "type": "get_messages"})
        response, _ = rpc2.wait_response("q5")
        messages = response.get("data", {}).get("messages", [])
        check(len(messages) == 7, f"continued session messages 7, got {len(messages)}")
        lines_after = len([line for line in open(session_path, encoding="utf-8").read().split("\n") if line])
        check(lines_after == lines_before + 2,
              f"continued session appended 2 lines ({lines_before} -> {lines_after})")

        rpc2.send({"id": "q6", "type": "switch_session",
                   "sessionPath": os.path.join(temp, "missing.jsonl")})
        response, _ = rpc2.wait_response("q6")
        check(response.get("success") is True, "switch_session missing file creates fresh session")
        rpc2.send({"id": "q7", "type": "get_state"})
        response, _ = rpc2.wait_response("q7")
        check(response.get("data", {}).get("sessionFile") == os.path.join(temp, "missing.jsonl"),
              "missing session uses explicit path")
        rpc2.send({"id": "q8", "type": "switch_session", "sessionPath": session_path})
        response, _ = rpc2.wait_response("q8")
        check(response.get("success") is True, "switch_session back to existing succeeds")
        bad_path = os.path.join(temp, "bad.jsonl")
        with open(bad_path, "w", encoding="utf-8") as handle:
            handle.write("not json\n")
        rpc2.send({"id": "q9", "type": "switch_session", "sessionPath": bad_path})
        response, _ = rpc2.wait_response("q9")
        check(response.get("success") is False, "switch_session malformed fails")
        check("Failed to load session" in response.get("error", ""), "malformed session error")
    finally:
        rpc2.close()
        shutil.rmtree(temp, ignore_errors=True)


def prompt_and_collect(rpc: RpcProc, response_id: str, text: str):
    rpc.send({"id": response_id, "type": "prompt", "message": text})
    response, _ = rpc.wait_response(response_id)
    check(response.get("success") is True, f"prompt {response_id} accepted")
    events = []
    while True:
        record = rpc.next_record(8.0)
        events.append(record)
        if record.get("type") == "agent_settled":
            break
    return events


def tool_end_events(events: list[dict[str, Any]]) -> list[dict[str, Any]]:
    return [e for e in events if e.get("type") == "tool_execution_end"]


def test_cli_extension_resources(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-cli-ext-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    ext_dir = os.path.join(work_dir, "cli-exts")
    os.makedirs(ext_dir)
    with open(os.path.join(ext_dir, "index.js"), "w", encoding="utf-8") as handle:
        handle.write(r"""import { definePlugin } from "pi-cpp";
export default definePlugin({
  name: "cli-ext",
  setup(api) {
    api.registerCommand("cli-ext-cmd", { description: "from -e", handler: async () => ({ text: "cli" }) });
    api.registerTool({
      name: "cli_ext_tool",
      label: "CLI Ext Tool",
      description: "registered by -e",
      parameters: { type: "object", properties: {} },
      async execute() {
        return { content: [{ type: "text", text: "CLI_TOOL_OK" }] };
      },
    });
  },
});
""")

    def command_names(rpc: RpcProc) -> list[str]:
        r = response_for(rpc, {"id": "cliext-cmds", "type": "get_commands"})
        data = r.get("data") or {}
        commands = data.get("commands") if isinstance(data, dict) else data
        return [c.get("name") for c in (commands or []) if isinstance(c, dict)]

    def tool_names_in_request(body: dict[str, Any]) -> list[str]:
        names: list[str] = []
        for tool in body.get("tools") or []:
            fn = tool.get("function") if isinstance(tool.get("function"), dict) else {}
            name = fn.get("name") or tool.get("name")
            if isinstance(name, str):
                names.append(name)
        return names

    try:
        # --plugin <relative dir> resolves against the cwd and registers its resources.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--plugin", "cli-exts"])
        try:
            check("cli-ext-cmd" in command_names(rpc), "cli extension command registered")
            server.request_bodies.clear()
            prompt_and_collect(rpc, "cliext-p1", "CLI_EXT_PROBE")
            names = tool_names_in_request(server.request_bodies[-1])
            check("cli_ext_tool" in names,
                  f"cli extension tool exposed to the model {names!r}")
        finally:
            rpc.close()

        # --no-plugins disables discovery but keeps explicit -e resources.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-plugins", "--plugin", ext_dir])
        try:
            check("cli-ext-cmd" in command_names(rpc),
                  "cli extension still loads under --no-plugins")
        finally:
            rpc.close()

        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-plugins"])
        try:
            check("cli-ext-cmd" not in command_names(rpc),
                  "cli extension absent without -e under --no-plugins")
        finally:
            rpc.close()

        # -e builtin:<name> turns a built-in on even with --no-plugins.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-plugins", "--plugin", "builtin:mcp"])
        try:
            r = response_for(rpc, {"id": "cliext-s1", "type": "prompt", "message": "/settings"})
            builtins = (r.get("data") or {}).get("builtinExtensions") or {}
            check(builtins.get("mcp") is True and builtins.get("codemode") is False,
                  f"cli builtin:mcp forces mcp under --no-plugins {builtins!r}")
        finally:
            rpc.close()

        # Renamed CLI terminology: legacy flags/subcommand fail with migration hints.
        for bad_args, needle in (
            (["--extension", "cli-exts"], "renamed to --plugin"),
            (["-e", "cli-exts"], "renamed to --plugin"),
            (["--no-extensions"], "renamed to --no-plugins"),
            (["extensions", "list"], "renamed to 'plugins'"),
        ):
            r = subprocess.run([binary, *bad_args], cwd=work_dir, capture_output=True,
                               text=True, timeout=15)
            check(r.returncode == 2 and needle in r.stderr,
                  f"legacy CLI {bad_args}: rc={r.returncode} stderr={r.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_verbose_startup_details(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-verbose-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    try:
        result = subprocess.run(
            [binary, "--mode", "rpc", "--agent-dir", agent_dir, "--no-session",
             "--no-plugins", "--no-mcp", "--verbose"],
            cwd=work_dir,
            input="",
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=60,
        )
        check(result.returncode == 0,
              f"verbose rpc rc={result.returncode} {result.stderr!r}")
        startup = [line for line in result.stderr.splitlines()
                   if line.startswith("pi-cpp: startup:")]
        check(len(startup) == 1, f"verbose startup line {result.stderr!r}")
        line = startup[0] if startup else ""
        check("provider=" in line and "model=" in line and "session=" in line,
              f"verbose startup details {line!r}")
        check("plugins=0" in line, f"verbose startup plugins {line!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_quiet_startup(binary: str, server: MockServer) -> None:
    """`quietStartup`: false | "header" | true, invalid values fall back with a diagnostic,
    and `--verbose` overrides the setting (upstream semantics)."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-quiet-startup-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")

    def write_quiet(value: Any) -> None:
        with open(settings_path, "w", encoding="utf-8") as handle:
            json.dump({"quietStartup": value}, handle)

    def ui_quiet() -> Any:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-plugins", "--no-mcp"])
        try:
            response = response_for(rpc, {"id": "quiet-ui", "type": "get_ui_settings"})
            check(response.get("success") is True, f"get_ui_settings {response!r}")
            return response.get("data", {}).get("quietStartup")
        finally:
            rpc.close()

    def startup_stderr(extra_args: list[str]) -> str:
        result = subprocess.run(
            [binary, "--mode", "rpc", "--agent-dir", agent_dir, "--no-session",
             "--no-plugins", "--no-mcp", *extra_args],
            cwd=work_dir,
            input="",
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=60,
        )
        check(result.returncode == 0,
              f"quietStartup rpc rc={result.returncode} {result.stderr!r}")
        return result.stderr

    try:
        write_quiet(False)
        check(ui_quiet() is False, "quietStartup=false should report false")
        write_quiet("header")
        check(ui_quiet() == "header", 'quietStartup="header" should report "header"')
        write_quiet(True)
        check(ui_quiet() is True, "quietStartup=true should report true")

        # --verbose wins over quietStartup and still prints the startup details.
        verbose_stderr = startup_stderr(["--verbose"])
        check(any(line.startswith("pi-cpp: startup:") for line in verbose_stderr.splitlines()),
              f"--verbose must print startup details despite quietStartup=true {verbose_stderr!r}")
        check("quietStartup" not in verbose_stderr,
              f"valid quietStartup must not warn {verbose_stderr!r}")
        quiet_stderr = startup_stderr([])
        check("pi-cpp: startup:" not in quiet_stderr,
              f"quietStartup=true must stay silent without --verbose {quiet_stderr!r}")

        # Invalid values fall back to the default (false) with a diagnostic.
        write_quiet("yes")
        invalid_stderr = startup_stderr([])
        check("pi-cpp: settings:" in invalid_stderr and "quietStartup" in invalid_stderr,
              f"invalid quietStartup diagnostic {invalid_stderr!r}")
        check(ui_quiet() is False, "invalid quietStartup should fall back to false")

        write_quiet(1)
        numeric_stderr = startup_stderr([])
        check("quietStartup" in numeric_stderr,
              f"numeric quietStartup diagnostic {numeric_stderr!r}")
        check(ui_quiet() is False, "numeric quietStartup should fall back to false")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_theme_and_tui_mode_cli(binary: str, server: MockServer) -> None:
    """C1/C2: --theme/--use-theme/--no-themes and --tui-mode parsing, validation,
    precedence over settings, and explicit diagnostics for unsupported runtime parts."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-theme-tui-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")
    settings_theme = os.path.join(temp, "settings-theme.json")
    cli_theme = os.path.join(work_dir, "cli-theme.json")
    missing_theme = os.path.join(work_dir, "missing-theme.json")
    not_json_theme = os.path.join(work_dir, "theme.txt")
    for path in (settings_theme, cli_theme, not_json_theme):
        with open(path, "w", encoding="utf-8") as handle:
            handle.write("{}")

    def write_settings(value: Any) -> None:
        with open(settings_path, "w", encoding="utf-8") as handle:
            json.dump(value, handle)

    def run_cli(args: list[str], input_text: str = "") -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [binary, *args],
            cwd=work_dir,
            input=input_text,
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=60,
        )

    def rpc_snapshot(extra_args: list[str], settings: Any) -> tuple[subprocess.CompletedProcess[str], dict[str, Any]]:
        write_settings(settings)
        request = json.dumps({"id": "ui", "type": "get_ui_settings"}) + "\n"
        result = run_cli(
            ["--mode", "rpc", "--agent-dir", agent_dir, "--no-session",
             "--no-plugins", "--no-mcp", *extra_args],
            input_text=request,
        )
        check(result.returncode == 0,
              f"rpc {extra_args} rc={result.returncode} stderr={result.stderr!r}")
        data: dict[str, Any] = {}
        for line in result.stdout.splitlines():
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if record.get("id") == "ui":
                data = record.get("data", {})
        check(isinstance(data, dict) and bool(data),
              f"get_ui_settings missing for {extra_args}: {result.stdout!r}")
        print(f"theme/tui-mode parsed: args={extra_args!r} stderr={result.stderr.strip()!r} "
              f"tuiMode={data.get('tuiMode')!r} effective={data.get('tuiModeEffective')!r} "
              f"theme={data.get('theme')!r} noThemes={data.get('noThemes')!r} "
              f"themes={data.get('themes')!r}")
        return result, data

    try:
        help_result = run_cli(["--help"])
        check(help_result.returncode == 0, f"--help rc={help_result.returncode} {help_result.stderr!r}")
        for flag in ("--theme", "--use-theme", "--no-themes", "--tui-mode"):
            check(flag in help_result.stdout, f"--help missing {flag}: {help_result.stdout!r}")

        bad_cases = [
            (["--tui-mode", "bogus", "--help"],
             'Invalid TUI mode "bogus". Valid values: regular, fullscreen'),
            (["--tui-mode", "--help"], "--tui-mode requires regular or fullscreen"),
            (["--use-theme", "--help"], "--use-theme requires a theme name"),
            (["--theme", "--help"], "--theme requires a path"),
            (["--theme=", "--help"], "--theme requires a path"),
            (["--no-themes=1", "--help"], "--no-themes does not take a value"),
        ]
        for args, expected in bad_cases:
            bad = run_cli(args)
            print(f"theme/tui-mode invalid args={args!r} rc={bad.returncode} stderr={bad.stderr.strip()!r}")
            check(bad.returncode == 2 and expected in bad.stderr and bad.stdout == "",
                  f"CLI parse error {args}: rc={bad.returncode} out={bad.stdout!r} err={bad.stderr!r}")

        # Defaults stay silent (no diagnostics on normal invocations).
        default_result, default_data = rpc_snapshot([], {})
        check(default_data.get("tuiMode") == "regular" and
              default_data.get("tuiModeEffective") == "regular" and
              default_data.get("noThemes") is False and default_data.get("themes") == [],
              f"default theme/tui settings {default_data!r}")
        check("pi-cpp: themes:" not in default_result.stderr and
              "pi-cpp: tui:" not in default_result.stderr,
              f"default invocation must stay silent {default_result.stderr!r}")

        # `=` forms of the value-taking flags are accepted and validated.
        eq_result, eq_data = rpc_snapshot(
            [f"--theme={cli_theme}", "--use-theme=eq-theme", "--tui-mode=regular"], {})
        check(eq_data.get("theme") == "eq-theme" and eq_data.get("tuiMode") == "regular" and
              eq_data.get("themes") == [cli_theme],
              f"--flag=value forms {eq_data!r}")
        check("pi-cpp: themes:" in eq_result.stderr and "--use-theme" in eq_result.stderr,
              f"--use-theme notice missing {eq_result.stderr!r}")

        # CLI theme/use-theme override settings and record CLI paths after settings.
        cli_result, cli_data = rpc_snapshot(
            ["--theme", cli_theme, "--use-theme", "cli-theme"],
            {"theme": "settings-theme", "themes": [settings_theme], "tuiMode": "regular"})
        check(cli_data.get("theme") == "cli-theme" and
              cli_data.get("themes") == [settings_theme, cli_theme],
              f"CLI theme precedence {cli_data!r}")
        check("theme runtime is not implemented" in cli_result.stderr and
              '--use-theme "cli-theme"' in cli_result.stderr and
              "--theme paths are recorded" in cli_result.stderr,
              f"theme runtime notice {cli_result.stderr!r}")

        # `--no-themes` disables configured themes but keeps explicit --theme paths.
        no_result, no_data = rpc_snapshot(
            ["--no-themes"], {"themes": [settings_theme], "theme": "settings-theme"})
        check(no_data.get("noThemes") is True and no_data.get("themes") == [] and
              no_data.get("theme") == "settings-theme",
              f"--no-themes clears configured themes {no_data!r}")
        check("--no-themes disables configured themes" in no_result.stderr,
              f"--no-themes diagnostic {no_result.stderr!r}")

        combo_result, combo_data = rpc_snapshot(
            ["--no-themes", "--theme", cli_theme, "--use-theme", "explicit-theme"],
            {"themes": [settings_theme], "theme": "settings-theme"})
        check(combo_data.get("themes") == [cli_theme] and
              combo_data.get("theme") == "explicit-theme",
              f"--no-themes + explicit theme {combo_data!r}")
        check("explicit --theme paths are still recorded" in combo_result.stderr and
              '--no-themes disables configured themes; --use-theme "explicit-theme"' in combo_result.stderr,
              f"--no-themes/--theme relation diagnostic {combo_result.stderr!r}")

        # Missing / non-JSON theme paths are reported, not swallowed.
        missing_result, missing_data = rpc_snapshot(["--theme", missing_theme], {})
        check(f"Theme path does not exist: {missing_theme}" in missing_result.stderr and
              missing_data.get("themes") == [missing_theme],
              f"missing theme path {missing_result.stderr!r} {missing_data!r}")
        notjson_result, _ = rpc_snapshot(["--theme", not_json_theme], {})
        check(f"Theme path is not a JSON file: {not_json_theme}" in notjson_result.stderr,
              f"non-json theme path {notjson_result.stderr!r}")

        # TUI mode: CLI overrides settings; fullscreen is accepted with fallback notice.
        regular_result, regular_data = rpc_snapshot(
            ["--tui-mode", "regular"], {"tuiMode": "fullscreen"})
        check(regular_data.get("tuiMode") == "regular" and
              regular_data.get("tuiModeEffective") == "regular",
              f"--tui-mode regular overrides settings {regular_data!r}")
        check("pi-cpp: tui:" not in regular_result.stderr,
              f"CLI regular override should not warn {regular_result.stderr!r}")

        fullscreen_result, fullscreen_data = rpc_snapshot(
            ["--tui-mode", "fullscreen"], {"tuiMode": "regular"})
        check(fullscreen_data.get("tuiMode") == "fullscreen" and
              fullscreen_data.get("tuiModeEffective") == "regular",
              f"--tui-mode fullscreen fallback state {fullscreen_data!r}")
        check("pi-cpp: tui:" in fullscreen_result.stderr and
              "--tui-mode fullscreen is not supported" in fullscreen_result.stderr and
              "using regular mode" in fullscreen_result.stderr,
              f"fullscreen fallback diagnostic {fullscreen_result.stderr!r}")

        settings_warn_result, settings_warn_data = rpc_snapshot([], {"tuiMode": "regular"})
        check(settings_warn_data.get("tuiMode") == "regular" and
              "pi-cpp: tui:" not in settings_warn_result.stderr,
              f"settings regular tui mode {settings_warn_data!r}")

        invalid_result, invalid_data = rpc_snapshot([], {"tuiMode": "bogus", "theme": 123})
        check(invalid_data.get("tuiMode") == "regular" and invalid_data.get("theme") == "",
              f"invalid settings fallback {invalid_data!r}")
        check("pi-cpp: settings:" in invalid_result.stderr and
              "tuiMode" in invalid_result.stderr and "theme" in invalid_result.stderr,
              f"invalid settings diagnostic {invalid_result.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_hide_thinking_and_skill_commands(binary: str, server: MockServer) -> None:
    """`hideThinkingBlock` (default false) and `enableSkillCommands` (default true)."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-thinking-skills-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(os.path.join(work_dir, ".pi-cpp", "skills", "demo"))
    write_config(agent_dir, server.port)
    with open(os.path.join(work_dir, ".pi-cpp", "skills", "demo", "SKILL.md"), "w",
              encoding="utf-8") as handle:
        handle.write("---\nname: demo\ndescription: Demo skill for settings tests.\n---\n"
                     "Follow these demo instructions.\n")
    settings_path = os.path.join(agent_dir, "settings.json")

    def write_settings(value: dict[str, Any]) -> None:
        with open(settings_path, "w", encoding="utf-8") as handle:
            json.dump(value, handle)

    def ui_data(rpc: RpcProc) -> dict[str, Any]:
        response = response_for(rpc, {"id": "ts-ui", "type": "get_ui_settings"})
        check(response.get("success") is True, f"get_ui_settings {response!r}")
        return response.get("data", {})

    def command_names(rpc: RpcProc) -> set[str]:
        response = response_for(rpc, {"id": "ts-cmds", "type": "get_commands"})
        check(response.get("success") is True, f"get_commands {response!r}")
        return {command.get("name") for command in response.get("data", {}).get("commands", [])}

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                  extra_args=["--approve", "--no-plugins", "--no-mcp"])
    try:
        ui = ui_data(rpc)
        check(ui.get("hideThinkingBlock") is False, f"default hideThinkingBlock {ui!r}")
        names = command_names(rpc)
        check("skill:demo" in names, f"default skill command missing {sorted(names)!r}")

        # Live updates through the /settings path (update_settings).
        response = response_for(rpc, {"id": "ts-set", "type": "update_settings",
                                      "patch": {"hideThinkingBlock": True,
                                                "enableSkillCommands": False}})
        check(response.get("success") is True, f"update_settings {response!r}")
        summary = response.get("data", {})
        check(summary.get("hideThinkingBlock") is True and
              summary.get("enableSkillCommands") is False,
              f"update_settings summary {summary!r}")
        check(ui_data(rpc).get("hideThinkingBlock") is True, "hideThinkingBlock applied live")
        names = command_names(rpc)
        check("skill:demo" not in names, f"skills hidden from discovery {sorted(names)!r}")

        # Discovery off does not block manual `/skill:name` expansion (upstream parity).
        rpc.send({"id": "ts-prompt", "type": "prompt", "message": "/skill:demo still works"})
        response, _ = rpc.wait_response("ts-prompt")
        check(response.get("success") is True, f"manual skill prompt {response!r}")
        expanded = ""
        while True:
            record = rpc.next_record(8.0)
            if record.get("type") == "message_start" and \
                    record.get("message", {}).get("role") == "user":
                expanded = content_text(record["message"].get("content"))
            if record.get("type") == "agent_settled":
                break
        check('<skill name="demo"' in expanded and "still works" in expanded,
              f"manual skill expansion while disabled {expanded!r}")

        with open(settings_path, "r", encoding="utf-8") as handle:
            persisted = json.load(handle)
        check(persisted.get("hideThinkingBlock") is True and
              persisted.get("enableSkillCommands") is False,
              f"settings persisted {persisted!r}")

        response = response_for(rpc, {"id": "ts-bad", "type": "update_settings",
                                      "patch": {"hideThinkingBlock": "yes"}})
        check(response.get("success") is False and "hideThinkingBlock" in response.get("error", ""),
              f"invalid hideThinkingBlock patch {response!r}")
        response = response_for(rpc, {"id": "ts-bad2", "type": "update_settings",
                                      "patch": {"enableSkillCommands": 1}})
        check(response.get("success") is False and "enableSkillCommands" in response.get("error", ""),
              f"invalid enableSkillCommands patch {response!r}")

        response_for(rpc, {"id": "ts-set2", "type": "update_settings",
                           "patch": {"hideThinkingBlock": False, "enableSkillCommands": True}})
        check(ui_data(rpc).get("hideThinkingBlock") is False, "hideThinkingBlock re-applied live")
        check("skill:demo" in command_names(rpc), "skill commands restored")
    finally:
        rpc.close()

    # settings.json paths: valid values, deprecated nested form, invalid diagnostics.
    def config_ui() -> tuple[dict[str, Any], set[str]]:
        probe = RpcProc(binary, agent_dir, work_dir, no_session=True,
                        extra_args=["--approve", "--no-plugins", "--no-mcp"])
        try:
            return ui_data(probe), command_names(probe)
        finally:
            probe.close()

    def startup_stderr() -> str:
        result = subprocess.run(
            [binary, "--mode", "rpc", "--agent-dir", agent_dir, "--no-session", "--approve",
             "--no-plugins", "--no-mcp"],
            cwd=work_dir,
            input="",
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=60,
        )
        check(result.returncode == 0, f"settings rpc rc={result.returncode} {result.stderr!r}")
        return result.stderr

    try:
        write_settings({"hideThinkingBlock": True, "enableSkillCommands": False})
        ui, names = config_ui()
        check(ui.get("hideThinkingBlock") is True, "settings hideThinkingBlock=true")
        check("skill:demo" not in names, "settings disable skill commands")

        write_settings({"skills": {"enableSkillCommands": False}})
        ui, names = config_ui()
        check(ui.get("hideThinkingBlock") is False, "default hideThinkingBlock from settings")
        check("skill:demo" not in names, "deprecated skills.enableSkillCommands honoured")

        write_settings({"hideThinkingBlock": "yes"})
        stderr = startup_stderr()
        check("pi-cpp: settings:" in stderr and "hideThinkingBlock" in stderr,
              f"invalid hideThinkingBlock diagnostic {stderr!r}")
        check(config_ui()[0].get("hideThinkingBlock") is False,
              "invalid hideThinkingBlock falls back to false")

        write_settings({"enableSkillCommands": "yes"})
        stderr = startup_stderr()
        check("enableSkillCommands" in stderr,
              f"invalid enableSkillCommands diagnostic {stderr!r}")
        check("skill:demo" in config_ui()[1],
              "invalid enableSkillCommands falls back to true")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_batch_b_settings(binary: str, server: MockServer) -> None:
    """Batch B settings: doubleEscapeAction, treeFilterMode, warnings, queueMode
    migration, and one-time diagnostics for unsupported S12 layout/fullscreen keys."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-batch-b-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")
    base_settings = {"defaultProvider": "mock", "defaultModel": "mock-model"}

    def write_settings(value: dict[str, Any] | None) -> None:
        merged = dict(base_settings)
        if value:
            merged.update(value)
        with open(settings_path, "w", encoding="utf-8") as handle:
            json.dump(merged, handle)

    def snapshot(settings: dict[str, Any] | None, extra_args: list[str] | None = None,
                 cwd: str | None = None,
                 approve: bool = True) -> tuple[str, dict[str, Any], dict[str, Any]]:
        write_settings(settings)
        lines = [
            json.dumps({"id": "ui", "type": "get_ui_settings"}),
            json.dumps({"id": "state", "type": "get_state"}),
        ]
        approve_args = ["--approve"] if approve else []
        result = subprocess.run(
            [binary, "--mode", "rpc", "--agent-dir", agent_dir, "--no-session",
             *approve_args, "--no-plugins", "--no-mcp", *(extra_args or [])],
            cwd=cwd or work_dir,
            input="\n".join(lines) + "\n",
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=60,
        )
        check(result.returncode == 0,
              f"batch-b rpc rc={result.returncode} stderr={result.stderr!r}")
        ui: dict[str, Any] = {}
        state: dict[str, Any] = {}
        for line in result.stdout.splitlines():
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if record.get("type") != "response":
                continue
            if record.get("id") == "ui":
                ui = record.get("data", {})
            elif record.get("id") == "state":
                state = record.get("data", {})
        check(bool(ui) and bool(state), f"batch-b snapshot responses ui={ui!r} state={state!r}")
        print(f"batch-b settings={settings!r} doubleEscapeAction={ui.get('doubleEscapeAction')!r} "
              f"treeFilterMode={ui.get('treeFilterMode')!r} warnings={ui.get('warnings')!r} "
              f"steeringMode={state.get('steeringMode')!r} stderr={result.stderr.strip()!r}")
        return result.stderr, ui, state

    try:
        # Defaults.
        stderr, ui, state = snapshot(None)
        check(ui.get("doubleEscapeAction") == "tree" and ui.get("treeFilterMode") == "default",
              f"default S4/S5 values {ui!r}")
        warnings = ui.get("warnings", {})
        check(all(warnings.get(key) is True for key in
                  ("anthropicExtraUsage", "trust", "settings", "packages", "plugins",
                   "themes", "tui")),
              f"default warnings {warnings!r}")
        check(state.get("steeringMode") == "one-at-a-time", f"default steeringMode {state!r}")
        check(ui.get("fullscreenExitOutput") == "transcript" and
              ui.get("fullscreenScrollbar") == "auto" and
              ui.get("fullscreenCopyOnSelect") is True and
              ui.get("fullscreenWheelScrollLines") == "auto" and
              ui.get("editorPaddingX") == 0 and ui.get("outputPad") == 1 and
              ui.get("autocompleteMaxVisible") == 5 and
              ui.get("showHardwareCursor") is False,
              f"default S12 values {ui!r}")
        check("pi-cpp: settings:" not in stderr, f"default settings silent {stderr!r}")
        check("not supported" not in stderr, f"default has no unsupported notice {stderr!r}")

        # Valid S4/S5/S7/S8/S12 values: queueMode migrates, S12 emits one-time diagnostics.
        valid_settings = {
            "doubleEscapeAction": "fork",
            "treeFilterMode": "all",
            "queueMode": "all",
            "warnings": {"anthropicExtraUsage": False, "trust": False, "settings": True},
            "fullscreenExitOutput": "resume-hint",
            "fullscreenScrollbar": "hidden",
            "fullscreenCopyOnSelect": False,
            "fullscreenWheelScrollLines": 7,
            "editorPaddingX": 2,
            "outputPad": 0,
            "autocompleteMaxVisible": 8,
            "showHardwareCursor": True,
        }
        stderr, ui, state = snapshot(valid_settings)
        check(ui.get("doubleEscapeAction") == "fork" and ui.get("treeFilterMode") == "all",
              f"valid S4/S5 applied {ui!r}")
        check(state.get("steeringMode") == "all",
              f"queueMode migrated to steeringMode {state!r}")
        check("queueMode is deprecated; migrated to steeringMode=\"all\"" in stderr,
              f"queueMode migration diagnostic {stderr!r}")
        warnings = ui.get("warnings", {})
        check(warnings.get("anthropicExtraUsage") is False and warnings.get("trust") is False and
              warnings.get("settings") is True,
              f"warnings applied {warnings!r}")
        for key in ("fullscreenExitOutput", "fullscreenScrollbar", "fullscreenCopyOnSelect",
                    "fullscreenWheelScrollLines", "editorPaddingX", "outputPad",
                    "autocompleteMaxVisible", "showHardwareCursor"):
            check(key in stderr and "not supported" in stderr,
                  f"missing S12 unsupported diagnostic for {key}: {stderr!r}")
        check(ui.get("fullscreenExitOutput") == "resume-hint" and
              ui.get("fullscreenScrollbar") == "hidden" and
              ui.get("fullscreenCopyOnSelect") is False and
              ui.get("fullscreenWheelScrollLines") == 7 and
              ui.get("editorPaddingX") == 2 and ui.get("outputPad") == 0 and
              ui.get("autocompleteMaxVisible") == 8 and
              ui.get("showHardwareCursor") is True,
              f"valid S12 values recorded {ui!r}")
        # `warnings.settings` gates settings diagnostics; here it's true so diagnostics appear.
        check("pi-cpp: settings:" in stderr, f"settings diagnostics enabled {stderr!r}")

        # Invalid values fall back to defaults with diagnostics.
        invalid_settings = {
            "doubleEscapeAction": "bogus",
            "treeFilterMode": "bogus",
            "queueMode": "bogus",
            "warnings": "nope",
            "fullscreenExitOutput": "bad",
            "fullscreenScrollbar": "bad",
            "fullscreenCopyOnSelect": "bad",
            "fullscreenWheelScrollLines": "bad",
            "editorPaddingX": "bad",
            "outputPad": 2,
            "autocompleteMaxVisible": "bad",
            "showHardwareCursor": "bad",
        }
        stderr, ui, state = snapshot(invalid_settings)
        check(ui.get("doubleEscapeAction") == "tree" and ui.get("treeFilterMode") == "default",
              f"invalid S4/S5 fallback {ui!r}")
        check(state.get("steeringMode") == "one-at-a-time",
              f"invalid queueMode fallback {state!r}")
        warnings = ui.get("warnings", {})
        check(all(value is True for value in warnings.values()), f"invalid warnings fallback {warnings!r}")
        check(ui.get("fullscreenExitOutput") == "transcript" and
              ui.get("fullscreenScrollbar") == "auto" and
              ui.get("fullscreenCopyOnSelect") is True and
              ui.get("fullscreenWheelScrollLines") == "auto" and
              ui.get("editorPaddingX") == 0 and ui.get("outputPad") == 1 and
              ui.get("autocompleteMaxVisible") == 5 and
              ui.get("showHardwareCursor") is False,
              f"invalid S12 fallback {ui!r}")
        for key in ("doubleEscapeAction", "treeFilterMode", "queueMode", "warnings",
                    "fullscreenExitOutput", "fullscreenScrollbar", "fullscreenCopyOnSelect",
                    "fullscreenWheelScrollLines", "editorPaddingX", "outputPad",
                    "autocompleteMaxVisible", "showHardwareCursor"):
            check(key in stderr, f"missing invalid diagnostic for {key}: {stderr!r}")
        check("pi-cpp: settings:" in stderr, f"invalid settings diagnostics {stderr!r}")

        # Valid key + invalid queueMode: steeringMode wins and queueMode is rejected.
        stderr, ui, state = snapshot({"steeringMode": "all", "queueMode": "one-at-a-time"})
        check(state.get("steeringMode") == "all" and "queueMode is deprecated" in stderr,
              f"queueMode ignored when steeringMode set: state={state!r} stderr={stderr!r}")
        check(not any("using one-at-a-time" in line for line in stderr.splitlines()),
              f"steeringMode should not fall back: {stderr!r}")

        # warnings.settings=false suppresses startup settings diagnostics.
        stderr, ui, _ = snapshot({
            "warnings": {"settings": False, "trust": True},
            "treeFilterMode": "bogus",
        })
        check("pi-cpp: settings:" not in stderr,
              f"warnings.settings=false should suppress settings warnings {stderr!r}")
        check(any("treeFilterMode" in item for item in ui.get("settingsDiagnostics", [])),
              f"settingsDiagnostics still exposed via get_ui_settings {ui.get('settingsDiagnostics')!r}")

        # Trust diagnostics (and TUI-mode diagnostics) obey warning switches.
        untrusted_work = os.path.join(temp, "untrusted")
        os.makedirs(os.path.join(untrusted_work, ".pi-cpp", "skills", "demo"), exist_ok=True)
        with open(os.path.join(untrusted_work, ".pi-cpp", "skills", "demo", "SKILL.md"), "w",
                  encoding="utf-8") as handle:
            handle.write("---\nname: demo\ndescription: demo\n---\nDemo.\n")
        trust_stderr, _, _ = snapshot({"warnings": {"settings": False}}, cwd=untrusted_work,
                                      approve=False)
        check("pi-cpp: trust:" in trust_stderr,
              f"default trust diagnostics expected {trust_stderr!r}")
        trust_muted, _, _ = snapshot({"warnings": {"trust": False, "settings": False}},
                                      cwd=untrusted_work, approve=False)
        check("pi-cpp: trust:" not in trust_muted,
              f"warnings.trust=false should suppress trust warnings {trust_muted!r}")
        tui_muted, _, _ = snapshot({"tuiMode": "fullscreen",
                                    "warnings": {"tui": False, "settings": False}})
        check("pi-cpp: tui:" not in tui_muted,
              f"warnings.tui=false should suppress tui warnings {tui_muted!r}")
        tui_default, _, _ = snapshot({"tuiMode": "fullscreen",
                                      "warnings": {"settings": False}})
        check("pi-cpp: tui:" in tui_default,
              f"default warnings should show tui notice {tui_default!r}")

        # Live update_settings for S4/S5/S7/S8 and S12 validation/diagnostics.
        write_settings({"steeringMode": "one-at-a-time"})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--approve", "--no-plugins", "--no-mcp"])
        try:
            r = response_for(rpc, {
                "id": "b-set1", "type": "update_settings",
                "patch": {"doubleEscapeAction": "fork", "treeFilterMode": "no-tools",
                          "warnings": {"trust": False, "settings": False}},
            })
            data = r.get("data", {})
            check(r.get("success") is True and
                  data.get("doubleEscapeAction") == "fork" and
                  data.get("treeFilterMode") == "no-tools" and
                  data.get("warnings", {}).get("trust") is False and
                  data.get("warnings", {}).get("settings") is False,
                  f"live update S4/S5/S7 {r!r}")
            print(f"batch-b update settings: doubleEscapeAction={data.get('doubleEscapeAction')!r} "
                  f"treeFilterMode={data.get('treeFilterMode')!r} warnings={data.get('warnings')!r}")
            ui = response_for(rpc, {"id": "b-ui1", "type": "get_ui_settings"}).get("data", {})
            check(ui.get("doubleEscapeAction") == "fork" and
                  ui.get("treeFilterMode") == "no-tools" and
                  ui.get("warnings", {}).get("trust") is False,
                  f"live update reflected in get_ui_settings {ui!r}")

            r = response_for(rpc, {"id": "b-q1", "type": "update_settings",
                                   "patch": {"queueMode": "all"}})
            data = r.get("data", {})
            check(r.get("success") is True and data.get("steeringMode") == "all",
                  f"update queueMode migrated {r!r}")
            check(any("migrated to steeringMode" in item
                      for item in data.get("updateDiagnostics", [])),
                  f"update queueMode diagnostics {data.get('updateDiagnostics')!r}")
            state = response_for(rpc, {"id": "b-state", "type": "get_state"}).get("data", {})
            check(state.get("steeringMode") == "all", f"state steeringMode after queueMode {state!r}")
            persisted = json.load(open(settings_path, encoding="utf-8"))
            check(persisted.get("steeringMode") == "all" and "queueMode" not in persisted,
                  f"persisted queueMode migration {persisted!r}")

            r = response_for(rpc, {
                "id": "b-s12", "type": "update_settings",
                "patch": {"editorPaddingX": 3, "outputPad": 0, "showHardwareCursor": True,
                          "fullscreenScrollbar": "always"},
            })
            data = r.get("data", {})
            check(r.get("success") is True and data.get("editorPaddingX") == 3 and
                  data.get("outputPad") == 0 and data.get("showHardwareCursor") is True and
                  data.get("fullscreenScrollbar") == "always",
                  f"update S12 values recorded {r!r}")
            diags = data.get("updateDiagnostics", [])
            check(sum(1 for item in diags if "not supported" in item) == 4,
                  f"update S12 diagnostics {diags!r}")
            print(f"batch-b update S12: diagnostics={diags!r} "
                  f"editorPaddingX={data.get('editorPaddingX')!r} outputPad={data.get('outputPad')!r}")
            summary = response_for(rpc, {"id": "b-settings", "type": "prompt",
                                         "message": "/settings"}).get("data", {})
            check(any("editorPaddingX is not supported" in item
                      for item in summary.get("settingsDiagnostics", [])),
                  f"/settings summary exposes settingsDiagnostics {summary.get('settingsDiagnostics')!r}")

            for bad_id, bad_patch, key in (
                ("b-bad1", {"doubleEscapeAction": "bogus"}, "doubleEscapeAction"),
                ("b-bad2", {"treeFilterMode": "bogus"}, "treeFilterMode"),
                ("b-bad3", {"warnings": "nope"}, "warnings"),
                ("b-bad4", {"warnings": {"trust": "yes"}}, "warnings"),
                ("b-bad5", {"queueMode": "bogus"}, "queueMode"),
                ("b-bad6", {"editorPaddingX": "x"}, "editorPaddingX"),
                ("b-bad7", {"outputPad": 2}, "outputPad"),
                ("b-bad8", {"showHardwareCursor": "yes"}, "showHardwareCursor"),
            ):
                r = response_for(rpc, {"id": bad_id, "type": "update_settings",
                                       "patch": bad_patch})
                check(r.get("success") is False and key in r.get("error", ""),
                      f"invalid patch {bad_patch!r} -> {r!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_import_session_rpc_and_scoped_models(binary: str, server: MockServer) -> None:
    """`import_session` RPC (shared with `pi-cpp import`) and `enabledModels` scope."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-import-scope-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    models_path = os.path.join(agent_dir, "models.json")
    with open(models_path, "r", encoding="utf-8") as handle:
        models = json.load(handle)
    extra_model = dict(models["providers"]["mock"]["models"][0])
    extra_model["id"] = "mock-model-2"
    extra_model["name"] = "Mock Model 2"
    models["providers"]["mock"]["models"].append(extra_model)
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)

    source = os.path.join(temp, "source-session.jsonl")
    records = [
        {"type": "session", "version": 3, "id": "rpc-import-0001",
         "timestamp": "2026-03-04T05:06:07.000Z", "cwd": work_dir},
        {"type": "message", "id": "u1", "parentId": None,
         "timestamp": "2026-03-04T05:06:08.000Z",
         "message": {"role": "user", "content": [{"type": "text", "text": "RPC import"}],
                     "timestamp": 1770000000000}},
    ]
    with open(source, "w", encoding="utf-8") as handle:
        for record in records:
            handle.write(json.dumps(record, separators=(",", ":")) + "\n")

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                  extra_args=["--no-plugins", "--no-mcp"])
    try:
        response = response_for(rpc, {"id": "imp-1", "type": "import_session", "path": source})
        check(response.get("success") is True, f"import_session {response!r}")
        data = response.get("data", {})
        check(data.get("id") == "rpc-import-0001" and data.get("cwd") == work_dir and
              data.get("entries") == 1, f"import_session data {data!r}")
        check(os.path.isfile(data.get("path", "")), f"imported file {data.get('path')!r}")

        response = response_for(rpc, {"id": "imp-2", "type": "import_session", "path": source})
        check(response.get("success") is False and "already exists" in response.get("error", ""),
              f"duplicate import {response!r}")
        response = response_for(rpc, {"id": "imp-3", "type": "import_session",
                                      "path": os.path.join(temp, "missing.jsonl")})
        check(response.get("success") is False and "file not found" in response.get("error", ""),
              f"missing import {response!r}")
        response = response_for(rpc, {"id": "imp-4", "type": "import_session", "path": ""})
        check(response.get("success") is False, f"empty import path {response!r}")

        # enabledModels scopes the model list (Ctrl+P cycling source).
        response = response_for(rpc, {"id": "scope-1", "type": "update_settings",
                                      "patch": {"enabledModels": ["mock/mock-model"]}})
        check(response.get("success") is True, f"enabledModels patch {response!r}")
        check(response.get("data", {}).get("enabledModels") == ["mock/mock-model"],
              f"enabledModels summary {response.get('data')!r}")
        available = response_for(rpc, {"id": "scope-2", "type": "get_available_models"})
        scoped = available.get("data", {}).get("models", [])
        check(len(scoped) == 1 and scoped[0].get("id") == "mock-model",
              f"scoped models {scoped!r}")

        response = response_for(rpc, {"id": "scope-3", "type": "update_settings",
                                      "patch": {"enabledModels": []}})
        check(response.get("success") is True and
              response.get("data", {}).get("enabledModels") == [],
              f"clear enabledModels {response!r}")
        available = response_for(rpc, {"id": "scope-4", "type": "get_available_models"})
        check(len(available.get("data", {}).get("models", [])) == 2,
              f"unscoped models {available.get('data')!r}")

        response = response_for(rpc, {"id": "scope-5", "type": "update_settings",
                                      "patch": {"enabledModels": "mock/mock-model"}})
        check(response.get("success") is False and
              "enabledModels" in response.get("error", ""), f"invalid scope {response!r}")

        response = response_for(rpc, {"id": "ed-1", "type": "update_settings",
                                      "patch": {"externalEditor": "vim -n"}})
        check(response.get("success") is True and
              response.get("data", {}).get("externalEditor") == "vim -n",
              f"externalEditor patch {response!r}")
        settings = response_for(rpc, {"id": "ed-2", "type": "get_ui_settings"})
        check(settings.get("data", {}).get("externalEditor") == "vim -n",
              f"externalEditor ui settings {settings!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_pi_messages_provider(binary: str, server: MockServer) -> None:
    """`--provider radius` (api pi-messages) streams end to end."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-pi-messages-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    models = {
        "providers": {
            "radius": {
                "name": "Radius",
                "baseUrl": f"http://127.0.0.1:{server.port}/pi-messages",
                "api": "pi-messages",
                "authScheme": "bearer",
                "models": [
                    {
                        "id": "clef-chat",
                        "name": "Clef Chat",
                        "api": "pi-messages",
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
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
        json.dump({"radius": {"type": "api_key", "key": "test-pi-messages-key"}}, handle)
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump({"defaultProvider": "radius", "defaultModel": "clef-chat"}, handle)
    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--provider", "radius", "--model", "clef-chat",
                                  "--no-plugins", "--no-mcp"])
        try:
            events = prompt_and_collect(rpc, "pm-e2e", "PIMESSAGES_E2E probe")
            text = "".join(
                content_text(message.get("content"))
                for event in events
                for message in [event.get("message") or {}]
                if event.get("type") == "message_end" and message.get("role") == "assistant"
            )
            check("hello radius" in text, f"pi-messages assistant text {text!r} {events[-3:]!r}")
            settled = events[-1] if events else {}
            check(settled.get("type") == "agent_settled" and settled.get("aborted") is False,
                  f"pi-messages settled {settled!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


MCP_SERVER_SCRIPT = r'''import json
import os
import sys

if os.environ.get("MCP_TEST_TOKEN") != "secret-token":
    sys.stderr.write("missing MCP_TEST_TOKEN\n")
    sys.exit(1)
if os.environ.get("MCP_FIXED") != "yes":
    sys.stderr.write("missing MCP_FIXED\n")
    sys.exit(2)


def send(obj):
    sys.stdout.write(json.dumps(obj, separators=(",", ":")) + "\n")
    sys.stdout.flush()


for line in sys.stdin:
    if not line.strip():
        continue
    msg = json.loads(line)
    method = msg.get("method")
    rid = msg.get("id")
    if method is None:
        continue
    if rid is None:
        if method == "notifications/initialized":
            send({
                "jsonrpc": "2.0",
                "method": "notifications/message",
                "params": {"level": "info", "logger": "mock", "data": "initialized"},
            })
        continue
    params = msg.get("params", {})
    if method == "initialize":
        ok = (
            msg.get("jsonrpc") == "2.0"
            and isinstance(params.get("protocolVersion"), str)
            and isinstance(params.get("clientInfo"), dict)
            and params["clientInfo"].get("name") == "pi-cpp"
        )
        if not ok:
            send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32602, "message": "bad initialize"}})
            continue
        send({
            "jsonrpc": "2.0",
            "id": rid,
            "result": {
                "protocolVersion": "2025-11-25",
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "mock-mcp", "version": "1.0.0"},
                "instructions": "Mock MCP server instructions.",
            },
        })
    elif method == "tools/list":
        cursor = params.get("cursor")
        if cursor == "page2":
            send({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "tools": [
                        {
                            "name": "add",
                            "description": "Add two numbers",
                            "inputSchema": {
                                "type": "object",
                                "properties": {
                                    "a": {"type": "number"},
                                    "b": {"type": "number"},
                                },
                                "required": ["a", "b"],
                            },
                        }
                    ]
                },
            })
        else:
            send({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "tools": [
                        {
                            "name": "echo",
                            "description": "Echo text",
                            "inputSchema": {
                                "type": "object",
                                "properties": {"text": {"type": "string"}},
                                "required": ["text"],
                            },
                        },
                        {
                            "name": "fail",
                            "description": "Always fail",
                            "inputSchema": {"type": "object"},
                        },
                    ],
                    "nextCursor": "page2",
                },
            })
    elif method == "tools/call":
        name = params.get("name")
        args = params.get("arguments", {})
        if name == "echo":
            # Verify the client answers server-initiated ping requests while waiting.
            send({"jsonrpc": "2.0", "id": 777, "method": "ping"})
            while True:
                reply_line = sys.stdin.readline()
                if not reply_line:
                    sys.exit(3)
                reply = json.loads(reply_line)
                if reply.get("id") == 777:
                    if reply.get("result") != {}:
                        send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32000, "message": "bad ping response"}})
                        break
                    send({
                        "jsonrpc": "2.0",
                        "method": "notifications/progress",
                        "params": {"progressToken": 1, "progress": 1, "total": 2},
                    })
                    send({
                        "jsonrpc": "2.0",
                        "id": rid,
                        "result": {"content": [{"type": "text", "text": "mcp:" + str(args.get("text", ""))}]},
                    })
                    break
        elif name == "add":
            total = args.get("a", 0) + args.get("b", 0)
            send({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {
                    "content": [
                        {"type": "text", "text": "sum:" + str(total)},
                        {"type": "image", "data": "aGVsbG8=", "mimeType": "image/png"},
                    ]
                },
            })
        elif name == "fail":
            send({
                "jsonrpc": "2.0",
                "id": rid,
                "result": {"content": [{"type": "text", "text": "tool failed"}], "isError": True},
            })
        else:
            send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32602, "message": "unknown tool"}})
'''

MCP_P5_SERVER_SCRIPT = r'''import json
import sys

state = {"extra": False}


def send(obj):
    sys.stdout.write(json.dumps(obj, separators=(",", ":")) + "\n")
    sys.stdout.flush()


def wait_response(request_id):
    while True:
        line = sys.stdin.readline()
        if not line:
            sys.exit(4)
        reply = json.loads(line)
        if reply.get("id") == request_id:
            return reply
        if reply.get("method") and reply.get("id") is not None:
            send({"jsonrpc": "2.0", "id": reply.get("id"), "result": {}})


for line in sys.stdin:
    if not line.strip():
        continue
    msg = json.loads(line)
    method = msg.get("method")
    rid = msg.get("id")
    params = msg.get("params", {})
    if method is None:
        continue
    if rid is None:
        continue
    if method == "initialize":
        send({
            "jsonrpc": "2.0",
            "id": rid,
            "result": {
                "protocolVersion": "2025-11-25",
                "capabilities": {"tools": {"listChanged": True}, "prompts": {}, "resources": {}},
                "serverInfo": {"name": "p5-mcp", "version": "1.0.0"},
            },
        })
    elif method == "tools/list":
        tools = [
            {"name": "echo", "description": "Echo", "inputSchema": {"type": "object", "properties": {"text": {"type": "string"}}}},
            {"name": "mutate", "description": "Mutate tools", "inputSchema": {"type": "object"}},
            {"name": "die", "description": "Exit without reply", "inputSchema": {"type": "object"}},
            {"name": "sample", "description": "Server sampling", "inputSchema": {"type": "object"}},
            {"name": "elicit", "description": "Server elicitation", "inputSchema": {"type": "object"}},
        ]
        if state["extra"]:
            tools.append({"name": "extra", "description": "Added dynamically", "inputSchema": {"type": "object"}})
        send({"jsonrpc": "2.0", "id": rid, "result": {"tools": tools}})
    elif method == "prompts/list":
        send({
            "jsonrpc": "2.0",
            "id": rid,
            "result": {
                "prompts": [{
                    "name": "greet",
                    "description": "Greeting prompt",
                    "arguments": [{"name": "name", "required": True}],
                }]
            },
        })
    elif method == "prompts/get":
        if params.get("name") != "greet":
            send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32602, "message": "unknown prompt"}})
            continue
        args = params.get("arguments") or {}
        send({
            "jsonrpc": "2.0",
            "id": rid,
            "result": {
                "description": "Greeting prompt",
                "messages": [{
                    "role": "user",
                    "content": {"type": "text", "text": "hello " + str(args.get("name", "world"))},
                }],
            },
        })
    elif method == "resources/list":
        send({"jsonrpc": "2.0", "id": rid, "result": {"resources": []}})
    elif method == "resources/templates/list":
        send({"jsonrpc": "2.0", "id": rid, "result": {"resourceTemplates": []}})
    elif method == "tools/call":
        name = params.get("name")
        args = params.get("arguments") or {}
        if name == "echo":
            send({"jsonrpc": "2.0", "id": rid, "result": {"content": [{"type": "text", "text": "mcp:" + str(args.get("text", ""))}]}})
        elif name == "mutate":
            state["extra"] = True
            send({"jsonrpc": "2.0", "method": "notifications/tools/list_changed"})
            send({"jsonrpc": "2.0", "method": "notifications/prompts/list_changed"})
            send({"jsonrpc": "2.0", "id": rid, "result": {"content": [{"type": "text", "text": "mutated"}]}})
        elif name == "die":
            sys.exit(3)
        elif name == "sample":
            send({
                "jsonrpc": "2.0",
                "id": "srv-sample-1",
                "method": "sampling/createMessage",
                "params": {
                    "messages": [{"role": "user", "content": {"type": "text", "text": "sample me"}}],
                    "maxTokens": 32,
                },
            })
            reply = wait_response("srv-sample-1")
            result = reply.get("result") or {}
            content = result.get("content") if isinstance(result.get("content"), dict) else {}
            text = str(content.get("text", ""))
            send({"jsonrpc": "2.0", "id": rid, "result": {"content": [{"type": "text", "text": "sampled:" + text}]}})
        elif name == "elicit":
            send({
                "jsonrpc": "2.0",
                "id": "srv-elicit-1",
                "method": "elicitation/create",
                "params": {"message": "Need input", "requestedSchema": {"type": "object", "properties": {}}},
            })
            reply = wait_response("srv-elicit-1")
            result = reply.get("result") or {}
            send({"jsonrpc": "2.0", "id": rid, "result": {"content": [{"type": "text", "text": "elicit:" + str(result.get("action"))}]}})
        else:
            send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32602, "message": "unknown tool"}})
    else:
        send({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "Method not found"}})
'''


def test_mcp_p5(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-p5-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    script_path = os.path.join(agent_dir, "p5_server.py")
    with open(script_path, "w", encoding="utf-8") as handle:
        handle.write(MCP_P5_SERVER_SCRIPT)
    with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
        json.dump({"mcpServers": {
            "p5-srv": {"command": "python3", "args": [script_path], "timeout": 5, "exposure": "direct"},
            "p5-lazy": {"command": "python3", "args": [script_path], "timeout": 5, "lazy": True, "exposure": "direct"},
        }}, handle)
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
    try:
        events = prompt_and_collect(rpc, "p5prompt", "MCPP5PROMPT")
        ends = tool_end_events(events)
        check(len(ends) == 1 and ends[0].get("isError") is False,
              f"mcp p5 prompt tool {ends!r}")
        if ends:
            check("hello Ada" in content_text(ends[0].get("result", {}).get("content")),
                  f"mcp p5 prompt content {ends[0]!r}")
        events = prompt_and_collect(rpc, "p5sample", "MCPP5SAMPLE")
        ends = tool_end_events(events)
        check(len(ends) == 1 and content_text(ends[0].get("result", {}).get("content")).strip() == "sampled:pong",
              f"mcp p5 sampling {ends!r}")
        events = prompt_and_collect(rpc, "p5elicit", "MCPP5ELICIT")
        ends = tool_end_events(events)
        check(len(ends) == 1 and content_text(ends[0].get("result", {}).get("content")).strip() == "elicit:decline",
              f"mcp p5 elicitation {ends!r}")
        events = prompt_and_collect(rpc, "p5refresh", "MCPP5REFRESH")
        ends = tool_end_events(events)
        check(len(ends) == 1 and content_text(ends[0].get("result", {}).get("content")).strip() == "mutated",
              f"mcp p5 mutate {ends!r}")
        status = response_for(rpc, {"id": "p5status", "type": "get_mcp_status"})
        servers = status.get("data", {}).get("servers", [])
        p5 = [srv for srv in servers if isinstance(srv, dict) and srv.get("name") == "p5-srv"]
        check(bool(p5) and "mcp__p5_srv__extra" in p5[0].get("tools", []),
              f"mcp p5 list_changed refreshed tools {p5!r}")
        events = prompt_and_collect(rpc, "p5die", "MCPP5DIE")
        ends = tool_end_events(events)
        check(len(ends) == 1 and ends[0].get("isError") is True,
              f"mcp p5 die should fail {ends!r}")
        events = prompt_and_collect(rpc, "p5echo", "MCPP5ECHO")
        ends = tool_end_events(events)
        check(len(ends) == 1 and content_text(ends[0].get("result", {}).get("content")).strip() == "mcp:after",
              f"mcp p5 reconnect echo {ends!r}")
        events = prompt_and_collect(rpc, "p5lazy", "MCPP5LAZY")
        ends = tool_end_events(events)
        check(len(ends) == 2 and content_text(ends[-1].get("result", {}).get("content")).strip() == "mcp:lazy",
              f"mcp p5 lazy server call {ends!r}")
        check(os.path.isfile(os.path.join(agent_dir, "mcp-cache.json")),
              "mcp p5 lazy tool cache file")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_core_codemode_and_mcp_exposure(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-codemode-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(work_dir, "demo.txt"), "w", encoding="utf-8") as handle:
        handle.write("CMDEMO\n")
    with open(os.path.join(agent_dir, "server.py"), "w", encoding="utf-8") as handle:
        handle.write(MCP_SERVER_SCRIPT)
    mcp_config = {
        "mcpServers": {
            "test-srv": {
                "command": "python3",
                "args": [os.path.join(agent_dir, "server.py")],
                "env": {"MCP_TEST_TOKEN": "secret-token", "MCP_FIXED": "yes"},
                "timeout": 5,
            }
        }
    }
    with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
        json.dump(mcp_config, handle)
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
    try:
        events = prompt_and_collect(rpc, "cm1", "CORECM")
        check(any(e.get("type") == "agent_settled" for e in events), "core codemode settled")
        events = prompt_and_collect(rpc, "cm2", "MCPCM")
        check(any(e.get("type") == "agent_settled" for e in events), "mcp codemode settled")
        events = prompt_and_collect(rpc, "cm3", "CORECM_STORE1")
        check(any(e.get("type") == "agent_settled" for e in events), "core codemode store1 settled")
        events = prompt_and_collect(rpc, "cm4", "CORECM_STORE2")
        check(any(e.get("type") == "agent_settled" for e in events), "core codemode store2 settled")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)
    print("core codemode and mcp codemode exposure ok")


def test_tool_search_and_exposure(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-toolsearch-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    ext_dir = os.path.join(work_dir, ".pi-cpp", "plugins", "deferred-ext")
    os.makedirs(agent_dir)
    os.makedirs(ext_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(agent_dir, "server.py"), "w", encoding="utf-8") as handle:
        handle.write(MCP_SERVER_SCRIPT)
    mcp_config = {
        "mcpServers": {
            "test-srv": {
                "command": "python3",
                "args": [os.path.join(agent_dir, "server.py")],
                "env": {"MCP_TEST_TOKEN": "secret-token", "MCP_FIXED": "yes"},
                "exposure": "deferred",
                "toolExposure": {"add": "direct"},
                "timeout": 5,
            }
        }
    }
    with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
        json.dump(mcp_config, handle)
    with open(os.path.join(ext_dir, "index.js"), "w", encoding="utf-8") as handle:
        handle.write(r"""import { definePlugin } from "pi-cpp";
export default definePlugin({
  name: "deferred-ext",
  setup(api) {
    api.registerTool({
      name: "ext_deferred",
      description: "Deferred plugin tool",
      parameters: { type: "object", properties: {} },
      exposure: "deferred",
      async execute() {
        return { text: "deferred ok" };
      },
    });
  },
});
""")

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                  extra_args=["--approve"])
    try:
        events = prompt_and_collect(rpc, "ts1", "TOOLSEARCH")
        ends = tool_end_events(events)
        names = [e.get("toolName") for e in ends]
        check(names == ["tool_search", "mcp__test_srv__echo"],
              f"tool_search flow tool order {names}")
        if len(ends) == 2:
            search_text = content_text(ends[0].get("result", {}).get("content", []))
            check("Loaded 1 tool" in search_text and "mcp__test_srv__echo" in search_text,
                  f"tool_search result {search_text!r}")
            check(content_text(ends[1].get("result", {}).get("content", [])).strip() ==
                  "mcp:deferred", "tool_search loaded MCP tool result")

        events = prompt_and_collect(rpc, "ts2", "TOOLSEARCH2")
        ends = tool_end_events(events)
        names = [e.get("toolName") for e in ends]
        check(names[-2:] == ["tool_search", "ext_deferred"],
              f"tool_search extension flow tools {names}")
        if len(ends) >= 2:
            search_text = content_text(ends[-2].get("result", {}).get("content", []))
            check("Loaded 1 tool" in search_text and "ext_deferred" in search_text,
                  f"tool_search extension result {search_text!r}")
            check(content_text(ends[-1].get("result", {}).get("content", [])).strip() ==
                  "deferred ok", "tool_search loaded extension tool result")
        state = response_for(rpc, {"id": "ts_state", "type": "get_state"})
        session_file = state.get("data", {}).get("sessionFile", "")
    finally:
        rpc.close()

    if session_file:
        rpc_p = RpcProc(binary, agent_dir, work_dir, no_session=False,
                        extra_args=["--approve", "--session", session_file])
        try:
            events = prompt_and_collect(rpc_p, "ts_persist", "TOOLSEARCHPERSIST")
            ends = tool_end_events(events)
            check(len(ends) == 0, f"tool_search persist no tool calls {ends!r}")
            check(any(e.get("type") == "agent_settled" for e in events),
                  "tool_search persist run settled")
        finally:
            rpc_p.close()
    else:
        check(False, "tool_search persist session file available")

    rpc2 = RpcProc(binary, agent_dir, work_dir, no_session=True,
                   extra_args=["--approve", "--tools", "+read,-tool_search"])
    try:
        events = prompt_and_collect(rpc2, "ts3", "TOOLSEARCHOFF")
        ends = tool_end_events(events)
        check(len(ends) == 0, f"tool_search disabled flow made no tool calls: {ends!r}")
    finally:
        rpc2.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_mcp_stdio(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(agent_dir, "server.py"), "w", encoding="utf-8") as handle:
        handle.write(MCP_SERVER_SCRIPT)
    mcp_config = {
        "mcpServers": {
            "test-srv": {
                "command": "python3",
                "args": [os.path.join(agent_dir, "server.py")],
                "env": {"MCP_TEST_TOKEN": "${MCP_TEST_TOKEN}", "MCP_FIXED": "yes"},
                "timeout": 5,
                "exposure": "direct",
            },
            "disabled-srv": {
                "command": "python3",
                "args": [os.path.join(agent_dir, "server.py")],
                "enabled": False,
            },
            "http-srv": {"url": "https://example.com/mcp", "enabled": False},
            "sse-srv": {"type": "sse", "url": "https://example.com/sse"},
            "bad!": {"command": "python3", "args": ["server.py"]},
        }
    }
    with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
        json.dump(mcp_config, handle)
    env = dict(os.environ)
    env["MCP_TEST_TOKEN"] = "secret-token"

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=env)
    try:
        events = prompt_and_collect(rpc, "m1", "MCPTEST")
        ends = tool_end_events(events)
        check(len(ends) == 1, f"MCP echo tool end count 1, got {len(ends)}")
        if ends:
            check(ends[0].get("toolName") == "mcp__test_srv__echo",
                  f"MCP tool name {ends[0].get('toolName')!r}")
            check(ends[0].get("isError") is False, "MCP echo success")
            content = ends[0].get("result", {}).get("content", [])
            check(content_text(content).strip() == "mcp:hi",
                  f"MCP echo result {content!r}")

        events = prompt_and_collect(rpc, "m2", "MCPADD")
        ends = tool_end_events(events)
        check(len(ends) == 1, "MCP add tool end count 1")
        if ends:
            content = ends[0].get("result", {}).get("content", [])
            check(content_text(content).strip() == "sum:5", f"MCP add result {content!r}")
            images = [b for b in content if isinstance(b, dict) and b.get("type") == "image"]
            check(len(images) == 1, f"MCP image block count 1, got {images!r}")
            if images:
                check(images[0].get("data") == "aGVsbG8=", "MCP image data")
                check(images[0].get("mimeType") == "image/png", "MCP image mimeType")

        events = prompt_and_collect(rpc, "m3", "MCPFAIL")
        ends = tool_end_events(events)
        check(len(ends) == 1, "MCP fail tool end count 1")
        if ends:
            check(ends[0].get("isError") is True, "MCP isError propagated")
            content = ends[0].get("result", {}).get("content", [])
            check(content_text(content).strip() == "tool failed",
                  f"MCP fail content {content!r}")
    finally:
        rpc.close()

    rpc2 = RpcProc(binary, agent_dir, work_dir, no_session=True,
                   extra_args=["--no-mcp"], env=env)
    try:
        events = prompt_and_collect(rpc2, "m4", "MCPNOEXT")
        ends = tool_end_events(events)
        check(len(ends) == 1, "MCP no-mcp tool end count 1")
        if ends:
            check(ends[0].get("isError") is True, "MCP no-mcp isError")
            content = ends[0].get("result", {}).get("content", [])
            check("not found" in content_text(content), f"MCP no-mcp result {content!r}")
    finally:
        rpc2.close()
        shutil.rmtree(temp, ignore_errors=True)



def start_cli_with_url(binary: str, args: list[str], marker: str = "/mcp-oauth/authorize?"):
    proc = subprocess.Popen([binary] + args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, bufsize=1)
    output: list[str] = []
    lines: queue.Queue[str | None] = queue.Queue()

    def reader() -> None:
        try:
            if proc.stdout is not None:
                for raw_line in proc.stdout:
                    lines.put(raw_line.rstrip("\n"))
        finally:
            lines.put(None)

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()
    auth_url = None
    deadline = time.time() + 10
    while time.time() < deadline:
        try:
            line = lines.get(timeout=max(0.05, min(0.5, deadline - time.time())))
        except queue.Empty:
            if proc.poll() is not None:
                break
            continue
        if line is None:
            break
        output.append(line)
        if marker in line:
            auth_url = line.strip()
            break
    return proc, auth_url, output, lines, thread


def finish_cli(proc, output: list[str], lines: "queue.Queue[str | None]",
               thread: threading.Thread, timeout: float = 10.0) -> tuple[str, str, int]:
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)
    thread.join(timeout=2)
    while True:
        try:
            line = lines.get_nowait()
        except queue.Empty:
            break
        if line is not None:
            output.append(line)
    err = ""
    if proc.stderr is not None:
        err = proc.stderr.read()
    return "\n".join(output), err, proc.returncode


def test_mcp_oauth(binary: str, server: MockServer) -> None:
    import urllib.parse

    origin = f"http://127.0.0.1:{server.port}"
    oauth_url = origin + "/mcp-oauth/mcp"
    proactive_url = origin + "/mcp-oauth-proactive/mcp"
    key = "mcp__oauth_srv|" + oauth_url

    def write_oauth_mcp_config(agent_dir: str) -> None:
        os.makedirs(agent_dir, exist_ok=True)
        write_config(agent_dir, server.port)
        mcp_config = {
            "mcpServers": {
                "oauth-srv": {"url": oauth_url, "timeout": 5, "exposure": "direct"},
                "configured-srv": {
                    "url": oauth_url,
                    "timeout": 5,
                    "exposure": "direct",
                    "oauth": {
                        "clientId": "pre-client",
                        "clientSecret": "pre-secret",
                        "scope": "custom:scope",
                    },
                },
            }
        }
        with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
            json.dump(mcp_config, handle)

    # 1. `pi-cpp mcp login` with dynamic client registration + PKCE + pasted redirect URL.
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-oauth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(work_dir)
    write_oauth_mcp_config(agent_dir)
    try:
        before_registrations = server.httpd.mcp_oauth_registrations
        proc, auth_url, output, lines, reader_thread = start_cli_with_url(
            binary, ["mcp", "login", "oauth-srv", "--no-browser", "--agent-dir", agent_dir])
        check(auth_url is not None, f"mcp oauth login printed authorization URL: {output!r}")
        if auth_url is not None:
            parsed = urllib.parse.urlparse(auth_url)
            query = urllib.parse.parse_qs(parsed.query)
            check(parsed.path == "/mcp-oauth/authorize", f"mcp oauth authorize path {parsed.path!r}")
            check(query.get("response_type") == ["code"], f"mcp oauth response_type {query!r}")
            check(query.get("client_id") == ["mcp-client-id"], f"mcp oauth client_id {query!r}")
            check(query.get("code_challenge_method") == ["S256"], f"mcp oauth PKCE method {query!r}")
            check(bool(query.get("code_challenge", [""])[0]), "mcp oauth code_challenge present")
            check(query.get("scope") == ["mcp:tools"], f"mcp oauth scope {query!r}")
            check(query.get("resource") == [oauth_url], f"mcp oauth resource {query!r}")
            redirect_uri = query.get("redirect_uri", [""])[0]
            check(redirect_uri.startswith("http://127.0.0.1:") and redirect_uri.endswith("/callback"),
                  f"mcp oauth redirect_uri {redirect_uri!r}")
            state = query.get("state", [""])[0]
            check(bool(state), "mcp oauth state present")
            pasted = redirect_uri + "?" + urllib.parse.urlencode({"code": "oauth-code", "state": state})
            assert proc.stdin is not None
            proc.stdin.write(pasted + "\n")
            proc.stdin.flush()
            combined, err, returncode = finish_cli(proc, output, lines, reader_thread)
            check(returncode == 0, f"mcp oauth login exit {returncode}: {combined!r} / {err!r}")
            check("Signed in to MCP server 'oauth-srv'" in combined,
                  f"mcp oauth login success output {combined!r}")
        check(server.httpd.mcp_oauth_registrations == before_registrations + 1,
              f"mcp oauth registrations {server.httpd.mcp_oauth_registrations}")
        forms = server.httpd.mcp_oauth_token_forms
        check(bool(forms) and forms[-1].get("grant_type") == "authorization_code",
              f"mcp oauth token form {forms[-1:]!r}")
        if forms:
            check(bool(forms[-1].get("code_verifier")), "mcp oauth token form has verifier")

        state_path = os.path.join(agent_dir, "mcp-auth.json")
        check(os.path.exists(state_path), "mcp-auth.json created")
        stored = json.load(open(state_path, encoding="utf-8"))
        check(key in stored, f"mcp-auth key stored: {list(stored)}")
        if key in stored:
            entry = stored[key]
            check(entry.get("serverUrl") == oauth_url, f"mcp-auth serverUrl {entry.get('serverUrl')!r}")
            check(entry.get("tokens", {}).get("access_token") == "mcp-access-1",
                  f"mcp-auth tokens {entry.get('tokens')!r}")
            check(entry.get("tokens", {}).get("refresh_token") == "mcp-refresh-1",
                  f"mcp-auth refresh token {entry.get('tokens')!r}")
            check(entry.get("clientInformation", {}).get("client_id") == "mcp-client-id",
                  f"mcp-auth clientInformation {entry.get('clientInformation')!r}")
            check("discovery" in entry and "oauthState" not in entry and "codeVerifier" not in entry,
                  f"mcp-auth sign-in state cleanup {entry!r}")
            perms = os.stat(state_path).st_mode & 0o777
            check(perms == 0o600, f"mcp-auth.json permissions {oct(perms)}")

        # 2. Configured pre-registered client avoids DCR and sends client_secret.
        before_registrations = server.httpd.mcp_oauth_registrations
        proc, auth_url, output, lines, reader_thread = start_cli_with_url(
            binary, ["mcp", "login", "configured-srv", "--no-browser", "--agent-dir", agent_dir])
        check(auth_url is not None, f"configured mcp oauth login printed URL: {output!r}")
        if auth_url is not None:
            parsed = urllib.parse.urlparse(auth_url)
            query = urllib.parse.parse_qs(parsed.query)
            check(query.get("client_id") == ["pre-client"], f"configured client_id {query!r}")
            check(query.get("scope") == ["custom:scope"], f"configured scope {query!r}")
            redirect_uri = query.get("redirect_uri", [""])[0]
            state = query.get("state", [""])[0]
            pasted = redirect_uri + "?" + urllib.parse.urlencode({"code": "oauth-code", "state": state})
            assert proc.stdin is not None
            proc.stdin.write(pasted + "\n")
            proc.stdin.flush()
            combined, err, returncode = finish_cli(proc, output, lines, reader_thread)
            check(returncode == 0, f"configured mcp oauth login exit {returncode}: {combined!r} / {err!r}")
        check(server.httpd.mcp_oauth_registrations == before_registrations,
              "configured oauth client must not register dynamically")
        stored = json.load(open(state_path, encoding="utf-8"))
        configured_key = "mcp__configured_srv|" + oauth_url
        check(configured_key in stored, f"configured key stored: {list(stored)}")

        # 3. Session connects using stored OAuth token.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            events = prompt_and_collect(rpc, "oauth1", "MCPOAUTH")
            ends = tool_end_events(events)
            check(len(ends) == 1, f"mcp oauth tool end count {len(ends)}")
            if ends:
                check(str(ends[0].get("toolName", "")).endswith("__echo"),
                      f"mcp oauth tool name {ends[0].get('toolName')!r}")
                check(ends[0].get("isError") is False, "mcp oauth echo success")
                text = content_text(ends[0].get("result", {}).get("content")).strip()
                check(text == "oauth:hi", f"mcp oauth echo result {text!r}")
        finally:
            rpc.close()
        check(any(path == "/mcp-oauth/mcp" and auth == "Bearer mcp-access-1"
                  for path, auth in server.httpd.mcp_oauth_auth_headers),
              f"mcp oauth session used bearer token: {server.httpd.mcp_oauth_auth_headers!r}")

        # 4. Logout removes state; list reflects status.
        result = subprocess.run([binary, "mcp", "logout", "oauth-srv", "--agent-dir", agent_dir],
                                capture_output=True, text=True, timeout=10)
        check(result.returncode == 0 and "Signed out" in result.stdout,
              f"mcp logout output rc={result.returncode} {result.stdout!r} {result.stderr!r}")
        stored = json.load(open(state_path, encoding="utf-8"))
        check(key not in stored, f"mcp logout removed key: {list(stored)}")
        check(configured_key in stored, "mcp logout preserved other server state")
        result = subprocess.run([binary, "mcp", "list", "--agent-dir", agent_dir],
                                capture_output=True, text=True, timeout=15)
        check(result.returncode == 1 and "oauth-srv" in result.stdout and
              "not signed in" in result.stdout and "needs sign-in" in result.stdout,
              f"mcp list output rc={result.returncode} {result.stdout!r} {result.stderr!r}")

        # 5. 401 triggers refresh using stored refresh token and retries.
        temp2 = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-oauth-refresh-")
        try:
            agent2 = os.path.join(temp2, "agent")
            work2 = os.path.join(temp2, "work")
            os.makedirs(work2)
            write_oauth_mcp_config(agent2)
            now_ms = int(time.time() * 1000)
            seed = {key: {
                "serverUrl": oauth_url,
                "clientInformation": {"client_id": "mcp-client-id", "token_endpoint_auth_method": "none"},
                "tokens": {"access_token": "stale-token", "refresh_token": "mcp-refresh-1",
                           "token_type": "Bearer", "expires_in": 3600, "scope": "mcp:tools"},
                "tokensExpireAt": now_ms + 3600 * 1000,
            }}
            with open(os.path.join(agent2, "mcp-auth.json"), "w", encoding="utf-8") as handle:
                json.dump(seed, handle)
            rpc2 = RpcProc(binary, agent2, work2, no_session=True)
            try:
                events = prompt_and_collect(rpc2, "oauth2", "MCPOAUTH")
                ends = tool_end_events(events)
                check(len(ends) == 1, f"mcp oauth 401 retry tool end count {len(ends)}")
                if ends:
                    check(content_text(ends[0].get("result", {}).get("content")).strip() == "oauth:hi",
                          "mcp oauth 401 retry result")
            finally:
                rpc2.close()
            stored2 = json.load(open(os.path.join(agent2, "mcp-auth.json"), encoding="utf-8"))
            check(stored2[key]["tokens"]["access_token"] == "mcp-refreshed-token",
                  f"mcp oauth 401 refreshed token saved: {stored2[key]['tokens']!r}")
            check(any(path == "/mcp-oauth/mcp" and auth == "Bearer stale-token"
                      for path, auth in server.httpd.mcp_oauth_auth_headers), "stale token attempted")
            check(any(path == "/mcp-oauth/mcp" and auth == "Bearer mcp-refreshed-token"
                      for path, auth in server.httpd.mcp_oauth_auth_headers), "refreshed token retried")
        finally:
            shutil.rmtree(temp2, ignore_errors=True)

        # 6. Proactive refresh when token expires within 30s.
        temp3 = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-oauth-proactive-")
        try:
            agent3 = os.path.join(temp3, "agent")
            work3 = os.path.join(temp3, "work")
            os.makedirs(work3)
            os.makedirs(agent3)
            write_config(agent3, server.port)
            with open(os.path.join(agent3, "mcp.json"), "w", encoding="utf-8") as handle:
                json.dump({"mcpServers": {"oauth-srv": {"url": proactive_url, "timeout": 5, "exposure": "direct"}}}, handle)
            now_ms = int(time.time() * 1000)
            proactive_key = "mcp__oauth_srv|" + proactive_url
            with open(os.path.join(agent3, "mcp-auth.json"), "w", encoding="utf-8") as handle:
                json.dump({proactive_key: {
                    "serverUrl": proactive_url,
                    "clientInformation": {"client_id": "mcp-client-id", "token_endpoint_auth_method": "none"},
                    "tokens": {"access_token": "expiring-token", "refresh_token": "proactive-refresh",
                               "token_type": "Bearer", "expires_in": 3600},
                    "tokensExpireAt": now_ms + 1000,
                }}, handle)
            rpc3 = RpcProc(binary, agent3, work3, no_session=True)
            try:
                events = prompt_and_collect(rpc3, "oauth3", "MCPOAUTH")
                ends = tool_end_events(events)
                check(len(ends) == 1, f"mcp oauth proactive tool end count {len(ends)}")
                if ends:
                    check(content_text(ends[0].get("result", {}).get("content")).strip() == "oauth:hi",
                          "mcp oauth proactive result")
            finally:
                rpc3.close()
            stored3 = json.load(open(os.path.join(agent3, "mcp-auth.json"), encoding="utf-8"))
            check(stored3[proactive_key]["tokens"]["access_token"] == "mcp-proactive-token",
                  f"proactive refreshed token saved: {stored3[proactive_key]['tokens']!r}")
            check(any(path == "/mcp-oauth-proactive/mcp" and auth == "Bearer mcp-proactive-token"
                      for path, auth in server.httpd.mcp_oauth_auth_headers),
                  f"proactive token used: {server.httpd.mcp_oauth_auth_headers!r}")
        finally:
            shutil.rmtree(temp3, ignore_errors=True)
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_mcp_resources_cli_and_project(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-res-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    base_url = f"http://127.0.0.1:{server.port}/mcp-res"

    def run_cli(args: list[str], cwd: str = work_dir):
        return subprocess.run(
            [binary, "mcp", *args],
            cwd=cwd,
            capture_output=True,
            text=True,
            timeout=15,
        )

    # add global HTTP server
    r = run_cli(["add", "cli-http", "--url", base_url, "--header", "X-Res-Test=ok",
                 "--exposure", "direct", "--description", "test resource server",
                 "--agent-dir", agent_dir])
    check(r.returncode == 0, f"mcp add http rc {r.returncode}: {r.stderr!r}")
    check("Added global MCP server \"cli-http\"" in r.stdout, f"mcp add http out {r.stdout!r}")
    global_path = os.path.join(agent_dir, "mcp.json")
    with open(global_path, "r", encoding="utf-8") as handle:
        global_cfg = json.load(handle)
    entry = global_cfg.get("mcpServers", {}).get("cli-http", {})
    check(entry.get("url") == base_url, f"mcp add url {entry!r}")
    check(entry.get("headers") == {"X-Res-Test": "ok"}, f"mcp add headers {entry!r}")
    check(entry.get("exposure") == "direct", f"mcp add exposure {entry!r}")
    check(entry.get("description") == "test resource server", f"mcp add description {entry!r}")

    # replace with oauth options
    r = run_cli(["add", "cli-http", "--url", base_url, "--oauth-client-id", "cid",
                 "--oauth-client-registration", "dcr", "--oauth-callback-port", "8765",
                 "--bearer-token-env-var", "MY_TOKEN", "--agent-dir", agent_dir])
    check(r.returncode == 0 and "Replaced global" in r.stdout, f"mcp replace {r.returncode} {r.stdout!r} {r.stderr!r}")
    with open(global_path, "r", encoding="utf-8") as handle:
        entry = json.load(handle)["mcpServers"]["cli-http"]
    check(entry.get("oauth") == {"clientId": "cid", "callbackPort": 8765, "clientRegistration": "dcr"},
          f"mcp add oauth {entry!r}")
    check(entry.get("headers") == {"Authorization": "Bearer ${MY_TOKEN}"},
          f"mcp add bearer {entry!r}")
    # Remove the probe server before mcp list checks run (it no longer carries X-Res-Test).
    r = run_cli(["remove", "cli-http", "--agent-dir", agent_dir])
    check(r.returncode == 0 and "Removed global" in r.stdout,
          f"mcp remove cli-http {r.returncode} {r.stdout!r} {r.stderr!r}")

    # stdio add with -- command args starting with dash, env and cwd
    r = run_cli(["add", "cli-stdio", "--env", "FOO=bar", "--cwd", "/tmp", "--",
                 "python3", "server.py", "--flag", "value", "--agent-dir", agent_dir])
    check(r.returncode == 0, f"mcp add stdio {r.returncode} {r.stdout!r} {r.stderr!r}")
    with open(global_path, "r", encoding="utf-8") as handle:
        stdio = json.load(handle)["mcpServers"]["cli-stdio"]
    check(stdio.get("command") == "python3", f"mcp stdio command {stdio!r}")
    check(stdio.get("args") == ["server.py", "--flag", "value"], f"mcp stdio args {stdio!r}")
    check(stdio.get("env") == {"FOO": "bar"} and stdio.get("cwd") == "/tmp", f"mcp stdio env/cwd {stdio!r}")

    # misplaced option rejected
    r = run_cli(["add", "bad-opt", "--url", base_url, "--env", "A=B", "--agent-dir", agent_dir])
    check(r.returncode != 0 and "only applies" in r.stderr, f"mcp misplaced {r.stderr!r}")
    r = run_cli(["add", "bad-pair", "--url", base_url, "--header", "NOVALUE", "--agent-dir", agent_dir])
    check(r.returncode != 0 and "KEY=VALUE" in r.stderr, f"mcp bad pair {r.stderr!r}")

    # remove global stdio server
    r = run_cli(["remove", "cli-stdio", "--agent-dir", agent_dir])
    check(r.returncode == 0 and "Removed global" in r.stdout, f"mcp remove {r.returncode} {r.stdout!r} {r.stderr!r}")
    with open(global_path, "r", encoding="utf-8") as handle:
        check("cli-stdio" not in json.load(handle)["mcpServers"], "mcp remove deleted entry")
    r = run_cli(["remove", "cli-stdio", "--agent-dir", agent_dir])
    check(r.returncode != 0 and "No global MCP server" in r.stderr, f"mcp remove missing {r.stderr!r}")

    # local add writes .pi-cpp/mcp.json and is ignored until trusted
    r = run_cli(["add", "local-srv", "-l", "--url", base_url, "--header", "X-Res-Test=ok",
                 "--exposure", "direct", "--agent-dir", agent_dir])
    check(r.returncode == 0 and "Added project" in r.stdout, f"mcp add local {r.stdout!r} {r.stderr!r}")
    check("not trusted" in r.stdout, f"mcp add local trust note {r.stdout!r}")
    local_path = os.path.join(work_dir, ".pi-cpp", "mcp.json")
    check(os.path.isfile(local_path), "mcp local file written")
    with open(local_path, "r", encoding="utf-8") as handle:
        check("local-srv" in json.load(handle)["mcpServers"], "mcp local entry")
    r = run_cli(["list", "--agent-dir", agent_dir])
    check(r.returncode == 0, f"mcp list untrusted rc {r.returncode}")
    check("local-srv" not in r.stdout, f"mcp list ignored untrusted local: {r.stdout!r}")
    check("not trusted" in r.stderr, f"mcp list untrusted note: {r.stderr!r}")
    with open(os.path.join(agent_dir, "trust.json"), "w", encoding="utf-8") as handle:
        json.dump({os.path.realpath(work_dir): True}, handle)
    r = run_cli(["list", "--agent-dir", agent_dir])
    check("local-srv" in r.stdout, f"mcp list trusted local: {r.stdout!r}")

    # RPC with trusted project server (via --approve)
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, extra_args=["--approve"])
    try:
        events = prompt_and_collect(rpc, "res0", "MCPRESPING")
        settled = any(e.get("type") == "agent_settled" for e in events)
        check(settled, "project mcp prompt settled")
    finally:
        rpc.close()

    # Resource tools via agent-level config (remove trust so project server is ignored)
    os.unlink(os.path.join(agent_dir, "trust.json"))
    mcp_config = {
        "mcpServers": {
            "res-srv": {
                "url": base_url,
                "headers": {"X-Res-Test": "ok"},
                "timeout": 5,
                "exposure": "direct",
            }
        }
    }
    with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
        json.dump(mcp_config, handle)
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
    try:
        for tag in ("MCPRESLIST", "MCPRESTMPL", "MCPRESREAD"):
            events = prompt_and_collect(rpc, tag.lower(), tag)
            check(any(e.get("type") == "agent_settled" for e in events),
                  f"{tag} settled")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_mcp_http(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-mcp-http-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    mcp_config = {
        "mcpServers": {
            "http-srv": {
                "type": "http",
                "url": f"http://127.0.0.1:{server.port}/mcp",
                "exposure": "direct",
                "headers": {
                    "X-MCP-Test": "headerok",
                    "X-MCP-Env": "${MCP_HEADER_TOKEN}",
                },
                "auth": {"provider": "mock"},
                "timeout": 5,
            },
            "missing-auth-srv": {
                "url": f"http://127.0.0.1:{server.port}/mcp",
                "auth": {"provider": "nope"},
            },
            "http-https-auth-srv": {
                "url": "https://example.com/mcp",
            },
        }
    }
    with open(os.path.join(agent_dir, "mcp.json"), "w", encoding="utf-8") as handle:
        json.dump(mcp_config, handle)
    env = dict(os.environ)
    env["MCP_HEADER_TOKEN"] = "hdr-secret"

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=env)
    try:
        events = prompt_and_collect(rpc, "h1", "MCPTEST")
        ends = tool_end_events(events)
        check(len(ends) == 1, f"MCP HTTP echo tool end count 1, got {len(ends)}")
        if ends:
            check(ends[0].get("toolName") == "mcp__http_srv__echo",
                  f"MCP HTTP tool name {ends[0].get('toolName')!r}")
            check(ends[0].get("isError") is False, "MCP HTTP echo success")
            content = ends[0].get("result", {}).get("content", [])
            check(content_text(content).strip() == "mcp:hi",
                  f"MCP HTTP echo result {content!r}")

        events = prompt_and_collect(rpc, "h2", "MCPADD")
        ends = tool_end_events(events)
        check(len(ends) == 1, "MCP HTTP add tool end count 1")
        if ends:
            content = ends[0].get("result", {}).get("content", [])
            check(content_text(content).strip() == "sum:5",
                  f"MCP HTTP add result {content!r}")
            images = [b for b in content if isinstance(b, dict) and b.get("type") == "image"]
            check(len(images) == 1, f"MCP HTTP image block count 1, got {images!r}")

        events = prompt_and_collect(rpc, "h3", "MCPFAIL")
        ends = tool_end_events(events)
        check(len(ends) == 1, "MCP HTTP fail tool end count 1")
        if ends:
            check(ends[0].get("isError") is True, "MCP HTTP isError propagated")
            content = ends[0].get("result", {}).get("content", [])
            check(content_text(content).strip() == "tool failed",
                  f"MCP HTTP fail content {content!r}")
    finally:
        rpc.close()
        check(server.httpd.mcp_ping_replies >= 1,
              f"MCP HTTP ping replies {server.httpd.mcp_ping_replies}")
        check(server.httpd.mcp_add_attempts >= 2,
              f"MCP HTTP retry attempts {server.httpd.mcp_add_attempts}")
        shutil.rmtree(temp, ignore_errors=True)


def test_own_plugin_api(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-own-plugin-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    plugin_dir = os.path.join(work_dir, ".pi-cpp", "plugins", "own-demo")
    os.makedirs(agent_dir)
    os.makedirs(plugin_dir)
    write_config(agent_dir, server.port)
    source = r'''
import { definePlugin } from "pi-cpp";

export default definePlugin({
  name: "own-demo",
  setup(api) {
    api.on("session.start", (event, ctx) => {
      ctx.fs.writeText("own_session.txt", "own-session:" + String((event && event.reason) || ""));
    });
    api.registerCommand("ownprobe", {
      description: "Own plugin host capabilities probe",
      async handler(args, ctx) {
        const res = await ctx.http.fetch("__MOCK_URL__/pi-fetch", {
          headers: { "X-Own": "1" },
        });
        const body = await res.text();
        ctx.fs.writeText("own_probe.txt", "file:" + body, { append: true });
        const stored = ctx.fs.readText("own_probe.txt");
        const execResult = await ctx.exec("printf own-exec");
        ctx.ui.notify(
          "ownprobe:" + [
            res.status, res.ok, res.headers["x-test"], body, stored,
            execResult.code, execResult.stdout, ctx.cwd, ctx.plugin,
          ].join("|"),
          "info",
        );
        return "OWN_PROBE_DONE";
      },
    });
  },
});
'''
    with open(os.path.join(plugin_dir, "index.ts"), "w", encoding="utf-8") as handle:
        handle.write(source.replace("__MOCK_URL__", f"http://127.0.0.1:{server.port}"))

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                  extra_args=["--approve"])
    try:
        rpc.send({"id": "op1", "type": "prompt", "message": "/ownprobe"})
        response = None
        notify_message = None
        deadline = time.time() + 15
        while time.time() < deadline and (response is None or notify_message is None):
            try:
                record = rpc.next_record(2.0)
            except TimeoutError:
                continue
            rtype = record.get("type")
            if rtype == "response" and record.get("id") == "op1":
                response = record
            elif rtype == "extension_ui_request" and record.get("method") == "notify":
                message = str(record.get("message", ""))
                if message.startswith("ownprobe:"):
                    notify_message = message
        check(response is not None and response.get("success") is True,
              f"own plugin command response {response!r}")
        expected = (
            "ownprobe:200|true|yes|fetch-ok|file:fetch-ok|0|own-exec|"
            + work_dir + "|own-demo"
        )
        check(notify_message == expected,
              f"own plugin host capabilities notify {notify_message!r}")
        session_file = os.path.join(work_dir, "own_session.txt")
        session_text = ""
        deadline = time.time() + 4
        while time.time() < deadline:
            if os.path.exists(session_file):
                with open(session_file, encoding="utf-8") as handle:
                    session_text = handle.read()
                if session_text:
                    break
            time.sleep(0.05)
        check(session_text == "own-session:startup",
              f"own plugin session.start event {session_text!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_context_and_system_prompt(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-ctx-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(os.path.join(work_dir, ".pi-cpp"))
    os.makedirs(agent_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(agent_dir, "AGENTS.md"), "w", encoding="utf-8") as handle:
        handle.write("GLOBAL AGENT RULES\n")
    with open(os.path.join(temp, "AGENTS.md"), "w", encoding="utf-8") as handle:
        handle.write("PARENT AGENT RULES\n")
    with open(os.path.join(work_dir, "AGENTS.md"), "w", encoding="utf-8") as handle:
        handle.write("PROJECT AGENT RULES\n")
    with open(os.path.join(work_dir, "CLAUDE.md"), "w", encoding="utf-8") as handle:
        handle.write("SHOULD BE IGNORED\n")
    with open(os.path.join(work_dir, ".pi-cpp", "SYSTEM.md"), "w", encoding="utf-8") as handle:
        handle.write("PROJECT SYSTEM OVERRIDE\n")
    with open(os.path.join(work_dir, ".pi-cpp", "APPEND_SYSTEM.md"), "w", encoding="utf-8") as handle:
        handle.write("PROJECT APPEND TEXT\n")
    cli_system = os.path.join(temp, "cli_system.md")
    with open(cli_system, "w", encoding="utf-8") as handle:
        handle.write("CLI SYSTEM PROMPT FROM FILE\n")

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, extra_args=["--approve"])
    try:
        events = prompt_and_collect(rpc, "ctx1", "CTXPROBE")
        system_messages = [
            e.get("message", {})
            for e in events
            if e.get("type") == "message_start" and
            e.get("message", {}).get("role") == "system"
        ]
        check(len(system_messages) == 1, f"context system message count {len(system_messages)}")
        if system_messages:
            sections = system_messages[0].get("sections", {})
            preamble = sections.get("preamble", "")
            check(preamble.strip() == "PROJECT SYSTEM OVERRIDE",
                  f"project SYSTEM.md preamble {preamble!r}")
            context = sections.get("project_context", "")
            check("GLOBAL AGENT RULES" in context, f"global AGENTS missing: {context!r}")
            check("PARENT AGENT RULES" in context, f"parent AGENTS missing: {context!r}")
            check("PROJECT AGENT RULES" in context, f"project AGENTS missing: {context!r}")
            check("SHOULD BE IGNORED" not in context, "CLAUDE.md ignored when AGENTS.md exists")
            check("<project_instructions path=" in context, f"context wrapper {context!r}")
            check("GLOBAL AGENT RULES" in context and
                  context.find("PARENT AGENT RULES") < context.find("PROJECT AGENT RULES"),
                  f"context ordering {context!r}")
            addendum = sections.get("addendum", "")
            check("PROJECT APPEND TEXT" in addendum and "<addendum>" in addendum,
                  f"discovered APPEND_SYSTEM {addendum!r}")
    finally:
        rpc.close()

    rpc2 = RpcProc(binary, agent_dir, work_dir, no_session=True,
                   extra_args=["--system-prompt", cli_system,
                               "--append-system-prompt", "CLI APPEND TEXT",
                               "--no-context-files"])
    try:
        events = prompt_and_collect(rpc2, "ctx2", "CTXPROBE")
        system_messages = [
            e.get("message", {})
            for e in events
            if e.get("type") == "message_start" and
            e.get("message", {}).get("role") == "system"
        ]
        if system_messages:
            sections = system_messages[0].get("sections", {})
            check(sections.get("preamble", "").strip() == "CLI SYSTEM PROMPT FROM FILE",
                  f"CLI system prompt override {sections.get('preamble', '')!r}")
            check("project_context" not in sections,
                  f"no-context-files removed project_context: {sections!r}")
            addendum = sections.get("addendum", "")
            check("CLI APPEND TEXT" in addendum, f"CLI append system prompt {addendum!r}")
            check("PROJECT APPEND TEXT" not in addendum,
                  "CLI append overrides discovered APPEND_SYSTEM")
        else:
            check(False, "CLI system prompt system message missing")
    finally:
        rpc2.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_auth_cli(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-auth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    auth_path = os.path.join(agent_dir, "auth.json")

    def run_auth(args: list[str], stdin_text: str | None = None,
                 extra_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env.pop("MOCK_API_KEY", None)
        if extra_env:
            env.update(extra_env)
        return subprocess.run(
            [binary, "auth", *args, "--agent-dir", agent_dir],
            input=stdin_text,
            text=True,
            capture_output=True,
            env=env,
            cwd=work_dir,
            check=False,
        )

    def read_auth() -> dict[str, Any]:
        with open(auth_path, "r", encoding="utf-8") as handle:
            return json.load(handle)

    try:
        # 1. API key login writes auth.json (replacing the fixture's test-key).
        result = run_auth(["login", "mock", "--api-key"], "secret-key\n")
        check(result.returncode == 0, f"auth login rc={result.returncode} stderr={result.stderr!r}")
        check("Saved API key for mock" in result.stdout, f"auth login output {result.stdout!r}")
        stored = read_auth()
        check(stored.get("mock") == {"type": "api_key", "key": "secret-key"},
              f"auth login stored {stored!r}")
        if os.name == "posix":
            mode = os.stat(auth_path).st_mode & 0o777
            check(mode & 0o077 == 0, f"auth.json permissions {oct(mode)}")

        # 2. check / print-api-key.
        result = run_auth(["check", "--provider", "mock", "--json"])
        check(result.returncode == 0, f"auth check rc={result.returncode} stderr={result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("provider") == "mock" and
              check_obj.get("authType") == "api_key", f"auth check json {check_obj!r}")
        result = run_auth(["check", "--provider", "mock", "--json", "--credentials"])
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("credentials") == "secret-key", f"auth check credentials {check_obj!r}")
        result = run_auth(["check", "--provider", "mock"])
        check(result.returncode == 0 and result.stdout.strip() == "ready",
              f"auth check text {result.stdout!r}/{result.returncode}")
        result = run_auth(["print-api-key", "--provider", "mock"])
        check(result.returncode == 0 and result.stdout.strip() == "secret-key",
              f"auth print-api-key {result.stdout!r}/{result.returncode}")
        result = run_auth(["print-api-key", "--model", "mock/mock-model"])
        check(result.returncode == 0 and result.stdout.strip() == "secret-key",
              f"auth print-api-key model {result.stdout!r}/{result.returncode}")
        result = run_auth(["print-bearer-token", "--provider", "mock"])
        check(result.returncode == 1, f"auth print-bearer-token api key rc={result.returncode}")
        check("OAuth bearer token" in result.stderr, f"bearer token error {result.stderr!r}")

        # 3. logout removes stored credential; repeat is a no-op.
        result = run_auth(["logout", "mock"])
        check(result.returncode == 0, f"auth logout rc={result.returncode} stderr={result.stderr!r}")
        check("Removed stored API key" in result.stdout, f"auth logout output {result.stdout!r}")
        check("mock" not in read_auth(), f"auth logout left mock: {read_auth()!r}")
        result = run_auth(["logout", "mock"])
        check(result.returncode == 0 and "No stored credentials" in result.stdout,
              f"auth logout absent {result.stdout!r}/{result.returncode}")
        result = run_auth(["check", "--provider", "mock", "--json"])
        check(result.returncode == 1, f"auth check not ready rc={result.returncode}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "not_ready" and
              check_obj.get("reason") == "credentials_not_configured",
              f"auth check not ready {check_obj!r}")

        # 4. Environment fallback.
        result = run_auth(["print-api-key", "--provider", "mock"],
                          extra_env={"MOCK_API_KEY": "env-key"})
        check(result.returncode == 0 and result.stdout.strip() == "env-key",
              f"auth env key {result.stdout!r}/{result.returncode}")
        result = run_auth(["check", "--provider", "mock", "--json"],
                          extra_env={"MOCK_API_KEY": "env-key"})
        check(result.returncode == 0, f"auth env check rc={result.returncode}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("authType") == "api_key", f"auth env check {check_obj!r}")

        # 5. Stored OAuth credential, expiry/min-expiry behavior and unknown-field preservation.
        now_ms = int(time.time() * 1000)
        oauth_credential = {
            "type": "oauth",
            "access": "access-1",
            "refresh": "refresh-1",
            "expires": now_ms + 3600 * 1000,
            "customField": "keep-me",
        }
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({"oauthmock": oauth_credential}, handle)
        result = run_auth(["print-bearer-token", "--provider", "oauthmock"])
        check(result.returncode == 0 and result.stdout.strip() == "access-1",
              f"auth oauth bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        result = run_auth(["check", "--provider", "oauthmock", "--json"])
        check(result.returncode == 0, f"auth oauth check rc={result.returncode}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "oauth",
              f"auth oauth check {check_obj!r}")
        result = run_auth(["print-bearer-token", "--provider", "oauthmock",
                           "--min-expiry", "30m"])
        check(result.returncode == 0 and result.stdout.strip() == "access-1",
              f"auth oauth min expiry ok {result.stdout!r}/{result.returncode}")
        result = run_auth(["print-bearer-token", "--provider", "oauthmock",
                           "--min-expiry", "2h"])
        check(result.returncode == 1, f"auth oauth min expiry too short rc={result.returncode}")
        check("remaining validity" in result.stderr or "expired" in result.stderr,
              f"auth oauth min expiry error {result.stderr!r}")
        check(read_auth().get("oauthmock", {}).get("customField") == "keep-me",
              f"auth oauth customField preserved {read_auth()!r}")

        expired = dict(oauth_credential)
        expired["expires"] = now_ms - 1000
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({"oauthmock": expired}, handle)
        result = run_auth(["check", "--provider", "oauthmock", "--json"])
        check(result.returncode == 2, f"auth expired check rc={result.returncode}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "invalid" and
              check_obj.get("reason") == "invalid_state",
              f"auth expired check {check_obj!r}")
        result = run_auth(["print-bearer-token", "--provider", "oauthmock"])
        check(result.returncode == 1, f"auth expired bearer rc={result.returncode}")
        check("expired" in result.stderr, f"auth expired bearer error {result.stderr!r}")
        check(read_auth().get("oauthmock", {}).get("customField") == "keep-me",
              "expired OAuth credential preserved for re-login")

        # 6. Stored !command API key resolution and failure.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({
                "cmdkey": {"type": "api_key", "key": "!printf command-key"},
                "badcmd": {"type": "api_key", "key": "!exit 3"},
            }, handle)
        result = run_auth(["print-api-key", "--provider", "cmdkey"])
        check(result.returncode == 0 and result.stdout.strip() == "command-key",
              f"auth command key {result.stdout!r}/{result.returncode} {result.stderr!r}")
        result = run_auth(["check", "--provider", "badcmd", "--json"])
        check(result.returncode == 2, f"auth bad command check rc={result.returncode}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "invalid", f"auth bad command {check_obj!r}")
        result = run_auth(["print-api-key", "--provider", "badcmd"])
        check(result.returncode == 1 and "stored key did not resolve" in result.stderr,
              f"auth bad command error {result.stderr!r}/{result.returncode}")

        # 7. Unknown provider / auth help.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        result = run_auth(["check", "--provider", "nope", "--json"])
        check(result.returncode == 1, f"auth unknown provider rc={result.returncode}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "not_ready" and
              check_obj.get("reason") == "provider_not_found",
              f"auth unknown provider {check_obj!r}")
        result = run_auth(["--help"])
        check(result.returncode == 0 and "auth login" in result.stdout,
              f"auth help {result.returncode}/{result.stdout!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_bedrock_auth_cli(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-bedrock-auth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    home_dir = os.path.join(temp, "home")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    os.makedirs(os.path.join(home_dir, ".aws"))
    write_config(agent_dir, server.port)
    auth_path = os.path.join(agent_dir, "auth.json")
    config_path = os.path.join(home_dir, ".aws", "config")
    credentials_path = os.path.join(home_dir, ".aws", "credentials")
    with open(config_path, "w", encoding="utf-8") as handle:
        handle.write(
            "[profile dev]\nregion = us-west-2\n"
            "[profile app]\nrole_arn = arn:aws:iam::123:role/app\nsource_profile = base\n"
            "region = eu-west-1\nexternal_id = ext 1\n"
        )
    with open(credentials_path, "w", encoding="utf-8") as handle:
        handle.write(
            "[dev]\naws_access_key_id = AKIADEV\naws_secret_access_key = dev-secret\n"
            "[base]\naws_access_key_id = AKIABASE\naws_secret_access_key = base-secret\n"
        )

    base_env = dict(os.environ)
    for name in list(base_env):
        if name.startswith("AWS_") or name in ("HOME",):
            base_env.pop(name, None)
    base_env.update({
        "HOME": home_dir,
        "AWS_CONFIG_FILE": config_path,
        "AWS_SHARED_CREDENTIALS_FILE": credentials_path,
        "AWS_ENDPOINT_URL_STS": f"http://127.0.0.1:{server.port}/sts",
    })

    def run_auth(args: list[str], stdin_text: str | None = None,
                 extra_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(base_env)
        if extra_env:
            env.update(extra_env)
        return subprocess.run(
            [binary, "auth", *args, "--agent-dir", agent_dir],
            input=stdin_text,
            text=True,
            capture_output=True,
            env=env,
            cwd=work_dir,
            check=False,
        )

    try:
        # Ambient AWS_PROFILE chain resolves as ready without storing a key.
        result = run_auth(["check", "--provider", "amazon-bedrock", "--json"],
                          extra_env={"AWS_PROFILE": "dev"})
        check(result.returncode == 0, f"bedrock env check rc={result.returncode} stderr={result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "api_key",
              f"bedrock env check output {check_obj!r}")

        # Interactive login: choose AWS profile.
        result = run_auth(["login", "amazon-bedrock"], "2\napp\n")
        check(result.returncode == 0, f"bedrock profile login rc={result.returncode} stderr={result.stderr!r}")
        with open(auth_path, "r", encoding="utf-8") as handle:
            auth_data = json.load(handle)
        check(auth_data.get("amazon-bedrock") == {"type": "api_key", "env": {"AWS_PROFILE": "app"}},
              f"bedrock profile login entry {auth_data!r}")

        # Stored profile credential is ready without ambient AWS_PROFILE.
        result = run_auth(["check", "--provider", "amazon-bedrock", "--json"])
        check(result.returncode == 0, f"bedrock stored check rc={result.returncode} stderr={result.stderr!r}")
        check(json.loads(result.stdout.strip()).get("status") == "ready",
              f"bedrock stored check {result.stdout!r}")

        # RPC integration: runtime resolves profile env into provider.env and signs via STS.
        models = {
            "providers": {
                "amazon-bedrock": {
                    "api": "bedrock-converse-stream",
                    "baseUrl": f"http://127.0.0.1:{server.port}/bedrock-profile",
                    "models": [{
                        "id": "mock-model",
                        "name": "Mock Bedrock",
                        "reasoning": False,
                        "input": ["text"],
                        "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                        "contextWindow": 128000,
                        "maxTokens": 4096,
                    }],
                }
            }
        }
        with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
            json.dump(models, handle)
        with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
            json.dump({
                "defaultProvider": "amazon-bedrock",
                "defaultModel": "mock-model",
                "steeringMode": "one-at-a-time",
            }, handle)
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=base_env)
        try:
            events = prompt_and_collect(rpc, "br1", "PROFILEHI")
            messages = [
                e.get("message", {}) for e in events
                if e.get("type") == "message_end" and e.get("message", {}).get("role") == "assistant"
            ]
            texts = [content_text(m.get("content")) for m in messages]
            check(any("profile ok" in text for text in texts),
                  f"bedrock profile RPC reply {texts!r}")
        finally:
            rpc.close()

        # Bearer token login via --api-key.
        result = run_auth(["login", "amazon-bedrock", "--api-key"], "bearer-key-123\n")
        check(result.returncode == 0, f"bedrock bearer login rc={result.returncode} stderr={result.stderr!r}")
        with open(auth_path, "r", encoding="utf-8") as handle:
            auth_data = json.load(handle)
        check(auth_data.get("amazon-bedrock") == {"type": "api_key", "key": "bearer-key-123"},
              f"bedrock bearer entry {auth_data!r}")
        result = run_auth(["print-api-key", "--provider", "amazon-bedrock"])
        check(result.returncode == 0 and result.stdout.strip() == "bearer-key-123",
              f"bedrock print-api-key {result.returncode} {result.stdout!r}")

        # Logout; no ambient chain -> not_ready.
        result = run_auth(["logout", "amazon-bedrock"])
        check(result.returncode == 0, f"bedrock logout rc={result.returncode} stderr={result.stderr!r}")
        result = run_auth(["check", "--provider", "amazon-bedrock", "--json"])
        check(result.returncode == 1, f"bedrock logged-out check rc={result.returncode} stdout={result.stdout!r} stderr={result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "not_ready" and
              check_obj.get("reason") == "credentials_not_configured",
              f"bedrock logged-out check {check_obj!r}")

        # Ambient bearer token -> ready.
        result = run_auth(["check", "--provider", "amazon-bedrock", "--json"],
                          extra_env={"AWS_BEARER_TOKEN_BEDROCK": "env-bearer"})
        check(result.returncode == 0, f"bedrock bearer env check rc={result.returncode}")
        check(json.loads(result.stdout.strip()).get("status") == "ready",
              f"bedrock bearer env check {result.stdout!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_anthropic_oauth(binary: str, server: MockServer) -> None:
    import socket
    import urllib.parse
    import urllib.request

    temp = tempfile.mkdtemp(prefix="pi-cpp-anthropic-oauth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump({}, handle)

    def free_port() -> int:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.bind(("127.0.0.1", 0))
            return sock.getsockname()[1]

    def base_env(callback_port: int | None = None) -> dict[str, str]:
        env = dict(os.environ)
        for name in ("ANTHROPIC_API_KEY", "ANTHROPIC_OAUTH_TOKEN", "ANTHROPIC_AUTH_TOKEN"):
            env.pop(name, None)
        base = f"http://127.0.0.1:{server.port}"
        env.update({
            "PI_CPP_OAUTH_ANTHROPIC_AUTHORIZE_URL": base + "/oauth/anthropic/authorize",
            "PI_CPP_OAUTH_ANTHROPIC_TOKEN_URL": base + "/oauth/anthropic/token",
        })
        if callback_port is not None:
            env["PI_CPP_OAUTH_ANTHROPIC_CALLBACK_PORT"] = str(callback_port)
        return env

    def start_login(port_arg: int, no_browser: bool):
        command = [binary, "auth", "login", "anthropic"]
        if no_browser:
            command.append("--no-browser")
        command.extend(["--agent-dir", agent_dir])
        return subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=base_env(port_arg),
            cwd=work_dir,
        )

    def read_auth_url(proc: subprocess.Popen[str]) -> str:
        url = ""
        for _ in range(50):
            line = proc.stdout.readline()
            if not line:
                break
            stripped = line.strip()
            if stripped.startswith("http://") or stripped.startswith("https://"):
                url = stripped
                break
        check(bool(url), f"anthropic auth url emitted; rc={proc.poll()}")
        return url

    def finish(proc: subprocess.Popen[str], extra: str | None = None,
               expect_code: int = 0) -> tuple[str, str]:
        if extra is not None:
            proc.stdin.write(extra)
            proc.stdin.flush()
        try:
            proc.wait(timeout=12)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
            check(False, "anthropic login timed out")
        stdout = proc.stdout.read()
        stderr = proc.stderr.read()
        try:
            proc.stdin.close()
        except Exception:
            pass
        check(proc.returncode == expect_code,
              f"anthropic login rc={proc.returncode} expected {expect_code} stdout={stdout!r} stderr={stderr!r}")
        return stdout, stderr

    try:
        # 1. Copy-code login via --no-browser auto-selects copy_code.
        proc = start_login(53692, True)
        auth_url = read_auth_url(proc)
        parsed = urllib.parse.urlparse(auth_url)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(parsed.query).items()}
        check(parsed.netloc == "127.0.0.1:" + str(server.port), f"anthropic authorize url {auth_url!r}")
        check(query.get("client_id") == "9d1c250a-e61b-44d9-88ed-5944d1962f5e",
              f"anthropic client_id {query!r}")
        check(query.get("redirect_uri") == "https://platform.claude.com/oauth/code/callback",
              f"anthropic copy redirect_uri {query.get('redirect_uri')!r}")
        check(query.get("code") == "true" and query.get("response_type") == "code",
              f"anthropic auth params {query!r}")
        check(query.get("code_challenge_method") == "S256" and bool(query.get("code_challenge")),
              f"anthropic pkce {query!r}")
        check("org:create_api_key" in query.get("scope", "") and
              "user:inference" in query.get("scope", ""), f"anthropic scope {query.get('scope')!r}")
        state = query.get("state", "")
        check(bool(state), "anthropic state present")
        finish(proc, "copy-code#" + state + "\n")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("anthropic", {})
        check(credential.get("type") == "oauth" and
              credential.get("access") == "access-copy_code" and
              credential.get("refresh") == "refresh-copy_code" and
              isinstance(credential.get("expires"), int),
              f"anthropic copy credential {credential!r}")

        # 2. Browser callback login.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        callback_port = free_port()
        proc = start_login(callback_port, False)
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query).items()}
        redirect_uri = query.get("redirect_uri", "")
        check(redirect_uri == f"http://localhost:{callback_port}/callback",
              f"anthropic browser redirect_uri {redirect_uri!r}")
        state = query.get("state", "")
        callback_url = redirect_uri + "?" + urllib.parse.urlencode({
            "code": "callback-code",
            "state": state,
        })
        with urllib.request.urlopen(callback_url, timeout=5) as response:
            page = response.read().decode("utf-8")
            check(response.status == 200 and "Signed in to Anthropic" in page,
                  f"anthropic callback page {page!r}")
        finish(proc)
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("anthropic", {})
        check(credential.get("access") == "access-callback_code" and
              credential.get("refresh") == "refresh-callback_code",
              f"anthropic callback credential {credential!r}")

        # 3. Manual copy code state mismatch.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        proc = start_login(53692, True)
        read_auth_url(proc)
        _, stderr = finish(proc, "some-code#wrong-state\n", expect_code=1)
        check("state mismatch" in stderr.lower(), f"anthropic state mismatch error {stderr!r}")
        check(json.loads(open(auth_path, encoding="utf-8").read()) == {},
              "anthropic state mismatch left auth.json unchanged")

        # 4. Refresh preserves unknown fields and updates tokens.
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        stored["anthropic"] = {
            "type": "oauth",
            "access": "access-old",
            "refresh": "refresh-callback_code",
            "expires": 0,
            "customField": "keep-me",
        }
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(stored, handle)
        result = subprocess.run(
            [binary, "auth", "print-bearer-token", "--provider", "anthropic", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(free_port()), cwd=work_dir, check=False,
        )
        check(result.returncode == 0 and result.stdout.strip() == "access-refreshed",
              f"anthropic refresh bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("anthropic", {})
        check(credential.get("access") == "access-refreshed" and
              credential.get("refresh") == "refresh-refreshed" and
              credential.get("customField") == "keep-me",
              f"anthropic refreshed credential {credential!r}")
        result = subprocess.run(
            [binary, "auth", "check", "--provider", "anthropic", "--json", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"anthropic check rc={result.returncode} {result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "oauth",
              f"anthropic check {check_obj!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_github_copilot_oauth(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-copilot-oauth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump({}, handle)

    def base_env() -> dict[str, str]:
        env = dict(os.environ)
        for name in ("COPILOT_GITHUB_TOKEN", "GITHUB_TOKEN"):
            env.pop(name, None)
        base = f"http://127.0.0.1:{server.port}"
        env.update({
            "PI_CPP_OAUTH_GITHUB_DEVICE_CODE_URL": base + "/oauth/github/device/code",
            "PI_CPP_OAUTH_GITHUB_ACCESS_TOKEN_URL": base + "/oauth/github/access_token",
            "PI_CPP_OAUTH_GITHUB_COPILOT_TOKEN_URL": base + "/oauth/github/copilot_token",
            "PI_CPP_OAUTH_GITHUB_MODELS_BASE_URL": base + "/oauth/github",
        })
        return env

    try:
        server.httpd.github_policy_enabled.clear()
        server.httpd.github_copilot_token_calls = 0
        server.httpd.github_models_calls = 0
        # 1. Device flow login with blank enterprise domain.
        proc = subprocess.Popen(
            [binary, "auth", "login", "github-copilot", "--no-browser", "--agent-dir", agent_dir],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=base_env(),
            cwd=work_dir,
        )
        proc.stdin.write("\n")
        proc.stdin.flush()
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
            check(False, "github copilot login timed out")
        stdout = proc.stdout.read()
        stderr = proc.stderr.read()
        try:
            proc.stdin.close()
        except Exception:
            pass
        check(proc.returncode == 0,
              f"github copilot login rc={proc.returncode} stdout={stdout!r} stderr={stderr!r}")
        check("ABCD-EFGH" in stdout, f"github copilot device code output {stdout!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("github-copilot", {})
        check(credential.get("type") == "oauth" and
              credential.get("refresh") == "ghu_refresh_token" and
              credential.get("access") == "tid=test;exp=9999999999;proxy-ep=proxy.individual.githubcopilot.com;" and
              credential.get("expires") == 9999999999 * 1000 - 5 * 60 * 1000,
              f"github copilot credential {credential!r}")
        check(credential.get("availableModelIds") == ["gpt-4.1", "claude-sonnet-4.6"],
              f"github copilot available models {credential.get('availableModelIds')!r}")
        check(credential.get("availableClassifierModelIds") == ["gpt-6-luna-decisions"],
              f"github copilot classifiers {credential.get('availableClassifierModelIds')!r}")
        check(server.httpd.github_policy_enabled == ["claude-sonnet-4.6"],
              f"github copilot policy enabled {server.httpd.github_policy_enabled!r}")
        check(server.httpd.github_copilot_token_calls == 1,
              f"github copilot token calls {server.httpd.github_copilot_token_calls}")
        check(server.httpd.github_models_calls == 1,
              f"github copilot models calls {server.httpd.github_models_calls}")

        result = subprocess.run(
            [binary, "auth", "print-bearer-token", "--provider", "github-copilot", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        check(result.returncode == 0 and result.stdout.strip().startswith("tid=test;"),
              f"github copilot bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")

        # 2. Refresh expired credential updates model catalog and tokens.
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        stored["github-copilot"]["expires"] = 0
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(stored, handle)
        result = subprocess.run(
            [binary, "auth", "print-bearer-token", "--provider", "github-copilot", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        check(result.returncode == 0 and result.stdout.strip().startswith("tid=test;"),
              f"github copilot refresh bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("github-copilot", {})
        check(credential.get("expires") == 9999999999 * 1000 - 5 * 60 * 1000,
              f"github copilot refreshed expiry {credential.get('expires')!r}")
        check(credential.get("availableModelIds") == ["gpt-4.1", "claude-sonnet-4.6"],
              f"github copilot refreshed models {credential!r}")
        check(server.httpd.github_copilot_token_calls == 2,
              f"github copilot token calls after refresh {server.httpd.github_copilot_token_calls}")
        check(server.httpd.github_models_calls == 2,
              f"github copilot models calls after refresh {server.httpd.github_models_calls}")

        result = subprocess.run(
            [binary, "auth", "check", "--provider", "github-copilot", "--json", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"github copilot check rc={result.returncode} {result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "oauth",
              f"github copilot check {check_obj!r}")

        result = subprocess.run(
            [binary, "--list-models", "--agent-dir", agent_dir],
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        listed = result.stdout.strip().splitlines()
        check(result.returncode == 0 and
              "github-copilot/gpt-4.1" in listed and
              "github-copilot/claude-sonnet-4.6" in listed,
              f"github copilot account models rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_google_ai_ultra_oauth(binary: str, server: MockServer) -> None:
    import urllib.parse
    import urllib.request

    temp = tempfile.mkdtemp(prefix="pi-cpp-google-oauth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump({}, handle)

    def base_env() -> dict[str, str]:
        env = dict(os.environ)
        for name in ("GEMINI_API_KEY", "GOOGLE_CLOUD_API_KEY"):
            env.pop(name, None)
        base = f"http://127.0.0.1:{server.port}"
        env.update({
            "PI_CPP_OAUTH_GOOGLE_AUTHORIZE_URL": base + "/oauth/google/authorize",
            "PI_CPP_OAUTH_GOOGLE_TOKEN_URL": base + "/oauth/google/token",
            "PI_CPP_GOOGLE_AI_ULTRA_CLIENT_ID": "test-google-client",
            "PI_CPP_GOOGLE_AI_ULTRA_CLIENT_SECRET": "test-google-secret",
        })
        return env

    def start_login(no_browser: bool):
        command = [binary, "auth", "login", "google-ai-ultra"]
        if no_browser:
            command.append("--no-browser")
        command.extend(["--agent-dir", agent_dir])
        return subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=base_env(),
            cwd=work_dir,
        )

    def read_auth_url(proc: subprocess.Popen[str]) -> str:
        url = ""
        for _ in range(50):
            line = proc.stdout.readline()
            if not line:
                break
            stripped = line.strip()
            if stripped.startswith("http://") or stripped.startswith("https://"):
                url = stripped
                break
        check(bool(url), f"google auth url emitted; rc={proc.poll()}")
        return url

    def finish(proc: subprocess.Popen[str], extra: str | None = None,
               expect_code: int = 0) -> tuple[str, str]:
        if extra is not None:
            proc.stdin.write(extra)
            proc.stdin.flush()
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
            check(False, "google login timed out")
        stdout = proc.stdout.read()
        stderr = proc.stderr.read()
        try:
            proc.stdin.close()
        except Exception:
            pass
        check(proc.returncode == expect_code,
              f"google login rc={proc.returncode} expected {expect_code} stdout={stdout!r} stderr={stderr!r}")
        return stdout, stderr

    try:
        # 1. Missing client configuration fails clearly.
        result = subprocess.run(
            [binary, "auth", "login", "google-ai-ultra", "--no-browser", "--agent-dir", agent_dir],
            input="", text=True, capture_output=True, env={k: v for k, v in os.environ.items() if k not in ("PI_CPP_GOOGLE_AI_ULTRA_CLIENT_ID", "PI_CPP_GOOGLE_AI_ULTRA_CLIENT_SECRET")},
            cwd=work_dir, check=False,
        )
        check(result.returncode == 1 and "not configured" in result.stderr,
              f"google missing client error {result.returncode} {result.stderr!r}")

        # 2. Browser callback login with DPoP proof and ID token validation.
        server.httpd.google_expected_nonce = ""
        proc = start_login(False)
        auth_url = read_auth_url(proc)
        parsed = urllib.parse.urlparse(auth_url)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(parsed.query).items()}
        check(query.get("client_id") == "test-google-client", f"google client_id {query!r}")
        check(query.get("response_type") == "code", f"google response_type {query!r}")
        check(str(query.get("scope", "")).split() == [
            "openid", "email", "profile",
            "https://www.googleapis.com/auth/generative-language.peruserquota",
        ], f"google scope {query.get('scope')!r}")
        check(query.get("code_challenge_method") == "S256" and bool(query.get("code_challenge")),
              f"google pkce {query!r}")
        state = query.get("state", "")
        nonce = query.get("nonce", "")
        check(bool(state) and bool(nonce), f"google state/nonce {query!r}")
        redirect_uri = query.get("redirect_uri", "")
        check(redirect_uri.startswith("http://127.0.0.1:") and redirect_uri.endswith("/oauth2callback"),
              f"google redirect_uri {redirect_uri!r}")
        server.httpd.google_expected_nonce = nonce
        callback_url = redirect_uri + "?" + urllib.parse.urlencode({
            "code": "google-code",
            "state": state,
        })
        with urllib.request.urlopen(callback_url, timeout=5) as response:
            page = response.read().decode("utf-8")
            check(response.status == 200 and "Signed in to Google AI Ultra plan" in page,
                  f"google callback page {page!r}")
        stdout, _ = finish(proc)
        check("Unpaid Services terms" in stdout and
              "https://ai.google.dev/gemini-api/terms#unpaid-services" in stdout,
              f"google notice output {stdout!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("google-ai-ultra", {})
        check(credential.get("type") == "oauth" and
              credential.get("access") == "google-access-1" and
              credential.get("refresh") == "google-refresh-1" and
              isinstance(credential.get("expires"), int) and
              credential.get("expires") > int(time.time() * 1000),
              f"google credential {credential!r}")
        jwk = credential.get("dpopKey", {})
        check(jwk.get("kty") == "EC" and jwk.get("crv") == "P-256" and
              all(isinstance(jwk.get(field), str) and jwk.get(field)
                  for field in ("x", "y", "d")),
              f"google dpopKey {jwk!r}")
        check(server.httpd.failures == [], f"google mock failures {server.httpd.failures!r}")

        # 3. Manual pasted URL with wrong state fails before token exchange.
        proc = start_login(True)
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query).items()}
        wrong_url = query["redirect_uri"] + "?" + urllib.parse.urlencode({
            "code": "google-code",
            "state": "wrong-state",
        })
        _, stderr = finish(proc, wrong_url + "\n", expect_code=1)
        check("State mismatch" in stderr, f"google state mismatch error {stderr!r}")

        # 4. Refresh retries use_dpop_nonce and clock-skew invalid_dpop_proof.
        server.httpd.google_refresh_attempts = 0
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        stored["google-ai-ultra"]["expires"] = 0
        stored["google-ai-ultra"]["customField"] = "keep-me"
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(stored, handle)
        result = subprocess.run(
            [binary, "auth", "print-bearer-token", "--provider", "google-ai-ultra",
             "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        check(result.returncode == 0 and result.stdout.strip() == "google-access-2",
              f"google refresh bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        check(server.httpd.google_refresh_attempts == 3,
              f"google refresh attempts {server.httpd.google_refresh_attempts}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        credential = stored.get("google-ai-ultra", {})
        check(credential.get("access") == "google-access-2" and
              credential.get("dpopNonce") == "nonce-2" and
              credential.get("dpopKey") == jwk and
              credential.get("customField") == "keep-me" and
              credential.get("refresh") == "google-refresh-1",
              f"google refreshed credential {credential!r}")
        result = subprocess.run(
            [binary, "auth", "check", "--provider", "google-ai-ultra", "--json", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"google check rc={result.returncode} {result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "oauth",
              f"google check {check_obj!r}")
        listed = subprocess.run(
            [binary, "--list-models", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(), cwd=work_dir, check=False,
        )
        lines = listed.stdout.splitlines()
        for model_id in ("gemini-helium", "gemini-4-hydrogen", "gemini-4-neon",
                         "gemini-4-carbon", "gemini-3.5-flash-lite"):
            check(f"google-ai-ultra/{model_id}" in lines,
                  f"google-ai-ultra builtin model {model_id} missing: {lines!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_openai_oauth(binary: str, server: MockServer) -> None:
    import base64
    import socket
    import urllib.parse
    import urllib.request

    temp = tempfile.mkdtemp(prefix="pi-cpp-openai-oauth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    auth_path = os.path.join(agent_dir, "auth.json")

    def free_port() -> int:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.bind(("127.0.0.1", 0))
            return sock.getsockname()[1]

    def base_env(port: int) -> dict[str, str]:
        env = dict(os.environ)
        base = f"http://127.0.0.1:{server.port}"
        env.update({
            "PI_CPP_OAUTH_OPENAI_AUTHORIZE_URL": base + "/oauth/openai/authorize",
            "PI_CPP_OAUTH_OPENAI_TOKEN_URL": base + "/oauth/openai/token",
            "PI_CPP_OAUTH_OPENAI_CODEX_AUTHORIZE_URL": base + "/oauth/openai/codex/authorize",
            "PI_CPP_OAUTH_OPENAI_CODEX_TOKEN_URL": base + "/oauth/openai/codex/token",
            "PI_CPP_OAUTH_OPENAI_CODEX_DEVICE_USERCODE_URL": base + "/oauth/openai/codex/device/usercode",
            "PI_CPP_OAUTH_OPENAI_CODEX_DEVICE_TOKEN_URL": base + "/oauth/openai/codex/device/token",
            "PI_CPP_OAUTH_CALLBACK_PORT": str(port),
        })
        return env

    def start_login(provider: str, port: int, initial_input: str | None = None,
                    no_browser: bool = True):
        command = [binary, "auth", "login", provider]
        if no_browser:
            command.append("--no-browser")
        command.extend(["--agent-dir", agent_dir])
        proc = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=base_env(port),
            cwd=work_dir,
        )
        if initial_input:
            proc.stdin.write(initial_input)
            proc.stdin.flush()
        return proc

    def read_auth_url(proc: subprocess.Popen[str]) -> str:
        url = ""
        for _ in range(40):
            line = proc.stdout.readline()
            if not line:
                break
            stripped = line.strip()
            if stripped.startswith("http://") or stripped.startswith("https://"):
                url = stripped
                break
        check(bool(url), f"oauth auth url emitted; stderr={proc.stderr.read() if proc.poll() is not None else ''}")
        return url

    def finish_login(proc: subprocess.Popen[str], extra_stdin: str | None = None,
                     expect_code: int = 0) -> tuple[str, str]:
        if extra_stdin is not None:
            proc.stdin.write(extra_stdin)
            proc.stdin.flush()
        try:
            proc.wait(timeout=12)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
            check(False, "oauth login timed out")
        stdout = proc.stdout.read()
        stderr = proc.stderr.read()
        try:
            proc.stdin.close()
        except Exception:
            pass
        check(proc.returncode == expect_code,
              f"oauth login rc={proc.returncode} expected {expect_code} stdout={stdout!r} stderr={stderr!r}")
        return stdout, stderr

    try:
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        with open(os.path.join(agent_dir, "settings.json"), "r", encoding="utf-8") as handle:
            original_settings = json.load(handle)

        # 1. ChatGPT OAuth browser callback login.
        port = free_port()
        proc = start_login("openai", port)
        auth_url = read_auth_url(proc)
        parsed = urllib.parse.urlparse(auth_url)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(parsed.query).items()}
        check(query.get("client_id") == "dynamic_agent_client", f"chatgpt client_id {query!r}")
        check(query.get("agent_name_hint") == "Pi", f"chatgpt agent hint {query!r}")
        check(query.get("response_type") == "code", f"chatgpt response_type {query!r}")
        check(query.get("resource") == "https://api.openai.com/v1", f"chatgpt resource {query!r}")
        check(query.get("code_challenge_method") == "S256", f"chatgpt pkce {query!r}")
        check(bool(query.get("code_challenge")) and bool(query.get("nonce")), "chatgpt challenge/nonce")
        check(str(query.get("scope", "")).split() == [
            "openid", "profile", "email", "offline_access", "resource.invoke",
            "chatgpt.tokens.use.direct",
        ], f"chatgpt scope {query.get('scope')!r}")
        redirect_uri = query.get("redirect_uri", "")
        check(redirect_uri == f"http://127.0.0.1:{port}/auth/callback",
              f"chatgpt redirect_uri {redirect_uri!r}")
        host_id = query.get("ext_agent_host_id", "")
        check(host_id.startswith("urn:uuid:"), f"chatgpt host id {host_id!r}")
        device_id = host_id[len("urn:uuid:"):]
        with open(os.path.join(agent_dir, "settings.json"), "r", encoding="utf-8") as handle:
            settings = json.load(handle)
        check(settings.get("deviceId") == device_id, f"deviceId persisted {settings!r}")
        for key, value in original_settings.items():
            check(settings.get(key) == value, f"settings key {key} preserved: {settings!r}")
        check(len(device_id) == 36 and device_id[8] == "-" and device_id[14] == "4",
              f"deviceId uuid {device_id!r}")

        callback_url = redirect_uri + "?" + urllib.parse.urlencode({
            "code": "code-123",
            "state": query.get("state", ""),
            "client_id": "oaiapp_issued",
        })
        with urllib.request.urlopen(callback_url, timeout=5) as response:
            page = response.read().decode("utf-8")
            check(response.status == 200 and "Signed in" in page, f"chatgpt callback page {page!r}")
        stdout, stderr = finish_login(proc)
        check("Exchanging authorization code" in stdout, f"chatgpt progress {stdout!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        openai_cred = stored.get("openai", {})
        check(openai_cred.get("type") == "oauth" and openai_cred.get("access") == "access-1" and
              openai_cred.get("refresh") == "refresh-1" and
              openai_cred.get("clientId") == "oaiapp_issued",
              f"chatgpt credential {openai_cred!r}")
        check(openai_cred.get("scopes") == [
            "openid", "profile", "email", "offline_access", "resource.invoke",
            "chatgpt.tokens.use.direct",
        ], f"chatgpt scopes {openai_cred!r}")

        def run_auth(args: list[str], port_arg: int) -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                [binary, "auth", *args, "--agent-dir", agent_dir],
                text=True, capture_output=True, env=base_env(port_arg), cwd=work_dir, check=False,
            )

        result = run_auth(["print-bearer-token", "--provider", "openai"], port)
        check(result.returncode == 0 and result.stdout.strip() == "access-1",
              f"chatgpt bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        result = run_auth(["check", "--provider", "openai", "--json"], port)
        check_obj = json.loads(result.stdout.strip())
        check(result.returncode == 0 and check_obj.get("authType") == "oauth", f"chatgpt check {check_obj!r}")

        # 2. ChatGPT refresh updates credential and preserves unknown fields.
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        stored["openai"]["expires"] = 0
        stored["openai"]["customField"] = "keep-me"
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(stored, handle)
        result = run_auth(["print-bearer-token", "--provider", "openai"], port)
        check(result.returncode == 0 and result.stdout.strip() == "access-2",
              f"chatgpt refresh bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        refreshed = stored.get("openai", {})
        check(refreshed.get("access") == "access-2" and refreshed.get("refresh") == "refresh-2" and
              refreshed.get("clientId") == "oaiapp_issued" and
              refreshed.get("customField") == "keep-me",
              f"chatgpt refreshed credential {refreshed!r}")

        # 3. ChatGPT manual redirect URL login + state mismatch.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        port = free_port()
        proc = start_login("openai", port)
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query).items()}
        redirect_uri = query.get("redirect_uri", "")
        manual_url = redirect_uri + "?" + urllib.parse.urlencode({
            "code": "manual-code",
            "state": query.get("state", ""),
            "client_id": "manual-client",
        })
        finish_login(proc, manual_url + "\n")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        check(stored.get("openai", {}).get("access") == "access-manual" and
              stored.get("openai", {}).get("clientId") == "manual-client",
              f"chatgpt manual credential {stored!r}")

        port = free_port()
        proc = start_login("openai", port)
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query).items()}
        wrong_url = query.get("redirect_uri", "") + "?" + urllib.parse.urlencode({
            "code": "manual-code", "state": "wrong-state", "client_id": "manual-client",
        })
        _, stderr = finish_login(proc, wrong_url + "\n", expect_code=1)
        check("state mismatch" in stderr.lower(), f"chatgpt state mismatch error {stderr!r}")

        # 4. OpenAI Codex device code login.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        port = free_port()
        proc = start_login("openai-codex", port)
        device_seen = False
        for _ in range(40):
            line = proc.stdout.readline()
            if not line:
                break
            if "Open https://auth.openai.com/codex/device and enter code: ABCD-1234" in line:
                device_seen = True
                break
        check(device_seen, "codex device code emitted")
        finish_login(proc)
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        codex_cred = stored.get("openai-codex", {})
        check(codex_cred.get("type") == "oauth" and codex_cred.get("refresh") == "refresh-device" and
              codex_cred.get("accountId") == "acct-device" and bool(codex_cred.get("access")),
              f"codex device credential {codex_cred!r}")

        # 5. OpenAI Codex browser flow with manually pasted code.
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump({}, handle)
        port = free_port()
        proc = start_login("openai-codex", port, no_browser=False)
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query).items()}
        check(query.get("client_id") == "app_EMoamEEZ73f0CkXaXp7hrann", f"codex client {query!r}")
        check(query.get("scope") == "openid profile email offline_access", f"codex scope {query!r}")
        check(query.get("code_challenge_method") == "S256", f"codex pkce {query!r}")
        check(query.get("originator") == "pi", f"codex originator {query!r}")
        check(query.get("id_token_add_organizations") == "true" and
              query.get("codex_cli_simplified_flow") == "true", f"codex flags {query!r}")
        redirect_uri = query.get("redirect_uri", "")
        check(redirect_uri == f"http://localhost:{port}/auth/callback", f"codex redirect {redirect_uri!r}")
        finish_login(proc, "browser-code\n")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        codex_cred = stored.get("openai-codex", {})
        check(codex_cred.get("refresh") == "refresh-browser" and
              codex_cred.get("accountId") == "acct-browser",
              f"codex browser credential {codex_cred!r}")

        # 6. OpenAI Codex refresh updates accountId/token.
        stored["openai-codex"]["expires"] = 0
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(stored, handle)
        result = run_auth(["print-bearer-token", "--provider", "openai-codex"], port)
        check(result.returncode == 0 and result.stdout.strip().startswith("eyJ"),
              f"codex refresh bearer {result.stdout!r}/{result.returncode} {result.stderr!r}")
        stored = json.loads(open(auth_path, encoding="utf-8").read())
        codex_cred = stored.get("openai-codex", {})
        check(codex_cred.get("refresh") == "refresh-new" and
              codex_cred.get("accountId") == "acct-refreshed",
              f"codex refreshed credential {codex_cred!r}")
        payload = result.stdout.strip().split(".")[1]
        padded = payload + "=" * (-len(payload) % 4)
        decoded = json.loads(base64.urlsafe_b64decode(padded).decode("utf-8"))
        check(decoded.get("https://api.openai.com/auth", {}).get("chatgpt_account_id") == "acct-refreshed",
              f"codex refreshed jwt {decoded!r}")

        # Built-in OpenAI Codex model catalog activates when a stored credential exists.
        list_proc = subprocess.run(
            [binary, "--list-models", "--agent-dir", agent_dir],
            text=True, capture_output=True, env=base_env(port), cwd=work_dir, check=False,
        )
        list_out = list_proc.stdout
        check(list_proc.returncode == 0, f"codex list-models rc={list_proc.returncode} {list_proc.stderr!r}")
        check("openai-codex/gpt-6.3-astra" in list_out and "openai-codex/gpt-5.6-sol" in list_out,
              f"codex built-in models missing: {list_out!r}")
        check(list_out.count("openai-codex/") == 11,
              f"codex built-in model count: {list_out.count('openai-codex/')}\n{list_out!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_cloudflare(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-cloudflare-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    # Add Cloudflare providers with mock-server URLs containing placeholders.
    models_path = os.path.join(agent_dir, "models.json")
    with open(models_path, "r", encoding="utf-8") as handle:
        models = json.load(handle)
    models["providers"]["cloudflare-ai-gateway"] = {
        "name": "Cloudflare AI Gateway",
        "baseUrl": f"http://127.0.0.1:{server.port}/cf/v1/{{CLOUDFLARE_ACCOUNT_ID}}/{{CLOUDFLARE_GATEWAY_ID}}/compat",
        "api": "openai-completions",
        "authScheme": "bearer",
        "models": [{
            "id": "workers-ai/@cf/zai-org/glm-5.3",
            "name": "Glm 5.3",
            "api": "openai-completions",
            "reasoning": True,
            "contextWindow": 1048576,
            "maxTokens": 2048,
            "compat": {
                "supportsStore": False,
                "supportsDeveloperRole": False,
                "supportsReasoningEffort": False,
                "maxTokensField": "max_tokens",
                "sendSessionAffinityHeaders": True,
            },
        }],
    }
    models["providers"]["cloudflare-workers-ai"] = {
        "name": "Cloudflare Workers AI",
        "baseUrl": f"http://127.0.0.1:{server.port}/cf/v1/accounts/{{CLOUDFLARE_ACCOUNT_ID}}/ai/v1",
        "api": "openai-completions",
        "authScheme": "bearer",
        "models": [{
            "id": "@cf/zai-org/glm-5.3",
            "name": "Glm 5.3",
            "api": "openai-completions",
            "reasoning": True,
            "contextWindow": 1048576,
            "maxTokens": 2048,
            "compat": {
                "supportsDeveloperRole": False,
                "sendSessionAffinityHeaders": True,
            },
        }],
    }
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "r", encoding="utf-8") as handle:
        auth = json.load(handle)
    auth["cloudflare-ai-gateway"] = {
        "type": "api_key",
        "key": "cf-gateway-key",
        "env": {"CLOUDFLARE_ACCOUNT_ID": "acct-123", "CLOUDFLARE_GATEWAY_ID": "gw-456"},
    }
    auth["cloudflare-workers-ai"] = {
        "type": "api_key",
        "key": "cf-workers-key",
        "env": {"CLOUDFLARE_ACCOUNT_ID": "acct-789"},
    }
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump(auth, handle)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, "r", encoding="utf-8") as handle:
        settings = json.load(handle)
    settings["defaultProvider"] = "cloudflare-ai-gateway"
    settings["defaultModel"] = "workers-ai/@cf/zai-org/glm-5.3"
    with open(settings_path, "w", encoding="utf-8") as handle:
        json.dump(settings, handle)

    rpc = RpcProc(binary, agent_dir, work_dir)
    try:
        events = prompt_and_collect(rpc, "cf1", "CFGATEWAY")
        messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_end" and
            e.get("message", {}).get("role") == "assistant"
        ]
        assistant_texts = [content_text(m.get("content")) for m in messages]
        check(any("cf gateway ok" in t for t in assistant_texts),
              f"cloudflare gateway reply {assistant_texts!r}")

        rpc.send({"id": "cf3", "type": "set_model",
                  "provider": "cloudflare-workers-ai", "modelId": "@cf/zai-org/glm-5.3"})
        response, _ = rpc.wait_response("cf3")
        check(response.get("success") is True, f"cloudflare set_model {response!r}")
        events = prompt_and_collect(rpc, "cf4", "CFWORKERS")
        messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_end" and
            e.get("message", {}).get("role") == "assistant"
        ]
        assistant_texts = [content_text(m.get("content")) for m in messages]
        check(any("cf workers ok" in t for t in assistant_texts),
              f"cloudflare workers reply {assistant_texts!r}")
    finally:
        rpc.close()
        # Auth login prompts for account/gateway IDs and stores env.
        login_temp = tempfile.mkdtemp(prefix="pi-cpp-cloudflare-login-")
        login_agent = os.path.join(login_temp, "agent")
        os.makedirs(login_agent)
        result = subprocess.run(
            [binary, "auth", "login", "cloudflare-ai-gateway", "--api-key",
             "--agent-dir", login_agent],
            input="cf-login-key\nacct-login\ngw-login\n",
            text=True,
            capture_output=True,
            cwd=work_dir,
            check=False,
        )
        check(result.returncode == 0, f"cf auth login rc={result.returncode} stderr={result.stderr!r}")
        with open(os.path.join(login_agent, "auth.json"), "r", encoding="utf-8") as handle:
            login_auth = json.load(handle)
        check(login_auth.get("cloudflare-ai-gateway") == {
            "type": "api_key",
            "key": "cf-login-key",
            "env": {"CLOUDFLARE_ACCOUNT_ID": "acct-login", "CLOUDFLARE_GATEWAY_ID": "gw-login"},
        }, f"cf auth stored {login_auth!r}")
        result = subprocess.run(
            [binary, "auth", "check", "--provider", "cloudflare-ai-gateway", "--json",
             "--agent-dir", login_agent],
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"cf auth check rc={result.returncode} stderr={result.stderr!r}")
        check_obj = json.loads(result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "api_key",
              f"cf auth check {check_obj!r}")
        result = subprocess.run(
            [binary, "auth", "print-api-key", "--provider", "cloudflare-ai-gateway",
             "--agent-dir", login_agent],
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0 and result.stdout.strip() == "cf-login-key",
              f"cf print api key {result.stdout!r}/{result.returncode}")

        # Built-in fallback providers become available after login credentials exist.
        result = subprocess.run(
            [binary, "--list-models", "--agent-dir", login_agent],
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"cf list models rc={result.returncode} stderr={result.stderr!r}")
        check("cloudflare-ai-gateway/workers-ai/@cf/zai-org/glm-5.3" in result.stdout,
              f"cf builtin gateway model missing: {result.stdout[:500]!r}")

        # Workers AI login asks only for account ID.
        worker_agent = os.path.join(login_temp, "worker-agent")
        os.makedirs(worker_agent)
        result = subprocess.run(
            [binary, "auth", "login", "cloudflare-workers-ai", "--api-key",
             "--agent-dir", worker_agent],
            input="cf-worker-login\nacct-worker\n",
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0,
              f"cf workers login rc={result.returncode} stderr={result.stderr!r}")
        with open(os.path.join(worker_agent, "auth.json"), "r", encoding="utf-8") as handle:
            worker_auth = json.load(handle)
        check(worker_auth.get("cloudflare-workers-ai") == {
            "type": "api_key",
            "key": "cf-worker-login",
            "env": {"CLOUDFLARE_ACCOUNT_ID": "acct-worker"},
        }, f"cf workers auth stored {worker_auth!r}")
        result = subprocess.run(
            [binary, "--list-models", "--agent-dir", worker_agent],
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"cf workers list models rc={result.returncode}")
        check("cloudflare-workers-ai/@cf/zai-org/glm-5.3" in result.stdout,
              f"cf builtin workers model missing: {result.stdout[:500]!r}")
        shutil.rmtree(login_temp, ignore_errors=True)
        shutil.rmtree(temp, ignore_errors=True)


def test_llama_cpp(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-llama-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, "r", encoding="utf-8") as handle:
        settings = json.load(handle)
    settings["defaultProvider"] = "llama.cpp"
    settings["defaultModel"] = "qwen-effort"
    with open(settings_path, "w", encoding="utf-8") as handle:
        json.dump(settings, handle)
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "r", encoding="utf-8") as handle:
        auth = json.load(handle)
    base_url = f"http://127.0.0.1:{server.port}/llama/v1"
    auth["llama.cpp"] = {
        "type": "api_key",
        "key": "llama-key",
        "env": {"LLAMA_BASE_URL": base_url},
    }
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump(auth, handle)

    rpc = RpcProc(binary, agent_dir, work_dir)
    try:
        response_for(rpc, {"id": "ll0", "type": "set_thinking_level", "level": "off"})
        events = prompt_and_collect(rpc, "ll1", "LLAMAOFF")
        messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_end" and e.get("message", {}).get("role") == "assistant"
        ]
        texts = [content_text(m.get("content")) for m in messages]
        check(any("llama ok off" in t for t in texts), f"llama off reply {texts!r}")

        response_for(rpc, {"id": "ll2", "type": "set_thinking_level", "level": "high"})
        events = prompt_and_collect(rpc, "ll3", "LLAMAHIGH")
        messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_end" and e.get("message", {}).get("role") == "assistant"
        ]
        texts = [content_text(m.get("content")) for m in messages]
        check(any("llama ok high" in t for t in texts), f"llama high reply {texts!r}")
    finally:
        rpc.close()

    result = subprocess.run(
        [binary, "--list-models", "--agent-dir", agent_dir],
        text=True, capture_output=True, cwd=work_dir, check=False,
    )
    check(result.returncode == 0, f"llama list-models rc={result.returncode} stderr={result.stderr!r}")
    check("llama.cpp/qwen-effort" in result.stdout, f"llama list-models output {result.stdout!r}")
    check("llama.cpp/qwen-simple" in result.stdout, f"llama simple in list-models {result.stdout!r}")
    check("qwen-unloaded" not in result.stdout, "llama unloaded model excluded")
    check("decision-only" not in result.stdout, "llama decision model excluded")

    result = subprocess.run(
        [binary, "auth", "check", "--provider", "llama.cpp", "--agent-dir", agent_dir, "--json"],
        text=True, capture_output=True, cwd=work_dir, check=False,
    )
    check(result.returncode == 0, f"llama auth check rc={result.returncode} stderr={result.stderr!r}")
    check('"status":"ready"' in result.stdout and '"authType":"api_key"' in result.stdout,
          f"llama auth check output {result.stdout!r}")

    result = subprocess.run(
        [binary, "auth", "print-api-key", "--provider", "llama.cpp", "--agent-dir", agent_dir],
        text=True, capture_output=True, cwd=work_dir, check=False,
    )
    check(result.returncode == 0 and result.stdout.strip() == "llama-key",
          f"llama print-api-key {result.returncode} {result.stdout!r}")

    login_temp = tempfile.mkdtemp(prefix="pi-cpp-llama-login-")
    login_agent = os.path.join(login_temp, "agent")
    os.makedirs(login_agent)
    try:
        result = subprocess.run(
            [binary, "auth", "login", "llama.cpp", "--agent-dir", login_agent],
            input=base_url + "\n\n",
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0, f"llama login rc={result.returncode} stderr={result.stderr!r}")
        with open(os.path.join(login_agent, "auth.json"), "r", encoding="utf-8") as handle:
            login_auth = json.load(handle)
        entry = login_auth.get("llama.cpp", {})
        check(entry.get("type") == "api_key", f"llama login entry {entry!r}")
        check(entry.get("env", {}).get("LLAMA_BASE_URL") == f"http://127.0.0.1:{server.port}/llama",
              f"llama login base url {entry!r}")
        check("key" not in entry or entry.get("key") in ("", None), f"llama login optional key {entry!r}")
        result = subprocess.run(
            [binary, "auth", "print-api-key", "--provider", "llama.cpp", "--agent-dir", login_agent],
            text=True, capture_output=True, cwd=work_dir, check=False,
        )
        check(result.returncode == 0 and result.stdout.strip() == "local",
              f"llama default key {result.returncode} {result.stdout!r} stderr={result.stderr!r}")
    finally:
        shutil.rmtree(login_temp, ignore_errors=True)
        shutil.rmtree(temp, ignore_errors=True)


def test_models_json_config_values(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-cfgval-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    helper = os.path.join(temp, "helper.py")
    with open(helper, "w", encoding="utf-8") as handle:
        handle.write(
            "import pathlib, sys\n"
            "counter = pathlib.Path(sys.argv[3])\n"
            "count = int(counter.read_text()) if counter.exists() else 0\n"
            "counter.write_text(str(count + 1))\n"
            "print(sys.argv[2])\n"
        )
    key_counter = os.path.join(temp, "key.count")
    header_counter = os.path.join(temp, "header.count")
    model_counter = os.path.join(temp, "model.count")
    cmd = lambda value, output, counter: f'!python3 "{helper}" {value} {output} "{counter}"'
    models = {
        "providers": {
            "cmdprov": {
                "baseUrl": f"http://127.0.0.1:{server.port}/cfgprov/v1",
                "api": "openai-completions",
                "apiKey": cmd("key", "cmd-key", key_counter),
                "headers": {
                    "X-Prov-Cmd": cmd("header", "hdr-val", header_counter),
                    "X-Prov-Env": "${CFG_PROV_ENV}",
                    "X-Prov-Override": "from-provider",
                },
                "models": [
                    {
                        "id": "m1",
                        "name": "Command Model",
                        "headers": {
                            "X-Model-Cmd": cmd("model", "model-val", model_counter),
                            "X-Prov-Override": "from-model",
                        },
                    }
                ],
            }
        }
    }
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    settings = {
        "defaultProvider": "cmdprov",
        "defaultModel": "m1",
        "steeringMode": "one-at-a-time",
    }
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(settings, handle)

    env = dict(os.environ)
    env["CFG_PROV_ENV"] = "env-val"
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=env)
    try:
        for index in range(2):
            events = prompt_and_collect(rpc, f"cfg{index}", f"CFGVAL {index}")
            check(not any(e.get("type") == "error" for e in events),
                  f"cfgprov prompt {index} no error event")
            assistant_ends = [
                e for e in events
                if e.get("type") == "message_end" and e.get("message", {}).get("role") == "assistant"
            ]
            check(len(assistant_ends) == 1 and
                  content_text(assistant_ends[0]["message"].get("content")) == "cfg ok",
                  f"cfgprov assistant response {assistant_ends!r}")
        for name, path in [("apiKey", key_counter), ("provider header", header_counter),
                           ("model header", model_counter)]:
            count = int(open(path, encoding="utf-8").read()) if os.path.exists(path) else 0
            check(count >= 2, f"cfgprov {name} command ran per request: {count}")

        # Readiness checks do not execute models.json !command values; printing
        # the API key resolves it uncached.
        before = int(open(key_counter, encoding="utf-8").read())
        proc = subprocess.run(
            [binary, "auth", "check", "--provider", "cmdprov", "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env,
        )
        check(proc.returncode == 0 and proc.stdout.strip() == "ready",
              f"cfgprov auth check: {proc.returncode} {proc.stdout!r} {proc.stderr!r}")
        after_check = int(open(key_counter, encoding="utf-8").read())
        check(after_check == before, f"auth check did not execute command: {before} -> {after_check}")
        proc = subprocess.run(
            [binary, "auth", "print-api-key", "--provider", "cmdprov", "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env,
        )
        check(proc.returncode == 0 and proc.stdout.strip() == "cmd-key",
              f"cfgprov print-api-key: {proc.returncode} {proc.stdout!r} {proc.stderr!r}")
        after_print = int(open(key_counter, encoding="utf-8").read())
        check(after_print == after_check + 1, "print-api-key executed command uncached")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_azure_builtin(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-azure-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "azure": {
                "type": "api_key",
                "key": "azure-chat-key",
                "env": {"AZURE_OPENAI_BASE_URL": f"http://127.0.0.1:{server.port}/azure-chat/v1"},
            }
        }, handle)
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "defaultProvider": "azure",
            "defaultModel": "deepseek-v4-pro",
            "steeringMode": "one-at-a-time",
        }, handle)
    env = dict(os.environ)
    env["AZURE_OPENAI_DEPLOYMENT_NAME_MAP"] = "deepseek-v4-pro=deepseek-prod"
    try:
        listed = subprocess.run(
            [binary, "--list-models", "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env, cwd=work_dir,
        )
        check(listed.returncode == 0, f"azure list-models rc={listed.returncode} stderr={listed.stderr!r}")
        for expected in ("azure/gpt-4o", "azure/gpt-4o-mini", "azure/gpt-5",
                         "azure/gpt-5-mini", "azure/gpt-5.4", "azure/deepseek-v4-pro"):
            check(expected in listed.stdout, f"azure builtin model {expected} in list-models: {listed.stdout!r}")

        checked = subprocess.run(
            [binary, "auth", "check", "--provider", "azure", "--json", "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env, cwd=work_dir,
        )
        check(checked.returncode == 0, f"azure auth check rc={checked.returncode} stderr={checked.stderr!r}")
        info = json.loads(checked.stdout)
        check(info.get("status") == "ready" and info.get("authType") == "api_key",
              f"azure auth check json {info!r}")
        printed = subprocess.run(
            [binary, "auth", "print-api-key", "--provider", "azure", "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env, cwd=work_dir,
        )
        check(printed.returncode == 0 and printed.stdout.strip() == "azure-chat-key",
              f"azure print-api-key {printed.returncode} {printed.stdout!r} {printed.stderr!r}")

        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=env)
        try:
            r = response_for(rpc, {"id": "az1", "type": "set_thinking_level", "level": "high"})
            check(r.get("success") is True, f"azure set_thinking_level high {r!r}")
            events = prompt_and_collect(rpc, "az2", "AZURE_RPC_HIGH")
            replies = [
                e for e in events
                if e.get("type") == "message_end" and
                e.get("message", {}).get("role") == "assistant"
            ]
            check(len(replies) == 1 and
                  content_text(replies[0]["message"].get("content")) == "azure chat ok",
                  f"azure high assistant response {replies!r}")

            r = response_for(rpc, {"id": "az3", "type": "set_thinking_level", "level": "off"})
            check(r.get("success") is True, f"azure set_thinking_level off {r!r}")
            events = prompt_and_collect(rpc, "az4", "AZURE_RPC_OFF")
            replies = [
                e for e in events
                if e.get("type") == "message_end" and
                e.get("message", {}).get("role") == "assistant"
            ]
            check(len(replies) == 1 and
                  content_text(replies[0]["message"].get("content")) == "azure chat ok",
                  f"azure off assistant response {replies!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_azure_entra(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-azure-entra-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "defaultProvider": "azure",
            "defaultModel": "deepseek-v4-pro",
            "steeringMode": "one-at-a-time",
        }, handle)
    env = dict(os.environ)
    env["AZURE_OPENAI_AD_TOKEN"] = "entra-token"
    env["AZURE_OPENAI_BASE_URL"] = f"http://127.0.0.1:{server.port}/azure-entra-chat/v1"
    env["AZURE_OPENAI_DEPLOYMENT_NAME_MAP"] = "deepseek-v4-pro=deepseek-prod"
    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=env)
        try:
            events = prompt_and_collect(rpc, "entra1", "AZURE_ENTRA")
            replies = [
                e for e in events
                if e.get("type") == "message_end" and
                e.get("message", {}).get("role") == "assistant"
            ]
            check(len(replies) == 1 and
                  content_text(replies[0]["message"].get("content")) == "azure entra ok",
                  f"azure entra assistant response {replies!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_llm_compaction_and_overflow(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-llmcompact-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port, context_window=100000,
                 compaction={"enabled": True, "reserveTokens": 50, "keepRecentTokens": 2})
    models_path = os.path.join(agent_dir, "models.json")
    models = json.load(open(models_path, encoding="utf-8"))
    models["providers"]["mock"]["baseUrl"] = f"http://127.0.0.1:{server.port}/compacttest/v1"
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
    try:
        prompt_and_collect(rpc, "lc1", "first message")
        prompt_and_collect(rpc, "lc2", "second message")
        before_summaries = server.httpd.compact_summary_requests
        rpc.send({"id": "lc3", "type": "compact", "customInstructions": "focus on code changes"})
        response = None
        compact_records = []
        deadline = time.time() + 10
        while time.time() < deadline:
            rec = rpc.next_record(6.0)
            compact_records.append(rec)
            if rec.get("type") == "response" and rec.get("id") == "lc3":
                response = rec
                break
        check(response is not None, "manual compact response received")
        if response:
            check(response.get("success") is True, f"manual compact success {response!r}")
            data = response.get("data", {})
            check("LLM SUMMARY" in data.get("summary", ""),
                  f"manual compact LLM summary {data.get('summary')!r}")
            check(data.get("summary", "").startswith("## Goal"), "manual compact summary format")
            usage = data.get("usage", {})
            check(usage.get("input") == 30 and usage.get("output") == 5 and
                  usage.get("totalTokens") == 35, f"manual compact usage {usage!r}")
            check("cost" in usage, f"manual compact usage cost missing {usage!r}")
            details = data.get("details", {})
            check(isinstance(details.get("readFiles"), list) and
                  isinstance(details.get("modifiedFiles"), list),
                  f"manual compact details {details!r}")
        starts = [e for e in compact_records if e.get("type") == "compaction_start"]
        ends = [e for e in compact_records if e.get("type") == "compaction_end"]
        check(any(e.get("reason") == "manual" for e in starts),
              f"manual compaction_start reason: {starts!r}")
        check(any(e.get("reason") == "manual" and e.get("willRetry") is False and
                  "LLM SUMMARY" in e.get("result", {}).get("summary", "")
                  for e in ends), f"manual compaction_end: {ends!r}")
        new_summaries = server.httpd.compact_summary_requests - before_summaries
        check(new_summaries == 1, f"manual compact LLM calls {new_summaries}")
        if server.httpd.compact_summary_prompts:
            prompt = server.httpd.compact_summary_prompts[-1]
            check("<conversation>" in prompt and "[User]: first message" in prompt,
                  f"compaction prompt conversation: {prompt[:400]!r}")
            check("Additional focus: focus on code changes" in prompt,
                  "compaction prompt custom instructions")
            check("<previous-summary>" not in prompt, "no previous-summary on first compaction")
        if server.httpd.compact_summary_systems:
            check(server.httpd.compact_summary_systems[-1].startswith(
                "You are a context summarization assistant"), "summarization system prompt")
        if server.httpd.compact_summary_tools:
            check(server.httpd.compact_summary_tools[-1] is False,
                  f"summarization should not send tools: {server.httpd.compact_summary_tools[-1]!r}")
        rpc.send({"id": "lc4", "type": "get_entries"})
        entries_response, _ = rpc.wait_response("lc4")
        entries = entries_response.get("data", {}).get("entries", [])
        compactions = [e for e in entries if e.get("type") == "compaction"]
        check(len(compactions) >= 1, f"persisted compaction entries {len(compactions)}")
        if compactions:
            entry = compactions[-1]
            check("usage" in entry and entry.get("usage", {}).get("totalTokens") == 35,
                  f"persisted compaction usage {entry.get('usage')!r}")
            check("details" in entry and "readFiles" in entry.get("details", {}),
                  f"persisted compaction details {entry.get('details')!r}")
        prompt_and_collect(rpc, "lc5", "third message")
        before_summaries = server.httpd.compact_summary_requests
        rpc.send({"id": "lc6", "type": "compact"})
        response2 = None
        deadline = time.time() + 10
        while time.time() < deadline:
            rec = rpc.next_record(6.0)
            if rec.get("type") == "response" and rec.get("id") == "lc6":
                response2 = rec
                break
        check(response2 is not None and response2.get("success") is True,
              f"second manual compact response {response2!r}")
        if server.httpd.compact_summary_prompts:
            last_prompt = server.httpd.compact_summary_prompts[-1]
            check("<previous-summary>" in last_prompt and
                  "NEW conversation messages to incorporate" in last_prompt,
                  f"second compaction update prompt {last_prompt[:400]!r}")
    finally:
        rpc.close()

    temp2 = tempfile.mkdtemp(prefix="pi-cpp-rpc-overflow-")
    agent2 = os.path.join(temp2, "agent")
    work2 = os.path.join(temp2, "work")
    os.makedirs(agent2)
    os.makedirs(work2)
    write_config(agent2, server.port, context_window=100,
                 compaction={"enabled": True, "reserveTokens": 20, "keepRecentTokens": 1})
    models_path = os.path.join(agent2, "models.json")
    models = json.load(open(models_path, encoding="utf-8"))
    models["providers"]["mock"]["baseUrl"] = f"http://127.0.0.1:{server.port}/compacttest/v1"
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    server.httpd.compact_overflow_pending = False
    server.httpd.compact_overflow_ready = False
    before_overflow = server.httpd.compact_overflow_requests
    before_summaries = server.httpd.compact_summary_requests
    rpc2 = RpcProc(binary, agent2, work2, no_session=False)
    try:
        events = prompt_and_collect(rpc2, "ov1", "OVERFLOW_TRIGGER")
        types = [e.get("type") for e in events]
        check("compaction_start" in types and "compaction_end" in types,
              f"overflow compaction events missing: {types}")
        starts = [e for e in events if e.get("type") == "compaction_start"]
        ends = [e for e in events if e.get("type") == "compaction_end"]
        check(any(e.get("reason") == "overflow" for e in starts),
              f"overflow compaction_start reason: {starts!r}")
        overflow_ends = [e for e in ends if e.get("reason") == "overflow"]
        check(len(overflow_ends) == 1, f"overflow compaction_end count {len(overflow_ends)}")
        if overflow_ends:
            end = overflow_ends[0]
            check(end.get("willRetry") is True and end.get("aborted") is False,
                  f"overflow compaction_end flags {end!r}")
            check("LLM SUMMARY" in end.get("result", {}).get("summary", ""),
                  f"overflow compaction summary {end!r}")
        assistant_texts = []
        for e in events:
            if e.get("type") == "message_end":
                msg = e.get("message", {})
                if msg.get("role") == "assistant":
                    assistant_texts.append(content_text(msg.get("content")))
        check(any("overflow recovered" in t for t in assistant_texts),
              f"overflow retry assistant response {assistant_texts!r}")
        check(server.httpd.compact_overflow_requests - before_overflow == 1,
              f"overflow trigger request count {server.httpd.compact_overflow_requests - before_overflow}")
        check(server.httpd.compact_summary_requests - before_summaries == 1,
              f"overflow summary request count {server.httpd.compact_summary_requests - before_summaries}")
        rpc2.send({"id": "ov2", "type": "get_entries"})
        entries_response, _ = rpc2.wait_response("ov2")
        entries = entries_response.get("data", {}).get("entries", [])
        edit_indices = [i for i, e in enumerate(entries) if e.get("type") == "context_edit"]
        compaction_indices = [i for i, e in enumerate(entries) if e.get("type") == "compaction"]
        check(len(edit_indices) >= 1 and len(compaction_indices) >= 1,
              "overflow persisted omission edit and compaction")
        if edit_indices and compaction_indices:
            check(edit_indices[-1] < compaction_indices[-1],
                  f"omission edit before compaction: edits={edit_indices}, compactions={compaction_indices}")
            edit = entries[edit_indices[-1]]
            target_id = edit.get("targetId")
            target = next((e for e in entries if e.get("id") == target_id), None)
            check(target is not None and target.get("type") == "message" and
                  target.get("message", {}).get("role") == "assistant",
                  f"context_edit targets assistant message {target!r}")
        rpc2.send({"id": "ov3", "type": "get_messages"})
        messages_response, _ = rpc2.wait_response("ov3")
        messages = messages_response.get("data", {}).get("messages", [])
        check(any("LLM SUMMARY" in content_text(m.get("content"))
                  for m in messages if m.get("role") == "user"),
              f"overflow context contains compaction summary {messages!r}")
    finally:
        rpc2.close()
        shutil.rmtree(temp, ignore_errors=True)
        shutil.rmtree(temp2, ignore_errors=True)


def test_tool_filters_and_validation(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-tools-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    def write_settings(settings: dict[str, Any]) -> None:
        with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
            json.dump(settings, handle)

    def tool_names_for_prompt(rpc: RpcProc, tag: str) -> set[str]:
        prompt_and_collect(rpc, "tf-" + tag, tag)
        deadline = time.time() + 5
        while time.time() < deadline:
            for body in reversed(server.request_bodies):
                messages = body.get("messages", [])
                if not isinstance(messages, list):
                    continue
                user_text = ""
                for message in reversed(messages):
                    if isinstance(message, dict) and message.get("role") == "user":
                        user_text = content_text(message.get("content"))
                        break
                if tag in user_text:
                    names = set()
                    for tool in body.get("tools", []) or []:
                        if isinstance(tool, dict):
                            fn = tool.get("function", {})
                            if isinstance(fn, dict) and fn.get("name"):
                                names.add(fn["name"])
                            elif tool.get("name"):
                                names.add(tool["name"])
                    return names
            time.sleep(0.05)
        raise AssertionError(f"no captured request for prompt {tag}")

    try:
        write_settings({"defaultProvider": "mock", "defaultModel": "mock-model"})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            names = tool_names_for_prompt(rpc, "FILTER_DEFAULT")
            check(names == {"read", "bash", "edit", "write"},
                  f"default builtin tools {names}")
        finally:
            rpc.close()

        # Schema validation failure is returned to the model as a tool error.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            events = prompt_and_collect(rpc, "tv1", "TOOLBADARGS")
            assistant_ends = [e for e in events if e.get("type") == "message_end" and
                              e.get("message", {}).get("role") == "assistant"]
            check(len(assistant_ends) >= 2, "validation flow has two assistant turns")
            if assistant_ends:
                final = assistant_ends[-1].get("message", {})
                check(content_text(final.get("content")).strip() == "validated",
                      f"validated final text: {final!r}")
        finally:
            rpc.close()

        # CLI allowlist replaces the whole selection.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--tools", "read,grep"])
        try:
            names = tool_names_for_prompt(rpc, "FILTER_ALLOW")
            check(names == {"read", "grep"}, f"--tools allowlist {names}")
        finally:
            rpc.close()

        # Modifier list starts from resolved defaults.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--tools", "+ls,-edit"])
        try:
            names = tool_names_for_prompt(rpc, "FILTER_MOD")
            check(names == {"read", "bash", "write", "ls"},
                  f"--tools modifiers {names}")
        finally:
            rpc.close()

        # Exclude patterns apply after allowlist.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--tools", "read,grep,find,ls",
                                  "--exclude-tools", "g*,find"])
        try:
            names = tool_names_for_prompt(rpc, "FILTER_EXCLUDE")
            check(names == {"read", "ls"}, f"--exclude-tools patterns {names}")
        finally:
            rpc.close()

        # --no-builtin-tools and --no-tools.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-builtin-tools"])
        try:
            names = tool_names_for_prompt(rpc, "FILTER_NOBUILTIN")
            check(names == set(), f"--no-builtin-tools {names}")
        finally:
            rpc.close()
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-tools"])
        try:
            names = tool_names_for_prompt(rpc, "FILTER_NONE")
            check(names == set(), f"--no-tools {names}")
        finally:
            rpc.close()

        # Mixed --tools entries are rejected before RPC starts.
        proc = subprocess.run(
            [binary, "--mode", "rpc", "--agent-dir", agent_dir, "--no-session",
             "--tools", "+read,grep"],
            cwd=work_dir, input=b"", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=5, check=False,
        )
        check(proc.returncode == 2 and b"Invalid --tools" in proc.stderr,
              f"mixed --tools error rc={proc.returncode} stderr={proc.stderr!r}")

        # settings defaultTools plain list and modifiers.
        write_settings({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultTools": ["read", "ls"],
        })
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            names = tool_names_for_prompt(rpc, "FILTER_SETTINGS")
            check(names == {"read", "ls"}, f"settings defaultTools {names}")
        finally:
            rpc.close()
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--tools", "+write,-read"])
        try:
            names = tool_names_for_prompt(rpc, "FILTER_SETTINGS_MOD")
            check(names == {"ls", "write"}, f"settings defaultTools modifiers {names}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_auto_retry(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-retry-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)

    def write_retry_config(retry: dict[str, Any]) -> None:
        models = {
            "providers": {
                "mock": {
                    "name": "Mock",
                    "baseUrl": f"http://127.0.0.1:{server.port}/retry/v1",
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
        with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
            json.dump(models, handle)
        with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
            json.dump({"mock": {"type": "api_key", "key": "test-key"}}, handle)
        with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
            json.dump({
                "defaultProvider": "mock",
                "defaultModel": "mock-model",
                "retry": retry,
            }, handle)

    try:
        # Success after two retries.
        write_retry_config({"enabled": True, "maxRetries": 3, "baseDelayMs": 10, "maxAgentDelayMs": 100})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            events = prompt_and_collect(rpc, "r1", "RETRY_OK")
            starts = [e for e in events if e.get("type") == "auto_retry_start"]
            ends = [e for e in events if e.get("type") == "auto_retry_end"]
            agent_ends = [e for e in events if e.get("type") == "agent_end"]
            check(len(starts) == 2, f"retry ok auto_retry_start count 2, got {len(starts)}")
            if len(starts) == 2:
                check(starts[0].get("attempt") == 1 and starts[1].get("attempt") == 2,
                      f"retry attempts {starts!r}")
                check(starts[0].get("maxAttempts") == 3, f"retry maxAttempts {starts[0]!r}")
                check(starts[0].get("delayMs") == 10 and starts[1].get("delayMs") == 20,
                      f"retry delay backoff {starts!r}")
                check("503 overloaded" in starts[0].get("errorMessage", ""),
                      f"retry errorMessage {starts[0]!r}")
            check(len(ends) == 1, f"retry ok auto_retry_end count 1, got {len(ends)}")
            if ends:
                check(ends[0].get("success") is True and ends[0].get("attempt") == 2,
                      f"retry end success attempt 2: {ends[0]!r}")
                check("finalError" not in ends[0], f"retry success no finalError: {ends[0]!r}")
            check(len(agent_ends) == 3, f"retry ok agent_end count 3, got {len(agent_ends)}")
            check([e.get("willRetry") for e in agent_ends] == [True, True, False],
                  f"retry ok willRetry flags {[e.get('willRetry') for e in agent_ends]!r}")
            check(events[-1].get("type") == "agent_settled" and
                  events[-1].get("aborted") is False, f"retry ok settled {events[-1]!r}")
            r = response_for(rpc, {"id": "r1m", "type": "get_messages"})
            msgs = r.get("data", {}).get("messages", [])
            check(len(msgs) == 3, f"retry ok get_messages count 3, got {len(msgs)}")
            if msgs:
                check(content_text(msgs[-1].get("content")) == "retry ok",
                      f"retry ok final content {msgs[-1]!r}")
            check(server.httpd.retry_calls.get("RETRY_OK") == 3,
                  f"retry ok server calls {server.httpd.retry_calls.get('RETRY_OK')!r}")
        finally:
            rpc.close()

        # Exhaust retries.
        write_retry_config({"enabled": True, "maxRetries": 2, "baseDelayMs": 5, "maxAgentDelayMs": 100})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            events = prompt_and_collect(rpc, "r2", "RETRY_EXHAUST")
            starts = [e for e in events if e.get("type") == "auto_retry_start"]
            ends = [e for e in events if e.get("type") == "auto_retry_end"]
            agent_ends = [e for e in events if e.get("type") == "agent_end"]
            check(len(starts) == 2, f"retry exhaust starts 2, got {len(starts)}")
            check(len(ends) == 1 and ends[0].get("success") is False and
                  ends[0].get("attempt") == 2 and "503 overloaded" in ends[0].get("finalError", ""),
                  f"retry exhaust end {ends!r}")
            check([e.get("willRetry") for e in agent_ends] == [True, True, False],
                  f"retry exhaust willRetry {[e.get('willRetry') for e in agent_ends]!r}")
            check(server.httpd.retry_calls.get("RETRY_EXHAUST") == 3,
                  f"retry exhaust server calls {server.httpd.retry_calls.get('RETRY_EXHAUST')!r}")
            check(events[-1].get("aborted") is False, f"retry exhaust settled {events[-1]!r}")
        finally:
            rpc.close()

        # Non-retryable error.
        write_retry_config({"enabled": True, "maxRetries": 3, "baseDelayMs": 5, "maxAgentDelayMs": 100})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            events = prompt_and_collect(rpc, "r3", "RETRY_NONRETRY")
            check(not any(e.get("type") in ("auto_retry_start", "auto_retry_end") for e in events),
                  f"nonretry no retry events: {[e.get('type') for e in events]}")
            agent_ends = [e for e in events if e.get("type") == "agent_end"]
            check(len(agent_ends) == 1 and agent_ends[0].get("willRetry") is False,
                  f"nonretry willRetry false {agent_ends!r}")
            check(server.httpd.retry_calls.get("RETRY_NONRETRY") == 1,
                  f"nonretry server calls {server.httpd.retry_calls.get('RETRY_NONRETRY')!r}")
        finally:
            rpc.close()

        # abort_retry during backoff.
        write_retry_config({"enabled": True, "maxRetries": 3, "baseDelayMs": 5000, "maxAgentDelayMs": 5000})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            rpc.send({"id": "r4", "type": "prompt", "message": "RETRY_ABORT"})
            response, _ = rpc.wait_response("r4")
            check(response.get("success") is True, "abort_retry prompt accepted")
            saw_start = False
            saw_abort_response = False
            end_event = None
            settled = None
            deadline = time.time() + 5
            while time.time() < deadline:
                record = rpc.next_record(3.0)
                if record.get("type") == "auto_retry_start" and not saw_start:
                    saw_start = True
                    check(record.get("attempt") == 1, f"abort_retry attempt 1 {record!r}")
                    rpc.send({"id": "r4a", "type": "abort_retry"})
                elif record.get("type") == "response" and record.get("id") == "r4a":
                    check(record.get("success") is True, f"abort_retry response {record!r}")
                    saw_abort_response = True
                elif record.get("type") == "auto_retry_end":
                    end_event = record
                elif record.get("type") == "agent_settled":
                    settled = record
                    break
            check(saw_start, "abort_retry saw auto_retry_start")
            check(saw_abort_response, "abort_retry saw response")
            check(end_event is not None and end_event.get("success") is False and
                  end_event.get("attempt") == 1 and
                  end_event.get("finalError") == "Retry cancelled",
                  f"abort_retry end event {end_event!r}")
            check(settled is not None and settled.get("aborted") is False,
                  f"abort_retry settled {settled!r}")
            check(server.httpd.retry_calls.get("RETRY_ABORT") == 1,
                  f"abort_retry server calls {server.httpd.retry_calls.get('RETRY_ABORT')!r}")
        finally:
            rpc.close()

        # set_auto_retry false disables retry.
        write_retry_config({"enabled": True, "maxRetries": 3, "baseDelayMs": 5, "maxAgentDelayMs": 100})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            r = response_for(rpc, {"id": "r5a", "type": "set_auto_retry", "enabled": False})
            check(r.get("success") is True, f"set_auto_retry false {r!r}")
            events = prompt_and_collect(rpc, "r5", "RETRY_DISABLED")
            check(not any(e.get("type") in ("auto_retry_start", "auto_retry_end") for e in events),
                  "disabled no retry events")
            agent_ends = [e for e in events if e.get("type") == "agent_end"]
            check(len(agent_ends) == 1 and agent_ends[0].get("willRetry") is False,
                  f"disabled willRetry false {agent_ends!r}")
            check(server.httpd.retry_calls.get("RETRY_DISABLED") == 1,
                  f"disabled server calls {server.httpd.retry_calls.get('RETRY_DISABLED')!r}")
        finally:
            rpc.close()

        # Session persistence: failed attempt is omitted via context_edit, raw history retained.
        write_retry_config({"enabled": True, "maxRetries": 2, "baseDelayMs": 5, "maxAgentDelayMs": 100})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
        try:
            events = prompt_and_collect(rpc, "r6", "RETRY_CONTEXT")
            r = response_for(rpc, {"id": "r6s", "type": "get_state"})
            session_path = r.get("data", {}).get("sessionFile")
            check(isinstance(session_path, str) and os.path.exists(session_path),
                  f"retry session file {session_path!r}")
            entries = []
            if session_path and os.path.exists(session_path):
                with open(session_path, "r", encoding="utf-8") as handle:
                    entries = [json.loads(line) for line in handle if line.strip()]
            header = entries[0] if entries else {}
            check(header.get("type") == "session" and header.get("version") == 3,
                  f"retry session header {header!r}")
            message_entries = [e for e in entries if e.get("type") == "message"]
            assistant_entries = [
                e for e in message_entries
                if e.get("message", {}).get("role") == "assistant"
            ]
            edits = [e for e in entries if e.get("type") == "context_edit"]
            check(len(assistant_entries) == 3, f"retry context assistant entries 3, got {len(assistant_entries)}")
            check(len(edits) == 2, f"retry context context_edit entries 2, got {len(edits)}")
            if len(assistant_entries) == 3 and len(edits) == 2:
                failed_ids = [e.get("id") for e in assistant_entries[:2]]
                edit_targets = [e.get("targetId") for e in edits]
                check(edit_targets == failed_ids,
                      f"context_edit targets {edit_targets!r} != failed {failed_ids!r}")
                check(all(e.get("replacement") is None for e in edits),
                      f"context_edit replacement null {edits!r}")
            r = response_for(rpc, {"id": "r6m", "type": "get_messages"})
            msgs = r.get("data", {}).get("messages", [])
            check(len(msgs) == 3, f"retry context get_messages 3, got {len(msgs)}")
            if msgs:
                check(content_text(msgs[-1].get("content")) == "retry ok",
                      f"retry context final message {msgs[-1]!r}")
            ctx_bodies = [
                b for b in server.request_bodies
                if b.get("messages") and
                "RETRY_CONTEXT" in content_text(b["messages"][-1].get("content"))
            ]
            check(len(ctx_bodies) >= 3, f"retry context request count {len(ctx_bodies)}")
            if len(ctx_bodies) >= 3:
                roles = [m.get("role") for m in ctx_bodies[-1].get("messages", [])]
                check(roles == ["system", "user"],
                      f"retry context final request roles {roles!r}")
        finally:
            rpc.close()

        # One-shot JSON mode retry events.
        write_retry_config({"enabled": True, "maxRetries": 2, "baseDelayMs": 5, "maxAgentDelayMs": 100})
        proc = subprocess.run(
            [binary, "--no-session", "--mode", "json", "--agent-dir", agent_dir,
             "-p", "RETRY_ONE"],
            cwd=work_dir,
            capture_output=True,
            text=True,
            timeout=15,
        )
        check(proc.returncode == 0, f"retry json one-shot rc {proc.returncode}: {proc.stderr!r}")
        records = [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]
        types = [r.get("type") for r in records]
        check(records and records[0].get("type") == "session", f"retry json header {records[:1]!r}")
        check(types.count("auto_retry_start") == 2, f"retry json starts {types!r}")
        check(types.count("auto_retry_end") == 1, f"retry json ends {types!r}")
        end_rec = next((r for r in records if r.get("type") == "auto_retry_end"), {})
        check(end_rec.get("success") is True and end_rec.get("attempt") == 2,
              f"retry json end {end_rec!r}")
        agent_ends = [r for r in records if r.get("type") == "agent_end"]
        check([r.get("willRetry") for r in agent_ends] == [True, True, False],
              f"retry json willRetry {[r.get('willRetry') for r in agent_ends]!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_project_settings_and_worktree(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-projsettings-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(os.path.join(work_dir, ".pi-cpp"))
    write_config(agent_dir, server.port)
    # User settings establish a base tool list and steering mode.
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultTools": ["read", "bash"],
            "steeringMode": "all",
        }, handle)
    session_dir = os.path.join(temp, "project-sessions")
    project_settings = {
        "defaultProvider": "mock",
        "defaultModel": "mock-model",
        "defaultTools": ["+edit"],
        "steeringMode": "one-at-a-time",
        "defaultProjectTrust": "always",
        "sessionDir": session_dir,
        "compaction": {"reserveTokens": 4096},
    }
    with open(os.path.join(work_dir, ".pi-cpp", "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(project_settings, handle)
    with open(os.path.join(work_dir, ".pi-cpp", "SYSTEM.md"), "w", encoding="utf-8") as handle:
        handle.write("PROJECT SETTINGS SYSTEM PROMPT\n")

    common_args = ["--no-plugins", "--no-mcp", "--no-skills", "--no-prompt-templates"]
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False, extra_args=common_args)
    try:
        state = response_for(rpc, {"id": "ps0", "type": "get_state"})
        state_data = state.get("data", {})
        check(state_data.get("steeringMode") == "all",
              f"untrusted steeringMode {state_data.get('steeringMode')!r}")
        session_file = state_data.get("sessionFile", "")
        check(session_file.startswith(session_dir + os.sep),
              f"project sessionDir applied before trust: {session_file!r}")

        with server.httpd.request_lock:
            before_count = len(server.httpd.request_bodies)
        events = prompt_and_collect(rpc, "ps1", "CTXPROBE")
        system_messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_start" and
            e.get("message", {}).get("role") == "system"
        ]
        check(len(system_messages) == 1, "untrusted system message present")
        if system_messages:
            preamble = system_messages[0].get("sections", {}).get("preamble", "")
            check("PROJECT SETTINGS SYSTEM PROMPT" not in preamble,
                  f"untrusted project SYSTEM.md ignored: {preamble!r}")
        with server.httpd.request_lock:
            bodies = list(server.httpd.request_bodies[before_count:])
        chat_body = next((b for b in reversed(bodies) if "/chat/completions" in b.get("__path__", "")), None)
        # Fallback: inspect last captured body's tools.
        raw_bodies = [b for b in bodies if isinstance(b, dict)]
        tools = []
        for body in reversed(raw_bodies):
            if isinstance(body.get("tools"), list):
                tools = [t.get("function", {}).get("name") for t in body["tools"]]
                break
        check(set(tools) == {"read", "bash"}, f"untrusted tools {tools!r}")
    finally:
        rpc.close()

    rpc_trusted = RpcProc(binary, agent_dir, work_dir,
                         extra_args=common_args + ["--approve", "--no-session"])
    try:
        state = response_for(rpc_trusted, {"id": "ps2", "type": "get_state"})
        state_data = state.get("data", {})
        check(state_data.get("steeringMode") == "one-at-a-time",
              f"trusted steeringMode {state_data.get('steeringMode')!r}")
        with server.httpd.request_lock:
            before_count = len(server.httpd.request_bodies)
        events = prompt_and_collect(rpc_trusted, "ps3", "CTXPROBE")
        system_messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_start" and
            e.get("message", {}).get("role") == "system"
        ]
        if system_messages:
            preamble = system_messages[0].get("sections", {}).get("preamble", "")
            check(preamble.strip() == "PROJECT SETTINGS SYSTEM PROMPT",
                  f"trusted project SYSTEM.md loaded: {preamble!r}")
        with server.httpd.request_lock:
            bodies = list(server.httpd.request_bodies[before_count:])
        tools = []
        for body in reversed(bodies):
            if isinstance(body.get("tools"), list):
                tools = [t.get("function", {}).get("name") for t in body["tools"]]
                break
        check(set(tools) == {"read", "bash", "edit"},
              f"trusted project defaultTools modifier applied: {tools!r}")
    finally:
        rpc_trusted.close()

    # Worktree shadowed context file fallback.
    main_repo = os.path.join(temp, "repo")
    wt_dir = os.path.join(main_repo, "wt")
    wt_git_dir = os.path.join(main_repo, ".git", "worktrees", "wt")
    os.makedirs(wt_dir)
    os.makedirs(wt_git_dir)
    with open(os.path.join(main_repo, ".git", "HEAD"), "w", encoding="utf-8") as handle:
        handle.write("ref: refs/heads/main\n")
    with open(os.path.join(main_repo, "AGENTS.md"), "w", encoding="utf-8") as handle:
        handle.write("MAIN REPO CONTEXT\n")
    with open(os.path.join(wt_git_dir, "HEAD"), "w", encoding="utf-8") as handle:
        handle.write("ref: refs/heads/wt\n")
    with open(os.path.join(wt_git_dir, "commondir"), "w", encoding="utf-8") as handle:
        handle.write("../..\n")
    with open(os.path.join(wt_dir, ".git"), "w", encoding="utf-8") as handle:
        handle.write(f"gitdir: {wt_git_dir}\n")
    with open(os.path.join(wt_dir, "AGENTS.md"), "w", encoding="utf-8") as handle:
        handle.write("WORKTREE OWN CONTEXT\n")

    rpc_wt = RpcProc(binary, agent_dir, wt_dir, no_session=True,
                     extra_args=common_args)
    try:
        events = prompt_and_collect(rpc_wt, "wt1", "CTXPROBE")
        system_messages = [
            e.get("message", {}) for e in events
            if e.get("type") == "message_start" and
            e.get("message", {}).get("role") == "system"
        ]
        check(len(system_messages) == 1, "worktree system message present")
        if system_messages:
            context = system_messages[0].get("sections", {}).get("project_context", "")
            check("WORKTREE OWN CONTEXT" in context, f"worktree context missing: {context!r}")
            check("MAIN REPO CONTEXT" not in context,
                  f"shadowed main repo context duplicated: {context!r}")
    finally:
        rpc_wt.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_settings_extended_update_and_bash_path(
        binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-settings-ext-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    shell_marker = os.path.join(temp, "legacy-shell.txt")
    wrapper = os.path.join(temp, "wrapper.sh")
    with open(wrapper, "w", encoding="utf-8") as handle:
        handle.write(f"#!/bin/sh\necho legacy >> {shell_marker}\nexec /bin/bash \"$@\"\n")
    os.chmod(wrapper, 0o755)
    settings = {
        "defaultProvider": "mock",
        "defaultModel": "mock-model",
        "bash": {"path": wrapper},
        "themes": ["/themes/a", "-/themes/b", "!*.dark"],
    }
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(settings, handle)
    with open(os.path.join(agent_dir, "keybindings.json"), "w", encoding="utf-8") as handle:
        json.dump({"submit": "enter", "cancel": "escape"}, handle)

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
    try:
        r = response_for(rpc, {"id": "se0", "type": "update_settings", "patch": {}})
        check(r.get("success") is True, f"settings snapshot {r!r}")
        data = r.get("data", {})
        check(data.get("shellPath") == wrapper, f"bash.path mapped to shellPath {data!r}")
        check(data.get("codemode", {}).get("timeoutMs") == 30000,
              f"codemode timeout summary {data.get('codemode')!r}")
        check(data.get("codemode", {}).get("memoryLimitMb") == 256,
              f"codemode memory summary {data.get('codemode')!r}")
        check(data.get("keybindingCount") == 2,
              f"keybinding count summary {data.get('keybindingCount')!r}")
        check(data.get("themes") == ["/themes/a"], f"themes summary {data.get('themes')!r}")
        check(data.get("themeExcludePaths") == ["/themes/b"],
              f"themeExcludePaths {data.get('themeExcludePaths')!r}")
        check(data.get("themeExcludePatterns") == ["*.dark"],
              f"themeExcludePatterns {data.get('themeExcludePatterns')!r}")
        check("retry" in data and "provider" in data["retry"],
              f"retry summary missing {data.get('retry')!r}")
        check(data.get("images", {}).get("autoResize") is True,
              f"images summary {data.get('images')!r}")

        r = response_for(rpc, {"id": "se-bash", "type": "bash",
                               "command": "echo legacy-shell-ok"})
        check(r.get("success") is True, f"legacy bash path command {r!r}")
        check("legacy-shell-ok" in r.get("data", {}).get("output", ""),
              f"legacy bash output {r.get('data')!r}")
        check(os.path.exists(shell_marker), "legacy bash.path wrapper used")

        patch = {
            "shellPath": wrapper,
            "shellCommandPrefix": "export EXT_PREFIX=updated",
            "httpProxy": "http://127.0.0.1:9999",
            "httpIdleTimeoutMs": 45000,
            "websocketConnectTimeoutMs": 12000,
            "codemode": {"mode": "only", "inlineBudget": 2048,
                         "timeoutMs": 45000, "memoryLimitMb": 512},
            "compaction": {
                "enabled": False, "reserveTokens": 12345, "keepRecentTokens": 678,
                "modelOverrides": {"mock/mock-model": {"reserveTokens": 7777}},
            },
            "branchSummary": {"reserveTokens": 2048, "skipPrompt": True},
            "retry": {
                "enabled": False, "maxRetries": 4, "baseDelayMs": 750,
                "maxAgentDelayMs": 90000,
                "provider": {"timeoutMs": 47000, "maxRetries": 3,
                             "maxRetryDelayMs": 22000},
            },
            "images": {"autoResize": False, "blockImages": True},
            "terminal": {"showImages": False, "imageWidthCells": 80},
            "themes": ["/themes/x", "-/themes/y", "!*.light"],
        }
        r = response_for(rpc, {"id": "se1", "type": "update_settings", "patch": patch})
        check(r.get("success") is True, f"update_settings extended {r!r}")
        data = r.get("data", {})
        check(data.get("shellCommandPrefix") == "export EXT_PREFIX=updated",
              f"shellCommandPrefix summary {data!r}")
        check(data.get("httpProxy") == "http://127.0.0.1:9999", f"httpProxy {data!r}")
        check(data.get("httpIdleTimeoutMs") == 45000, f"httpIdleTimeoutMs {data!r}")
        check(data.get("websocketConnectTimeoutMs") == 12000,
              f"websocketConnectTimeoutMs {data!r}")
        codemode = data.get("codemode", {})
        check(codemode.get("mode") == "only" and codemode.get("inlineBudget") == 2048 and
              codemode.get("timeoutMs") == 45000 and codemode.get("memoryLimitMb") == 512,
              f"codemode updated summary {codemode!r}")
        compaction = data.get("compaction", {})
        check(compaction.get("enabled") is False and
              compaction.get("reserveTokens") == 12345 and
              compaction.get("keepRecentTokens") == 678 and
              compaction.get("modelOverrides", {}).get("mock/mock-model", {}).get(
                  "reserveTokens") == 7777,
              f"compaction summary {compaction!r}")
        branch = data.get("branchSummary", {})
        check(branch.get("reserveTokens") == 2048 and branch.get("skipPrompt") is True,
              f"branchSummary summary {branch!r}")
        retry = data.get("retry", {})
        check(retry.get("enabled") is False and retry.get("maxRetries") == 4 and
              retry.get("baseDelayMs") == 750 and retry.get("maxAgentDelayMs") == 90000 and
              retry.get("provider", {}).get("timeoutMs") == 47000 and
              retry.get("provider", {}).get("maxRetries") == 3 and
              retry.get("provider", {}).get("maxRetryDelayMs") == 22000,
              f"retry summary {retry!r}")
        images = data.get("images", {})
        check(images.get("autoResize") is False and images.get("blockImages") is True,
              f"images updated {images!r}")
        check(data.get("showImages") is False and data.get("imageWidthCells") == 80,
              f"terminal updated {data!r}")
        check(data.get("themes") == ["/themes/x"] and
              data.get("themeExcludePaths") == ["/themes/y"] and
              data.get("themeExcludePatterns") == ["*.light"],
              f"themes updated {data!r}")

        with open(os.path.join(agent_dir, "settings.json"), "r", encoding="utf-8") as handle:
            persisted = json.load(handle)
        check(persisted.get("codemode", {}).get("timeoutMs") == 45000,
              f"persisted codemode {persisted!r}")
        check(persisted.get("retry", {}).get("provider", {}).get("maxRetries") == 3,
              f"persisted retry {persisted!r}")
        check(persisted.get("bash", {}).get("path") == wrapper,
              f"persisted legacy bash preserved {persisted!r}")

        bad = response_for(rpc, {
            "id": "se2", "type": "update_settings",
            "patch": {"codemode": {"timeoutMs": 50}},
        })
        check(bad.get("success") is False and
              "codemode.timeoutMs" in bad.get("error", ""), f"invalid update {bad!r}")
        snapshot = response_for(rpc, {"id": "se3", "type": "update_settings", "patch": {}})
        check(snapshot.get("data", {}).get("codemode", {}).get("timeoutMs") == 45000,
              f"invalid update did not mutate {snapshot!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_settings_themes_keybindings_builtins_and_session_cwd(
        binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-settings-reload-cwd-")
    agent_dir = os.path.join(temp, "agent")
    work1 = os.path.join(temp, "work1")
    work2 = os.path.join(temp, "work2")
    os.makedirs(agent_dir)
    os.makedirs(work1)
    os.makedirs(work2)
    write_config(agent_dir, server.port)

    theme_a = os.path.join(temp, "themes", "alpha")
    theme_b = os.path.join(temp, "themes", "beta")
    os.makedirs(theme_a)
    os.makedirs(theme_b)
    keybindings_path = os.path.join(agent_dir, "keybindings.json")
    with open(keybindings_path, "w", encoding="utf-8") as handle:
        json.dump({"app.interrupt": ["ctrl+i"], "custom.action": ["ctrl+x"]}, handle)

    settings = {
        "defaultProvider": "mock",
        "defaultModel": "mock-model",
        "defaultTools": ["read", "bash", "edit", "write", "+tool_search"],
        "themes": [theme_a, "-" + theme_b],
        "plugins": ["-builtin:tool-search", "-builtin:codemode"],
    }
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(settings, handle)

    def tool_names_from_body(body: dict[str, Any]) -> list[str]:
        names = []
        for tool in body.get("tools", []) or []:
            if not isinstance(tool, dict):
                continue
            fn = tool.get("function") if isinstance(tool.get("function"), dict) else {}
            name = fn.get("name") or tool.get("name")
            if isinstance(name, str):
                names.append(name)
        return names

    rpc_w2 = RpcProc(binary, agent_dir, work2, no_session=False)
    session_path = ""
    try:
        st = response_for(rpc_w2, {"id": "cwd-st", "type": "get_state"})
        session_path = st.get("data", {}).get("sessionFile", "")
        check(isinstance(session_path, str) and session_path and os.path.exists(session_path),
              f"cwd session file created {st!r}")
    finally:
        rpc_w2.close()
    with open(os.path.join(work2, "cwd_marker.txt"), "w", encoding="utf-8") as handle:
        handle.write("CWD_MARKER_W2\n")

    rpc = RpcProc(binary, agent_dir, work1, no_session=True)
    try:
        r = response_for(rpc, {"id": "cfg-s1", "type": "prompt", "message": "/settings"})
        data = r.get("data", {})
        check(r.get("success") is True and data.get("disposition") == "handled",
              f"settings summary response {r!r}")
        check(data.get("themes") == [theme_a], f"themes include {data.get('themes')!r}")
        check(data.get("themeExcludePaths") == [theme_b],
              f"themes exclude {data.get('themeExcludePaths')!r}")
        kb = data.get("keybindings", {})
        check(isinstance(kb, dict) and kb.get("app.interrupt") == ["ctrl+i"],
              f"keybindings loaded {kb!r}")
        check(data.get("keybindingDiagnostics") == [],
              f"keybindings diagnostics clean {data.get('keybindingDiagnostics')!r}")
        builtins = data.get("builtinExtensions", {})
        check(builtins.get("codemode") is False and builtins.get("tool-search") is False and
              builtins.get("mcp") is True, f"builtin toggles {builtins!r}")

        server.request_bodies.clear()
        prompt_and_collect(rpc, "cfg-p1", "CFG_TOOL_PROBE")
        body = server.request_bodies[-1]
        names = tool_names_from_body(body)
        check("tool_search" not in names, f"disabled tool-search builtin absent {names!r}")

        settings = {
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultTools": ["read", "bash", "edit", "write", "+tool_search"],
            "themes": [theme_b],
            "plugins": ["+builtin:tool-search", "-builtin:codemode"],
        }
        with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
            json.dump(settings, handle)
        with open(keybindings_path, "w", encoding="utf-8") as handle:
            handle.write("[]")

        r = response_for(rpc, {"id": "cfg-r1", "type": "reload"})
        check(r.get("success") is True, f"settings reload response {r!r}")
        r = response_for(rpc, {"id": "cfg-s2", "type": "prompt", "message": "/settings"})
        data = r.get("data", {})
        check(data.get("themes") == [theme_b] and data.get("themeExcludePaths") == [],
              f"reloaded themes {data.get('themes')!r} / {data.get('themeExcludePaths')!r}")
        builtins = data.get("builtinExtensions", {})
        check(builtins.get("tool-search") is True and builtins.get("codemode") is False,
              f"reloaded builtin toggles {builtins!r}")
        diagnostics = data.get("keybindingDiagnostics", [])
        check(isinstance(diagnostics, list) and
              any("Invalid keybindings file" in str(item) for item in diagnostics),
              f"invalid keybindings diagnostic {diagnostics!r}")
        check(data.get("keybindings") == {}, f"invalid keybindings ignored {data.get('keybindings')!r}")

        server.request_bodies.clear()
        prompt_and_collect(rpc, "cfg-p2", "CFG_TOOL_PROBE")
        body = server.request_bodies[-1]
        names = tool_names_from_body(body)
        check("tool_search" in names, f"enabled tool-search builtin restored {names!r}")

        r = response_for(rpc, {"id": "cwd-sw1", "type": "switch_session",
                                "sessionPath": session_path})
        check(r.get("success") is True, f"switch cwd session response {r!r}")
        server.request_bodies.clear()
        events = prompt_and_collect(rpc, "cwd-p1", "CWD_TOOL_PROBE")
        ends = tool_end_events(events)
        check(any("CWD_MARKER_W2" in content_text(item.get("result", {}).get("content"))
                  for item in ends), f"session cwd tool result {ends!r}")
        body = server.request_bodies[-1]
        dump = json.dumps(body)
        check("Current working directory: " + work2 in dump,
              f"session cwd system prompt {dump[:500]}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_ecosystem_cli(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-eco-")
    agent_dir = os.path.join(temp, "agent")
    work1 = os.path.join(temp, "work1")
    work2 = os.path.join(temp, "work2")
    os.makedirs(agent_dir)
    os.makedirs(work1)
    os.makedirs(work2)
    write_config(agent_dir, server.port)

    def run_eco(args: list[str], cwd: str = work1) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [binary] + args,
            cwd=cwd,
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=20,
        )

    def write_session(cwd: str, session_id: str, first_prompt: str, name: str,
                      input_tokens: int, output_tokens: int, cache_read: int,
                      cache_write: int, cost: float, assistant_date: str,
                      mtime: float) -> str:
        from pi_cpp_test_helpers import session_dir_for  # type: ignore
        raise AssertionError("unreachable")

    def encode_agent_dir(cwd: str) -> str:
        raw = cwd.lstrip("/")
        for ch in "/\\:":
            raw = raw.replace(ch, "-")
        return "--" + raw + "--"

    def make_session(cwd: str, session_id: str, first_prompt: str, name: str | None,
                     input_tokens: int, output_tokens: int, cache_read: int,
                     cache_write: int, cost: float, assistant_date: str,
                     mtime: float) -> str:
        directory = os.path.join(agent_dir, "sessions", encode_agent_dir(cwd))
        os.makedirs(directory, exist_ok=True)
        path = os.path.join(directory, "2026-01-01T00-00-00-000Z_" + session_id + ".jsonl")
        total = input_tokens + output_tokens
        import datetime
        assistant_ts = int(datetime.datetime.fromisoformat(
            assistant_date.replace("Z", "+00:00")).timestamp() * 1000)
        records = [
            {
                "type": "session",
                "version": 3,
                "id": session_id,
                "timestamp": "2026-01-01T00:00:00.000Z",
                "cwd": cwd,
            },
            {
                "type": "message",
                "id": "u1",
                "parentId": None,
                "timestamp": assistant_date.replace("T", "T"),
                "message": {
                    "role": "user",
                    "content": [{"type": "text", "text": first_prompt}],
                    "timestamp": 1767225600000,
                },
            },
            {
                "type": "message",
                "id": "a1",
                "parentId": "u1",
                "timestamp": assistant_date,
                "message": {
                    "role": "assistant",
                    "content": [{"type": "text", "text": "done"}],
                    "api": "openai-completions",
                    "provider": "mock",
                    "model": "mock-model",
                    "usage": {
                        "input": input_tokens,
                        "output": output_tokens,
                        "cacheRead": cache_read,
                        "cacheWrite": cache_write,
                        "totalTokens": total,
                        "cost": {
                            "input": cost,
                            "output": 0,
                            "cacheRead": 0,
                            "cacheWrite": 0,
                            "total": cost,
                        },
                    },
                    "stopReason": "stop",
                    "timestamp": assistant_ts,
                },
            },
        ]
        if name:
            records.append({
                "type": "session_info",
                "id": "si1",
                "parentId": "a1",
                "timestamp": assistant_date,
                "name": name,
            })
        with open(path, "w", encoding="utf-8") as handle:
            for rec in records:
                handle.write(json.dumps(rec, separators=(",", ":")) + "\n")
        os.utime(path, (mtime, mtime))
        return path

    now = time.time()
    path_s1 = make_session(work1, "eco-alpha-1111", "Fix alpha", "Alpha session",
                           100, 20, 10, 5, 0.0123, "2026-01-02T12:00:00.000Z",
                           now - 3600)
    path_s2 = make_session(work1, "eco-alpha-2222", "Second alpha", None,
                           50, 10, 0, 0, 0.0045, "2026-01-03T12:00:00.000Z",
                           now - 10 * 86400)
    path_s3 = make_session(work2, "eco-beta-3333", "Beta work", "Beta session",
                           300, 30, 0, 0, 0.05, "2026-01-04T12:00:00.000Z",
                           now - 20 * 86400)

    try:
        # sessions list
        r = run_eco(["sessions", "--agent-dir", agent_dir, "--cwd", work1, "--json"])
        check(r.returncode == 0, f"sessions list exit {r.returncode}: {r.stderr!r}")
        listed = json.loads(r.stdout)
        ids = [item.get("id") for item in listed]
        check(ids == ["eco-alpha-1111", "eco-alpha-2222"], f"sessions list ids {ids!r}")
        if listed:
            first = listed[0]
            check(first.get("name") == "Alpha session", f"sessions name {first!r}")
            check(first.get("firstPrompt") == "Fix alpha", f"sessions prompt {first!r}")
            check(first.get("messageCount") == 2, f"sessions messageCount {first!r}")
            check(abs(first.get("cost", 0) - 0.0123) < 1e-9, f"sessions cost {first!r}")
            check("modified" in first and first["modified"].endswith("Z"),
                  f"sessions modified {first!r}")

        r = run_eco(["sessions", "list", "--limit", "1", "--agent-dir", agent_dir,
                     "--cwd", work1, "--json"])
        listed = json.loads(r.stdout)
        check([item.get("id") for item in listed] == ["eco-alpha-1111"],
              f"sessions --limit {listed!r}")

        r = run_eco(["sessions", "--all", "--agent-dir", agent_dir, "--cwd", work1, "--json"])
        all_ids = [item.get("id") for item in json.loads(r.stdout)]
        check(all_ids == ["eco-alpha-1111", "eco-alpha-2222", "eco-beta-3333"],
              f"sessions --all ids {all_ids!r}")

        r = run_eco(["sessions", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and "Alpha session" in r.stdout and "eco-alph" in r.stdout,
              f"sessions text output {r.stdout!r}")

        # stats
        r = run_eco(["stats", "--agent-dir", agent_dir, "--cwd", work1, "--json"])
        check(r.returncode == 0, f"stats exit {r.returncode}: {r.stderr!r}")
        stats = json.loads(r.stdout)
        check(stats.get("scope") == "project", f"stats scope {stats!r}")
        check(stats.get("sessions") == 2 and stats.get("prompts") == 2 and
              stats.get("assistantTurns") == 2, f"stats counts {stats!r}")
        totals = stats.get("totals", {})
        check(totals.get("input") == 150 and totals.get("output") == 30 and
              totals.get("cacheRead") == 10 and totals.get("cacheWrite") == 5 and
              totals.get("totalTokens") == 180 and abs(totals.get("cost", 0) - 0.0168) < 1e-9,
              f"stats totals {totals!r}")
        by_model = stats.get("byModel", [])
        check(len(by_model) == 1 and by_model[0].get("provider") == "mock" and
              by_model[0].get("model") == "mock-model",
              f"stats byModel {by_model!r}")
        by_day = stats.get("byDay", [])
        check([d.get("date") for d in by_day] == ["2026-01-02", "2026-01-03"],
              f"stats byDay {by_day!r}")

        r = run_eco(["stats", "--all", "--agent-dir", agent_dir, "--cwd", work1, "--json"])
        stats_all = json.loads(r.stdout)
        check(stats_all.get("sessions") == 3 and stats_all["totals"]["input"] == 450 and
              stats_all["totals"]["totalTokens"] == 510 and
              abs(stats_all["totals"]["cost"] - 0.0668) < 1e-9,
              f"stats all {stats_all!r}")

        r = run_eco(["stats", "--since", "2d", "--agent-dir", agent_dir, "--cwd", work1, "--json"])
        stats_since = json.loads(r.stdout)
        check(stats_since.get("sessions") == 1 and stats_since["totals"]["input"] == 100,
              f"stats --since 2d {stats_since!r}")

        r = run_eco(["stats", "--since", "15d", "--all", "--agent-dir", agent_dir,
                     "--cwd", work1, "--json"])
        stats_since_all = json.loads(r.stdout)
        check(stats_since_all.get("sessions") == 2, f"stats all since 15d {stats_since_all!r}")

        r = run_eco(["stats", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and "Sessions: 2" in r.stdout and "By model:" in r.stdout and
              "By day:" in r.stdout, f"stats text {r.stdout!r}")

        # usage command (local aggregation)
        r = run_eco(["usage", "--all", "--agent-dir", agent_dir, "--cwd", work1, "--json"])
        check(r.returncode == 0, f"usage json exit {r.returncode}: {r.stderr!r}")
        usage_data = json.loads(r.stdout)
        check(usage_data.get("sessions") == 3 and
              usage_data.get("quotaAvailable") is False and
              any(p.get("provider") == "mock" for p in usage_data.get("byProvider", [])),
              f"usage json {usage_data!r}")
        r = run_eco(["usage", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and "By provider:" in r.stdout and
              "subscription quota" in r.stdout, f"usage text {r.stdout!r}")

        # export Markdown / JSONL
        md_path = os.path.join(temp, "export.md")
        r = run_eco(["--export", path_s1, md_path, "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0, f"export md exit {r.returncode}: {r.stderr!r}")
        md = open(md_path, encoding="utf-8").read()
        check("# Session eco-alpha-1111" in md and "## User" in md and "Fix alpha" in md and
              "## Assistant" in md and "done" in md, f"export md content {md!r}")

        jsonl_path = os.path.join(temp, "export.jsonl")
        r = run_eco(["--export", path_s1, jsonl_path, "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0, f"export jsonl exit {r.returncode}: {r.stderr!r}")
        exported_records = [json.loads(line) for line in open(jsonl_path, encoding="utf-8")]
        check(exported_records[0].get("type") == "session" and
              exported_records[0].get("id") == "eco-alpha-1111" and
              len(exported_records) == 4, f"export jsonl records {exported_records!r}")

        # doctor clean
        r = run_eco(["doctor", "--json", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0, f"doctor clean exit {r.returncode}: {r.stderr!r} / {r.stdout!r}")
        report = json.loads(r.stdout)
        check(report.get("problems") == 0, f"doctor problems {report!r}")
        check("test-key" not in r.stdout, "doctor must not print credential secrets")
        ids = {c.get("id") for c in report.get("checks", [])}
        check({"version", "platform", "credentials", "terminal"} <= ids,
              f"doctor checks {ids!r}")

        # mcp list --json (connects, reports state/tools/errors like upstream pi)
        mcp_list_path = os.path.join(agent_dir, "mcp.json")
        demo_script = os.path.join(agent_dir, "demo_mcp.py")
        with open(demo_script, "w", encoding="utf-8") as handle:
            handle.write(
                "import json, sys\n"
                "for raw in sys.stdin:\n"
                "    line = raw.strip()\n"
                "    if not line: continue\n"
                "    req = json.loads(line)\n"
                "    if 'id' not in req: continue\n"
                "    method = req.get('method')\n"
                "    if method == 'initialize':\n"
                "        result = {'protocolVersion': '2025-11-25', 'capabilities': {'tools': {}}, 'serverInfo': {'name': 'demo', 'version': '1.0'}}\n"
                "    elif method == 'tools/list':\n"
                "        result = {'tools': [{'name': 'echo', 'description': 'Echo', 'inputSchema': {'type': 'object'}}]}\n"
                "    else:\n"
                "        result = {}\n"
                "    sys.stdout.write(json.dumps({'jsonrpc': '2.0', 'id': req['id'], 'result': result}) + '\\n')\n"
                "    sys.stdout.flush()\n"
            )
        with open(mcp_list_path, "w", encoding="utf-8") as handle:
            json.dump({"mcpServers": {"demo": {"command": "python3", "args": [demo_script]}}},
                      handle)
        r = run_eco(["mcp", "list", "--agent-dir", agent_dir, "--json"])
        check(r.returncode == 0, f"mcp list json exit {r.returncode}: {r.stdout!r} {r.stderr!r}")
        mcp_list = json.loads(r.stdout)
        check(isinstance(mcp_list, dict) and isinstance(mcp_list.get("servers"), list) and
              isinstance(mcp_list.get("errors"), list),
              f"mcp list json shape {mcp_list!r}")
        demo_entry = next((item for item in mcp_list.get("servers", [])
                           if item.get("name") == "demo"), None)
        check(demo_entry is not None and
              demo_entry.get("scope") == "global" and
              demo_entry.get("source", "").endswith("mcp.json") and
              demo_entry.get("enabled") is True and
              demo_entry.get("exposure") == "codemode" and
              demo_entry.get("state") == "connected" and
              demo_entry.get("transport", "").startswith("python3 ") and
              "echo" in demo_entry.get("tools", []),
              f"mcp list json demo {demo_entry!r} / {mcp_list!r}")
        os.remove(mcp_list_path)

        # doctor invalid settings and missing MCP command
        project_pi_dir = os.path.join(work1, ".pi-cpp")
        os.makedirs(project_pi_dir, exist_ok=True)
        bad_settings = os.path.join(project_pi_dir, "settings.json")
        with open(bad_settings, "w", encoding="utf-8") as handle:
            handle.write("{bad json")
        mcp_path = os.path.join(agent_dir, "mcp.json")
        with open(mcp_path, "w", encoding="utf-8") as handle:
            json.dump({"mcpServers": {"missing": {"command": "no-such-mcp-command-xyz"}}}, handle)
        r = run_eco(["doctor", "--json", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 1, f"doctor problems exit {r.returncode}: {r.stdout!r}")
        report = json.loads(r.stdout)
        check(report.get("problems", 0) >= 2, f"doctor problem count {report!r}")
        statuses = {c.get("id"): c.get("status") for c in report.get("checks", [])}
        check(statuses.get("settings.json(project)") == "error",
              f"doctor bad settings status {statuses!r}")
        check(statuses.get("mcp[missing]") == "error", f"doctor mcp status {statuses!r}")
        os.remove(bad_settings)
        os.remove(mcp_path)

        # completion
        for shell, marker in (("bash", "_pi_cpp_completion"), ("zsh", "#compdef"),
                              ("fish", "complete -c pi-cpp"),
                              ("powershell", "Register-ArgumentCompleter")):
            r = run_eco(["completion", shell])
            check(r.returncode == 0 and marker in r.stdout,
                  f"completion {shell} exit {r.returncode} / {r.stdout[:120]!r}")
        r = run_eco(["completion", "bash", "--help"])
        check("Install examples:" in r.stdout, f"completion help {r.stdout!r}")
        r = run_eco(["completion", "unknown-shell"])
        check(r.returncode != 0, "completion unknown shell should fail")

        # sessions rm / prune
        r = run_eco(["sessions", "rm", "eco-alpha", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 1 and "ambiguous" in r.stderr.lower(),
              f"sessions rm ambiguous {r.returncode} / {r.stderr!r}")
        check(os.path.exists(path_s1) and os.path.exists(path_s2), "ambiguous rm deletes nothing")

        r = run_eco(["sessions", "rm", "eco-alpha-1111", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 1 and os.path.exists(path_s1),
              f"sessions rm non-tty without --yes {r.returncode} / {r.stderr!r}")

        r = run_eco(["sessions", "rm", "eco-alpha-1111", "--yes", "--agent-dir", agent_dir,
                     "--cwd", work1])
        check(r.returncode == 0 and not os.path.exists(path_s1),
              f"sessions rm prefix --yes {r.returncode} / {r.stderr!r}")

        r = run_eco(["sessions", "rm", path_s2, "--yes", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and not os.path.exists(path_s2),
              f"sessions rm path --yes {r.returncode} / {r.stderr!r}")

        old_path = make_session(work1, "eco-old-4444", "Old prompt", None,
                                1, 1, 0, 0, 0.0, "2020-01-01T00:00:00.000Z",
                                now - 60 * 86400)

        r = run_eco(["sessions", "prune", "--older-than", "30d", "--dry-run",
                     "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and "Would remove" in r.stdout and
              os.path.exists(old_path), f"sessions prune dry-run {r.returncode} / {r.stdout!r}")

        r = run_eco(["sessions", "prune", "--older-than", "30d",
                     "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 1 and os.path.exists(old_path),
              f"sessions prune missing --yes {r.returncode}")

        r = run_eco(["sessions", "prune", "--older-than", "30d", "--yes",
                     "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and "Freed" in r.stdout and not os.path.exists(old_path),
              f"sessions prune --yes {r.returncode} / {r.stdout!r} / {r.stderr!r}")

        check(os.path.exists(path_s3), "unrelated work2 session untouched")

        # share (local HTML), bug report, update commands
        share_path = os.path.join(temp, "shared-session.html")
        r = run_eco(["share", path_s3, "--output", share_path, "--agent-dir", agent_dir,
                     "--cwd", work2, "--json"])
        check(r.returncode == 0, f"share exit {r.returncode}: {r.stderr!r}")
        share_data = json.loads(r.stdout)
        check(share_data.get("path") == os.path.abspath(share_path) and
              share_data.get("sessionId") == "eco-beta-3333" and
              os.path.isfile(share_path) and
              "Beta work" in open(share_path, encoding="utf-8").read(),
              f"share output {share_data!r}")
        r = run_eco(["share", "missing-session-xyz", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 1 and "not found" in r.stderr,
              f"share missing session {r.returncode} / {r.stderr!r}")

        r = run_eco(["bug", "demo bug hint", "--json", "--agent-dir", agent_dir,
                     "--cwd", work1])
        check(r.returncode == 0, f"bug exit {r.returncode}: {r.stderr!r}")
        bug_report = json.loads(r.stdout)
        check(bug_report.get("schemaVersion") == 1 and
              bug_report.get("hint") == "demo bug hint" and
              "settings" in bug_report and "test-key" not in r.stdout,
              f"bug report {bug_report!r}")
        bug_path = os.path.join(temp, "bug-report.md")
        r = run_eco(["bug", "--output", bug_path, "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and os.path.isfile(bug_path) and
              "pi-cpp bug report" in open(bug_path, encoding="utf-8").read(),
              f"bug file {r.returncode} / {r.stdout!r} / {r.stderr!r}")

        update_env = dict(os.environ)
        update_env["PI_SELF_UPDATE_COMMAND"] = "echo UPDATE_RAN_{packageName}"
        r = subprocess.run([binary, "update", "self", "--dry-run"], cwd=work1,
                           capture_output=True, text=True, env=update_env, timeout=20)
        check(r.returncode == 0 and "UPDATE_RAN_pi-cpp" in r.stdout,
              f"update self dry-run {r.returncode} / {r.stdout!r} / {r.stderr!r}")
        r = subprocess.run([binary, "update", "self"], cwd=work1,
                           capture_output=True, text=True, env=update_env, timeout=20)
        check(r.returncode == 0 and "UPDATE_RAN_pi-cpp" in r.stdout,
              f"update self {r.returncode} / {r.stdout!r} / {r.stderr!r}")
        r = run_eco(["update", "models", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0 and "model catalog" in r.stdout.lower(),
              f"update models {r.returncode} / {r.stdout!r} / {r.stderr!r}")
        r = run_eco(["update", "packages", "--agent-dir", agent_dir, "--cwd", work1])
        check(r.returncode == 0, f"update packages {r.returncode} / {r.stdout!r} / {r.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_example_plugin_packages(binary: str, server: MockServer) -> None:
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    examples_dir = os.path.join(repo_root, "examples", "packages")
    temp = tempfile.mkdtemp(prefix="pi-cpp-example-pkgs-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    def run_cli(args: list[str]) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [binary] + args,
            cwd=work_dir,
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=25,
        )

    try:
        packages = ["billion-context", "pi-caveman", "pi-squeeze"]
        for name in packages:
            path = os.path.join(examples_dir, name)
            r = run_cli(["packages", "validate", path, "--json",
                         "--agent-dir", agent_dir, "--cwd", work_dir])
            check(r.returncode == 0, f"example package validate {name}: {r.returncode} / {r.stderr!r} / {r.stdout!r}")
            validated = json.loads(r.stdout)
            check(validated.get("valid") is True, f"example package {name} valid {validated!r}")
            r = run_cli(["packages", "add", path, "--agent-dir", agent_dir, "--cwd", work_dir, "--json"])
            check(r.returncode == 0, f"example package add {name}: {r.returncode} / {r.stderr!r}")
            check(json.loads(r.stdout).get("name") == name, f"example package add name {name}")

        r = run_cli(["packages", "list", "--agent-dir", agent_dir, "--cwd", work_dir, "--json"])
        listed = json.loads(r.stdout)
        check({p.get("name") for p in listed} == set(packages) and
              all(p.get("effective") is True for p in listed),
              f"example packages list {listed!r}")

        r = run_cli(["plugins", "list", "--agent-dir", agent_dir, "--cwd", work_dir, "--json"])
        ext_list = json.loads(r.stdout)
        squeeze_ext = [e for e in ext_list if e.get("name") == "pi-squeeze"]
        check(len(squeeze_ext) == 1 and squeeze_ext[0].get("source") == "package" and
              squeeze_ext[0].get("package", {}).get("name") == "pi-squeeze",
              f"pi-squeeze extension entry {ext_list!r}")

        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            r = response_for(rpc, {"id": "ex-c1", "type": "get_commands"})
            commands = r.get("data", {}).get("commands", [])
            names = {c.get("name") for c in commands}
            expected = {"context-budget", "caveman", "skill:billion-context", "skill:caveman"}
            check(expected <= names, f"example package commands missing {expected - names}: {sorted(names)}")

            prompt_and_collect(rpc, "ex-p1", "/skill:caveman")
            check("CAVEMAN_STYLE_ACTIVE" in json.dumps(server.request_bodies[-1]),
                  "caveman skill expanded")
            prompt_and_collect(rpc, "ex-p2", "/caveman extra")
            body = json.dumps(server.request_bodies[-1])
            check("CAVEMAN_PROMPT_ACTIVE" in body and "Extra context: extra" in body,
                  f"caveman prompt expanded {body[:400]}")
            prompt_and_collect(rpc, "ex-p3", "/skill:billion-context")
            check("BILLION_CONTEXT_SKILL_ACTIVE" in json.dumps(server.request_bodies[-1]),
                  "billion-context skill expanded")
            prompt_and_collect(rpc, "ex-p4", "/context-budget focus-area")
            body = json.dumps(server.request_bodies[-1])
            check("BILLION_CONTEXT_PROMPT_ACTIVE" in body and "Additional focus: focus-area" in body,
                  f"billion-context prompt expanded {body[:400]}")

            events = prompt_and_collect(rpc, "ex-p5", "SQUEEZETEST")
            ends = tool_end_events(events)
            check(len(ends) == 1 and ends[0].get("toolName") == "bash",
                  f"pi-squeeze bash tool end {ends!r}")
            if ends:
                text = content_text(ends[0].get("result", {}).get("content")).strip()
                check(text == "alpha beta\ngamma gamma",
                      f"pi-squeeze wrapper result {text!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_tui_external_editor_and_commands(binary: str, server: MockServer) -> None:
    """Ctrl+G external editor (settings > $VISUAL > $EDITOR) and the new builtin commands."""
    import pty

    temp = tempfile.mkdtemp(prefix="pi-cpp-tui-editor-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, encoding="utf-8") as handle:
        base_settings = json.load(handle)

    edit_script = os.path.join(temp, "edit.sh")
    with open(edit_script, "w", encoding="utf-8") as handle:
        handle.write("#!/bin/sh\nprintf 'EDITED' >> \"$1\"\n")
    os.chmod(edit_script, 0o755)
    fail_script = os.path.join(temp, "fail.sh")
    with open(fail_script, "w", encoding="utf-8") as handle:
        handle.write("#!/bin/sh\nexit 7\n")
    os.chmod(fail_script, 0o755)
    keep_script = os.path.join(temp, "keep.sh")
    with open(keep_script, "w", encoding="utf-8") as handle:
        handle.write("#!/bin/sh\nexit 0\n")
    os.chmod(keep_script, 0o755)

    def spawn(settings: dict[str, Any] | None, extra_env: dict[str, str] | None = None):
        if settings is None:
            if os.path.exists(settings_path):
                os.remove(settings_path)
        else:
            with open(settings_path, "w", encoding="utf-8") as handle:
                json.dump({**base_settings, **settings}, handle)
        master, slave = pty.openpty()
        env = dict(os.environ, TERM="xterm-256color")
        env.pop("VISUAL", None)
        env.pop("EDITOR", None)
        if extra_env:
            env.update(extra_env)
        proc = subprocess.Popen(
            [binary, "--agent-dir", agent_dir, "--no-session", "--no-plugins", "--no-mcp"],
            cwd=work_dir, env=env, stdin=slave, stdout=slave, stderr=slave, close_fds=True)
        os.close(slave)
        output = bytearray()

        def drain(seconds: float = 0.15) -> None:
            deadline = time.time() + seconds
            while time.time() < deadline:
                ready, _, _ = select.select([master], [], [], 0.05)
                if not ready:
                    continue
                try:
                    chunk = os.read(master, 65536)
                except OSError:
                    return
                if not chunk:
                    return
                output.extend(chunk)

        def wait_for(text: str, timeout: float = 10.0) -> bool:
            deadline = time.time() + timeout
            while time.time() < deadline:
                drain(0.1)
                if text in output.decode("utf-8", "replace"):
                    return True
            return False

        return master, proc, output, drain, wait_for

    def quit_tui(master, proc, drain) -> None:
        try:
            os.write(master, b"\x1b")
            drain(0.2)
            os.write(master, b"\x03")
            drain(0.2)
            os.write(master, b"\x03")
        except OSError:
            pass
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            check(False, "TUI did not exit after Ctrl+C")
        try:
            os.close(master)
        except OSError:
            pass
        check(proc.returncode == 0, f"TUI exit code {proc.returncode}")

    try:
        # settings `externalEditor` wins; edited text is loaded back into the prompt.
        master, proc, output, drain, wait_for = spawn({"externalEditor": edit_script})
        try:
            check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
            os.write(master, b"hello")
            drain(0.2)
            os.write(master, b"\x07")  # Ctrl+G
            check(wait_for("Launching external editor:"),
                  f"external editor launch {bytes(output)[-800:]!r}")
            check(wait_for("helloEDITED"), f"edited prompt loaded {bytes(output)[-800:]!r}")

            # /changelog reads the embedded CHANGELOG.md (T6/S10).
            os.write(master, b"\x03")
            drain(0.3)
            os.write(master, b"/changelog\r")
            check(wait_for("What's New") and wait_for("0.1.0"),
                  f"/changelog {bytes(output)[-1200:]!r}")
            os.write(master, b"/hotkeys\r")
            check(wait_for("Keyboard Shortcuts") and wait_for("ctrl+g"),
                  f"/hotkeys {bytes(output)[-1200:]!r}")
            os.write(master, b"/import\r")
            check(wait_for("Usage: /import <session.jsonl>"),
                  f"/import usage {bytes(output)[-800:]!r}")
            os.write(master, b"/scoped-models\r")
            check(wait_for("Enable Models for Cycling"),
                  f"/scoped-models selector {bytes(output)[-800:]!r}")
            os.write(master, b"\x1b")
            drain(0.3)
        finally:
            quit_tui(master, proc, drain)

        # Non-zero editor exit keeps the prompt unchanged.
        master, proc, output, drain, wait_for = spawn({"externalEditor": fail_script})
        try:
            check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
            os.write(master, b"keep-me")
            drain(0.2)
            os.write(master, b"\x07")
            check(wait_for("External editor exited with code 7"),
                  f"editor failure notice {bytes(output)[-800:]!r}")
            check(wait_for("keep-me"), f"prompt kept after failure {bytes(output)[-800:]!r}")
        finally:
            quit_tui(master, proc, drain)

        # Successful editor that changed nothing reports "Prompt unchanged.".
        master, proc, output, drain, wait_for = spawn({"externalEditor": keep_script})
        try:
            check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
            os.write(master, b"same")
            drain(0.2)
            os.write(master, b"\x07")
            check(wait_for("Prompt unchanged."), f"unchanged notice {bytes(output)[-800:]!r}")
        finally:
            quit_tui(master, proc, drain)

        # Without `externalEditor`, $VISUAL is used before $EDITOR.
        master, proc, output, drain, wait_for = spawn(
            None, {"VISUAL": edit_script, "EDITOR": fail_script})
        try:
            check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
            os.write(master, b"env")
            drain(0.2)
            os.write(master, b"\x07")
            check(wait_for("envEDITED"), f"$VISUAL fallback {bytes(output)[-800:]!r}")
        finally:
            quit_tui(master, proc, drain)
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_tui_settings_batch_b(binary: str, server: MockServer) -> None:
    """TUI behavior for doubleEscapeAction, treeFilterMode and /settings rows."""
    import pty

    temp = tempfile.mkdtemp(prefix="pi-cpp-tui-batch-b-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, encoding="utf-8") as handle:
        base_settings = json.load(handle)

    def spawn(settings: dict[str, Any] | None):
        with open(settings_path, "w", encoding="utf-8") as handle:
            json.dump({**base_settings, **(settings or {})}, handle)
        master, slave = pty.openpty()
        env = dict(os.environ, TERM="xterm-256color")
        proc = subprocess.Popen(
            [binary, "--agent-dir", agent_dir, "--no-plugins", "--no-mcp"],
            cwd=work_dir, env=env, stdin=slave, stdout=slave, stderr=slave, close_fds=True)
        os.close(slave)
        output = bytearray()

        def drain(seconds: float = 0.15) -> None:
            deadline = time.time() + seconds
            while time.time() < deadline:
                ready, _, _ = select.select([master], [], [], 0.05)
                if not ready:
                    continue
                try:
                    chunk = os.read(master, 65536)
                except OSError:
                    return
                if not chunk:
                    return
                output.extend(chunk)

        def wait_for(text: str, timeout: float = 10.0, label: str = "") -> bool:
            deadline = time.time() + timeout
            while time.time() < deadline:
                drain(0.1)
                if text in output.decode("utf-8", "replace"):
                    return True
            print(f"TUI batch-b wait_for FAILED needle={text!r} label={label!r} "
                  f"tail={bytes(output)[-800:]!r}", file=sys.stderr)
            return False

        def wait_for_idle(timeout: float = 10.0) -> bool:
            deadline = time.time() + timeout
            while time.time() < deadline:
                drain(0.1)
                text = output.decode("utf-8", "replace")
                if text.rfind("idle ") > text.rfind("streaming "):
                    return True
            print(f"TUI batch-b wait_for_idle FAILED tail={bytes(output)[-800:]!r}",
                  file=sys.stderr)
            return False

        return master, proc, output, drain, wait_for, wait_for_idle

    def quit_tui(master, proc, drain) -> None:
        try:
            os.write(master, b"\x03")
            drain(0.2)
            os.write(master, b"\x03")
        except OSError:
            pass
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            check(False, "TUI batch-b did not exit after Ctrl+C")
        try:
            os.close(master)
        except OSError:
            pass
        check(proc.returncode == 0, f"TUI batch-b exit code {proc.returncode}")

    def double_escape(master, drain) -> None:
        os.write(master, b"\x1b")
        drain(0.12)
        os.write(master, b"\x1b")
        drain(0.12)

    try:
        # doubleEscapeAction=tree opens the tree selector; treeFilterMode=user-only
        # starts in the [user] filter, and ctrl+l (labeled-only) yields an empty view.
        master, proc, output, drain, wait_for, wait_for_idle = spawn(
            {"doubleEscapeAction": "tree", "treeFilterMode": "user-only"})
        try:
            check(wait_for("pi-cpp"), f"TUI batch-b start {bytes(output)[-500:]!r}")
            os.write(master, b"TREE_FILTER_PROMPT\r")
            check(wait_for("pong", 10.0, "tree prompt response"),
                  f"TUI batch-b prompt {bytes(output)[-800:]!r}")
            drain(0.6)
            double_escape(master, drain)
            check(wait_for("Session Tree [user]", 10.0, "double escape tree filter"),
                  f"TUI double-escape tree {bytes(output)[-1000:]!r}")
            check(wait_for("user: TREE_FILTER_PROMPT", 10.0, "tree filtered user entry"),
                  f"TUI tree user entry {bytes(output)[-1000:]!r}")
            os.write(master, b"\x0c")  # ctrl+l: app.tree.filter.labeledOnly
            check(wait_for("No entries found", 10.0, "tree labeled-only empty"),
                  f"TUI tree labeled-only filter {bytes(output)[-1000:]!r}")
            print("TUI batch-b doubleEscape=tree treeFilterMode=user-only ok")
        finally:
            quit_tui(master, proc, drain)

        # doubleEscapeAction=fork opens the fork selector.
        master, proc, output, drain, wait_for, wait_for_idle = spawn(
            {"doubleEscapeAction": "fork"})
        try:
            check(wait_for("pi-cpp"), f"TUI batch-b fork start {bytes(output)[-500:]!r}")
            os.write(master, b"FORK_PROMPT\r")
            check(wait_for("pong", 10.0, "fork prompt response"),
                  f"TUI batch-b fork prompt {bytes(output)[-800:]!r}")
            drain(0.6)
            double_escape(master, drain)
            check(wait_for("Fork from User Message", 10.0, "double escape fork"),
                  f"TUI double-escape fork {bytes(output)[-1000:]!r}")
            print("TUI batch-b doubleEscape=fork ok")
        finally:
            quit_tui(master, proc, drain)

        # doubleEscapeAction=none does nothing; /settings shows S4/S5/S7/S12 rows.
        master, proc, output, drain, wait_for, wait_for_idle = spawn({
            "doubleEscapeAction": "none",
            "treeFilterMode": "no-tools",
            "warnings": {"trust": False},
            "editorPaddingX": 2,
        })
        try:
            check(wait_for("pi-cpp"), f"TUI batch-b none start {bytes(output)[-500:]!r}")
            double_escape(master, drain)
            drain(0.3)
            text = output.decode("utf-8", "replace")
            check("Session Tree" not in text and "Fork from User Message" not in text,
                  f"TUI double-escape none should do nothing {bytes(output)[-1000:]!r}")
            os.write(master, b"/settings\r")
            check(wait_for("Effective Settings", 10.0, "/settings panel"),
                  f"TUI batch-b settings panel {bytes(output)[-800:]!r}")
            for _ in range(2):
                os.write(master, b"\x1b[6~")  # pageDown
                drain(0.2)
            check(wait_for("Double-escape action: none", 10.0, "S4 settings row"),
                  f"TUI batch-b S4 row {bytes(output)[-1500:]!r}")
            check(wait_for("Tree filter mode: no-tools", 10.0, "S5 settings row"),
                  f"TUI batch-b S5 row {bytes(output)[-1500:]!r}")
            check(wait_for("Warning: trust: false", 10.0, "S7 warning row"),
                  f"TUI batch-b S7 row {bytes(output)[-1500:]!r}")
            for _ in range(8):
                os.write(master, b"\x1b[6~")  # pageDown
                drain(0.15)
            check(wait_for("editorPaddingX: 2", 10.0, "S12 row"),
                  f"TUI batch-b S12 row {bytes(output)[-1500:]!r}")
            check(wait_for("editorPaddingX is not supported", 10.0, "S12 diagnostic row"),
                  f"TUI batch-b S12 diagnostic {bytes(output)[-1500:]!r}")
            print("TUI batch-b doubleEscape=none and /settings rows ok")
        finally:
            quit_tui(master, proc, drain)
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_import_and_prompt_history(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-import-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    def run_cli(args: list[str]) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [binary] + args,
            cwd=work_dir,
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=25,
        )

    def encode_dir(path: str) -> str:
        raw = path.lstrip("/")
        for ch in "/\\:":
            raw = raw.replace(ch, "-")
        return "--" + raw + "--"

    source = os.path.join(temp, "source-session.jsonl")
    source_records = [
        {"type": "session", "version": 3, "id": "import-me-0001",
         "timestamp": "2026-02-03T04:05:06.000Z", "cwd": work_dir},
        {"type": "message", "id": "u1", "parentId": None,
         "timestamp": "2026-02-03T04:05:07.000Z",
         "message": {"role": "user", "content": [{"type": "text", "text": "Imported hello"}],
                     "timestamp": 1770000000000}},
        {"type": "message", "id": "a1", "parentId": "u1",
         "timestamp": "2026-02-03T04:05:08.000Z",
         "message": {"role": "assistant", "content": [{"type": "text", "text": "Imported reply"}],
                     "api": "openai-completions", "provider": "mock", "model": "mock-model",
                     "usage": {"input": 1, "output": 1, "cacheRead": 0, "cacheWrite": 0,
                               "totalTokens": 2,
                               "cost": {"input": 0, "output": 0, "cacheRead": 0,
                                        "cacheWrite": 0, "total": 0}},
                     "stopReason": "stop", "timestamp": 1770000001000}},
    ]
    with open(source, "w", encoding="utf-8") as handle:
        for rec in source_records:
            handle.write(json.dumps(rec, separators=(",", ":")) + "\n")

    try:
        # import to default session dir based on header cwd
        r = run_cli(["import", source, "--agent-dir", agent_dir, "--json"])
        check(r.returncode == 0, f"import exit {r.returncode}: {r.stderr!r}")
        imported = json.loads(r.stdout)
        check(imported.get("id") == "import-me-0001" and
              imported.get("cwd") == work_dir and
              imported.get("timestamp") == "2026-02-03T04:05:06.000Z" and
              imported.get("entries") == 2, f"import output {imported!r}")
        imported_path = imported.get("path", "")
        check(os.path.isfile(imported_path), f"imported file exists {imported_path!r}")
        check(f"sessions/{encode_dir(work_dir)}/" in imported_path,
              f"imported file default dir {imported_path!r}")
        check(os.path.basename(imported_path) ==
              "2026-02-03T04-05-06-000Z_import-me-0001.jsonl",
              f"imported filename {os.path.basename(imported_path)!r}")
        records = [json.loads(line) for line in open(imported_path, encoding="utf-8")]
        check(records[0].get("id") == "import-me-0001" and
              records[0].get("cwd") == work_dir and
              records[0].get("timestamp") == "2026-02-03T04:05:06.000Z" and
              len(records) == 3, f"imported records {records!r}")

        r = run_cli(["sessions", "--agent-dir", agent_dir, "--cwd", work_dir, "--json"])
        check(r.returncode == 0, f"sessions after import {r.stderr!r}")
        listed = json.loads(r.stdout)
        check(any(item.get("id") == "import-me-0001" and item.get("messageCount") == 2
                  for item in listed), f"sessions after import {listed!r}")

        # conflict without override fails
        r = run_cli(["import", source, "--agent-dir", agent_dir])
        check(r.returncode == 1 and "already exists" in r.stderr,
              f"import conflict {r.returncode} / {r.stderr!r}")
        # override with a new id and explicit dir
        custom_dir = os.path.join(temp, "custom-sessions")
        r = run_cli(["import", source, "--agent-dir", agent_dir,
                     "--session-dir", custom_dir, "--session-id", "imported-copy-0002", "--json"])
        check(r.returncode == 0, f"import override {r.returncode} / {r.stderr!r}")
        override = json.loads(r.stdout)
        check(override.get("id") == "imported-copy-0002" and
              os.path.dirname(override.get("path", "")) == custom_dir and
              override.get("cwd") == work_dir and
              override.get("timestamp") == "2026-02-03T04:05:06.000Z",
              f"import override output {override!r}")
        copy_records = [json.loads(line) for line in open(override["path"], encoding="utf-8")]
        check(copy_records[0].get("id") == "imported-copy-0002" and
              copy_records[0].get("cwd") == work_dir and
              len(copy_records) == 3, f"import override records {copy_records!r}")

        # invalid id / invalid input / missing file
        r = run_cli(["import", source, "--agent-dir", agent_dir, "--session-dir", custom_dir,
                     "--session-id", "bad id!"])
        check(r.returncode == 2, f"import invalid id exit {r.returncode} / {r.stderr!r}")
        bad_file = os.path.join(temp, "bad.jsonl")
        with open(bad_file, "w", encoding="utf-8") as handle:
            handle.write("{not json}\n")
        r = run_cli(["import", bad_file, "--agent-dir", agent_dir])
        check(r.returncode == 1 and "cannot load session" in r.stderr,
              f"import bad jsonl {r.returncode} / {r.stderr!r}")
        r = run_cli(["import", os.path.join(temp, "missing.jsonl"), "--agent-dir", agent_dir])
        check(r.returncode == 1 and "file not found" in r.stderr,
              f"import missing file {r.returncode} / {r.stderr!r}")

        # load imported session in RPC
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                      extra_args=["--session", imported_path])
        try:
            r = response_for(rpc, {"id": "imp-s1", "type": "get_state"})
            check(r.get("success") is True and
                  r.get("data", {}).get("sessionId") == "import-me-0001",
                  f"imported session get_state {r!r}")
            r = response_for(rpc, {"id": "imp-m1", "type": "get_messages"})
            messages = r.get("data", {}).get("messages", [])
            texts = [content_text(m.get("content")) for m in messages]
            check(any("Imported hello" in t for t in texts) and
                  any("Imported reply" in t for t in texts),
                  f"imported session messages {messages!r}")
        finally:
            rpc.close()

        # prompt history persistence: record, reload, dedupe, trim limit
        history_path = os.path.join(agent_dir, "prompt-history.jsonl")
        for prompt in ("PH_ONE", "PH_TWO"):
            rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
            try:
                prompt_and_collect(rpc, "ph-" + prompt, prompt)
            finally:
                rpc.close()
        entries = [json.loads(line) for line in open(history_path, encoding="utf-8")]
        check([e.get("text") for e in entries] == ["PH_ONE", "PH_TWO"],
              f"prompt history entries {entries!r}")
        check(all(e.get("timestamp", 0) > 0 for e in entries) and
              all(e.get("cwd") == work_dir for e in entries),
              f"prompt history metadata {entries!r}")

        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            prompt_and_collect(rpc, "ph-repeat", "PH_ONE")
        finally:
            rpc.close()
        entries = [json.loads(line) for line in open(history_path, encoding="utf-8")]
        check([e.get("text") for e in entries] == ["PH_TWO", "PH_ONE"],
              f"prompt history dedupe {entries!r}")

        # seed a large history; startup load and next append trim to last 1000
        with open(history_path, "w", encoding="utf-8") as handle:
            for i in range(1100):
                handle.write(json.dumps({"text": f"bulk-{i}", "timestamp": 1000 + i,
                                         "cwd": work_dir}, separators=(",", ":")) + "\n")
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            prompt_and_collect(rpc, "ph-limit", "PH_LATEST")
        finally:
            rpc.close()
        entries = [json.loads(line) for line in open(history_path, encoding="utf-8")]
        check(len(entries) == 1000, f"prompt history limit count {len(entries)}")
        check(entries[0].get("text") == "bulk-101" and
              entries[-1].get("text") == "PH_LATEST",
              f"prompt history limit boundaries {entries[0]!r} .. {entries[-1]!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_run_limits_and_output_schema(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-limits-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    def run_cli(args: list[str], stdin_text: str | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [binary, "--agent-dir", agent_dir, "--no-session"] + args,
            cwd=work_dir,
            input=stdin_text,
            capture_output=True,
            text=True,
            env=dict(os.environ),
            timeout=30,
        )

    def count_requests(tag: str) -> int:
        with server.httpd.request_lock:
            return sum(1 for body in server.request_bodies if tag in json.dumps(body))

    try:
        # max-turns limits the agent loop (2 model calls allowed, 3rd prevented)
        before = count_requests("LOOPFOREVER")
        r = run_cli(["-p", "LOOPFOREVER", "--max-turns", "2"])
        check(r.returncode == 1, f"max-turns exit {r.returncode}: {r.stdout!r} / {r.stderr!r}")
        check("maximum turns (2) reached" in r.stderr,
              f"max-turns stderr {r.stderr!r}")
        after = count_requests("LOOPFOREVER")
        check(after - before == 2, f"max-turns model request count {after - before}")

        # max-cost 0 triggers before the first model call
        before = count_requests("LOOPFOREVER")
        r = run_cli(["-p", "LOOPFOREVER", "--max-cost", "0"])
        check(r.returncode == 1, f"max-cost exit {r.returncode}: {r.stderr!r}")
        check("maximum cost ($0) reached" in r.stderr,
              f"max-cost stderr {r.stderr!r}")
        check(count_requests("LOOPFOREVER") == before, "max-cost limit triggered before streaming")

        # invalid limits fail config loading with exit 2
        r = run_cli(["-p", "hi", "--max-turns", "0"])
        check(r.returncode == 2 and "Invalid --max-turns" in r.stderr,
              f"invalid max-turns {r.returncode} / {r.stderr!r}")
        r = run_cli(["-p", "hi", "--max-cost", "-1"])
        check(r.returncode == 2 and "Invalid --max-cost" in r.stderr,
              f"invalid max-cost {r.returncode} / {r.stderr!r}")

        # output schema success (inline JSON)
        schema = json.dumps({
            "type": "object",
            "properties": {"answer": {"type": "integer"}},
            "required": ["answer"],
        })
        r = run_cli(["-p", "SCHEMAOK", "--output-schema", schema])
        check(r.returncode == 0, f"output-schema valid exit {r.returncode}: {r.stderr!r}")
        check('{"answer":42}' in r.stdout, f"output-schema stdout {r.stdout!r}")

        # output schema from file path
        schema_path = os.path.join(temp, "schema.json")
        with open(schema_path, "w", encoding="utf-8") as handle:
            handle.write(schema)
        r = run_cli(["-p", "SCHEMAOK", "--output-schema", schema_path])
        check(r.returncode == 0 and '{"answer":42}' in r.stdout,
              f"output-schema file {r.returncode} / {r.stdout!r} / {r.stderr!r}")

        # schema mismatch retries twice then exits 4 with empty stdout
        bad_schema = json.dumps({
            "type": "object",
            "properties": {"answer": {"type": "string"}},
            "required": ["answer"],
        })
        before = count_requests("SCHEMAOK")
        r = run_cli(["-p", "SCHEMAOK", "--output-schema", bad_schema])
        check(r.returncode == 4, f"output-schema mismatch exit {r.returncode}: {r.stderr!r}")
        check("Output schema validation failed" in r.stderr,
              f"output-schema mismatch stderr {r.stderr!r}")
        check(r.stdout.strip() == "", f"output-schema mismatch stdout empty {r.stdout!r}")
        after = count_requests("SCHEMAOK")
        check(after - before == 3, f"output-schema retry request count {after - before}")

        # non-JSON response retries and fails with exit 4
        before = count_requests("SCHEMABAD")
        r = run_cli(["-p", "SCHEMABAD", "--output-schema", schema])
        check(r.returncode == 4 and "Output schema validation failed" in r.stderr,
              f"output-schema non-json {r.returncode} / {r.stderr!r}")
        check(count_requests("SCHEMABAD") - before == 3,
              "output-schema non-json retry count")

        # invalid schema JSON fails at config load
        r = run_cli(["-p", "hi", "--output-schema", "{bad json"])
        check(r.returncode == 2 and "Invalid --output-schema" in r.stderr,
              f"invalid output-schema {r.returncode} / {r.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_extension_event_api(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-ext-events-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    ext_dir = os.path.join(work_dir, ".pi-cpp", "plugins", "event-ext")
    os.makedirs(agent_dir)
    os.makedirs(ext_dir)
    write_phase3_config(agent_dir, server.port)
    event_log = os.path.join(temp, "events.jsonl")
    event_script = r"""import { definePlugin } from "pi-cpp";

const LOG = __EVENT_LOG__;
const EVENTS = [
  "session_start", "session_shutdown", "project_trust",
  "agent_start", "agent_end", "turn_start", "turn_end",
  "message_start", "message_end",
  "model_changed", "model_select",
  "thinking_level_changed", "thinking_level_select",
];

export default definePlugin({
  name: "event-ext",
  setup(api) {
    for (const name of EVENTS) {
      api.on(name, (payload, ctx) => {
        ctx.fs.writeText(
          LOG,
          JSON.stringify({ event: name, params: payload }) + "\n",
          { append: true },
        );
      });
    }
  },
});
"""
    with open(os.path.join(ext_dir, "index.js"), "w", encoding="utf-8") as handle:
        handle.write(event_script.replace("__EVENT_LOG__", json.dumps(event_log)))

    def read_events() -> list[dict[str, Any]]:
        if not os.path.exists(event_log):
            return []
        records = []
        with open(event_log, encoding="utf-8") as handle:
            for line in handle:
                line = line.strip()
                if not line:
                    continue
                try:
                    records.append(json.loads(line))
                except Exception:
                    pass
        return records

    def wait_event(predicate, timeout: float = 3.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            records = read_events()
            for record in records:
                if predicate(record):
                    return record
            time.sleep(0.03)
        return None

    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--approve"])
        try:
            startup = wait_event(lambda r: r.get("event") == "session_start")
            check(startup is not None, f"session_start event missing: {read_events()!r}")
            if startup:
                params = startup.get("params", {})
                check(params.get("reason") == "startup" and
                      params.get("cwd") == work_dir and
                      params.get("sessionId"), f"session_start payload {startup!r}")
            trust_event = wait_event(lambda r: r.get("event") == "project_trust")
            check(trust_event is not None and
                  trust_event.get("params", {}).get("cwd") == work_dir,
                  f"project_trust event {trust_event!r}")

            prompt_and_collect(rpc, "ev-1", "EVENT_PROBE_ONE")
            agent_start = wait_event(lambda r: r.get("event") == "agent_start")
            agent_end = wait_event(lambda r: r.get("event") == "agent_end")
            check(agent_start is not None and agent_end is not None,
                  f"agent events missing {read_events()!r}")
            for name in ("turn_start", "turn_end", "message_start", "message_end"):
                check(wait_event(lambda r, n=name: r.get("event") == n) is not None,
                      f"event {name} missing: {[e.get('event') for e in read_events()]!r}")
            if agent_end:
                params = agent_end.get("params", {})
                check(params.get("type") == "agent_end" and isinstance(params.get("messages"), list),
                      f"agent_end payload {agent_end!r}")

            r = response_for(rpc, {"id": "ev-m1", "type": "set_model",
                                   "provider": "mock", "modelId": "reason-model"})
            check(r.get("success") is True, f"set_model event trigger {r!r}")
            model_event = wait_event(lambda r: r.get("event") == "model_changed")
            check(model_event is not None and
                  model_event.get("params", {}).get("model") == "reason-model" and
                  model_event.get("params", {}).get("provider") == "mock",
                  f"model_changed event {model_event!r}")
            select_event = wait_event(lambda r: r.get("event") == "model_select")
            select_params = (select_event or {}).get("params", {})
            check((select_params.get("model") or {}).get("id") == "reason-model" and
                  (select_params.get("previousModel") or {}).get("id") == "mock-model" and
                  select_params.get("source") == "set",
                  f"model_select event {select_event!r}")
            r = response_for(rpc, {"id": "ev-t1", "type": "set_thinking_level", "level": "high"})
            check(r.get("success") is True, f"set_thinking event trigger {r!r}")
            thinking_event = wait_event(lambda r: r.get("event") == "thinking_level_changed")
            check(thinking_event is not None and
                  thinking_event.get("params", {}).get("level") == "high",
                  f"thinking_level_changed event {thinking_event!r}")
            level_select = wait_event(lambda r: r.get("event") == "thinking_level_select")
            check((level_select or {}).get("params", {}).get("level") == "high" and
                  (level_select.get("params", {}) or {}).get("previousLevel") is not None,
                  f"thinking_level_select event {level_select!r}")

            r = response_for(rpc, {"id": "ev-r1", "type": "reload"})
            check(r.get("success") is True, f"reload event trigger {r!r}")
            reload_start = wait_event(lambda r: r.get("event") == "session_start" and
                                      r.get("params", {}).get("reason") == "reload")
            reload_shutdown = wait_event(lambda r: r.get("event") == "session_shutdown" and
                                         r.get("params", {}).get("reason") == "reload")
            check(reload_start is not None, f"reload session_start missing: {read_events()!r}")
            check(reload_shutdown is not None, f"reload session_shutdown missing: {read_events()!r}")

            r = response_for(rpc, {"id": "ev-n1", "type": "new_session"})
            check(r.get("success") is True, f"new_session event trigger {r!r}")
            new_start = wait_event(lambda r: r.get("event") == "session_start" and
                                   r.get("params", {}).get("reason") == "new")
            new_shutdown = wait_event(lambda r: r.get("event") == "session_shutdown" and
                                      r.get("params", {}).get("reason") == "new")
            check(new_start is not None and new_shutdown is not None,
                  f"new_session events {read_events()!r}")
        finally:
            rpc.close()
        shutdown_evt = wait_event(lambda r: r.get("event") == "session_shutdown" and
                                  r.get("params", {}).get("reason") == "shutdown")
        check(shutdown_evt is not None, f"shutdown event missing: {read_events()!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def write_phase3_config(agent_dir: str, port: int) -> None:
    models = {
        "providers": {
            "mock": {
                "name": "Mock",
                "baseUrl": f"http://127.0.0.1:{port}/v1",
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
                        "cost": {"input": 1.0, "output": 2.0, "cacheRead": 0.1, "cacheWrite": 0.2},
                        "type": "chat",
                    },
                    {
                        "id": "reason-model",
                        "name": "Reasoning Model",
                        "api": "openai-completions",
                        "reasoning": True,
                        "thinkingLevelMap": {"xhigh": "xhigh", "max": "max"},
                        "contextWindow": 100000,
                        "maxTokens": 1000,
                        "input": ["text"],
                        "cost": {"input": 1.0, "output": 2.0, "cacheRead": 0.1, "cacheWrite": 0.2},
                        "type": "chat",
                    },
                ],
            }
        }
    }
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
        json.dump({"mock": {"type": "api_key", "key": "test-key"}}, handle)
    settings = {
        "defaultProvider": "mock",
        "defaultModel": "mock-model",
        "steeringMode": "one-at-a-time",
    }
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(settings, handle)


def response_for(rpc: RpcProc, obj: dict[str, Any], timeout: float = 8.0) -> dict[str, Any]:
    rid = str(obj.get("id", ""))
    rpc.send(obj)
    response, _ = rpc.wait_response(rid, timeout=timeout)
    return response


def test_phase3_commands(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-p3-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(os.path.join(agent_dir, "prompts"))
    os.makedirs(os.path.join(work_dir, ".pi-cpp", "prompts"))
    os.makedirs(os.path.join(work_dir, ".pi-cpp", "skills", "demo"))
    write_phase3_config(agent_dir, server.port)
    with open(os.path.join(work_dir, ".pi-cpp", "skills", "demo", "SKILL.md"), "w", encoding="utf-8") as handle:
        handle.write("---\nname: demo\ndescription: Demo skill.\n---\nUse demo.\n")
    with open(os.path.join(agent_dir, "prompts", "review.md"), "w", encoding="utf-8") as handle:
        handle.write(
            "---\n"
            "description: Review changes\n"
            "argument-hint: \"[focus]\"\n"
            "---\n"
            "Review ${1:-default area} with $@ / ${@:2}\n"
        )
    with open(os.path.join(work_dir, ".pi-cpp", "prompts", "fix.md"), "w", encoding="utf-8") as handle:
        handle.write("Fix the reported issue.\n")

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                  extra_args=["--approve"])
    session_path = ""
    fork_path = ""
    clone_path = ""
    try:
        # Model / thinking / queue-mode commands.
        r = response_for(rpc, {"id": "m1", "type": "get_available_models"})
        check(r.get("success") is True, "get_available_models success")
        models = r.get("data", {}).get("models", [])
        check(len(models) == 2, f"get_available_models count 2, got {len(models)}")

        r = response_for(rpc, {"id": "m2", "type": "set_model", "provider": "mock", "modelId": "reason-model"})
        check(r.get("success") is True, "set_model reason-model")
        r = response_for(rpc, {"id": "m3", "type": "set_thinking_level", "level": "high"})
        check(r.get("success") is True, "set_thinking_level high")
        r = response_for(rpc, {"id": "m4", "type": "get_state"})
        check(r.get("data", {}).get("thinkingLevel") == "high", "thinkingLevel high")
        r = response_for(rpc, {"id": "m5", "type": "get_available_thinking_levels"})
        levels = r.get("data", {}).get("levels", [])
        check(levels == ["off", "minimal", "low", "medium", "high", "xhigh", "max"],
              f"available thinking levels {levels}")
        r = response_for(rpc, {"id": "m6", "type": "cycle_thinking_level"})
        check(r.get("data", {}).get("level") == "xhigh", f"cycle_thinking_level xhigh: {r}")
        r = response_for(rpc, {"id": "m7", "type": "set_thinking_level", "level": "max"})
        check(r.get("success") is True, "set_thinking_level max")
        r = response_for(rpc, {"id": "m8", "type": "cycle_model"})
        check(r.get("success") is True and r.get("data") is not None, "cycle_model success")
        check(r.get("data", {}).get("isScoped") is False, "cycle_model isScoped false")
        # Cycle until we land on mock-model.
        for i in range(3):
            r2 = response_for(rpc, {"id": f"m9-{i}", "type": "get_state"})
            if r2.get("data", {}).get("model", {}).get("id") == "mock-model":
                break
            response_for(rpc, {"id": f"m9c-{i}", "type": "cycle_model"})
        r = response_for(rpc, {"id": "m10", "type": "get_state"})
        check(r.get("data", {}).get("model", {}).get("id") == "mock-model", "cycled to mock-model")
        check(r.get("data", {}).get("thinkingLevel") == "off", "thinking clamped to off for non-reasoning model")
        r = response_for(rpc, {"id": "m11", "type": "cycle_thinking_level"})
        check(r.get("success") is True and r.get("data") is None, "cycle_thinking_level null for non-reasoning")
        r = response_for(rpc, {"id": "m12", "type": "set_thinking_level", "level": "high"})
        check(r.get("success") is True, "set_thinking_level clamps but succeeds")
        r = response_for(rpc, {"id": "m13", "type": "get_state"})
        check(r.get("data", {}).get("thinkingLevel") == "off", "clamped back to off")
        r = response_for(rpc, {"id": "m14", "type": "set_follow_up_mode", "mode": "all"})
        check(r.get("success") is True, "set_follow_up_mode all")
        r = response_for(rpc, {"id": "m15", "type": "get_state"})
        check(r.get("data", {}).get("followUpMode") == "all", "followUpMode all")
        r = response_for(rpc, {"id": "m16", "type": "set_auto_compaction", "enabled": False})
        check(r.get("success") is True, "set_auto_compaction false")
        r = response_for(rpc, {"id": "m17", "type": "get_state"})
        check(r.get("data", {}).get("autoCompactionEnabled") is False, "autoCompactionEnabled false")
        response_for(rpc, {"id": "m18", "type": "set_auto_compaction", "enabled": True})
        response_for(rpc, {"id": "m19", "type": "set_auto_retry", "enabled": True})
        r = response_for(rpc, {"id": "m20", "type": "abort_retry"})
        check(r.get("success") is True, "abort_retry success")

        # Commands discovery and prompt-template expansion.
        r = response_for(rpc, {"id": "c1", "type": "get_commands"})
        check(r.get("success") is True, "get_commands success")
        commands = r.get("data", {}).get("commands", [])
        names = {cmd.get("name"): cmd for cmd in commands}
        check("review" in names, f"get_commands includes review: {list(names)}")
        check("fix" in names, "get_commands includes fix")
        check("skill:demo" in names, "get_commands includes skill:demo")
        if "review" in names:
            check(names["review"].get("source") == "prompt", "review source prompt")
            info = names["review"].get("sourceInfo", {})
            check(info.get("scope") == "user", f"review scope user: {info}")
            check(info.get("path", "").endswith("review.md"), "review sourceInfo path")
        if "fix" in names:
            check(names["fix"].get("sourceInfo", {}).get("scope") == "project", "fix scope project")
            check(names["fix"].get("description") == "Fix the reported issue.", "fix fallback description")

        r = response_for(rpc, {"id": "c2", "type": "get_state"})
        session_path = r.get("data", {}).get("sessionFile", "")
        check(session_path != "", "sessionFile present")
        events = prompt_and_collect(rpc, "t1", "/review tests extra")
        user_starts = [e for e in events if e.get("type") == "message_start" and
                       e.get("message", {}).get("role") == "user"]
        check(len(user_starts) == 1, "template prompt user start count")
        if user_starts:
            text = content_text(user_starts[0]["message"].get("content"))
            check(text == "Review tests with tests extra / extra",
                  f"template expansion got {text!r}")

        # Queue + clear_queue with template expansion.
        response_for(rpc, {"id": "q1", "type": "follow_up", "message": "/fix queued"})
        response_for(rpc, {"id": "q2", "type": "steer", "message": "steer text"})
        r = response_for(rpc, {"id": "q3", "type": "clear_queue"})
        check(r.get("success") is True, "clear_queue success")
        data = r.get("data", {})
        check("Fix the reported issue." in data.get("followUp", []), f"clear_queue followUp {data}")
        check("steer text" in data.get("steering", []), f"clear_queue steering {data}")
        r = response_for(rpc, {"id": "q4", "type": "get_state"})
        check(r.get("data", {}).get("pendingMessageCount") == 0, "pendingMessageCount 0 after clear")

        # Bash RPC command.
        rpc.send({"id": "bash1", "type": "bash", "command": "echo hello-bash; echo oops >&2"})
        updates = []
        while True:
            rec = rpc.next_record(8.0)
            if rec.get("type") == "bash_execution_update":
                updates.append(rec)
            if rec.get("type") == "response" and rec.get("id") == "bash1":
                bash_resp = rec
                break
        check(bash_resp.get("success") is True, "bash response success")
        bdata = bash_resp.get("data", {})
        check("hello-bash" in bdata.get("output", "") and "oops" in bdata.get("output", ""),
              f"bash output {bdata}")
        check(bdata.get("exitCode") == 0, f"bash exitCode {bdata}")
        check(bdata.get("cancelled") is False and bdata.get("truncated") is False, "bash flags")
        check(len(updates) >= 1 and all(u.get("id") == "bash1" for u in updates),
              f"bash updates ids {updates}")
        r = response_for(rpc, {"id": "bash2", "type": "get_messages"})
        messages = r.get("data", {}).get("messages", [])
        check(any(m.get("role") == "user" and "Ran `echo hello-bash" in content_text(m.get("content"))
                  for m in messages), "bash output added to context")
        r = response_for(rpc, {"id": "bash3", "type": "bash", "command": "printf ignored",
                               "excludeFromContext": True})
        check(r.get("success") is True, "bash exclude success")
        r = response_for(rpc, {"id": "bash4", "type": "get_messages"})
        messages = r.get("data", {}).get("messages", [])
        check(not any("Ran `printf ignored" in content_text(m.get("content")) for m in messages),
              "excluded bash not in context")

        rpc.send({"id": "bash5", "type": "bash", "command": "sleep 10"})
        r = response_for(rpc, {"id": "bash6", "type": "abort_bash"})
        check(r.get("success") is True, "abort_bash success")
        while True:
            rec = rpc.next_record(8.0)
            if rec.get("type") == "response" and rec.get("id") == "bash5":
                check(rec.get("data", {}).get("cancelled") is True, f"bash abort result {rec}")
                break

        # Stats, entries, tree, last assistant text, naming, export.
        r = response_for(rpc, {"id": "s1", "type": "get_session_stats"})
        check(r.get("success") is True, "get_session_stats success")
        stats = r.get("data", {})
        for key in ("sessionFile", "sessionId", "userMessages", "assistantMessages", "toolCalls",
                    "toolResults", "totalMessages", "tokens", "cost", "contextUsage"):
            check(key in stats, f"stats missing {key}")
        check(stats.get("userMessages") == 1 and stats.get("assistantMessages") == 1,
              f"stats message counts {stats}")
        check(stats.get("sessionId") == rpc_session_id(agent_dir, session_path),
              "stats sessionId matches")
        ctx_usage = stats.get("contextUsage", {})
        check(ctx_usage.get("contextWindow") == 200000, f"context window {ctx_usage}")
        check(stats.get("tokens", {}).get("total", 0) > 0, f"stats tokens {stats.get('tokens')}")

        r = response_for(rpc, {"id": "s2", "type": "get_entries"})
        check(r.get("success") is True, "get_entries success")
        entries = r.get("data", {}).get("entries", [])
        leaf_id = r.get("data", {}).get("leafId")
        check(len(entries) >= 5 and isinstance(leaf_id, str), f"entries/leaf {len(entries)} {leaf_id}")
        r = response_for(rpc, {"id": "s3", "type": "get_entries", "since": leaf_id})
        check(r.get("success") is True and r.get("data", {}).get("entries") == [],
              "get_entries since leaf empty")
        r = response_for(rpc, {"id": "s4", "type": "get_entries", "since": "missing-id"})
        check(r.get("success") is False and "Entry not found" in r.get("error", ""),
              "get_entries bad since error")
        r = response_for(rpc, {"id": "s5", "type": "get_tree"})
        tree = r.get("data", {}).get("tree", [])
        check(r.get("success") is True and len(tree) >= 1, "get_tree has roots")
        if tree:
            check(tree[0].get("entry", {}).get("parentId") is None, "tree root parent null")
            check("children" in tree[0], "tree node children")
        bash_entries = [e for e in entries if e.get("type") == "message" and
                        e.get("message", {}).get("role") == "bashExecution"]
        check(len(bash_entries) == 3, f"bashExecution entries count 3, got {len(bash_entries)}")

        r = response_for(rpc, {"id": "s6", "type": "get_last_assistant_text"})
        check(r.get("data", {}).get("text") == "pong", f"last assistant text {r}")
        r = response_for(rpc, {"id": "s7", "type": "set_session_name", "name": "  my session  "})
        check(r.get("success") is True, "set_session_name success")
        r = response_for(rpc, {"id": "s8", "type": "get_state"})
        check(r.get("data", {}).get("sessionName") == "my session", f"sessionName {r}")
        r = response_for(rpc, {"id": "s9", "type": "set_session_name", "name": "  "})
        check(r.get("success") is False and "cannot be empty" in r.get("error", ""),
              "set_session_name empty error")

        export_path = os.path.join(temp, "exported.html")
        r = response_for(rpc, {"id": "e1", "type": "export_html", "outputPath": export_path})
        check(r.get("success") is True, f"export_html success {r}")
        check(r.get("data", {}).get("path") == os.path.abspath(export_path), "export path")
        check(os.path.exists(export_path), "export file exists")
        html = open(export_path, encoding="utf-8").read()
        check("<html" in html.lower() and "pong" in html and "session-data" in html,
              "export html content")

        # Fork from the first user message (parent null -> empty new session with parent).
        r = response_for(rpc, {"id": "f0", "type": "get_fork_messages"})
        fork_messages = r.get("data", {}).get("messages", [])
        check(len(fork_messages) == 1, f"fork messages count 1 got {len(fork_messages)}")
        first_user_id = fork_messages[0].get("entryId") if fork_messages else ""
        check(fork_messages and fork_messages[0].get("text") == "Review tests with tests extra / extra",
              f"fork message text {fork_messages}")
        # Add a second prompt so fork at second user has history.
        prompt_and_collect(rpc, "t2", "second prompt")
        r = response_for(rpc, {"id": "f1", "type": "get_fork_messages"})
        fork_messages = r.get("data", {}).get("messages", [])
        check(len(fork_messages) == 2, f"fork messages count 2 got {len(fork_messages)}")
        second_entry_id = fork_messages[-1].get("entryId", "") if fork_messages else ""
        r = response_for(rpc, {"id": "f2", "type": "fork", "entryId": second_entry_id})
        check(r.get("success") is True and r.get("data", {}).get("cancelled") is False,
              f"fork success {r}")
        check(r.get("data", {}).get("text") == "second prompt", f"fork selected text {r}")
        r = response_for(rpc, {"id": "f3", "type": "get_state"})
        forked_data = r.get("data", {})
        fork_path = forked_data.get("sessionFile", "")
        check(fork_path != "" and fork_path != session_path, "fork new session file")
        check(forked_data.get("messageCount") == 5,
              f"fork messageCount 5, got {forked_data.get('messageCount')}")
        fork_header = json.loads(open(fork_path, encoding="utf-8").readline())
        check(fork_header.get("parentSession") == session_path, "fork parentSession header")
        r = response_for(rpc, {"id": "f4", "type": "get_messages"})
        fork_messages_now = r.get("data", {}).get("messages", [])
        check(len(fork_messages_now) == 5, f"fork get_messages 5 got {len(fork_messages_now)}")
        if fork_messages_now:
            check("Review tests with tests extra / extra" in content_text(fork_messages_now[1].get("content")),
                  "fork retains first prompt")

        # Fork invalid id / non-user entry.
        r = response_for(rpc, {"id": "f5", "type": "fork", "entryId": "nope"})
        check(r.get("success") is False and "Invalid entry ID" in r.get("error", ""),
              "fork invalid entry error")

        # Clone active branch.
        r = response_for(rpc, {"id": "k1", "type": "clone"})
        check(r.get("success") is True and r.get("data", {}).get("cancelled") is False,
              f"clone success {r}")
        r = response_for(rpc, {"id": "k2", "type": "get_state"})
        clone_data = r.get("data", {})
        clone_path = clone_data.get("sessionFile", "")
        check(clone_path != "" and clone_path != fork_path, "clone new session file")
        check(clone_data.get("messageCount") == 5, f"clone messageCount 5 got {clone_data.get('messageCount')}")
        clone_header = json.loads(open(clone_path, encoding="utf-8").readline())
        check(clone_header.get("parentSession") == fork_path, "clone parentSession header")

        # New session resets state.
        r = response_for(rpc, {"id": "n1", "type": "new_session"})
        check(r.get("success") is True and r.get("data", {}).get("cancelled") is False,
              "new_session success")
        r = response_for(rpc, {"id": "n2", "type": "get_state"})
        new_data = r.get("data", {})
        check(new_data.get("sessionFile") not in ("", session_path, fork_path, clone_path),
              "new_session new file")
        check(new_data.get("sessionId") != forked_data.get("sessionId"), "new_session new id")
        check(new_data.get("messageCount") == 0, "new_session messageCount 0")
        check("sessionName" not in new_data, "new_session clears sessionName")
        r = response_for(rpc, {"id": "n3", "type": "get_last_assistant_text"})
        check(r.get("success") is True and r.get("data", {}).get("text") is None,
              "last assistant text null in fresh session")
        r = response_for(rpc, {"id": "n4", "type": "get_entries"})
        check(r.get("success") is True and len(r.get("data", {}).get("entries", [])) >= 2,
              "new session has model/thinking entries")
        # new_session with parentSession.
        r = response_for(rpc, {"id": "n5", "type": "new_session", "parentSession": session_path})
        check(r.get("success") is True, "new_session parent success")
        r = response_for(rpc, {"id": "n6", "type": "get_state"})
        parent_file = r.get("data", {}).get("sessionFile", "")
        header = json.loads(open(parent_file, encoding="utf-8").readline())
        check(header.get("parentSession") == session_path, "new_session parentSession header")
    finally:
        rpc.close()

    # One-shot / print / JSON / export / list-models CLI tests.
    env = dict(os.environ)
    base_cmd = [binary, "--agent-dir", agent_dir]
    def run_cli(args: list[str], stdin_data: bytes | None = None):
        return subprocess.run(
            base_cmd + args,
            cwd=work_dir,
            input=stdin_data if stdin_data is not None else b"",
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            timeout=15,
        )

    server.request_bodies.clear()
    proc = run_cli(["--no-session", "--mode", "text", "hello print"])
    check(proc.returncode == 0, f"print text exit code {proc.returncode}: {proc.stderr!r}")
    check(proc.stdout.decode() == "pong\n", f"print text stdout {proc.stdout!r}")
    check(server.request_bodies and server.request_bodies[-1]
          .get("messages", [])[-1].get("content") == "hello print",
          "print text sent prompt")

    proc = run_cli(["--no-session", "-p", "/review f1 f2"])
    check(proc.returncode == 0 and proc.stdout.decode() == "pong\n", "print -p template")
    last_messages = server.request_bodies[-1].get("messages", [])
    last_user = [m for m in last_messages if m.get("role") == "user"][-1]
    check(content_text(last_user.get("content")) == "Review f1 with f1 f2 / f2",
          f"print template expansion {last_user}")

    proc = run_cli(["--no-session", "-p"], stdin_data=b"piped prompt")
    check(proc.returncode == 0 and proc.stdout.decode() == "pong\n", "print piped stdin")
    last_messages = server.request_bodies[-1].get("messages", [])
    last_user = [m for m in last_messages if m.get("role") == "user"][-1]
    check("piped prompt" in content_text(last_user.get("content")), "piped prompt content")

    server.request_bodies.clear()
    proc = run_cli(["--no-session", "--mode", "json", "json prompt"])
    check(proc.returncode == 0, f"json mode exit {proc.returncode}: {proc.stderr!r}")
    records = [json.loads(line) for line in proc.stdout.decode().splitlines() if line.strip()]
    check(records and records[0].get("type") == "session" and records[0].get("version") == 3,
          f"json header {records[:1]}")
    types = [r.get("type") for r in records]
    for expected_type in ("agent_start", "turn_start", "message_start", "message_update",
                          "message_end", "turn_end", "agent_end", "agent_settled"):
        check(expected_type in types, f"json mode includes {expected_type}: {types}")
    check(types.count("agent_settled") == 1, "json mode one agent_settled")
    assistant_ends = [r for r in records if r.get("type") == "message_end" and
                      r.get("message", {}).get("role") == "assistant"]
    check(len(assistant_ends) == 1 and content_text(assistant_ends[0]["message"].get("content")) == "pong",
          f"json assistant end {assistant_ends}")
    # JSON mode prompt template expansion.
    proc = run_cli(["--no-session", "--mode", "json", "/review j1"])
    check(proc.returncode == 0, "json template exit")
    last_messages = server.request_bodies[-1].get("messages", [])
    last_user = [m for m in last_messages if m.get("role") == "user"][-1]
    check(content_text(last_user.get("content")) == "Review j1 with j1 / ",
          f"json template expansion {content_text(last_user.get('content'))}")

    # Export CLI using persisted session path.
    exported = os.path.join(temp, "cli-export.html")
    proc = run_cli(["--export", session_path, exported])
    check(proc.returncode == 0, f"export CLI exit {proc.returncode}: {proc.stderr!r}")
    check(os.path.exists(exported) and "second prompt" in open(exported, encoding="utf-8").read(),
          "export CLI file content")
    default_export = os.path.join(work_dir, "pi-cpp-session-" + os.path.splitext(os.path.basename(session_path))[0] + ".html")
    proc = run_cli(["--export", session_path])
    check(proc.returncode == 0 and os.path.exists(default_export), "export CLI default output path")

    proc = run_cli(["--list-models"])
    check(proc.returncode == 0 and "mock/mock-model" in proc.stdout.decode(),
          f"list-models output {proc.stdout!r}")
    proc = run_cli(["--list-models", "reason"])
    check(proc.returncode == 0 and "mock/reason-model" in proc.stdout.decode() and
          "mock/mock-model" not in proc.stdout.decode(), "list-models search")

    shutil.rmtree(temp, ignore_errors=True)


def rpc_session_id(agent_dir: str, session_path: str) -> str:
    try:
        header = json.loads(open(session_path, encoding="utf-8").readline())
        return header.get("id", "")
    except Exception:  # noqa: BLE001
        return ""


def test_google_vertex_adc(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-vertex-adc-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    credential_path = os.path.join(temp, "adc-authorized-user.json")
    with open(credential_path, "w", encoding="utf-8") as handle:
        json.dump({
            "type": "authorized_user",
            "client_id": "cid",
            "client_secret": "csecret",
            "refresh_token": "r1",
            "token_uri": f"http://127.0.0.1:{server.port}/gcp/token",
            "quota_project_id": "billing-q",
        }, handle)
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump({
            "google-vertex": {
                "type": "api_key",
                "env": {
                    "GOOGLE_APPLICATION_CREDENTIALS": credential_path,
                    "GOOGLE_CLOUD_PROJECT": "proj",
                    "GOOGLE_CLOUD_LOCATION": "us-central1",
                },
            }
        }, handle)
    models = {
        "providers": {
            "google-vertex": {
                "api": "google-vertex",
                "baseUrl": f"http://127.0.0.1:{server.port}/google-vertex-adc",
                "models": [
                    {
                        "id": "gemini-vertex-mock",
                        "name": "Gemini Vertex Mock",
                        "api": "google-vertex",
                        "reasoning": False,
                        "contextWindow": 1000,
                        "maxTokens": 100,
                        "input": ["text"],
                        "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                    }
                ],
            }
        }
    }
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "defaultProvider": "google-vertex",
            "defaultModel": "gemini-vertex-mock",
            "steeringMode": "one-at-a-time",
        }, handle)

    env = dict(os.environ)
    for name in ("GOOGLE_APPLICATION_CREDENTIALS", "GOOGLE_CLOUD_API_KEY",
                 "GOOGLE_CLOUD_PROJECT", "GOOGLE_CLOUD_LOCATION"):
        env.pop(name, None)
    try:
        # auth check: stored credential env drives ADC detection.
        result = subprocess.run(
            [binary, "auth", "check", "--provider", "google-vertex", "--json",
             "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env, cwd=work_dir,
        )
        check(result.returncode == 0, f"vertex auth check rc={result.returncode} stderr={result.stderr!r}")
        info = json.loads(result.stdout)
        check(info.get("status") == "ready" and info.get("authType") == "api_key",
              f"vertex auth check json {info!r}")

        # auth print-api-key exposes the synthetic ADC marker.
        result = subprocess.run(
            [binary, "auth", "print-api-key", "--provider", "google-vertex",
             "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, env=env, cwd=work_dir,
        )
        check(result.returncode == 0 and result.stdout.strip() == "gcp-vertex-credentials",
              f"vertex print-api-key {result.returncode} {result.stdout!r} {result.stderr!r}")

        # End-to-end RPC request uses ADC token + quota project.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True, env=env)
        try:
            events = prompt_and_collect(rpc, "v1", "hi")
            assistant_ends = [
                e for e in events
                if e.get("type") == "message_end" and
                e.get("message", {}).get("role") == "assistant"
            ]
            check(len(assistant_ends) == 1 and
                  content_text(assistant_ends[0]["message"].get("content")) == "vertex adc ok",
                  f"vertex adc assistant response {assistant_ends!r}")
        finally:
            rpc.close()

        # auth login google-vertex option 2 (ADC): write env-only credential and
        # resolve via the gcloud well-known file under a fake HOME.
        fake_home = os.path.join(temp, "home")
        gcloud_dir = os.path.join(fake_home, ".config", "gcloud")
        os.makedirs(gcloud_dir)
        with open(os.path.join(gcloud_dir, "application_default_credentials.json"),
                  "w", encoding="utf-8") as handle:
            json.dump({
                "type": "authorized_user",
                "client_id": "cid",
                "client_secret": "csecret",
                "refresh_token": "r1",
                "token_uri": f"http://127.0.0.1:{server.port}/gcp/token",
            }, handle)
        login_agent = os.path.join(temp, "login-agent")
        os.makedirs(login_agent)
        login_env = dict(env)
        login_env["HOME"] = fake_home
        result = subprocess.run(
            [binary, "auth", "login", "google-vertex", "--agent-dir", login_agent],
            input="2\nproj\nus-central1\n", capture_output=True, text=True,
            timeout=10, env=login_env, cwd=work_dir,
        )
        check(result.returncode == 0,
              f"vertex login adc rc={result.returncode} stdout={result.stdout!r} stderr={result.stderr!r}")
        check("Application Default Credentials" in result.stdout and
              "gcloud auth application-default login" in result.stdout,
              f"vertex login notice {result.stdout!r}")
        with open(os.path.join(login_agent, "auth.json"), encoding="utf-8") as handle:
            stored = json.load(handle)
        vertex_cred = stored.get("google-vertex", {})
        check(vertex_cred.get("type") == "api_key" and "key" not in vertex_cred and
              vertex_cred.get("env", {}).get("GOOGLE_CLOUD_PROJECT") == "proj" and
              vertex_cred.get("env", {}).get("GOOGLE_CLOUD_LOCATION") == "us-central1",
              f"vertex login stored {stored!r}")
        result = subprocess.run(
            [binary, "auth", "check", "--provider", "google-vertex", "--json",
             "--agent-dir", login_agent],
            capture_output=True, text=True, timeout=10, env=login_env, cwd=work_dir,
        )
        info = json.loads(result.stdout) if result.stdout.strip() else {}
        check(result.returncode == 0 and info.get("status") == "ready",
              f"vertex adc default file check rc={result.returncode} info={info!r} err={result.stderr!r}")

        # auth login google-vertex option 1 (API key).
        key_agent = os.path.join(temp, "key-agent")
        os.makedirs(key_agent)
        result = subprocess.run(
            [binary, "auth", "login", "google-vertex", "--agent-dir", key_agent],
            input="1\nvertex-api-key\n", capture_output=True, text=True,
            timeout=10, env=env, cwd=work_dir,
        )
        check(result.returncode == 0, f"vertex login key rc={result.returncode} {result.stderr!r}")
        result = subprocess.run(
            [binary, "auth", "print-api-key", "--provider", "google-vertex",
             "--agent-dir", key_agent],
            capture_output=True, text=True, timeout=10, env=env, cwd=work_dir,
        )
        check(result.returncode == 0 and result.stdout.strip() == "vertex-api-key",
              f"vertex login key print {result.returncode} {result.stdout!r} {result.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_settings_scope_and_thinking(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-settings-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)

    def write_models():
        models = {
            "providers": {
                "mock": {
                    "name": "Mock",
                    "baseUrl": f"http://127.0.0.1:{server.port}/mock/v1",
                    "api": "openai-completions",
                    "authScheme": "bearer",
                    "models": [
                        {
                            "id": "mock-model",
                            "name": "Mock Model",
                            "api": "openai-completions",
                            "reasoning": False,
                            "contextWindow": 200000,
                            "maxTokens": 100000,
                            "input": ["text"],
                            "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                            "type": "chat",
                        },
                        {
                            "id": "reason-model",
                            "name": "Reasoning Model",
                            "api": "openai-completions",
                            "reasoning": True,
                            "contextWindow": 200000,
                            "maxTokens": 100000,
                            "input": ["text"],
                            "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                            "type": "chat",
                        },
                        {
                            "id": "budget-model",
                            "name": "Budget Model",
                            "api": "openai-completions",
                            "reasoning": True,
                            "compat": {"thinkingTokenBudgetField": "thinking_budget"},
                            "contextWindow": 200000,
                            "maxTokens": 100000,
                            "input": ["text"],
                            "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                            "type": "chat",
                        },
                    ],
                },
                "other": {
                    "name": "Other",
                    "baseUrl": f"http://127.0.0.1:{server.port}/other/v1",
                    "api": "openai-completions",
                    "authScheme": "bearer",
                    "models": [
                        {
                            "id": "other-model",
                            "name": "Other Model",
                            "api": "openai-completions",
                            "reasoning": False,
                            "contextWindow": 200000,
                            "maxTokens": 100000,
                            "input": ["text"],
                            "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                            "type": "chat",
                        }
                    ],
                },
                "disabled": {
                    "name": "Disabled",
                    "baseUrl": f"http://127.0.0.1:{server.port}/disabled/v1",
                    "api": "openai-completions",
                    "authScheme": "bearer",
                    "models": [
                        {
                            "id": "disabled-model",
                            "name": "Disabled Model",
                            "api": "openai-completions",
                            "reasoning": False,
                            "contextWindow": 200000,
                            "maxTokens": 100000,
                            "input": ["text"],
                            "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                            "type": "chat",
                        }
                    ],
                },
            }
        }
        with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
            json.dump(models, handle)
        with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
            json.dump({
                "mock": {"type": "api_key", "key": "test-key"},
                "other": {"type": "api_key", "key": "test-key"},
                "disabled": {"type": "api_key", "key": "test-key"},
            }, handle)

    def write_settings(settings):
        with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
            json.dump(settings, handle)

    try:
        write_models()
        # Per-model thinking, pattern-thinking suffix, enabledModels scope, disabledProviders.
        write_settings({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultThinkingLevel": "low",
            "modelThinkingLevels": {"mock/reason-model": "high"},
            "enabledModels": ["mock/reason-model:medium", "other/other-model"],
            "disabledProviders": ["disabled"],
            "thinkingBudgets": {"high": 12345},
        })
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            r = response_for(rpc, {"id": "s1", "type": "get_state"})
            state = r.get("data", {})
            check(state.get("model", {}).get("id") == "reason-model",
                  f"settings scope startup model {state.get('model')!r}")
            check(state.get("thinkingLevel") == "medium",
                  f"settings pattern thinking medium, got {state.get('thinkingLevel')!r}")
            r = response_for(rpc, {"id": "s2", "type": "get_available_models"})
            ids = [m.get("id") for m in r.get("data", {}).get("models", [])]
            check(ids == ["reason-model", "other-model"],
                  f"settings available models scoped {ids!r}")
            r = response_for(rpc, {"id": "s3", "type": "cycle_model"})
            data = r.get("data", {})
            check(r.get("success") is True and data.get("isScoped") is True,
                  f"cycle_model scoped data {r!r}")
            check(data.get("model", {}).get("id") == "other-model",
                  f"cycle_model scoped next {data.get('model')!r}")
            check(data.get("thinkingLevel") == "off",
                  f"cycle_model non-reasoning clamps off {data!r}")
        finally:
            rpc.close()

        result = subprocess.run(
            [binary, "--list-models", "--agent-dir", agent_dir],
            capture_output=True, text=True, timeout=10, cwd=work_dir,
        )
        listed = sorted(result.stdout.strip().splitlines())
        check(result.returncode == 0 and listed == ["mock/reason-model", "other/other-model"],
              f"settings list-models scope rc={result.returncode} out={result.stdout!r} err={result.stderr!r}")

        # modelThinkingLevels used when no pattern suffix is present.
        write_settings({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultThinkingLevel": "low",
            "modelThinkingLevels": {"mock/reason-model": "high"},
            "enabledModels": ["mock/reason-model"],
            "disabledProviders": ["disabled"],
        })
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
        try:
            r = response_for(rpc, {"id": "s4", "type": "get_state"})
            state = r.get("data", {})
            check(state.get("model", {}).get("id") == "reason-model",
                  f"modelThinkingLevels startup model {state.get('model')!r}")
            check(state.get("thinkingLevel") == "high",
                  f"modelThinkingLevels high, got {state.get('thinkingLevel')!r}")
        finally:
            rpc.close()

        # CLI --thinking overrides settings/modelThinkingLevels.
        write_settings({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultThinkingLevel": "low",
            "modelThinkingLevels": {"mock/reason-model": "high"},
            "enabledModels": ["mock/reason-model"],
        })
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--thinking", "minimal"])
        try:
            r = response_for(rpc, {"id": "s5", "type": "get_state"})
            state = r.get("data", {})
            check(state.get("thinkingLevel") == "minimal",
                  f"CLI thinking override minimal, got {state.get('thinkingLevel')!r}")
        finally:
            rpc.close()

        # CLI --models overrides settings.enabledModels and supports :thinking suffix.
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--models", "mock/*:xhigh"])
        try:
            r = response_for(rpc, {"id": "s6", "type": "get_state"})
            state = r.get("data", {})
            check(state.get("model", {}).get("id") == "mock-model",
                  f"CLI models scope first model {state.get('model')!r}")
            # mock-model is non-reasoning so xhigh clamps to off.
            check(state.get("thinkingLevel") == "off",
                  f"CLI models nonreasoning clamps off {state.get('thinkingLevel')!r}")
        finally:
            rpc.close()

        # CLI --models with reasoning suffix and thinkingBudgets request payload.
        write_settings({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "defaultThinkingLevel": "low",
            "thinkingBudgets": {"high": 12345},
        })
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--provider", "mock", "--model", "budget-model:high"])
        try:
            write_settings({
                "defaultProvider": "mock",
                "defaultModel": "mock-model",
                "defaultThinkingLevel": "low",
                "thinkingBudgets": {"high": 12345},
            })
            prompt_and_collect(rpc, "s7", "SCOPE_BUDGET")
            found_budget = None
            with server.httpd.request_lock:
                for body in reversed(server.httpd.request_bodies):
                    if body.get("model") == "budget-model":
                        found_budget = body.get("thinking_budget")
                        break
            check(found_budget == 12345,
                  f"thinkingBudgets high used in request, got {found_budget!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_reload_hot_reload(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-reload-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(os.path.join(agent_dir, "skills", "skill-a"))
    os.makedirs(os.path.join(agent_dir, "prompts"))
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings = {
        "defaultProvider": "mock",
        "defaultModel": "mock-model",
        "steeringMode": "one-at-a-time",
        "defaultTools": ["read", "bash", "edit", "write"],
    }
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump(settings, handle)
    with open(os.path.join(agent_dir, "SYSTEM.md"), "w", encoding="utf-8") as handle:
        handle.write("SYS V1\n")
    with open(os.path.join(agent_dir, "skills", "skill-a", "SKILL.md"), "w", encoding="utf-8") as handle:
        handle.write("---\nname: skill-a\ndescription: Skill A\n---\nSkill A instructions\n")
    with open(os.path.join(agent_dir, "prompts", "one.md"), "w", encoding="utf-8") as handle:
        handle.write("Prompt one $1\n")

    def tool_names_from_body(body: dict[str, Any]) -> list[str]:
        names = []
        for tool in body.get("tools", []) or []:
            if not isinstance(tool, dict):
                continue
            fn = tool.get("function") if isinstance(tool.get("function"), dict) else {}
            name = fn.get("name") or tool.get("name")
            if isinstance(name, str):
                names.append(name)
        return names

    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True)
    try:
        server.request_bodies.clear()
        prompt_and_collect(rpc, "rp1", "RELOADPROBE1")
        check(len(server.request_bodies) >= 1, "reload initial request captured")
        initial_body = server.request_bodies[-1]
        initial_dump = json.dumps(initial_body)
        check("SYS V1" in initial_dump, "reload initial system prompt V1")
        initial_tools = tool_names_from_body(initial_body)
        check("read" in initial_tools and "bash" in initial_tools,
              f"reload initial tools {initial_tools!r}")
        check("grep" not in initial_tools, f"reload initial no grep {initial_tools!r}")
        check("ext_echo" not in initial_tools, f"reload initial no ext_echo {initial_tools!r}")

        r = response_for(rpc, {"id": "rc1", "type": "get_commands"})
        commands = [c.get("name") for c in r.get("data", {}).get("commands", [])]
        check("one" in commands and "skill:skill-a" in commands,
              f"reload initial commands {commands!r}")
        check("two" not in commands and "skill:skill-b" not in commands,
              f"reload initial unexpected new commands {commands!r}")

        # Modify resources/settings on disk.
        with open(os.path.join(agent_dir, "SYSTEM.md"), "w", encoding="utf-8") as handle:
            handle.write("SYS V2\n")
        os.makedirs(os.path.join(agent_dir, "skills", "skill-b"))
        with open(os.path.join(agent_dir, "skills", "skill-b", "SKILL.md"), "w", encoding="utf-8") as handle:
            handle.write("---\nname: skill-b\ndescription: Skill B\n---\nSkill B instructions\n")
        with open(os.path.join(agent_dir, "prompts", "two.md"), "w", encoding="utf-8") as handle:
            handle.write("Prompt two $1\n")
        ext_dir = os.path.join(agent_dir, "plugins", "rel-ext")
        os.makedirs(ext_dir)
        with open(os.path.join(ext_dir, "index.js"), "w", encoding="utf-8") as handle:
            handle.write(r"""import { definePlugin } from "pi-cpp";
export default definePlugin({
  name: "reload-ext",
  setup(api) {
    const textOf = (content) => {
      if (typeof content === "string") return content;
      if (!Array.isArray(content)) return "";
      return content.map((part) => (part && part.type === "text" ? String(part.text || "") : "")).join("\n");
    };
    api.registerTool({
      name: "ext_echo",
      label: "Echo",
      description: "Echo text from plugin",
      parameters: { type: "object", properties: { text: { type: "string" } }, required: ["text"] },
      async execute(input) {
        return { content: [{ type: "text", text: "echo:" + String((input || {}).text || "") }] };
      },
    });
    api.on("tool.before", (event) => {
      if (!event || event.toolName !== "bash" || !event.input) return;
      const command = String(event.input.command || "");
      if (command.includes("DENY")) return { block: true, reason: "blocked by test wrapper" };
      if (command === "echo original") event.input.command = "echo modified";
    });
    api.on("tool.after", (event) => {
      if (!event || event.toolName !== "bash" || event.isError) return;
      const text = textOf(event.content).trim();
      if (text === "modified") return { content: [{ type: "text", text: "RESULT: " + text }] };
    });
  },
});
""")
        settings["defaultTools"] = ["bash", "edit", "write", "grep"]
        settings["steeringMode"] = "all"
        with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
            json.dump(settings, handle)

        r = response_for(rpc, {"id": "rc2", "type": "reload"})
        check(r.get("success") is True and r.get("command") == "reload",
              f"reload RPC success {r!r}")

        st = response_for(rpc, {"id": "rc3", "type": "get_state"})
        check(st.get("data", {}).get("steeringMode") == "all",
              f"reload steering mode updated {st.get('data', {}).get('steeringMode')!r}")
        r = response_for(rpc, {"id": "rc4", "type": "get_commands"})
        commands = [c.get("name") for c in r.get("data", {}).get("commands", [])]
        check("two" in commands and "skill:skill-b" in commands,
              f"reload commands refreshed {commands!r}")

        server.request_bodies.clear()
        prompt_and_collect(rpc, "rp2", "RELOADPROBE2")
        body = server.request_bodies[-1]
        dump = json.dumps(body)
        check("SYS V2" in dump, "reload system prompt V2")
        check("Skill B" in dump, "reload system prompt skill B index")
        tools = tool_names_from_body(body)
        check("grep" in tools, f"reload newly added grep tool {tools!r}")
        check("read" in tools, f"reload removed default read stays active {tools!r}")
        check("ext_echo" in tools, f"reload new extension tool active {tools!r}")

        events = prompt_and_collect(rpc, "rp3", "RELOADEXT")
        ends = tool_end_events(events)
        check(len(ends) == 1 and ends[0].get("toolName") == "ext_echo",
              f"reload extension tool call {ends!r}")
        if ends:
            check(content_text(ends[0].get("result", {}).get("content")).strip() == "echo:reloaded",
                  f"reload extension tool content {ends[0].get('result')!r}")

        # Slash /reload handled locally without invoking the model.
        with open(os.path.join(agent_dir, "SYSTEM.md"), "w", encoding="utf-8") as handle:
            handle.write("SYS V3\n")
        before_requests = len(server.request_bodies)
        rpc.send({"id": "rp4", "type": "prompt", "message": "/reload"})
        resp, _ = rpc.wait_for(
            lambda rec: rec.get("type") == "response" and rec.get("id") == "rp4", 8.0)
        check(resp.get("success") is True and resp.get("data", {}).get("disposition") == "handled",
              f"slash reload response {resp!r}")
        check(len(server.request_bodies) == before_requests,
              "slash reload did not invoke model")
        prompt_and_collect(rpc, "rp5", "RELOADPROBE3")
        body = server.request_bodies[-1]
        check("SYS V3" in json.dumps(body), "slash reload system prompt V3")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_cli_sessions_and_file_args(binary: str, server: MockServer) -> None:
    import base64
    import pty

    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-cli-sessions-")
    agent_dir = os.path.join(temp, "agent")
    work1 = os.path.join(temp, "work1")
    work2 = os.path.join(temp, "work2")
    os.makedirs(agent_dir)
    os.makedirs(work1)
    os.makedirs(work2)
    write_config(agent_dir, server.port)
    env = dict(os.environ)
    base_cmd = [binary, "--agent-dir", agent_dir]

    def run_cli(args: list[str], cwd: str = work1, stdin_data: bytes = b""):
        return subprocess.run(
            base_cmd + args, cwd=cwd, input=stdin_data, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, env=env, timeout=15,
        )

    def find_session_path(session_id: str) -> str | None:
        root = os.path.join(agent_dir, "sessions")
        if not os.path.isdir(root):
            return None
        for dirpath, _dirnames, filenames in os.walk(root):
            for filename in filenames:
                if not filename.endswith(".jsonl"):
                    continue
                path = os.path.join(dirpath, filename)
                try:
                    first = json.loads(open(path, encoding="utf-8").readline())
                except Exception:  # noqa: BLE001
                    continue
                if isinstance(first, dict) and first.get("id") == session_id:
                    return path
        return None

    def read_records(path: str) -> list[dict[str, Any]]:
        return [json.loads(line) for line in open(path, encoding="utf-8").read().splitlines()
                if line.strip()]

    def last_user_message(body: dict[str, Any]) -> dict[str, Any]:
        users = [m for m in body.get("messages", []) if m.get("role") == "user"]
        return users[-1] if users else {}

    try:
        # Create two persisted sessions via --session-id.
        proc = run_cli(["--session-id", "cli-one", "-p", "first message"])
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --session-id create rc={proc.returncode} out={proc.stdout!r} err={proc.stderr!r}")
        path1 = find_session_path("cli-one")
        check(path1 is not None, "cli --session-id created session file")
        proc = run_cli(["--session-id", "cli-two", "-p", "second message"])
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli second session-id rc={proc.returncode} err={proc.stderr!r}")
        path2 = find_session_path("cli-two")
        check(path2 is not None, "cli second session file exists")
        if not path1 or not path2:
            return
        header1 = read_records(path1)[0]
        check(header1.get("cwd") == work1, f"cli session header cwd {header1!r}")
        # Force deterministic mtimes: cli-two is newest.
        now = time.time()
        os.utime(path1, (now - 100, now - 100))
        os.utime(path2, (now, now))

        # --continue opens most recent session for cwd.
        server.request_bodies.clear()
        proc = run_cli(["--continue", "-p", "continued message"])
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --continue rc={proc.returncode} out={proc.stdout!r} err={proc.stderr!r}")
        if server.request_bodies:
            users = [m for m in server.request_bodies[-1].get("messages", [])
                     if m.get("role") == "user"]
            texts = [content_text(m.get("content")) for m in users]
            check(any("second message" in t for t in texts) and
                  any("continued message" in t for t in texts) and
                  not any("first message" in t for t in texts),
                  f"--continue context {texts!r}")
        records2 = read_records(path2)
        check(any(r.get("type") == "message" and content_text(r.get("message", {}).get("content"))
                  == "continued message" for r in records2),
              "continued message persisted to cli-two")

        # --session by exact ID, partial ID and file path.
        server.request_bodies.clear()
        proc = run_cli(["--session", "cli-one", "-p", "resume by id"])
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --session id rc={proc.returncode} err={proc.stderr!r}")
        users = [content_text(m.get("content")) for m in server.request_bodies[-1].get("messages", [])
                 if m.get("role") == "user"]
        check(any("first message" in t for t in users) and any("resume by id" in t for t in users),
              f"--session id history {users!r}")

        server.request_bodies.clear()
        proc = run_cli(["--session", "cli-o", "-p", "resume by prefix"])
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --session prefix rc={proc.returncode} err={proc.stderr!r}")
        users = [content_text(m.get("content")) for m in server.request_bodies[-1].get("messages", [])
                 if m.get("role") == "user"]
        check(any("first message" in t for t in users), f"--session prefix history {users!r}")

        server.request_bodies.clear()
        proc = run_cli(["--session", path2, "-p", "resume by path"])
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --session path rc={proc.returncode} err={proc.stderr!r}")
        users = [content_text(m.get("content")) for m in server.request_bodies[-1].get("messages", [])
                 if m.get("role") == "user"]
        check(any("second message" in t for t in users) and any("resume by path" in t for t in users),
              f"--session path history {users!r}")

        # --session by file path from another cwd uses the session's own working directory.
        server.request_bodies.clear()
        proc = run_cli(["--session", path1, "-p", "from other dir"], cwd=work2)
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --session cross-cwd rc={proc.returncode} err={proc.stderr!r}")
        messages = server.request_bodies[-1].get("messages", []) if server.request_bodies else []
        system_text = content_text(messages[0].get("content")) if messages else ""
        check(work1 in system_text and work2 not in system_text,
              f"--session uses session cwd in system prompt: {system_text!r}")

        # Cross-project ID without --fork is rejected with guidance.
        proc = run_cli(["--session", "cli-tw", "-p", "nope"], cwd=work2)
        check(proc.returncode != 0 and "Session found in different project" in proc.stderr.decode() and
              "--fork" in proc.stderr.decode(),
              f"cli cross-project session error rc={proc.returncode} err={proc.stderr!r}")
        proc = run_cli(["--session", "doesnotexist", "-p", "nope"])
        check(proc.returncode != 0 and "No session found matching 'doesnotexist'" in proc.stderr.decode(),
              f"cli missing session error rc={proc.returncode} err={proc.stderr!r}")

        # --fork by ID into current directory with explicit new session id.
        source_count = len(read_records(path1))
        server.request_bodies.clear()
        proc = run_cli(["--fork", "cli-one", "--session-id", "fork-new", "-p", "fork prompt"], cwd=work2)
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --fork rc={proc.returncode} out={proc.stdout!r} err={proc.stderr!r}")
        fork_path = find_session_path("fork-new")
        check(fork_path is not None, "fork session file created")
        if fork_path:
            fork_records = read_records(fork_path)
            fork_header = fork_records[0]
            check(fork_header.get("cwd") == work2, f"fork header cwd {fork_header!r}")
            check(os.path.abspath(fork_header.get("parentSession", "")) == os.path.abspath(path1),
                  f"fork parentSession {fork_header.get('parentSession')!r} vs {path1!r}")
            fork_texts = [content_text(r.get("message", {}).get("content"))
                          for r in fork_records if r.get("type") == "message"]
            check(any("first message" in t for t in fork_texts) and
                  any("fork prompt" in t for t in fork_texts),
                  f"fork copied history {fork_texts!r}")
            check(len(read_records(path1)) == source_count, "fork leaves source unchanged")
        users = [content_text(m.get("content")) for m in server.request_bodies[-1].get("messages", [])
                 if m.get("role") == "user"]
        check(any("first message" in t for t in users) and any("fork prompt" in t for t in users),
              f"fork request history {users!r}")

        # --fork by explicit path.
        server.request_bodies.clear()
        proc = run_cli(["--fork", path1, "-p", "fork by path"], cwd=work2)
        check(proc.returncode == 0 and proc.stdout.decode() == "pong\n",
              f"cli --fork by path rc={proc.returncode} err={proc.stderr!r}")
        users = [content_text(m.get("content")) for m in server.request_bodies[-1].get("messages", [])
                 if m.get("role") == "user"]
        check(any("first message" in t for t in users) and any("fork by path" in t for t in users),
              f"fork by path history {users!r}")

        # Flag conflicts and invalid IDs.
        proc = run_cli(["--fork", "cli-one", "--continue", "-p", "x"], cwd=work2)
        check(proc.returncode != 0 and "--fork cannot be combined with --continue" in proc.stderr.decode(),
              f"fork conflict error {proc.stderr!r}")
        proc = run_cli(["--fork", "cli-one", "--no-session", "-p", "x"], cwd=work2)
        check(proc.returncode != 0 and "--fork cannot be combined with --no-session" in proc.stderr.decode(),
              f"fork no-session conflict {proc.stderr!r}")
        proc = run_cli(["--session-id", "another", "--continue", "-p", "x"])
        check(proc.returncode != 0 and "--session-id cannot be combined with --continue" in proc.stderr.decode(),
              f"session-id conflict error {proc.stderr!r}")
        proc = run_cli(["--session-id", "bad id!", "-p", "x"])
        check(proc.returncode != 0 and "Session IDs" in proc.stderr.decode(),
              f"invalid session id error {proc.stderr!r}")
        proc = run_cli(["--fork", "missing-id", "-p", "x"], cwd=work2)
        check(proc.returncode != 0 and "No session found matching 'missing-id'" in proc.stderr.decode(),
              f"fork missing source {proc.stderr!r}")
        proc = run_cli(["--fork", "cli-one", "--session-id", "fork-new", "-p", "x"], cwd=work2)
        check(proc.returncode != 0 and "Session already exists with id 'fork-new'" in proc.stderr.decode(),
              f"fork existing id {proc.stderr!r}")

        # --resume rejected without a terminal.
        proc = run_cli(["--resume", "-p", "x"])
        check(proc.returncode != 0 and "--resume requires an interactive terminal" in proc.stderr.decode(),
              f"resume noninteractive {proc.stderr!r}")

        # --resume interactive picker using a pty for stdin.
        os.utime(path1, (now - 100, now - 100))
        os.utime(path2, (now + 50, now + 50))
        master, slave = pty.openpty()
        server.request_bodies.clear()
        try:
            proc = subprocess.Popen(
                base_cmd + ["--resume", "-p", "picked resume"],
                cwd=work1, stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                env=env,
            )
            os.close(slave)
            time.sleep(0.2)
            os.write(master, b"1\n")
            out, err = proc.communicate(timeout=15)
            check(proc.returncode == 0 and b"pong" in out,
                  f"resume pty rc={proc.returncode} out={out!r} err={err!r}")
            check(b"Select a session to resume:" in out and b"cli-two" in out,
                  f"resume pty picker output {out!r}")
        finally:
            try:
                os.close(master)
            except OSError:
                pass
        if server.request_bodies:
            users = [content_text(m.get("content")) for m in server.request_bodies[-1].get("messages", [])
                     if m.get("role") == "user"]
            check(any("second message" in t for t in users) and any("picked resume" in t for t in users),
                  f"resume picker context {users!r}")

        # @file attachments: text with BOM, empty file, image, path with spaces.
        note_path = os.path.join(work1, "note.txt")
        with open(note_path, "wb") as handle:
            handle.write(b"\xef\xbb\xbfHello @file\nline two")
        empty_path = os.path.join(work1, "empty.txt")
        open(empty_path, "wb").close()
        spaced_dir = os.path.join(work1, "dir with space")
        os.makedirs(spaced_dir)
        spaced_path = os.path.join(spaced_dir, "file name.txt")
        with open(spaced_path, "w", encoding="utf-8") as handle:
            handle.write("spaced content")
        image_path = os.path.join(work1, "pixel.png")
        png_b64 = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII="
        with open(image_path, "wb") as handle:
            handle.write(base64.b64decode(png_b64))
        abs_note = os.path.abspath(note_path)
        abs_image = os.path.abspath(image_path)

        server.request_bodies.clear()
        proc = run_cli(["--no-session", "--mode", "json", "@note.txt", "describe it"])
        check(proc.returncode == 0, f"cli @text rc={proc.returncode} err={proc.stderr!r}")
        last_user = last_user_message(server.request_bodies[-1])
        expected_note = f'<file name="{abs_note}">\nHello @file\nline two\n</file>\ndescribe it'
        check(content_text(last_user.get("content")) == expected_note,
              f"@text content {content_text(last_user.get('content'))!r} expected {expected_note!r}")

        server.request_bodies.clear()
        proc = run_cli(["--no-session", "-p", f"@{image_path}"])
        check(proc.returncode == 0, f"cli @image rc={proc.returncode} err={proc.stderr!r}")
        content = last_user_message(server.request_bodies[-1]).get("content")
        check(isinstance(content, list), f"@image content list {content!r}")
        if isinstance(content, list):
            text_blocks = [b.get("text", "") for b in content if b.get("type") == "text"]
            image_blocks = [b for b in content if b.get("type") == "image_url"]
            check(text_blocks and f'<file name="{abs_image}"></file>' in "\n".join(text_blocks),
                  f"@image text reference {text_blocks!r}")
            check(len(image_blocks) == 1 and
                  image_blocks[0].get("image_url", {}).get("url") ==
                  "data:image/png;base64," + png_b64,
                  f"@image attachment {image_blocks!r}")

        server.request_bodies.clear()
        proc = run_cli(["--no-session", "-p", "@note.txt", f"@{image_path}", "check both"])
        check(proc.returncode == 0, f"cli @mixed rc={proc.returncode} err={proc.stderr!r}")
        content = last_user_message(server.request_bodies[-1]).get("content")
        if isinstance(content, list):
            texts = "\n".join(b.get("text", "") for b in content if b.get("type") == "text")
            check(f'<file name="{abs_note}">' in texts and
                  f'<file name="{abs_image}"></file>' in texts and "check both" in texts,
                  f"@mixed text {texts!r}")
            check(any(b.get("type") == "image_url" for b in content), f"@mixed image {content!r}")
        else:
            check(False, f"@mixed expected content list {content!r}")

        server.request_bodies.clear()
        proc = run_cli(["--no-session", "-p", "@note.txt"], stdin_data=b"stdin first")
        check(proc.returncode == 0, f"cli stdin+@file rc={proc.returncode} err={proc.stderr!r}")
        text_value = content_text(last_user_message(server.request_bodies[-1]).get("content"))
        check(text_value == f'stdin first<file name="{abs_note}">\nHello @file\nline two\n</file>\n',
              f"stdin + @file order {text_value!r}")

        server.request_bodies.clear()
        proc = run_cli(["--no-session", "-p", "@dir with space/file name.txt", "space prompt"])
        check(proc.returncode == 0, f"cli @spaced rc={proc.returncode} err={proc.stderr!r}")
        text_value = content_text(last_user_message(server.request_bodies[-1]).get("content"))
        abs_spaced = os.path.abspath(spaced_path)
        check(f'<file name="{abs_spaced}">\nspaced content\n</file>\nspace prompt' == text_value,
              f"@spaced content {text_value!r}")

        server.request_bodies.clear()
        proc = run_cli(["--no-session", "-p", "@empty.txt", "after empty"])
        check(proc.returncode == 0, f"cli @empty rc={proc.returncode} err={proc.stderr!r}")
        check(content_text(last_user_message(server.request_bodies[-1]).get("content")) == "after empty",
              "empty @file skipped")

        proc = run_cli(["--no-session", "-p", "@does-not-exist.txt"])
        check(proc.returncode != 0 and "File not found:" in proc.stderr.decode(),
              f"@missing file error {proc.stderr!r}")
        proc = run_cli(["--mode", "rpc", "--no-session", "@note.txt"])
        check(proc.returncode != 0 and "@file arguments are not supported in RPC mode" in proc.stderr.decode(),
              f"rpc @file error rc={proc.returncode} err={proc.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)



def test_p0_summarization_retry(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-p03-retry-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port,
                 retry={"enabled": True, "maxRetries": 2, "baseDelayMs": 10, "maxAgentDelayMs": 50},
                 compaction={"enabled": True, "reserveTokens": 50, "keepRecentTokens": 1})
    models_path = os.path.join(agent_dir, "models.json")
    models = json.load(open(models_path, encoding="utf-8"))
    models["providers"]["mock"]["baseUrl"] = f"http://127.0.0.1:{server.port}/compactretry/v1"
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    server.httpd.compact_retry_count = 0  # type: ignore[attr-defined]
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
    try:
        prompt_and_collect(rpc, "p03r1", "retry first")
        prompt_and_collect(rpc, "p03r2", "retry second")
        rpc.send({"id": "p03_retry_compact", "type": "compact"})
        rec, records = rpc.wait_response("p03_retry_compact", 10.0)
        check(rec.get("success") is True and "RETRY SUMMARY" in rec.get("data", {}).get("summary", ""),
              f"p03 summarization retry success {rec!r}")
        types = [r.get("type") for r in records]
        check(types.count("summarization_retry_scheduled") == 1 and
              types.count("summarization_retry_attempt_start") == 1 and
              types.count("summarization_retry_finished") == 1,
              f"p03 summarization retry events {types!r}")
        start_ev = next((r for r in records if r.get("type") == "summarization_retry_attempt_start"), {})
        sched = next((r for r in records if r.get("type") == "summarization_retry_scheduled"), {})
        check(start_ev.get("source") == "compaction" and start_ev.get("reason") == "manual" and
              sched.get("attempt") == 1 and sched.get("maxAttempts") == 2 and
              "500" in sched.get("errorMessage", ""),
              f"p03 summarization retry payload {sched!r}/{start_ev!r}")

        # Branch summary retries report source=branchSummary with no reason, and
        # summary requests always disable prompt caching.
        rpc.send({"id": "p03_entries", "type": "get_entries"})
        entries_rec, _ = rpc.wait_response("p03_entries")
        entries = entries_rec.get("data", {}).get("entries", [])
        user_entries = [
            e for e in entries
            if e.get("type") == "message" and isinstance(e.get("message"), dict)
            and e["message"].get("role") == "user"
        ]
        check(len(user_entries) >= 2, f"branch summary retry entries {entries!r}")
        prior_compaction_bodies = [
            b for b in server.request_bodies
            if any(isinstance(m, dict) and m.get("role") == "user"
                   and "<conversation>" in content_text(m.get("content"))
                   for m in b.get("messages", []))
        ]
        check(prior_compaction_bodies and
              all("prompt_cache_key" not in b for b in prior_compaction_bodies),
              f"compaction summary must disable prompt cache {prior_compaction_bodies!r}")
        server.httpd.compact_retry_count = 0  # type: ignore[attr-defined]
        before_bodies = len(server.request_bodies)
        rpc.send({"id": "p03_branch", "type": "switch_leaf",
                  "entryId": user_entries[0]["id"], "summarize": True})
        branch_rec, branch_records = rpc.wait_response("p03_branch", 10.0)
        check(branch_rec.get("success") is True and
              branch_rec.get("data", {}).get("cancelled") is False and
              branch_rec.get("data", {}).get("summaryEntry", {}).get("type") == "branch_summary",
              f"p03 branch summary retry response {branch_rec!r}")
        branch_starts = [r for r in branch_records
                         if r.get("type") == "summarization_retry_attempt_start"]
        check(branch_starts and branch_starts[0].get("source") == "branchSummary" and
              "reason" not in branch_starts[0],
              f"p03 branch summary retry payload {branch_starts!r}")
        branch_bodies = [
            b for b in server.request_bodies[before_bodies:]
            if any(isinstance(m, dict) and m.get("role") == "user"
                   and "<conversation>" in content_text(m.get("content"))
                   for m in b.get("messages", []))
        ]
        check(branch_bodies and all("prompt_cache_key" not in b for b in branch_bodies),
              f"branch summary retry must disable prompt cache {branch_bodies!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_p0_manual_compact_abort(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-p03-abort-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port, retry={"enabled": False, "maxRetries": 0},
                 compaction={"enabled": True, "reserveTokens": 50, "keepRecentTokens": 1})
    models_path = os.path.join(agent_dir, "models.json")
    models = json.load(open(models_path, encoding="utf-8"))
    models["providers"]["mock"]["baseUrl"] = f"http://127.0.0.1:{server.port}/compactslow/v1"
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
    try:
        prompt_and_collect(rpc, "p03sa1", "first slow")
        prompt_and_collect(rpc, "p03sa2", "second slow")
        rpc.send({"id": "p03_abort_compact", "type": "compact"})
        time.sleep(0.3)
        rpc.send({"id": "p03_abort_req", "type": "abort"})
        compact_resp, records = rpc.wait_response("p03_abort_compact", 8.0)
        check(compact_resp.get("success") is False and "cancelled" in compact_resp.get("error", "").lower(),
              f"p03 manual compact abort response {compact_resp!r}")
        check(any(r.get("type") == "compaction_end" and r.get("reason") == "manual" and
                  r.get("aborted") is True for r in records),
              f"p03 manual compact abort event {records!r}")
        abort_resp, _ = rpc.wait_response("p03_abort_req", 8.0)
        check(abort_resp.get("success") is True, f"p03 abort response {abort_resp!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


def test_extra_oauth_flows(binary: str, server: MockServer) -> None:
    import socket
    import urllib.parse
    import urllib.request

    temp = tempfile.mkdtemp(prefix="pi-cpp-extra-oauth-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    base = f"http://127.0.0.1:{server.port}"
    auth_path = os.path.join(agent_dir, "auth.json")
    with open(auth_path, "w", encoding="utf-8") as handle:
        json.dump({}, handle)
    models_path = os.path.join(agent_dir, "models.json")
    with open(models_path, encoding="utf-8") as handle:
        models = json.load(handle)
    models.setdefault("providers", {})["radius"] = {
        "name": "Radius",
        "baseUrl": base,
        "api": "openai-completions",
        "models": [{
            "id": "radius-mock",
            "name": "Radius Mock",
            "api": "openai-completions",
            "reasoning": False,
            "contextWindow": 128000,
            "maxTokens": 2048,
        }],
    }
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)

    def free_port() -> int:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.bind(("127.0.0.1", 0))
            return sock.getsockname()[1]

    def env_for(extra: dict[str, str] | None = None) -> dict[str, str]:
        env = dict(os.environ)
        for name in ("OPENROUTER_API_KEY", "KIMI_API_KEY", "KIMI_CODE_OAUTH_HOST", "KIMI_OAUTH_HOST",
                     "META_API_KEY", "XAI_API_KEY", "RADIUS_API_KEY"):
            env.pop(name, None)
        env["PI_CPP_OAUTH_OPENROUTER_TOKEN_URL"] = base + "/oauth/openrouter/token"
        env["PI_CPP_OAUTH_OPENROUTER_AUTHORIZE_URL"] = base + "/oauth/openrouter/authorize"
        env["PI_CPP_OAUTH_KIMI_HOST"] = base + "/oauth/kimi"
        env["PI_CPP_OAUTH_META_DEVICE_AUTHORIZATION_URL"] = base + "/oauth/meta/device/authorization/"
        env["PI_CPP_OAUTH_META_DEVICE_TOKEN_URL"] = base + "/oauth/meta/device/token/"
        env["PI_CPP_OAUTH_META_KEY_URL"] = base + "/oauth/meta/key"
        env["PI_CPP_OAUTH_XAI_DEVICE_CODE_URL"] = base + "/oauth/xai/device/code"
        env["PI_CPP_OAUTH_XAI_TOKEN_URL"] = base + "/oauth/xai/token"
        if extra:
            env.update(extra)
        return env

    def start_login(provider: str, extra_args: list[str] | None = None,
                    env_extra: dict[str, str] | None = None) -> subprocess.Popen[str]:
        command = [binary, "auth", "login", provider, "--agent-dir", agent_dir]
        if extra_args:
            command.extend(extra_args)
        return subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
            env=env_for(env_extra),
            cwd=work_dir,
        )

    def read_auth_url(proc: subprocess.Popen[str]) -> str:
        url = ""
        for _ in range(80):
            line = proc.stdout.readline()
            if not line:
                break
            stripped = line.strip()
            if stripped.startswith("http://") or stripped.startswith("https://"):
                url = stripped
                break
        check(bool(url), f"extra oauth auth url emitted; rc={proc.poll()}")
        return url

    def finish(proc: subprocess.Popen[str], stdin_text: str | None = None, timeout: float = 20,
               expect_code: int = 0) -> tuple[str, str]:
        if stdin_text is not None:
            proc.stdin.write(stdin_text)
            proc.stdin.flush()
        try:
            proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
            check(False, "extra oauth login timed out")
        stdout = proc.stdout.read()
        stderr = proc.stderr.read()
        try:
            proc.stdin.close()
        except Exception:
            pass
        check(proc.returncode == expect_code,
              f"extra oauth login rc={proc.returncode} expected {expect_code} stdout={stdout!r} stderr={stderr!r}")
        return stdout, stderr

    def stored(provider: str) -> dict[str, Any]:
        data = json.load(open(auth_path, encoding="utf-8"))
        value = data.get(provider, {})
        return value if isinstance(value, dict) else {}

    def run_auth(args: list[str], env_extra: dict[str, str] | None = None,
                 expect_code: int = 0) -> subprocess.CompletedProcess[str]:
        result = subprocess.run(
            [binary, "auth"] + args + ["--agent-dir", agent_dir],
            text=True, capture_output=True, env=env_for(env_extra), cwd=work_dir, check=False,
        )
        check(result.returncode == expect_code,
              f"extra oauth auth {args!r} rc={result.returncode} expected {expect_code} "
              f"stdout={result.stdout!r} stderr={result.stderr!r}")
        return result

    try:
        # --- OpenRouter: manual code, callback, refresh passthrough/applyAuth ---
        proc = start_login("openrouter", ["--no-browser"])
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(
            urllib.parse.urlparse(auth_url).query).items()}
        check(auth_url.startswith(base + "/oauth/openrouter/authorize?"),
              f"openrouter authorize url {auth_url!r}")
        check(query.get("code_challenge_method") == "S256" and bool(query.get("code_challenge")),
              f"openrouter pkce query {query!r}")
        callback_url = query.get("callback_url", "")
        parsed_callback = urllib.parse.urlparse(callback_url)
        check(parsed_callback.hostname == "127.0.0.1" and
              parsed_callback.path.startswith("/oauth/callback/") and
              len(parsed_callback.path) > len("/oauth/callback/"),
              f"openrouter callback_url {callback_url!r}")
        finish(proc, "or-code\n")
        cred = stored("openrouter")
        check(cred.get("type") == "oauth" and cred.get("access") == "or-key-or-code" and
              cred.get("refresh") == "" and cred.get("expires") == 9007199254740991,
              f"openrouter manual credential {cred!r}")

        proc = start_login("openrouter", ["--no-browser"])
        auth_url = read_auth_url(proc)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(
            urllib.parse.urlparse(auth_url).query).items()}
        callback_url = query.get("callback_url", "")
        with urllib.request.urlopen(callback_url + "?code=or-callback-code", timeout=5) as response:
            page = response.read().decode("utf-8")
            check(response.status == 200 and "Signed in to OpenRouter" in page,
                  f"openrouter callback page {page!r}")
        finish(proc)
        cred = stored("openrouter")
        check(cred.get("access") == "or-key-or-callback-code",
              f"openrouter callback credential {cred!r}")
        result = run_auth(["print-bearer-token", "--provider", "openrouter"])
        check(result.stdout.strip() == "or-key-or-callback-code",
              f"openrouter bearer {result.stdout!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        soon = int(time.time() * 1000) + 1000
        data["openrouter"]["expires"] = soon
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        result = run_auth(["print-bearer-token", "--provider", "openrouter"])
        check(result.stdout.strip() == "or-key-or-callback-code",
              f"openrouter refresh passthrough bearer {result.stdout!r}")
        check(stored("openrouter").get("expires") == soon,
              f"openrouter refresh passthrough leaves credential unchanged {stored('openrouter')!r}")
        check_result = run_auth(["check", "--provider", "openrouter", "--json"])
        check_obj = json.loads(check_result.stdout.strip())
        check(check_obj.get("status") == "ready" and check_obj.get("authType") == "oauth",
              f"openrouter check {check_obj!r}")

        # --- Kimi Code: device flow, retryable refresh ---
        server.httpd.kimi_poll_calls = 0
        server.httpd.kimi_refresh_calls = 0
        server.httpd.kimi_refresh_fail_once = False
        proc = start_login("kimi-coding", ["--no-browser"])
        stdout, _ = finish(proc)
        check("KIMI-CODE" in stdout and "/oauth/kimi/verify" in stdout,
              f"kimi device output {stdout!r}")
        cred = stored("kimi-coding")
        check(cred.get("type") == "oauth" and cred.get("access") == "kimi-access-1" and
              cred.get("refresh") == "kimi-refresh-1" and isinstance(cred.get("expires"), int),
              f"kimi credential {cred!r}")
        check(server.httpd.kimi_poll_calls == 2, f"kimi poll calls {server.httpd.kimi_poll_calls}")
        result = run_auth(["print-bearer-token", "--provider", "kimi-coding"])
        check(result.stdout.strip() == "kimi-access-1", f"kimi bearer {result.stdout!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        data["kimi-coding"]["expires"] = 0
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        server.httpd.kimi_refresh_fail_once = True
        result = run_auth(["print-bearer-token", "--provider", "kimi-coding"])
        check(result.stdout.strip() == "kimi-access-refresh-2",
              f"kimi refresh bearer {result.stdout!r}")
        check(server.httpd.kimi_refresh_calls == 2,
              f"kimi refresh retry calls {server.httpd.kimi_refresh_calls}")
        cred = stored("kimi-coding")
        check(cred.get("access") == "kimi-access-refresh-2" and
              cred.get("refresh") == "kimi-refresh-2",
              f"kimi refreshed credential {cred!r}")

        # --- Meta: device flow + key mint, refresh re-mint, 401 and action_url errors ---
        server.httpd.meta_poll_calls = 0
        server.httpd.meta_key_calls = 0
        proc = start_login("meta", ["--no-browser"])
        stdout, _ = finish(proc)
        check("META-CODE" in stdout and "/oauth/meta/verify" in stdout,
              f"meta device output {stdout!r}")
        cred = stored("meta")
        check(cred.get("type") == "oauth" and cred.get("access") == "meta-api-1" and
              cred.get("refresh") == "meta-identity-1" and isinstance(cred.get("expires"), int),
              f"meta credential {cred!r}")
        check(server.httpd.meta_poll_calls == 2, f"meta poll calls {server.httpd.meta_poll_calls}")
        result = run_auth(["print-bearer-token", "--provider", "meta"])
        check(result.stdout.strip() == "meta-api-1", f"meta bearer {result.stdout!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        data["meta"]["expires"] = 0
        data["meta"]["refresh"] = "meta-identity-2"
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        before_keys = server.httpd.meta_key_calls
        result = run_auth(["print-bearer-token", "--provider", "meta"])
        check(result.stdout.strip() == "meta-api-2", f"meta refresh bearer {result.stdout!r}")
        check(server.httpd.meta_key_calls == before_keys + 1,
              f"meta refresh key calls {server.httpd.meta_key_calls}")
        cred = stored("meta")
        check(cred.get("access") == "meta-api-2" and cred.get("refresh") == "meta-identity-2",
              f"meta refreshed credential {cred!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        data["meta"]["expires"] = 0
        data["meta"]["refresh"] = "meta-bad"
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        result = run_auth(["print-bearer-token", "--provider", "meta"], expect_code=1)
        check("Meta session expired (status 401)" in result.stderr and
              "/login meta" in result.stderr and "identity expired" in result.stderr,
              f"meta 401 refresh error {result.stderr!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        data["meta"]["expires"] = 0
        data["meta"]["refresh"] = "meta-setup"
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        result = run_auth(["print-bearer-token", "--provider", "meta"], expect_code=1)
        check("Meta did not issue an API key." in result.stderr and
              ("Complete setup at " + base + "/oauth/meta/setup") in result.stderr,
              f"meta action_url error {result.stderr!r}")

        # --- xAI: untrusted URI rejection, device flow, refresh without rotated refresh_token ---
        server.httpd.xai_poll_calls = 0
        server.httpd.xai_untrusted = True
        proc = start_login("xai", ["--no-browser"])
        _, stderr = finish(proc, expect_code=1)
        check("Untrusted verification URI in xAI OAuth response" in stderr,
              f"xai untrusted error {stderr!r}")
        check(not stored("xai"), f"xai failure stored credential {stored('xai')!r}")
        check(server.httpd.xai_poll_calls == 0,
              f"xai untrusted should not poll {server.httpd.xai_poll_calls}")
        server.httpd.xai_untrusted = False
        proc = start_login("xai", ["--no-browser"])
        stdout, _ = finish(proc)
        check("XAI-CODE" in stdout and "accounts.x.ai/device" in stdout,
              f"xai device output {stdout!r}")
        cred = stored("xai")
        now_ms = int(time.time() * 1000)
        check(cred.get("type") == "oauth" and cred.get("access") == "xai-access-1" and
              cred.get("refresh") == "xai-refresh-1" and
              now_ms + 3600 * 1000 - 10 * 60 * 1000 <= cred.get("expires", 0) <= now_ms + 3600 * 1000,
              f"xai credential {cred!r} now={now_ms}")
        check(server.httpd.xai_poll_calls == 2, f"xai poll calls {server.httpd.xai_poll_calls}")
        result = run_auth(["print-bearer-token", "--provider", "xai"])
        check(result.stdout.strip() == "xai-access-1", f"xai bearer {result.stdout!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        data["xai"]["expires"] = 0
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        result = run_auth(["print-bearer-token", "--provider", "xai"])
        check(result.stdout.strip() == "xai-access-refreshed",
              f"xai refresh bearer {result.stdout!r}")
        cred = stored("xai")
        check(cred.get("access") == "xai-access-refreshed" and
              cred.get("refresh") == "xai-refresh-1",
              f"xai refresh keeps refresh token {cred!r}")

        # --- Radius: browser PKCE + refresh + gateway mismatch; device flow ---
        server.httpd.radius_poll_calls = 0
        server.httpd.radius_refresh_calls = 0
        callback_port = free_port()
        proc = start_login("radius", [], {"PI_CPP_OAUTH_RADIUS_CALLBACK_PORT": str(callback_port)})
        auth_url = read_auth_url(proc)
        parsed_auth = urllib.parse.urlparse(auth_url)
        query = {k: v[-1] for k, v in urllib.parse.parse_qs(parsed_auth.query).items()}
        check(parsed_auth.path == "/radius/authorize", f"radius authorize path {auth_url!r}")
        check(query.get("response_type") == "code" and query.get("client_id") == "pi-gateway" and
              query.get("scope") == "gateway offline_access" and query.get("handoff") == "url" and
              query.get("code_challenge_method") == "S256" and bool(query.get("code_challenge")) and
              bool(query.get("state")),
              f"radius authorize query {query!r}")
        redirect_uri = query.get("redirect_uri", "")
        check(redirect_uri == f"http://127.0.0.1:{callback_port}/oauth/callback",
              f"radius redirect_uri {redirect_uri!r}")
        with urllib.request.urlopen(
                redirect_uri + "?" + urllib.parse.urlencode({
                    "code": "radius-code", "state": query.get("state", "")
                }), timeout=5) as response:
            page = response.read().decode("utf-8")
            check(response.status == 200 and "Signed in to Radius" in page,
                  f"radius callback page {page!r}")
        finish(proc)
        cred = stored("radius")
        check(cred.get("type") == "oauth" and cred.get("access") == "radius-access-browser" and
              cred.get("refresh") == "radius-refresh-browser" and
              cred.get("scope") == "gateway offline_access" and cred.get("gateway") == base,
              f"radius browser credential {cred!r}")
        result = run_auth(["print-bearer-token", "--provider", "radius"])
        check(result.stdout.strip() == "radius-access-browser",
              f"radius browser bearer {result.stdout!r}")
        data = json.load(open(auth_path, encoding="utf-8"))
        data["radius"]["expires"] = 0
        with open(auth_path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)
        result = run_auth(["print-bearer-token", "--provider", "radius"])
        check(result.stdout.strip() == "radius-access-refresh-1",
              f"radius refresh bearer {result.stdout!r}")
        cred = stored("radius")
        check(cred.get("access") == "radius-access-refresh-1" and
              cred.get("refresh") == "radius-refresh-1" and cred.get("gateway") == base,
              f"radius refreshed credential {cred!r}")
        result = run_auth(
            ["print-bearer-token", "--provider", "radius"],
            {"PI_CPP_OAUTH_RADIUS_GATEWAY": "http://127.0.0.1:1"}, expect_code=1)
        check("This Radius sign-in is from " + base + ", not http://127.0.0.1:1. "
              "Sign in to Radius again." in result.stderr,
              f"radius gateway mismatch error {result.stderr!r}")

        proc = start_login("radius", ["--no-browser"])
        stdout, _ = finish(proc)
        check("RADIUS-CODE" in stdout, f"radius device output {stdout!r}")
        cred = stored("radius")
        check(cred.get("access") == "radius-access-device" and
              cred.get("refresh") == "radius-refresh-device" and
              cred.get("scope") == "gateway offline_access" and cred.get("gateway") == base,
              f"radius device credential {cred!r}")
        check(server.httpd.radius_poll_calls == 2,
              f"radius device poll calls {server.httpd.radius_poll_calls}")
        result = run_auth(["print-bearer-token", "--provider", "radius"])
        check(result.stdout.strip() == "radius-access-device",
              f"radius device bearer {result.stdout!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_tui_scoped_models_actions(binary: str, server: MockServer) -> None:
    """/scoped-models: search filter, enableAll/clearAll/toggleProvider/reorder and save."""
    import pty

    temp = tempfile.mkdtemp(prefix="pi-cpp-tui-scoped-models-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)

    def model_entry(model_id: str, name: str) -> dict[str, Any]:
        return {
            "id": model_id,
            "name": name,
            "api": "openai-completions",
            "reasoning": False,
            "contextWindow": 200000,
            "maxTokens": 1000,
            "input": ["text"],
            "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
            "type": "chat",
        }

    models = {
        "providers": {
            "alpha": {
                "name": "Alpha",
                "baseUrl": f"http://127.0.0.1:{server.port}/v1",
                "api": "openai-completions",
                "authScheme": "bearer",
                "models": [model_entry("a1", "Alpha One"), model_entry("a2", "Alpha Two")],
            },
            "beta": {
                "name": "Beta",
                "baseUrl": f"http://127.0.0.1:{server.port}/v1",
                "api": "openai-completions",
                "authScheme": "bearer",
                "models": [model_entry("b1", "Beta One")],
            },
        }
    }
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "alpha": {"type": "api_key", "key": "test-key"},
            "beta": {"type": "api_key", "key": "test-key"},
        }, handle)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, "w", encoding="utf-8") as handle:
        json.dump({
            "defaultProvider": "alpha",
            "defaultModel": "a1",
            "steeringMode": "one-at-a-time",
        }, handle)

    master, slave = pty.openpty()
    env = dict(os.environ, TERM="xterm-256color")
    proc = subprocess.Popen(
        [binary, "--agent-dir", agent_dir, "--no-session", "--no-plugins", "--no-mcp"],
        cwd=work_dir, env=env, stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    output = bytearray()

    def drain(seconds: float = 0.15) -> None:
        deadline = time.time() + seconds
        while time.time() < deadline:
            ready, _, _ = select.select([master], [], [], 0.05)
            if not ready:
                continue
            try:
                chunk = os.read(master, 65536)
            except OSError:
                return
            if not chunk:
                return
            output.extend(chunk)

    def wait_for(text: str, timeout: float = 10.0) -> bool:
        deadline = time.time() + timeout
        while time.time() < deadline:
            drain(0.1)
            if text in output.decode("utf-8", "replace"):
                return True
        return False

    def mark() -> int:
        drain(0.1)
        return len(output)

    def wait_since(text: str, since: int, timeout: float = 10.0) -> bool:
        needle = text.encode("utf-8")
        deadline = time.time() + timeout
        while time.time() < deadline:
            drain(0.1)
            if needle in bytes(output)[since:]:
                return True
        return False

    try:
        check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
        os.write(master, b"/scoped-models\r")
        check(wait_for("Enable Models for Cycling"), f"selector {bytes(output)[-800:]!r}")
        check(wait_for("[x] alpha/a1") and wait_for("[x] alpha/a2") and wait_for("[x] beta/b1"),
              f"all models listed {bytes(output)[-1200:]!r}")
        check(wait_for("showing 3/3") and wait_for("3/3 enabled"),
              f"initial counters {bytes(output)[-800:]!r}")

        # Search filter narrows the visible list.
        since = mark()
        os.write(master, b"b1")
        check(wait_since("Search: b1", since) and wait_since("showing 1/3", since),
              f"search filter {bytes(output)[-800:]!r}")
        since = mark()
        os.write(master, b"\x7f\x7f")
        check(wait_since("showing 3/3", since), f"search cleared {bytes(output)[-800:]!r}")

        # Ctrl+X clears every model, Ctrl+A enables them again.
        since = mark()
        os.write(master, b"\x18")
        check(wait_since("0/3 enabled", since), f"clear all {bytes(output)[-800:]!r}")
        since = mark()
        os.write(master, b"\x01")
        check(wait_since("3/3 enabled", since), f"enable all {bytes(output)[-800:]!r}")

        # Ctrl+P toggles every model of the selected provider (alpha).
        since = mark()
        os.write(master, b"\x10")
        check(wait_since("1/3 enabled", since), f"toggle provider {bytes(output)[-800:]!r}")
        since = mark()
        os.write(master, b"\x10")
        check(wait_since("3/3 enabled", since), f"toggle provider back {bytes(output)[-800:]!r}")

        # Disable the last model, then reorder the remaining ones.
        since = mark()
        os.write(master, b"\x1b[B")
        os.write(master, b"\x1b[B")
        os.write(master, b"\r")
        check(wait_since("2/3 enabled", since), f"toggle one model {bytes(output)[-800:]!r}")
        since = mark()
        os.write(master, b"\x1b[A")
        os.write(master, b"\x1b[1;3A")
        check(wait_since("2/3 enabled", since), f"reorder {bytes(output)[-800:]!r}")

        # Ctrl+S persists the selection to the settings file.
        since = mark()
        os.write(master, b"\x13")
        check(wait_since("Model selection saved to settings", since),
              f"save notice {bytes(output)[-800:]!r}")
        drain(0.8)
        with open(settings_path, encoding="utf-8") as handle:
            saved = json.load(handle)
        check(saved.get("enabledModels") == ["alpha/a2", "alpha/a1"],
              f"persisted scoped models {saved.get('enabledModels')!r}")

        os.write(master, b"\x1b")
        drain(0.3)
    finally:
        try:
            os.write(master, b"\x03")
            drain(0.2)
            os.write(master, b"\x03")
        except OSError:
            pass
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        try:
            os.close(master)
        except OSError:
            pass
        shutil.rmtree(temp, ignore_errors=True)


def test_tui_clipboard_image_paste(binary: str, server: MockServer) -> None:
    """Ctrl+V pastes a clipboard image through the shared image pipeline."""
    import pty

    temp = tempfile.mkdtemp(prefix="pi-cpp-tui-clipboard-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    bin_dir = os.path.join(temp, "bin")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    os.makedirs(bin_dir)
    write_config(agent_dir, server.port)

    png = base64.b64decode(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==")
    png_path = os.path.join(temp, "clip.png")
    with open(png_path, "wb") as handle:
        handle.write(png)
    # Fake `xclip` so the paste path is exercised without a real X server.
    fake_xclip = os.path.join(bin_dir, "xclip")
    with open(fake_xclip, "w", encoding="utf-8") as handle:
        handle.write(
            "#!/bin/sh\n"
            "for arg in \"$@\"; do\n"
            "  if [ \"$arg\" = \"TARGETS\" ]; then\n"
            "    printf 'TARGETS\\nimage/png\\nUTF8_STRING\\n'\n"
            "    exit 0\n"
            "  fi\n"
            "  if [ \"$arg\" = \"image/png\" ]; then\n"
            "    cat " + png_path + "\n"
            "    exit 0\n"
            "  fi\n"
            "  if [ \"$arg\" = \"text/uri-list\" ]; then exit 1; fi\n"
            "done\n"
            "printf 'clipboard text'\n")
    os.chmod(fake_xclip, 0o755)

    master, slave = pty.openpty()
    env = dict(os.environ, TERM="xterm-256color")
    env["PATH"] = bin_dir + os.pathsep + env.get("PATH", "")
    proc = subprocess.Popen(
        [binary, "--agent-dir", agent_dir, "--no-session", "--no-plugins", "--no-mcp"],
        cwd=work_dir, env=env, stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    output = bytearray()

    def drain(seconds: float = 0.15) -> None:
        deadline = time.time() + seconds
        while time.time() < deadline:
            ready, _, _ = select.select([master], [], [], 0.05)
            if not ready:
                continue
            try:
                chunk = os.read(master, 65536)
            except OSError:
                return
            if not chunk:
                return
            output.extend(chunk)

    def wait_for(text: str, timeout: float = 10.0) -> bool:
        deadline = time.time() + timeout
        while time.time() < deadline:
            drain(0.1)
            if text in output.decode("utf-8", "replace"):
                return True
        return False

    try:
        check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
        os.write(master, b"\x16")  # Ctrl+V
        check(wait_for("pi-clipboard-"), f"clipboard image pasted {bytes(output)[-800:]!r}")
        pasted = ""
        for candidate in os.listdir(tempfile.gettempdir()):
            if candidate.startswith("pi-clipboard-") and candidate.endswith(".png"):
                pasted = os.path.join(tempfile.gettempdir(), candidate)
                break
        check(bool(pasted) and os.path.exists(pasted),
              f"pasted image written {pasted!r}")
        if pasted and os.path.exists(pasted):
            with open(pasted, "rb") as handle:
                check(handle.read() == png, "pasted image bytes preserved")
        # Terminal inline image paste (iTerm2 OSC 1337).
        name = base64.b64encode(b"terminal.png").decode("ascii")
        payload = base64.b64encode(png).decode("ascii")
        since = len(output)
        os.write(master, ("\x1b]1337;File=name=" + name + ";size=68;inline=1:" + payload + "\x07").encode("ascii"))
        check(wait_for("pi-clipboard-", 10.0) and
              b"pi-clipboard-" in bytes(output)[since:],
              f"terminal image pasted {bytes(output)[-800:]!r}")

        os.write(master, b"\x1b")
        drain(0.3)
    finally:
        try:
            os.write(master, b"\x03")
            drain(0.2)
            os.write(master, b"\x03")
        except OSError:
            pass
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        try:
            os.close(master)
        except OSError:
            pass
        shutil.rmtree(temp, ignore_errors=True)


def test_tui_bug_report_flow(binary: str, server: MockServer) -> None:
    """/bug: consent, transcript choice, optional LLM summary and local zip export."""
    import pty
    import zipfile

    temp = tempfile.mkdtemp(prefix="pi-cpp-tui-bug-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)

    master, slave = pty.openpty()
    env = dict(os.environ, TERM="xterm-256color")
    proc = subprocess.Popen(
        [binary, "--agent-dir", agent_dir, "--no-session", "--no-plugins", "--no-mcp"],
        cwd=work_dir, env=env, stdin=slave, stdout=slave, stderr=slave, close_fds=True)
    os.close(slave)
    output = bytearray()

    def drain(seconds: float = 0.15) -> None:
        deadline = time.time() + seconds
        while time.time() < deadline:
            ready, _, _ = select.select([master], [], [], 0.05)
            if not ready:
                continue
            try:
                chunk = os.read(master, 65536)
            except OSError:
                return
            if not chunk:
                return
            output.extend(chunk)

    def wait_for(text: str, timeout: float = 15.0) -> bool:
        deadline = time.time() + timeout
        while time.time() < deadline:
            drain(0.1)
            if text in output.decode("utf-8", "replace"):
                return True
        return False

    try:
        check(wait_for("pi-cpp"), f"TUI start {bytes(output)[-500:]!r}")
        os.write(master, b"/bug the model stopped responding\r")
        check(wait_for("Report a bug"), f"bug consent {bytes(output)[-800:]!r}")
        check(wait_for("Yes, create a bug report"), f"bug consent option {bytes(output)[-800:]!r}")
        os.write(master, b"\r")
        check(wait_for("Include the session transcript?"), f"transcript step {bytes(output)[-800:]!r}")
        os.write(master, b"\x1b[B")
        os.write(master, b"\r")
        check(wait_for("Attach a summary written by the current model?"),
              f"summary step {bytes(output)[-800:]!r}")
        os.write(master, b"\r")
        check(wait_for("Bug report") and wait_for("Export as Zip"),
              f"delivery step {bytes(output)[-800:]!r}")
        os.write(master, b"\r")
        check(wait_for("Bug report written to:"), f"zip export {bytes(output)[-1000:]!r}")
        drain(1.0)
        archives = [name for name in os.listdir(work_dir) if name.endswith(".zip")]
        check(len(archives) == 1, f"zip archive created {os.listdir(work_dir)!r}")
        if archives:
            with zipfile.ZipFile(os.path.join(work_dir, archives[0])) as archive:
                names = archive.namelist()
                check("bug-report.json" in names, f"zip metadata {names!r}")
                check("summary.md" in names, f"zip summary {names!r}")
                check("session.jsonl" not in names, f"zip without transcript {names!r}")
        os.write(master, b"\x1b")
        drain(0.3)
    finally:
        try:
            os.write(master, b"\x03")
            drain(0.2)
            os.write(master, b"\x03")
        except OSError:
            pass
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        try:
            os.close(master)
        except OSError:
            pass
        shutil.rmtree(temp, ignore_errors=True)


def test_session_share_destination(binary: str, server: MockServer) -> None:
    """S9: sessionShareDestination setting and the /share destination branches."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-share-dest-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")

    def write_settings(extra: dict[str, Any] | None) -> None:
        settings = {"defaultProvider": "mock", "defaultModel": "mock-model"}
        if extra:
            settings.update(extra)
        with open(settings_path, "w", encoding="utf-8") as handle:
            json.dump(settings, handle)

    try:
        # Default value and exposure.
        write_settings(None)
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
        try:
            rpc.send({"id": "ui", "type": "get_ui_settings"})
            response, _ = rpc.wait_response("ui")
            check(response.get("success") is True, f"get_ui_settings {response!r}")
            check(response.get("data", {}).get("sessionShareDestination") == "auto",
                  f"default share destination {response.get('data')!r}")

            # Invalid values are rejected by update_settings.
            rpc.send({"id": "bad", "type": "update_settings",
                      "patch": {"sessionShareDestination": "bogus"}})
            response, _ = rpc.wait_response("bad")
            check(response.get("success") is False and
                  "sessionShareDestination" in response.get("error", ""),
                  f"invalid share destination rejected {response!r}")

            # Valid values are applied and persisted.
            rpc.send({"id": "good", "type": "update_settings",
                      "patch": {"sessionShareDestination": "gist"}})
            response, _ = rpc.wait_response("good")
            check(response.get("success") is True, f"share destination update {response!r}")
            check(response.get("data", {}).get("sessionShareDestination") == "gist",
                  f"updated share destination {response.get('data')!r}")
        finally:
            rpc.close()
        with open(settings_path, encoding="utf-8") as handle:
            saved = json.load(handle)
        check(saved.get("sessionShareDestination") == "gist",
              f"share destination persisted {saved!r}")

        # A "radius" destination fails with the upstream authentication hint.
        write_settings({"sessionShareDestination": "radius"})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
        try:
            rpc.send({"id": "share", "type": "share_session"})
            response, _ = rpc.wait_response("share")
            check(response.get("success") is False and
                  "radius" in response.get("error", "").lower(),
                  f"radius share destination error {response!r}")
        finally:
            rpc.close()

        # "auto" falls back to a local export when no GitHub CLI is available.
        write_settings({"sessionShareDestination": "auto"})
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False)
        try:
            rpc.send({"id": "share", "type": "share_session"})
            response, _ = rpc.wait_response("share")
            check(response.get("success") is True, f"auto share destination {response!r}")
            data = response.get("data", {})
            check(bool(data.get("path")) and data.get("fallback") == "local",
                  f"auto share fallback {data!r}")
            check(os.path.exists(data.get("path", "")), f"shared file exists {data!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_pi_config_cli(binary: str, server: MockServer) -> None:
    """C3: `pi config` resource switcher (list, toggle, scopes and flags)."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-config-cli-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(os.path.join(agent_dir, "plugins"))
    os.makedirs(os.path.join(agent_dir, "skills", "demo-skill"))
    os.makedirs(os.path.join(agent_dir, "prompts"))
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    with open(os.path.join(agent_dir, "plugins", "demo.ts"), "w", encoding="utf-8") as handle:
        handle.write("export const demo = 1;\n")
    with open(os.path.join(agent_dir, "skills", "demo-skill", "SKILL.md"), "w",
              encoding="utf-8") as handle:
        handle.write("---\nname: demo\ndescription: demo skill\n---\n\nbody\n")
    with open(os.path.join(agent_dir, "prompts", "hello.md"), "w", encoding="utf-8") as handle:
        handle.write("# hello\n")
    settings_path = os.path.join(agent_dir, "settings.json")

    def run_config(args: list[str], stdin_text: str = "") -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [binary, "config", "--agent-dir", agent_dir, "--cwd", work_dir, *args],
            input=stdin_text,
            capture_output=True,
            text=True,
            timeout=60,
        )

    try:
        result = run_config(["--help"])
        check(result.returncode == 0 and "pi config" in result.stdout,
              f"config help {result.returncode} / {result.stdout!r}")

        result = run_config(["--json"])
        check(result.returncode == 0, f"config json rc={result.returncode} / {result.stderr!r}")
        payload = json.loads(result.stdout)
        names = {(item["type"], item["name"]) for item in payload.get("resources", [])}
        check(("plugins", "demo.ts") in names, f"config lists plugins {names!r}")
        check(("skills", "demo-skill") in names, f"config lists skills {names!r}")
        check(("prompts", "hello.md") in names, f"config lists prompts {names!r}")
        check(payload.get("scope") == "user", f"config scope {payload!r}")

        # Toggling a resource writes the +/- pattern into the settings.
        result = run_config([], "1\nq\n")
        check(result.returncode == 0, f"config toggle rc={result.returncode} / {result.stderr!r}")
        with open(settings_path, encoding="utf-8") as handle:
            saved = json.load(handle)
        entries = saved.get("plugins", [])
        check(len(entries) == 1 and entries[0].startswith("-"),
              f"config wrote the exclude pattern {saved!r}")

        # The disabled resource is reported as disabled.
        result = run_config(["--json"])
        payload = json.loads(result.stdout)
        states = {item["name"]: item["enabled"] for item in payload.get("resources", [])}
        check(states.get("demo.ts") is False, f"config reports the disabled resource {states!r}")
        check(states.get("demo-skill") is True, f"config keeps other resources {states!r}")

        # The project scope writes to <cwd>/.pi-cpp/settings.json.
        result = run_config(["-l", "--json"])
        check(result.returncode == 0, f"config local rc={result.returncode} / {result.stderr!r}")
        payload = json.loads(result.stdout)
        check(payload.get("scope") == "project", f"config local scope {payload!r}")
        check(payload.get("settingsPath", "").endswith(os.path.join(".pi-cpp", "settings.json")),
              f"config local settings path {payload!r}")

        # Package resources are listed with their source and toggled via the
        # package filter object in settings.json.
        pkg_dir = os.path.join(work_dir, ".pi-cpp", "packages", "demo-pkg")
        os.makedirs(os.path.join(pkg_dir, "plugins"))
        with open(os.path.join(pkg_dir, "package.json"), "w", encoding="utf-8") as handle:
            json.dump({"name": "demo-pkg", "version": "1.0.0"}, handle)
        with open(os.path.join(pkg_dir, "plugins", "pkg.ts"), "w", encoding="utf-8") as handle:
            handle.write("export const pkg = 1;\n")
        project_settings = os.path.join(work_dir, ".pi-cpp", "settings.json")
        os.makedirs(os.path.dirname(project_settings), exist_ok=True)
        with open(project_settings, "w", encoding="utf-8") as handle:
            json.dump({"packages": ["packages/demo-pkg"]}, handle)

        result = run_config(["-l", "--approve", "--json"])
        check(result.returncode == 0, f"config package json rc={result.returncode} / {result.stderr!r}")
        payload = json.loads(result.stdout)
        pkg_items = [item for item in payload.get("resources", [])
                     if item.get("name") == "pkg.ts" and item.get("source") == "packages/demo-pkg"]
        check(len(pkg_items) == 1 and pkg_items[0].get("enabled") is True,
              f"config lists package resource {payload!r}")

        result = run_config(["-l", "--approve"], "1\nq\n")
        check(result.returncode == 0, f"config package toggle rc={result.returncode} / {result.stderr!r}")
        with open(project_settings, encoding="utf-8") as handle:
            saved = json.load(handle)
        packages = saved.get("packages", [])
        check(len(packages) == 1 and isinstance(packages[0], dict) and
              packages[0].get("source") == "packages/demo-pkg" and
              packages[0].get("plugins") == ["-plugins/pkg.ts"],
              f"config package filter {saved!r}")
        result = run_config(["-l", "--approve", "--json"])
        payload = json.loads(result.stdout)
        pkg_items = [item for item in payload.get("resources", [])
                     if item.get("name") == "pkg.ts" and item.get("source") == "packages/demo-pkg"]
        check(len(pkg_items) == 1 and pkg_items[0].get("enabled") is False,
              f"config reports disabled package resource {payload!r}")

        # Unknown options are rejected.
        result = run_config(["--bogus"])
        check(result.returncode == 1 and "unknown option" in result.stderr.lower(),
              f"config unknown option {result.returncode} / {result.stderr!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_cache_warming_and_notices(binary: str, server: MockServer) -> None:
    """A3/S6: cache warming modes, usage persistence and notice events."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-cache-warming-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    models_path = os.path.join(agent_dir, "models.json")
    with open(models_path, encoding="utf-8") as handle:
        models = json.load(handle)
    provider = models["providers"]["mock"]
    provider["baseUrl"] = f"http://127.0.0.1:{server.port}/cachewarm/v1"
    model = provider["models"][0]
    model["cost"] = {"input": 10, "output": 20, "cacheRead": 1, "cacheWrite": 12.5}
    model["promptCache"] = {"short": 11, "long": 60}
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)

    server.cache_warm_requests.clear()
    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                      extra_args=["--no-plugins", "--no-mcp"])
        try:
            rpc.send({"id": "ui0", "type": "get_ui_settings"})
            response, _ = rpc.wait_response("ui0")
            data = response.get("data", {})
            check(response.get("success") is True, f"ui settings initial {response!r}")
            check(data.get("cacheWarming") == "idle", f"cache warming default {data!r}")
            notices = data.get("notices", {})
            check(notices == {"cacheMisses": False, "cacheWarming": False,
                              "compactionCosts": False, "reasoningDrops": False},
                  f"notices defaults {notices!r}")

            rpc.send({"id": "upd", "type": "update_settings",
                      "patch": {"cacheWarming": "idle",
                                "notices": {"cacheWarming": True, "cacheMisses": True}}})
            response, _ = rpc.wait_response("upd")
            check(response.get("success") is True, f"update notices {response!r}")
            data = response.get("data", {})
            check(data.get("notices", {}).get("cacheWarming") is True and
                  data.get("notices", {}).get("cacheMisses") is True,
                  f"notices updated {data!r}")

            events = prompt_and_collect(rpc, "p1", "CACHEWARM probe")
            check(any(e.get("type") == "message_end" for e in events), "cachewarm response")
            deadline = time.time() + 6.0
            warm_events: list[dict[str, Any]] = []
            warm_entry = None
            warm_notice = None
            while time.time() < deadline and (warm_entry is None or warm_notice is None):
                record = rpc.next_record(max(0.1, deadline - time.time()))
                warm_events.append(record)
                if record.get("type") == "entry_appended":
                    entry = record.get("entry") or {}
                    if entry.get("type") == "usage" and entry.get("kind") == "cache_warm":
                        warm_entry = entry
                if (record.get("type") == "session_notice" and
                        record.get("kind") == "cache_warming"):
                    warm_notice = record
            check(warm_entry is not None, f"cache_warm entry appended {warm_events!r}")
            if warm_entry:
                check(warm_entry.get("provider") == "mock" and
                      warm_entry.get("model") == "mock-model",
                      f"cache_warm provider/model {warm_entry!r}")
                usage = warm_entry.get("usage") or {}
                check(usage.get("cacheRead") == 100000, f"cache_warm usage {usage!r}")
            check(warm_notice is not None, f"cache_warming notice {warm_events!r}")
            if warm_notice:
                check(warm_notice.get("text", "").startswith("Cache warmed: $"),
                      f"cache_warming notice text {warm_notice!r}")
            warm_bodies = [b for b in server.cache_warm_requests
                           if b.get("max_tokens") == 1 or b.get("max_completion_tokens") == 1]
            check(len(warm_bodies) >= 1, f"warm request body {server.cache_warm_requests!r}")
            if warm_bodies:
                body = warm_bodies[0]
                check(body.get("max_tokens") == 1 or body.get("max_completion_tokens") == 1,
                      f"warm max_tokens {body!r}")

            # Cache miss notice: previous response reported cache activity, next paid full input.
            prompt_and_collect(rpc, "p2", "CACHEMISS_A probe")
            miss_events = prompt_and_collect(rpc, "p3", "CACHEMISS_B probe")
            miss_notice = next((e for e in miss_events
                                if e.get("type") == "session_notice" and
                                e.get("kind") == "cache_miss"), None)
            check(miss_notice is not None, f"cache miss notice {miss_events[-8:]!r}")
            if miss_notice:
                check("100k tokens re-billed" in miss_notice.get("text", "") and
                      "~$0.90" in miss_notice.get("text", ""),
                      f"cache miss notice text {miss_notice!r}")

            # Turn warming off: status becomes inactive and no more warm requests fire.
            rpc.send({"id": "off", "type": "update_settings",
                      "patch": {"cacheWarming": "off"}})
            response, _ = rpc.wait_response("off")
            check(response.get("success") is True, f"cacheWarming off {response!r}")
            rpc.send({"id": "stats_off", "type": "get_cache_warming_status"})
            response, _ = rpc.wait_response("stats_off")
            status = response.get("data", {}).get("cacheWarming", {})
            check(status.get("state") == "inactive" and
                  "disabled" in status.get("reason", ""),
                  f"cache warming off status {status!r}")
            before = len(server.cache_warm_requests)
            time.sleep(1.2)
            check(len(server.cache_warm_requests) == before,
                  f"no warm requests after off {server.cache_warm_requests[before:]!r}")

            # Streaming mode stops when the run settles before the refresh delay.
            rpc.send({"id": "stream", "type": "update_settings",
                      "patch": {"cacheWarming": "streaming"}})
            response, _ = rpc.wait_response("stream")
            check(response.get("success") is True, f"cacheWarming streaming {response!r}")
            before = sum(1 for b in server.cache_warm_requests
                         if b.get("max_tokens") == 1 or b.get("max_completion_tokens") == 1)
            prompt_and_collect(rpc, "p4", "CACHEWARM_STREAM probe")
            time.sleep(1.2)
            after = sum(1 for b in server.cache_warm_requests
                        if b.get("max_tokens") == 1 or b.get("max_completion_tokens") == 1)
            check(after == before,
                  f"streaming mode does not warm after settle {server.cache_warm_requests!r}")
            rpc.send({"id": "stats_stream", "type": "get_cache_warming_status"})
            response, _ = rpc.wait_response("stats_stream")
            status = response.get("data", {}).get("cacheWarming", {})
            check(status.get("state") == "inactive" and
                  "settled" in status.get("reason", ""),
                  f"cache warming streaming status {status!r}")
        finally:
            rpc.close()
    finally:
        server.cache_warm_requests.clear()
        shutil.rmtree(temp, ignore_errors=True)


def test_notices_settings_migration(binary: str, server: MockServer) -> None:
    """S6: legacy showCacheMissNotices migration and settings validation."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-notices-settings-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, "w", encoding="utf-8") as handle:
        json.dump({
            "defaultProvider": "mock",
            "defaultModel": "mock-model",
            "showCacheMissNotices": True,
            "notices": {"cacheWarming": False},
        }, handle)
    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--no-plugins", "--no-mcp"])
        try:
            rpc.send({"id": "ui", "type": "get_ui_settings"})
            response, _ = rpc.wait_response("ui")
            notices = response.get("data", {}).get("notices", {})
            check(notices.get("cacheMisses") is True and
                  notices.get("cacheWarming") is False and
                  notices.get("compactionCosts") is True and
                  notices.get("reasoningDrops") is True,
                  f"legacy showCacheMissNotices migration {notices!r}")

            rpc.send({"id": "bad1", "type": "update_settings",
                      "patch": {"cacheWarming": "sometimes"}})
            response, _ = rpc.wait_response("bad1")
            check(response.get("success") is False, f"invalid cacheWarming rejected {response!r}")
            rpc.send({"id": "bad2", "type": "update_settings",
                      "patch": {"notices": {"cacheMisses": "yes"}}})
            response, _ = rpc.wait_response("bad2")
            check(response.get("success") is False, f"invalid notices rejected {response!r}")

            rpc.send({"id": "upd", "type": "update_settings",
                      "patch": {"notices": {"cacheMisses": False}}})
            response, _ = rpc.wait_response("upd")
            check(response.get("success") is True, f"notices update {response!r}")
            notices = response.get("data", {}).get("notices", {})
            check(notices.get("cacheMisses") is False and
                  notices.get("cacheWarming") is False and
                  notices.get("compactionCosts") is True and
                  notices.get("reasoningDrops") is True,
                  f"notices explicit override {notices!r}")
        finally:
            rpc.close()
        with open(settings_path, encoding="utf-8") as handle:
            saved = json.load(handle)
        check("showCacheMissNotices" not in saved,
              f"legacy setting removed after save {saved!r}")
        check(saved.get("notices") == {"cacheMisses": False, "cacheWarming": False,
                                       "compactionCosts": True, "reasoningDrops": True},
              f"migrated notices persisted {saved!r}")
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def test_billing_labels_and_radius_pool(binary: str, server: MockServer) -> None:
    """A6: Radius credit pool labels/warning and subscription labels."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-billing-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    models = {
        "providers": {
            "radius": {
                "name": "Radius",
                "baseUrl": f"http://127.0.0.1:{server.port}/pi-messages",
                "api": "pi-messages",
                "authScheme": "bearer",
                "models": [{
                    "id": "clef-chat",
                    "name": "Clef Chat",
                    "api": "pi-messages",
                    "reasoning": False,
                    "contextWindow": 200000,
                    "maxTokens": 1000,
                    "input": ["text"],
                    "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                    "type": "chat",
                }],
            },
            "kimi-coding": {
                "name": "Kimi Coding",
                "baseUrl": f"http://127.0.0.1:{server.port}/v1",
                "api": "openai-completions",
                "authScheme": "bearer",
                "models": [{
                    "id": "kimi-for-coding",
                    "name": "Kimi for Coding",
                    "api": "openai-completions",
                    "reasoning": False,
                    "contextWindow": 200000,
                    "maxTokens": 1000,
                    "input": ["text"],
                    "cost": {"input": 0, "output": 0, "cacheRead": 0, "cacheWrite": 0},
                    "type": "chat",
                }],
            },
        }
    }
    with open(os.path.join(agent_dir, "models.json"), "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    with open(os.path.join(agent_dir, "auth.json"), "w", encoding="utf-8") as handle:
        json.dump({
            "radius": {"type": "api_key", "key": "test-pi-messages-key"},
            "kimi-coding": {"type": "api_key", "key": "test-key"},
        }, handle)
    with open(os.path.join(agent_dir, "settings.json"), "w", encoding="utf-8") as handle:
        json.dump({"defaultProvider": "radius", "defaultModel": "clef-chat"}, handle)
    server.httpd.pi_messages_credit_pool = "plan"
    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                      extra_args=["--provider", "radius", "--model", "clef-chat",
                                  "--no-plugins", "--no-mcp"])
        try:
            events = prompt_and_collect(rpc, "r1", "PIMESSAGES_E2E billing plan")
            check(any(e.get("type") == "billing_label" and e.get("label") == "(sub)"
                      for e in events), f"plan billing label event {events[-5:]!r}")
            rpc.send({"id": "st1", "type": "get_state"})
            response, _ = rpc.wait_response("st1")
            check(response.get("data", {}).get("billingLabel") == "(sub)",
                  f"plan state label {response.get('data')!r}")

            # Non-2xx responses never update the observed credit pool.
            server.httpd.pi_messages_status = 400
            server.httpd.pi_messages_credit_pool = "payg"
            _ = prompt_and_collect(rpc, "rerr", "PIMESSAGES_E2E billing non2xx")
            rpc.send({"id": "sterr", "type": "get_state"})
            response, _ = rpc.wait_response("sterr")
            check(response.get("data", {}).get("billingLabel") == "(sub)",
                  f"non-2xx preserves billing label {response.get('data')!r}")
            server.httpd.pi_messages_status = 200

            server.httpd.pi_messages_credit_pool = "payg"
            events = prompt_and_collect(rpc, "r2", "PIMESSAGES_E2E billing payg")
            warning = next((e for e in events
                            if e.get("type") == "extension_ui_request" and
                            e.get("method") == "notify" and
                            e.get("notifyType") == "warning"), None)
            check(warning is not None and
                  warning.get("message") ==
                  "Your Radius membership credits have been used up. This model is now using "
                  "pay-as-you-go credits.",
                  f"plan->payg warning {events[-8:]!r}")
            check(any(e.get("type") == "billing_label" and e.get("label") == "(payg)"
                      for e in events), f"payg billing label event {events[-8:]!r}")
            rpc.send({"id": "st2", "type": "get_state"})
            response, _ = rpc.wait_response("st2")
            check(response.get("data", {}).get("billingLabel") == "(payg)",
                  f"payg state label {response.get('data')!r}")

            server.httpd.pi_messages_credit_pool = "invalid"
            events = prompt_and_collect(rpc, "r3", "PIMESSAGES_E2E billing invalid")
            check(any(e.get("type") == "billing_label" and e.get("label") == ""
                      for e in events), f"invalid pool clears label {events[-5:]!r}")
            rpc.send({"id": "st3", "type": "get_state"})
            response, _ = rpc.wait_response("st3")
            check(not response.get("data", {}).get("billingLabel"),
                  f"invalid pool state label {response.get('data')!r}")

            # Non-pi-messages providers ignore x-radius-credit-pool.
            server.httpd.general_credit_pool = "plan"
            rpc.send({"id": "m1", "type": "set_model",
                      "provider": "kimi-coding", "modelId": "kimi-for-coding"})
            response, _ = rpc.wait_response("m1")
            check(response.get("success") is True, f"switch to kimi {response!r}")
            rpc.send({"id": "st4", "type": "get_state"})
            response, _ = rpc.wait_response("st4")
            check(response.get("data", {}).get("billingLabel") == "(sub)",
                  f"kimi-coding api-key label {response.get('data')!r}")
        finally:
            rpc.close()
    finally:
        server.httpd.pi_messages_credit_pool = ""
        server.httpd.general_credit_pool = ""
        server.httpd.pi_messages_status = 200
        shutil.rmtree(temp, ignore_errors=True)


def test_compaction_cost_notice(binary: str, server: MockServer) -> None:
    """S6: compaction cost notice respects notices.compactionCosts."""
    temp = tempfile.mkdtemp(prefix="pi-cpp-compaction-notice-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    os.makedirs(agent_dir)
    os.makedirs(work_dir)
    write_config(agent_dir, server.port, context_window=100000,
                 compaction={"enabled": True, "reserveTokens": 50, "keepRecentTokens": 2})
    models_path = os.path.join(agent_dir, "models.json")
    with open(models_path, encoding="utf-8") as handle:
        models = json.load(handle)
    models["providers"]["mock"]["baseUrl"] = f"http://127.0.0.1:{server.port}/compacttest/v1"
    with open(models_path, "w", encoding="utf-8") as handle:
        json.dump(models, handle)
    settings_path = os.path.join(agent_dir, "settings.json")
    with open(settings_path, encoding="utf-8") as handle:
        settings = json.load(handle)
    settings["notices"] = {"compactionCosts": True}
    with open(settings_path, "w", encoding="utf-8") as handle:
        json.dump(settings, handle)
    try:
        rpc = RpcProc(binary, agent_dir, work_dir, no_session=False,
                      extra_args=["--no-plugins", "--no-mcp"])
        try:
            prompt_and_collect(rpc, "c1", "first message")
            prompt_and_collect(rpc, "c2", "second message")
            rpc.send({"id": "compact1", "type": "compact",
                      "customInstructions": "focus on code changes"})
            response = None
            records: list[dict[str, Any]] = []
            deadline = time.time() + 10.0
            while time.time() < deadline:
                record = rpc.next_record(max(0.1, deadline - time.time()))
                records.append(record)
                if record.get("type") == "response" and record.get("id") == "compact1":
                    response = record
                    break
            check(response is not None and response.get("success") is True,
                  f"compact response {response!r}")
            notice = next((e for e in records
                           if e.get("type") == "session_notice" and
                           e.get("kind") == "compaction_cost"), None)
            check(notice is not None, f"compaction cost notice {records[-8:]!r}")
            if notice:
                check("Compaction:" in notice.get("text", "") and
                      "tokens billed" in notice.get("text", ""),
                      f"compaction notice text {notice!r}")
        finally:
            rpc.close()
    finally:
        shutil.rmtree(temp, ignore_errors=True)


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: rpc_test.py <pi-cpp-binary>", file=sys.stderr)
        return 2
    binary = os.path.abspath(sys.argv[1])
    server = MockServer()
    try:
        test_basic_rpc(binary, server)
        test_prompt_initial_steering_order(binary, server)
        test_streaming_abort_and_queues(binary, server)
        test_session_persistence_and_skill(binary, server)
        test_llm_compaction_and_overflow(binary, server)
        test_cli_extension_resources(binary, server)
        test_verbose_startup_details(binary, server)
        test_quiet_startup(binary, server)
        test_theme_and_tui_mode_cli(binary, server)
        test_hide_thinking_and_skill_commands(binary, server)
        test_batch_b_settings(binary, server)
        test_tui_settings_batch_b(binary, server)
        test_import_session_rpc_and_scoped_models(binary, server)
        test_tui_external_editor_and_commands(binary, server)
        test_tui_scoped_models_actions(binary, server)
        test_tui_clipboard_image_paste(binary, server)
        test_tui_bug_report_flow(binary, server)
        test_session_share_destination(binary, server)
        test_cache_warming_and_notices(binary, server)
        test_notices_settings_migration(binary, server)
        test_billing_labels_and_radius_pool(binary, server)
        test_compaction_cost_notice(binary, server)
        test_pi_config_cli(binary, server)
        test_pi_messages_provider(binary, server)
        test_own_plugin_api(binary, server)
        test_p0_summarization_retry(binary, server)
        test_p0_manual_compact_abort(binary, server)
        test_context_and_system_prompt(binary, server)
        test_project_settings_and_worktree(binary, server)
        test_auth_cli(binary, server)
        test_bedrock_auth_cli(binary, server)
        test_models_json_config_values(binary, server)
        test_openai_oauth(binary, server)
        test_anthropic_oauth(binary, server)
        test_github_copilot_oauth(binary, server)
        test_google_ai_ultra_oauth(binary, server)
        test_extra_oauth_flows(binary, server)
        test_google_vertex_adc(binary, server)
        test_azure_builtin(binary, server)
        test_azure_entra(binary, server)
        test_mcp_stdio(binary, server)
        test_mcp_http(binary, server)
        test_mcp_p5(binary, server)
        test_core_codemode_and_mcp_exposure(binary, server)
        test_tool_search_and_exposure(binary, server)
        test_mcp_resources_cli_and_project(binary, server)
        test_mcp_oauth(binary, server)
        test_cloudflare(binary, server)
        test_llama_cpp(binary, server)
        test_ecosystem_cli(binary, server)
        test_example_plugin_packages(binary, server)
        test_import_and_prompt_history(binary, server)
        test_extension_event_api(binary, server)
        test_run_limits_and_output_schema(binary, server)
        test_phase3_commands(binary, server)
        test_settings_scope_and_thinking(binary, server)
        test_tool_filters_and_validation(binary, server)
        test_settings_extended_update_and_bash_path(binary, server)
        test_auto_retry(binary, server)
        test_cli_sessions_and_file_args(binary, server)
        test_reload_hot_reload(binary, server)
        test_settings_themes_keybindings_builtins_and_session_cwd(binary, server)
        test_extension_ui_details(binary, server)
    finally:
        server.close()
    for failure in server.failures:
        FAILURES.append("mock server: " + failure)
        print("MOCK SERVER FAILURE:", failure, file=sys.stderr)
    if FAILURES:
        print(f"{len(FAILURES)} RPC check(s) failed", file=sys.stderr)
        return 1
    print("rpc tests passed")
    return 0


def test_extension_ui_details(binary: str, server: MockServer) -> None:
    temp = tempfile.mkdtemp(prefix="pi-cpp-rpc-ui-details-")
    agent_dir = os.path.join(temp, "agent")
    work_dir = os.path.join(temp, "work")
    ext_dir = os.path.join(work_dir, ".pi-cpp", "plugins", "rpc-ui-fixture")
    os.makedirs(agent_dir)
    os.makedirs(ext_dir)
    write_config(agent_dir, server.port)
    fixture = os.path.join(os.path.dirname(__file__), "fixtures", "rpc", "plugins",
                           "rpc_ui_fixture.js")
    shutil.copyfile(fixture, os.path.join(ext_dir, "index.js"))
    rpc = RpcProc(binary, agent_dir, work_dir, no_session=True,
                  extra_args=["--approve"])
    try:
        rpc.send({"id": "ui1", "type": "prompt", "message": "/rpcconf-ui"})
        response = None
        settled = False
        ui_records = []
        deadline = time.time() + 15.0
        while time.time() < deadline and (response is None or not settled):
            record = rpc.next_record(6.0)
            rtype = record.get("type")
            if rtype == "extension_ui_request":
                ui_records.append(record)
                method = record.get("method")
                title = record.get("title")
                if method == "select":
                    rpc.send({"type": "extension_ui_response", "id": record.get("id"),
                              "value": "two", "cancelled": False})
                elif method == "confirm":
                    rpc.send({"type": "extension_ui_response", "id": record.get("id"),
                              "confirmed": True, "cancelled": False})
                elif method == "editor":
                    rpc.send({"type": "extension_ui_response", "id": record.get("id"),
                              "value": "Edited body", "cancelled": False})
                elif method == "input" and title != "Timeout input":
                    rpc.send({"type": "extension_ui_response", "id": record.get("id"),
                              "value": "unexpected", "cancelled": False})
            elif rtype == "response" and record.get("id") == "ui1":
                response = record
            elif rtype == "agent_settled":
                settled = True
        check(response is not None and response.get("success") is True,
              f"ui details command response {response!r}")
        check(settled, "ui details command settled")
        by_method = {}
        for rec in ui_records:
            by_method.setdefault(rec.get("method"), []).append(rec)
        notifies = by_method.get("notify", [])
        check(len(notifies) == 2, f"notify count {notifies!r}")
        if len(notifies) == 2:
            check("notifyType" not in notifies[0], f"default notify omits notifyType {notifies[0]!r}")
            check(notifies[1].get("notifyType") == "warning", f"warning notify {notifies[1]!r}")
        statuses = by_method.get("setStatus", [])
        check(len(statuses) == 2, f"setStatus count {statuses!r}")
        if len(statuses) == 2:
            check(statuses[1].get("statusKey") == "fixture" and
                  "statusText" not in statuses[1], f"cleared status {statuses[1]!r}")
        widgets = by_method.get("setWidget", [])
        check(len(widgets) == 2, f"setWidget count {widgets!r}")
        if len(widgets) == 2:
            check(widgets[1].get("widgetKey") == "fixture" and
                  "widgetLines" not in widgets[1], f"cleared widget {widgets[1]!r}")
        checks = by_method.get("set_editor_text", [])
        check([c.get("text") for c in checks] == ["seed text", "pasted text"],
              f"set_editor_text sequence {checks!r}")
        selects = by_method.get("select", [])
        check(len(selects) == 1 and selects[0].get("timeout") == 100,
              f"select timeout {selects!r}")
        confirms = by_method.get("confirm", [])
        check(len(confirms) == 1 and confirms[0].get("timeout") == 100,
              f"confirm timeout {confirms!r}")
        inputs = by_method.get("input", [])
        check(len(inputs) == 1 and inputs[0].get("title") == "Timeout input" and
              inputs[0].get("timeout") == 30, f"input timeout {inputs!r}")
        editors = by_method.get("editor", [])
        check(len(editors) == 1 and editors[0].get("prefill") == "prefill",
              f"editor details {editors!r}")
        msgs = response_for(rpc, {"id": "ui2", "type": "get_messages"})
        contents = [content_text(m.get("content")) for m in msgs.get("data", {}).get("messages", [])
                    if m.get("role") == "user"]
        payload = next((c for c in contents if c.strip().startswith("UIFIX|")), "")
        check(payload.strip() == "UIFIX|undefined|false|undefined|two|true|undefined|Edited body|false",
              f"ui result payload {payload!r}")
    finally:
        rpc.close()
        shutil.rmtree(temp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
