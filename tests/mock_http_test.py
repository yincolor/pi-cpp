#!/usr/bin/env python3
"""Local mock SSE server harness for pi-cpp-ai integration tests."""

import base64
import ctypes
import ctypes.util
import hashlib
import hmac
import http.server
import json
import os
import re
import struct
import subprocess
import sys
import threading
import urllib.parse
import zlib
from typing import Any

FAILURES = []


def _load_zstd():
    candidates = []
    env_library = os.environ.get("PI_CPP_TEST_ZSTD_LIB") or os.environ.get("ZSTD_LIBRARY")
    if env_library:
        candidates.append(env_library)
    name = ctypes.util.find_library("zstd")
    if name:
        candidates.append(name)
    for name in ("zstd.dll", "libzstd.dll"):
        candidates.append(name)
    for vcpkg_root in (os.environ.get("VCPKG_INSTALLATION_ROOT"), os.environ.get("VCPKG_ROOT")):
        if vcpkg_root:
            candidates.append(os.path.join(
                vcpkg_root, "installed", "x64-windows", "bin", "zstd.dll"))
    # Homebrew's zstd is keg-only on macOS, so find_library() often misses it.
    for prefix in ("/opt/homebrew/opt/zstd/lib", "/usr/local/opt/zstd/lib",
                   "/opt/homebrew/lib", "/usr/local/lib"):
        for filename in ("libzstd.dylib", "libzstd.so", "libzstd.so.1"):
            candidates.append(os.path.join(prefix, filename))
    for candidate in candidates:
        try:
            lib = ctypes.CDLL(candidate)
            lib.ZSTD_getFrameContentSize.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
            lib.ZSTD_getFrameContentSize.restype = ctypes.c_ulonglong
            lib.ZSTD_decompress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
            lib.ZSTD_decompress.restype = ctypes.c_size_t
            lib.ZSTD_isError.argtypes = [ctypes.c_size_t]
            lib.ZSTD_isError.restype = ctypes.c_uint
            return lib
        except Exception:
            continue
    return None


ZSTD = _load_zstd()


def zstd_decompress(data):
    if ZSTD is None:
        raise RuntimeError("zstd library not available to decode request body")
    src = ctypes.create_string_buffer(data, len(data))
    size = ZSTD.ZSTD_getFrameContentSize(ctypes.cast(src, ctypes.c_void_p), len(data))
    if size in (0xFFFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFE):
        size = max(len(data) * 64, 1024 * 1024)
    dst = ctypes.create_string_buffer(int(size))
    written = ZSTD.ZSTD_decompress(ctypes.cast(dst, ctypes.c_void_p), len(dst),
                                   ctypes.cast(src, ctypes.c_void_p), len(data))
    if ZSTD.ZSTD_isError(written):
        raise RuntimeError("zstd decompression failed")
    return dst.raw[:written]


def fail(message):
    FAILURES.append(message)


def eventstream_frame(event_type, payload_obj):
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


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, fmt, *args):  # silence default request logging
        pass

    def _read_body(self):
        length = int(self.headers.get("Content-Length", "0"))
        return self.rfile.read(length) if length else b""

    def _handle_media(self, path, data):
        def require_auth(expected):
            if self.headers.get("Authorization") != f"Bearer {expected}":
                fail(f"media {path}: bad auth {self.headers.get('Authorization')!r}")

        if path == "/or-chat/chat/completions":
            require_auth("or-key")
            if data.get("model") != "google/gemini-2.5-flash-image":
                fail(f"or-chat: model {data.get('model')!r}")
            if data.get("stream") is not False or data.get("modalities") != ["image", "text"]:
                fail(f"or-chat: stream/modalities {data!r}")
            if data.get("image_config") != {"aspect_ratio": "16:9", "image_size": "2K"}:
                fail(f"or-chat: image_config {data.get('image_config')!r}")
            content = data.get("messages", [{}])[0].get("content")
            if not isinstance(content, list) or content[0].get("text") != "draw a circle":
                fail(f"or-chat: content {content!r}")
            if content[1].get("image_url", {}).get("url") != "data:image/png;base64,aW5wdXQ=":
                fail(f"or-chat: image url {content!r}")
            self._send_json(200, {
                "id": "or-img-1",
                "choices": [{
                    "finish_reason": "stop",
                    "message": {
                        "content": "Here it is",
                        "images": [{"image_url": {"url": "data:image/png;base64,aGVsbG8="}}],
                    },
                }],
                "usage": {
                    "prompt_tokens": 20,
                    "completion_tokens": 10,
                    "total_tokens": 30,
                    "prompt_tokens_details": {"cached_tokens": 4},
                    "completion_tokens_details": {"reasoning_tokens": 2, "image_tokens": 7},
                    "is_byok": False,
                    "cost": 0.0123,
                },
            })
            return
        if path == "/or-img/images":
            require_auth("or-key")
            if data.get("prompt") != "A mountain lake at dawn.":
                fail(f"or-img: prompt {data.get('prompt')!r}")
            if data.get("response_format") != "b64_json" or data.get("aspect_ratio") != "16:9" or data.get("resolution") != "2K":
                fail(f"or-img: params {data!r}")
            refs = data.get("input_references")
            if not isinstance(refs, list) or len(refs) != 1 or refs[0]["image_url"]["url"] != "data:image/jpeg;base64,aW5wdXQ=":
                fail(f"or-img: references {refs!r}")
            self._send_json(200, {
                "data": [{"b64_json": "aGVsbG8=", "media_type": "image/png"}],
                "usage": {"prompt_tokens": 5, "completion_tokens": 0, "total_tokens": 5, "cost": 0.005},
            })
            return
        if path in ("/pi-image/image", "/pi-image-error/image"):
            require_auth("pi-image-key")
            if path.endswith("-error/image"):
                if data.get("model") != "pi-img":
                    fail("pi-image-error: bad model")
                self._send_json(400, {"error": {"message": "bad prompt", "code": "invalid"}})
                return
            if data.get("model") != "gateway-image":
                fail(f"pi-image: model {data.get('model')!r}")
            context = data.get("context", {})
            blocks = context.get("input", [])
            if len(blocks) != 2 or blocks[0] != {"type": "text", "text": "make blue"} or blocks[1] != {"type": "image", "data": "aW5wdXQ=", "mimeType": "image/png"}:
                fail(f"pi-image: context {context!r}")
            opts = data.get("options", {})
            if opts.get("aspectRatio") != "1:1" or opts.get("size") != "1K" or opts.get("sessionId") != "s1" or opts.get("metadata") != {"trace": "x"}:
                fail(f"pi-image: options {opts!r}")
            self._send_json(200, {
                "responseId": "pi-img-1",
                "output": [
                    {"type": "text", "text": "caption"},
                    {"type": "image", "data": "aGVsbG8=", "mimeType": "image/png"},
                ],
                "usage": {
                    "input": 10, "output": 20, "cacheRead": 0, "cacheWrite": 0, "totalTokens": 30,
                    "cost": {"total": 0.25, "totalFromProvider": True},
                },
            })
            return
        if path in ("/pi-decision/decision", "/pi-decision-error/decision"):
            require_auth("pi-decision-key")
            if path.endswith("-error/decision"):
                self._send_json(500, {"error": {"message": "decision boom"}})
                return
            if data.get("model") != "gateway-decision":
                fail(f"pi-decision: model {data.get('model')!r}")
            if data.get("options") != {"sessionId": "sess-d"}:
                fail(f"pi-decision: options {data.get('options')!r}")
            context = data.get("context", {})
            if context.get("state") != {"message": "great"}:
                fail(f"pi-decision: state {context.get('state')!r}")
            if context.get("images") != [{"type": "image", "data": "aW1n", "mimeType": "image/png"}]:
                fail(f"pi-decision: images {context.get('images')!r}")
            questions = context.get("questions", {})
            if set(questions) != {"cat", "sat", "ok"}:
                fail(f"pi-decision: questions {questions!r}")
            self._send_json(200, {
                "responseId": "pd-1",
                "answers": {
                    "cat": {"type": "choice", "choice": "approval", "probabilities": {"approval": 0.8, "correction": 0.2}, "confidence": 0.6},
                    "sat": {"type": "score", "score": 1.5, "confidence": 0.7},
                    "ok": {"type": "bool", "probability": 0.9},
                },
                "usage": {"input": 11, "output": 3, "cacheRead": 1, "cacheWrite": 0, "totalTokens": 15},
            })
            return
        if path in ("/openai-decisions/decisions", "/openai-decisions-refusal/decisions"):
            if self.headers.get("Authorization") != "Bearer openai-key":
                fail(f"openai-decisions: bad auth {self.headers.get('Authorization')!r}")
            if data.get("model") != "gpt-6-luna":
                fail(f"openai-decisions: model {data.get('model')!r}")
            if path.endswith("-refusal/decisions"):
                self._send_json(200, {"answers": [
                    {"name": "cat", "type": "refusal"},
                    {"name": "sat", "type": "refusal"},
                    {"name": "ok", "type": "refusal"},
                ], "usage": {"input_tokens": 2}})
                return
            if data.get("input") != '{"message":"great"}':
                fail(f"openai-decisions: input {data.get('input')!r}")
            questions = data.get("questions", [])
            if len(questions) != 3:
                fail(f"openai-decisions: questions {questions!r}")
            if questions[0].get("type") != "choice" or questions[0].get("choices") != [{"value": "approval", "description": "yes"}, {"value": "correction"}]:
                fail(f"openai-decisions: choice q {questions[0]!r}")
            if questions[1].get("type") != "score" or [x.get("label") for x in questions[1].get("levels", [])] != ["bad", "mid", "good"]:
                fail(f"openai-decisions: score q {questions[1]!r}")
            if questions[2].get("type") != "predicate" or "True means: approved" not in questions[2].get("instructions", ""):
                fail(f"openai-decisions: predicate q {questions[2]!r}")
            self._send_json(200, {
                "answers": [
                    {"name": "cat", "type": "choice", "choice": "approval", "probabilities": [{"value": "approval", "probability": 0.8}, {"value": "correction", "probability": 0.2}], "confidence": 0.6},
                    {"name": "sat", "type": "score", "score": 1.0, "confidence": 0.5},
                    {"name": "ok", "type": "predicate", "probability": 0.75},
                ],
                "usage": {"input_tokens": 30, "output_tokens": 5},
            })
            return
        if path == "/systemone/systemone":
            if self.headers.get("Authorization") != "Bearer typesafe-key":
                fail(f"systemone: bad auth {self.headers.get('Authorization')!r}")
            if self.headers.get("TypeSafe-Danger-Zone-Images") != "true":
                fail(f"systemone: missing image opt-in {self.headers.get('TypeSafe-Danger-Zone-Images')!r}")
            if data.get("model") != "jev-latest":
                fail(f"systemone: model {data.get('model')!r}")
            state = data.get("state")
            if not isinstance(state, list) or state[0] != "<image-1>" or state[1] != {"message": "great"}:
                fail(f"systemone: state {state!r}")
            if data.get("assets", {}).get("<image-1>") != {"type": "image", "format": "png", "data_base64": "aW1n"}:
                fail(f"systemone: assets {data.get('assets')!r}")
            questions = data.get("questions", {})
            if questions.get("ok", {}).get("type") != "noul":
                fail(f"systemone: bool question {questions!r}")
            self._send_json(200, {
                "answers": {
                    "cat": {"type": "choice", "choice": "approval", "probabilities": {"approval": 0.7, "correction": 0.3}, "confidence": 0.4},
                    "sat": {"type": "score", "score": 0.5, "confidence": 0.2},
                    "ok": {"type": "noul", "noul": 0.85},
                },
                "usage": {"input_tokens": 12, "output_tokens": 0},
            })
            return
        if path == "/cfclassify/accounts/acct-123/ai/run":
            if self.headers.get("Authorization") != "Bearer cf-key":
                fail(f"cfclassify: bad auth {self.headers.get('Authorization')!r}")
            if data.get("model") != "@cf/cloudflare/clef":
                fail(f"cfclassify: model {data.get('model')!r}")
            inp = data.get("input", {})
            if inp.get("images") != ["data:image/webp;base64,aW1n"]:
                fail(f"cfclassify: images {inp.get('images')!r}")
            if inp.get("state") != {"message": "great"}:
                fail(f"cfclassify: state {inp.get('state')!r}")
            if inp.get("questions", {}).get("ok", {}).get("type") != "noul":
                fail("cfclassify: questions")
            self._send_json(200, {
                "success": True,
                "result": {
                    "model": "@cf/cloudflare/clef",
                    "answers": {
                        "cat": {"type": "choice", "choice": "a", "probabilities": {"a": 0.9, "b": 0.1}, "confidence": 0.8},
                        "sat": {"type": "score", "score": 1.0, "confidence": 0.5},
                        "ok": {"type": "noul", "noul": 0.6},
                    },
                    "usage": {"input_tokens": 8, "output_tokens": 0},
                },
            })
            return
        fail(f"media: unhandled path {path}")
        self._send_json(404, {"error": {"message": "not found"}})

    def _handle_llama_classify(self, path, data):
        if path == "/llama-classify/tokenize":
            content = data.get("content")
            table = {
                "\n": [10],
                "\nYes": [10, 11],
                "\nNo": [10, 12],
                "\nA": [10, 21],
                "\nB": [10, 22],
                "\n0": [10, 31],
                "\n1": [10, 32],
                "\n2": [10, 33],
                "Yes": [11],
                "No": [12],
                "A": [21],
                "B": [22],
                "0": [31],
                "1": [32],
                "2": [33],
            }
            if content not in table:
                fail(f"llama-classify: unknown tokenize content {content!r}")
                self._send_json(400, {"error": {"message": "unknown"}})
                return
            self._send_json(200, {"tokens": table[content]})
            return
        if path == "/llama-classify/apply-template":
            messages = data.get("messages", [])
            if len(messages) != 2 or messages[0].get("role") != "system" or "Judge" not in messages[0].get("content", "") and "answer one question" not in messages[0].get("content", ""):
                fail(f"llama-classify: template messages {messages!r}")
            if data.get("chat_template_kwargs") != {"enable_thinking": False}:
                fail(f"llama-classify: template kwargs {data.get('chat_template_kwargs')!r}")
            content = messages[1].get("content", "")
            if "State:" not in content or "Question:" not in content:
                fail(f"llama-classify: template content {content!r}")
            self._send_json(200, {"prompt": "<|system|>...<|user|>prompt<|assistant|>\n"})
            return
        if path == "/llama-classify/completion":
            if data.get("n_predict") != 1 or data.get("temperature") != 0 or data.get("post_sampling_probs") is not False:
                fail(f"llama-classify: completion params {data!r}")
            self._send_json(200, {
                "completion_probabilities": [{
                    "top_logprobs": [
                        {"id": 11, "logprob": -0.2},
                        {"id": 12, "logprob": -1.6},
                        {"id": 21, "logprob": -0.1},
                        {"id": 22, "logprob": -2.3},
                        {"id": 31, "logprob": -1.0},
                        {"id": 32, "logprob": -0.1},
                        {"id": 33, "logprob": -2.0},
                    ]
                }]
            })
            return
        fail(f"llama-classify: unhandled path {path}")
        self._send_json(404, {"error": {"message": "not found"}})

    def _send_sse(self, events):
        payload = "".join(events).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(payload)
        self.wfile.flush()

    def _send_eventstream(self, frames):
        body = b"".join(frames)
        self.send_response(200)
        self.send_header("Content-Type", "application/vnd.amazon.eventstream")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()

    def _send_json(self, status, obj, headers=None):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):  # noqa: N802
        path = self.path.split("?", 1)[0]
        if path.startswith("/codex-ws/") or path.startswith("/codex-fail-ws/"):
            self._handle_codex_websocket(path)
            return
        if path == "/sso/federation/credentials":
            from urllib.parse import parse_qs, urlparse
            query = parse_qs(urlparse(self.path).query)
            if query.get("account_id") != ["1"] or query.get("role_name") != ["Dev"]:
                fail(f"sso credentials: bad query {self.path!r}")
            if self.headers.get("x-amz-sso_bearer_token") != "sso-access":
                fail(f"sso credentials: bad bearer {self.headers.get('x-amz-sso_bearer_token')!r}")
            self._send_json(200, {
                "roleCredentials": {
                    "accessKeyId": "AKIASS O",
                    "secretAccessKey": "sso-secret",
                    "sessionToken": "sso-token",
                    "expiration": 4070908800000,
                }
            })
            return
        if path == "/ecs/creds":
            if self.headers.get("Authorization") != "Bearer pod":
                fail(f"ecs creds: bad auth {self.headers.get('Authorization')!r}")
            self._send_json(200, {
                "AccessKeyId": "AKIAECS",
                "SecretAccessKey": "ecs-secret",
                "Token": "ecs-token",
                "Expiration": "2099-01-01T00:00:00Z",
            })
            return
        if path.startswith("/imds/latest/meta-data/iam/security-credentials/"):
            if self.headers.get("x-aws-ec2-metadata-token") != "imds-token":
                fail(f"imds: bad token {self.headers.get('x-aws-ec2-metadata-token')!r}")
            if path.endswith("/web-role"):
                self._send_json(200, {
                    "AccessKeyId": "AKIAEC2",
                    "SecretAccessKey": "ec2-secret",
                    "Token": "ec2-token",
                    "Expiration": "2099-01-01T00:00:00Z",
                })
            else:
                body = b"web-role\n"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)
            return
        if path.startswith("/llama"):
            self._handle_llama_get(path)
            return
        if path.startswith("/schema-resolver/"):
            self._handle_schema_resolver(path)
            return
        if path == "/computeMetadata/v1/instance/service-accounts/default/token":
            if self.headers.get("Metadata-Flavor") != "Google":
                fail("metadata: missing Metadata-Flavor header")
            if "scopes=" not in self.path:
                fail(f"metadata: missing scopes query {self.path!r}")
            self._send_json(200, {"access_token": "metadata-token", "expires_in": 3600})
            return
        self.send_response(404)
        self.end_headers()

    def _handle_gcp_token(self, path: str, raw_body: str) -> None:
        import base64
        from urllib.parse import parse_qs

        form = {k: v[0] for k, v in parse_qs(raw_body, keep_blank_values=True).items()}
        if path == "/gcp/token-error":
            self._send_json(400, {"error": "invalid_grant", "error_description": "bad refresh"})
            return
        if form.get("grant_type") == "refresh_token":
            if form.get("client_id") != "cid" or form.get("client_secret") != "csecret" or form.get("refresh_token") != "r1":
                fail(f"gcp token: bad authorized_user form {form!r}")
            self._send_json(200, {"access_token": "adc-token", "expires_in": 3600, "token_type": "Bearer"})
            return
        if form.get("grant_type") == "urn:ietf:params:oauth:grant-type:jwt-bearer":
            assertion = form.get("assertion", "")
            parts = assertion.split(".")
            if len(parts) != 3:
                fail(f"gcp token: bad assertion {assertion!r}")
            else:
                def decode(segment: str) -> Any:
                    pad = "=" * (-len(segment) % 4)
                    return json.loads(base64.urlsafe_b64decode(segment + pad))
                header = decode(parts[0])
                claims = decode(parts[1])
                if header != {"alg": "RS256"}:
                    fail(f"gcp token: bad jwt header {header!r}")
                if claims.get("iss") != "bot@p.iam.gserviceaccount.com":
                    fail(f"gcp token: bad iss {claims!r}")
                if claims.get("scope") != "https://www.googleapis.com/auth/cloud-platform":
                    fail(f"gcp token: bad scope {claims!r}")
                if claims.get("aud") != f"http://127.0.0.1:{self.server.server_port}/gcp/token":
                    fail(f"gcp token: bad aud {claims!r}")
                if claims.get("exp", 0) - claims.get("iat", 0) != 3600:
                    fail(f"gcp token: bad iat/exp {claims!r}")
                if len(base64.urlsafe_b64decode(parts[2] + "=" * (-len(parts[2]) % 4))) != 256:
                    fail("gcp token: signature length != 256")
            self._send_json(200, {"access_token": "sa-token", "expires_in": 3600, "token_type": "Bearer"})
            return
        fail(f"gcp token: unexpected form {form!r}")
        self._send_json(400, {"error": "unsupported_grant_type"})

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
            fail(f"llama get: bad auth {auth!r}")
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
            fail(f"llama chat: bad auth {self.headers.get('Authorization')!r}")
        if data.get("stream") is not True:
            fail(f"llama chat: stream {data.get('stream')!r}")
        if data.get("model") != "qwen-effort":
            fail(f"llama chat: model {data.get('model')!r}")
        if data.get("max_tokens") != 8192:
            fail(f"llama chat: max_tokens {data.get('max_tokens')!r}")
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
            fail(f"llama chat: chat_template_kwargs {kwargs!r} != {expected!r}")
        reply = "llama ok high" if "LLAMAHIGH" in last else "llama ok off"
        self._send_sse([
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": reply}, "finish_reason": None}]}, separators=(",", ":")) + "\n\n",
            "data: " + json.dumps({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}, separators=(",", ":")) + "\n\n",
            "data: [DONE]\n\n",
        ])

    def do_PUT(self):  # noqa: N802
        body = self._read_body()
        path = self.path.split("?", 1)[0]
        if path == "/imds/latest/api/token":
            if self.headers.get("x-aws-ec2-metadata-token-ttl-seconds") != "21600":
                fail("imds: bad token ttl header")
            payload = b"imds-token"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(payload)
            return
        self.send_response(404)
        self.end_headers()

    def do_POST(self):
        body = self._read_body()
        encoding = (self.headers.get("Content-Encoding") or "").strip().lower()
        if encoding == "zstd":
            try:
                body = zstd_decompress(body)
            except Exception as exc:  # noqa: BLE001
                fail(f"{self.path}: zstd request body decode failed: {exc}")
                self._send_json(400, {"error": {"message": "zstd decode failed"}})
                return
        elif encoding and encoding != "identity":
            fail(f"{self.path}: unsupported request Content-Encoding {encoding!r}")
        path = self.path.split("?", 1)[0]
        if path in ("/oauth/token", "/oauth/error-token", "/oauth/refresh"):
            self._handle_oauth(path, body.decode("utf-8"))
            return
        if path in ("/gcp/token", "/gcp/token-error"):
            self._handle_gcp_token(path, body.decode("utf-8"))
            return
        if path == "/sts":
            self._handle_sts(body.decode("utf-8"))
            return
        try:
            data = json.loads(body.decode("utf-8")) if body else {}
        except Exception as exc:  # noqa: BLE001
            fail(f"{path}: invalid JSON request body: {exc}")
            self._send_json(400, {"error": {"message": "invalid json"}})
            return

        if path.startswith("/llama-classify/"):
            self._handle_llama_classify(path, data)
            return
        if path in ("/or-chat/chat/completions", "/or-img/images", "/pi-image/image",
                    "/pi-image-error/image", "/pi-decision/decision", "/pi-decision-error/decision",
                    "/openai-decisions/decisions", "/openai-decisions-refusal/decisions",
                    "/systemone/systemone", "/cfclassify/accounts/acct-123/ai/run"):
            self._handle_media(path, data)
            return
        if path == "/openai/v1/chat/completions":
            self._handle_openai(data)
        elif path == "/anthropic/v1/messages":
            self._handle_anthropic(data)
        elif path == "/anthropic-strict/v1/messages":
            self._handle_anthropic_strict(data)
        elif path == "/anthropic-schema/v1/messages":
            self._handle_anthropic_schema(data)
        elif path == "/azure/openai/v1/chat/completions":
            self._handle_azure(data)
        elif path == "/google/models/gemini-mock:streamGenerateContent":
            self._handle_google(data)
        elif path == "/google-vertex/v1/publishers/google/models/gemini-vertex-mock:streamGenerateContent":
            self._handle_google_vertex(data)
        elif path == "/google-vertex-adc/v1/publishers/google/models/gemini-vertex-mock:streamGenerateContent":
            self._handle_google_vertex_adc(data)
        elif path == "/google-vertex-sa/v1/publishers/google/models/gemini-vertex-mock:streamGenerateContent":
            self._handle_google_vertex_sa(data)
        elif path == "/google-interactions/v1beta/interactions:createPerUserQuota":
            self._handle_google_interactions(data)
        elif path == "/google-interactions-incomplete/v1beta/interactions:createPerUserQuota":
            self._handle_google_interactions_incomplete(data)
        elif path == "/google-interactions-sse-error/v1beta/interactions:createPerUserQuota":
            self._handle_google_interactions_sse_error(data)
        elif path == "/google-interactions-allowance/v1beta/interactions:createPerUserQuota":
            if self.headers.get("Authorization") != "Bearer interactions-token":
                fail("google interactions allowance: bad auth")
            self._send_json(
                429,
                {"error": {"message": "You've reached your monthly Google AI Ultra allowance in third-party apps. Switch to a Gemini API key or wait for it to reset."}},
                headers={"Retry-After": "1050000"},
            )
        elif path == "/google-interactions-not-on-plan/v1beta/interactions:createPerUserQuota":
            self._send_json(
                429,
                {"error": {"message": "Resource exhausted.", "details": [{"@type": "type.googleapis.com/google.rpc.QuotaFailure", "violations": [{"quotaId": "GenerateRequestsPerMinutePerUserPerModel", "quotaValue": "0"}]}]}},
            )
        elif path == "/google-interactions-signin/v1beta/interactions:createPerUserQuota":
            self._send_json(
                401,
                [{"error": {"code": 401, "message": "Request had invalid authentication credentials.", "status": "UNAUTHENTICATED"}}],
            )
        elif path == "/openai-responses/v1/responses":
            self._handle_openai_responses(data)
        elif path == "/codex/v1/codex/responses":
            self._handle_codex_responses(data)
        elif path == "/codex-ws/v1/codex/responses":
            self._handle_codex_responses(data)
        elif path == "/codex-fail-ws/v1/codex/responses":
            self._handle_codex_responses(data)
        elif path == "/codex-incomplete/v1/codex/responses":
            self._handle_codex_incomplete(data)
        elif path == "/codex-error/v1/codex/responses":
            self._handle_codex_error(data)
        elif path == "/azure-chat/v1/chat/completions":
            self._handle_azure_chat(data)
        elif path == "/azure-responses/openai/v1/responses":
            self._handle_azure_responses(data)
        elif path == "/azure-responses-error/openai/v1/responses":
            if self.headers.get("api-key") != "azure-key":
                fail(f"azure responses error: bad api-key {self.headers.get('api-key')!r}")
            self._send_json(400, {"error": {"message": "Bad input", "code": "bad"}})
        elif path == "/azure-responses-plain/openai/v1/responses":
            body_text = b"upstream down"
            self.send_response(502)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body_text)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body_text)
            self.wfile.flush()
        elif path == "/bedrock-profile/model/mock-model/converse-stream":
            self._handle_bedrock_profile(data, body, path)
        elif path == "/bedrock/model/mock-model/converse-stream":
            self._handle_bedrock_sigv4(data, body, path)
        elif path == "/bedrock/model/mock-bearer-model/converse-stream":
            self._handle_bedrock_bearer(data)
        elif path == "/bedrock-strict/model/mock-strict-model/converse-stream":
            self._handle_bedrock_strict(data)
        elif path == "/bedrock-error/model/mock-model/converse-stream":
            self._send_json(400, {"message": "bad input"})
        elif path == "/mistral/v1/chat/completions":
            self._handle_mistral(data)
        elif path == "/pi-messages/messages":
            self._handle_pi_messages(data)
        elif path == "/pi-messages-debug/messages":
            query = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
            if query.get("debug") != ["1"]:
                fail(f"pi-messages debug: missing debug=1 query in {self.path!r}")
            self._handle_pi_messages(data)
        elif path == "/pi-messages-payload/messages":
            if self.headers.get("Authorization") != "Bearer test-pi-messages-key":
                fail(f"pi-messages payload: bad auth {self.headers.get('Authorization')!r}")
            if data.get("rewritten") is not True:
                fail(f"pi-messages payload: onPayload rewrite missing {data!r}")
            if (data.get("options") or {}).get("payloadRewrite") != "yes":
                fail(f"pi-messages payload: options rewrite missing {data!r}")
            self._send_sse([
                'data: {"type":"start"}\n\n',
                'data: {"type":"text_start","contentIndex":0}\n\n',
                'data: {"type":"text_delta","contentIndex":0,"delta":"rewritten"}\n\n',
                'data: {"type":"text_end","contentIndex":0,"content":"rewritten"}\n\n',
                'data: {"type":"done","reason":"stop","usage":{"input":2,"output":1,"cacheRead":0,"cacheWrite":0,"totalTokens":3}}\n\n',
                "data: [DONE]\n\n",
            ])
        elif path == "/pi-messages-error/messages":
            if self.headers.get("Authorization") != "Bearer test-pi-messages-key":
                fail(f"pi-messages error: bad auth {self.headers.get('Authorization')!r}")
            self._send_sse([
                'data: {"type":"start"}\n\n',
                'data: {"type":"text_start","contentIndex":0}\n\n',
                'data: {"type":"text_delta","contentIndex":0,"delta":"partial"}\n\n',
                'data: {"type":"text_end","contentIndex":0,"content":"partial"}\n\n',
                'data: {"type":"error","reason":"error","errorMessage":"boom","usage":{"input":1,"output":1,"cacheRead":0,"cacheWrite":0,"totalTokens":2}}\n\n',
            ])
        elif path == "/pi-messages-http-error/messages":
            if self.headers.get("Authorization") != "Bearer test-pi-messages-key":
                fail(f"pi-messages http error: bad auth {self.headers.get('Authorization')!r}")
            self._send_json(400, {"error": {"message": "bad request body", "code": "invalid_request"}})
        elif path == "/pi-messages-no-terminal/messages":
            if self.headers.get("Authorization") != "Bearer test-pi-messages-key":
                fail(f"pi-messages no terminal: bad auth {self.headers.get('Authorization')!r}")
            self._send_sse([
                'data: {"type":"start"}\n\n',
                'data: {"type":"text_start","contentIndex":0}\n\n',
                'data: {"type":"text_delta","contentIndex":0,"delta":"half"}\n\n',
            ])
        elif path == "/mistral-error/v1/chat/completions":
            if self.headers.get("Authorization") != "Bearer test-mistral-key":
                fail(f"mistral error: bad auth {self.headers.get('Authorization')!r}")
            self._send_sse([
                'data: {"id":"err-1","choices":[{"index":0,"delta":{},"finish_reason":"error"}],"usage":{"prompt_tokens":1,"completion_tokens":0,"total_tokens":1}}\n\n',
                "data: [DONE]\n\n",
            ])
        elif path == "/mistral-http-error/v1/chat/completions":
            if self.headers.get("Authorization") != "Bearer test-mistral-key":
                fail(f"mistral http error: bad auth {self.headers.get('Authorization')!r}")
            body_text = b"bad tool schema"
            self.send_response(422)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body_text)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body_text)
            self.wfile.flush()
        elif path == "/llama/v1/chat/completions":
            self._handle_llama_chat(data)
        elif path == "/error/chat/completions":
            if self.headers.get("Authorization") != "Bearer error-key":
                fail("error endpoint: missing bearer auth")
            self._send_json(401, {"error": {"message": "invalid api key"}})
        elif path == "/agent-openai/v1/chat/completions":
            self._handle_agent_openai(data)
        elif path.startswith("/retry") and path.endswith("/v1/chat/completions"):
            self._handle_retry(path, data)
        else:
            fail(f"unexpected path: {path}")
            self._send_json(404, {"error": {"message": f"unknown path {path}"}})

    def _handle_retry(self, path, data):
        if self.headers.get("Authorization") != "Bearer retry-key":
            fail(f"retry: bad auth {self.headers.get('Authorization')!r}")
        with self.server.count_lock:
            count = self.server.request_counts.get(path, 0) + 1
            self.server.request_counts[path] = count
        if path == "/retry/v1/chat/completions":
            if count <= 2:
                self._send_json(429, {"error": {"message": "rate limited"}}, headers={"Retry-After-Ms": "1"})
                return
        elif path == "/retry-after/v1/chat/completions":
            if count <= 1:
                self._send_json(429, {"error": {"message": "slow down"}}, headers={"Retry-After": "0"})
                return
        elif path == "/retry-date/v1/chat/completions":
            if count <= 1:
                self._send_json(
                    429,
                    {"error": {"message": "retry on date"}},
                    headers={"Retry-After": "Wed, 21 Oct 2015 07:28:00 GMT"},
                )
                return
        elif path == "/retry-true/v1/chat/completions":
            if count <= 1:
                self._send_json(
                    400,
                    {"error": {"message": "override says retry"}},
                    headers={"x-should-retry": "true"},
                )
                return
        elif path == "/retry-409/v1/chat/completions":
            if count <= 1:
                self._send_json(409, {"error": {"message": "conflict retry"}})
                return
        elif path == "/retry-nope/v1/chat/completions":
            self._send_json(500, {"error": {"message": "server down"}}, headers={"x-should-retry": "false"})
            return
        elif path == "/retry-cap/v1/chat/completions":
            self._send_json(429, {"error": {"message": "long wait"}}, headers={"Retry-After": "120"})
            return
        events = [
            'data: {"choices":[{"index":0,"delta":{"content":"retry ok"}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}\n\n',
            'data: {"choices":[],"usage":{"prompt_tokens":1,"completion_tokens":1}}\n\n',
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_oauth(self, path, raw_body):
        form = urllib.parse.parse_qs(raw_body, keep_blank_values=True)
        def value(name):
            values = form.get(name)
            return values[0] if values else None
        if path == "/oauth/error-token":
            self._send_json(400, {"error": "invalid_grant", "error_description": "bad code"})
            return
        if path == "/oauth/token":
            expected = {
                "grant_type": "authorization_code",
                "client_id": "test-client",
                "code": "good-code",
                "redirect_uri": "http://127.0.0.1:1455/callback",
            }
            for key, wanted in expected.items():
                if value(key) != wanted:
                    fail(f"oauth token: bad {key}: {value(key)!r}")
            if not value("code_verifier"):
                fail("oauth token: missing code_verifier")
            self._send_json(200, {
                "access_token": "access-1",
                "refresh_token": "refresh-1",
                "token_type": "Bearer",
                "expires_in": 3600,
                "scope": "read write",
            })
            return
        if path == "/oauth/refresh":
            if value("grant_type") != "refresh_token":
                fail(f"oauth refresh: bad grant_type {value('grant_type')!r}")
            if value("refresh_token") != "refresh-1":
                fail(f"oauth refresh: bad refresh_token {value('refresh_token')!r}")
            if value("client_id") != "test-client":
                fail(f"oauth refresh: bad client_id {value('client_id')!r}")
            if value("extra") != "yes":
                fail(f"oauth refresh: bad extra {value('extra')!r}")
            self._send_json(200, {
                "access_token": "access-2",
                "refresh_token": "refresh-2",
                "expires_in": 7200,
            })
            return
        fail(f"unexpected oauth path {path}")

    def _handle_mistral(self, data):
        if self.headers.get("Authorization") != "Bearer test-mistral-key":
            fail(f"mistral: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("accept") != "text/event-stream":
            fail(f"mistral: bad accept {self.headers.get('accept')!r}")
        if self.headers.get("content-type") != "application/json":
            fail(f"mistral: bad content-type {self.headers.get('content-type')!r}")
        if not self.headers.get("user-agent", "").startswith("pi-cpp/0.1.0 ("):
            fail(f"mistral: bad user-agent {self.headers.get('user-agent')!r}")
        if self.headers.get("X-Custom") != "value":
            fail(f"mistral: bad custom header {self.headers.get('X-Custom')!r}")
        if self.headers.get("x-affinity") != "session-1":
            fail(f"mistral: bad x-affinity {self.headers.get('x-affinity')!r}")
        if data.get("model") != "mistral-large-latest":
            fail(f"mistral: bad model {data.get('model')!r}")
        if data.get("stream") is not True:
            fail("mistral: stream must be true")
        if data.get("max_tokens") != 123:
            fail(f"mistral: bad max_tokens {data.get('max_tokens')!r}")
        if data.get("temperature") != 0.25:
            fail(f"mistral: bad temperature {data.get('temperature')!r}")
        if data.get("reasoning_effort") != "high":
            fail(f"mistral: bad reasoning_effort {data.get('reasoning_effort')!r}")
        if "prompt_mode" in data:
            fail(f"mistral: unexpected prompt_mode {data.get('prompt_mode')!r}")
        if data.get("prompt_cache_key") != "session-1":
            fail(f"mistral: bad prompt_cache_key {data.get('prompt_cache_key')!r}")
        if "maxTokens" in data or "promptCacheKey" in data or "promptMode" in data:
            fail(f"mistral: camelCase keys leaked into wire payload: {data.keys()!r}")
        messages = data.get("messages")
        expected_messages = [
            {"role": "system", "content": "Be precise"},
            {
                "role": "user",
                "content": [
                    {"type": "text", "text": "describe"},
                    {"type": "image_url", "image_url": "data:image/png;base64,aGVsbG8="},
                ],
            },
            {
                "role": "assistant",
                "prefix": False,
                "content": [
                    {"type": "thinking", "thinking": [{"type": "text", "text": "reason"}]},
                    {"type": "text", "text": "answer"},
                ],
                "tool_calls": [
                    {
                        "id": "abc123456",
                        "type": "function",
                        "function": {"name": "lookup", "arguments": '{"query":"pi"}'},
                        "index": 0,
                    }
                ],
            },
            {
                "role": "tool",
                "tool_call_id": "abc123456",
                "name": "lookup",
                "content": [
                    {"type": "text", "text": "found"},
                    {"type": "image_url", "image_url": "data:image/png;base64,aGVsbG8="},
                ],
            },
        ]
        if messages != expected_messages:
            fail(f"mistral: messages mismatch:\n  got: {messages!r}\n  expected: {expected_messages!r}")
        tools = data.get("tools")
        if not isinstance(tools, list) or len(tools) != 1:
            fail(f"mistral: tools {tools!r}")
        else:
            tool = tools[0]
            if tool.get("type") != "function" or tool.get("function", {}).get("name") != "lookup":
                fail(f"mistral: bad tool {tool!r}")
            if tool.get("function", {}).get("description") != "Look something up":
                fail(f"mistral: bad tool description {tool!r}")
            if tool.get("function", {}).get("strict") is not False:
                fail(f"mistral: strict must be false {tool!r}")
            params = tool.get("function", {}).get("parameters", {})
            if params.get("required") != ["query"]:
                fail(f"mistral: bad tool params {params!r}")

        events = [
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"content":[{"type":"thinking","thinking":[{"type":"text","text":"reason"}]}]}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"content":""}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"content":[{"type":"text","text":""}]}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"content":"Hello "}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"content":[{"type":"text","text":"mistral"}]}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"content":"","tool_calls":[{"id":"stream123","index":0,"function":{"name":"lookup","arguments":"{\\"query\\":"}}]}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":null,"delta":{"tool_calls":[{"index":0,"function":{"name":"","arguments":"\\"pi\\"}"}}]}}]}\n\n',
            'data: {"id":"mistral-response-id","choices":[{"index":0,"finish_reason":"tool_calls","delta":{}}],"usage":{"prompt_tokens":10,"completion_tokens":4,"total_tokens":14,"prompt_tokens_details":{"cached_tokens":3}}}\n\n',
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_pi_messages(self, data):
        if self.headers.get("Authorization") != "Bearer test-pi-messages-key":
            fail(f"pi-messages: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("accept") != "text/event-stream":
            fail(f"pi-messages: bad accept {self.headers.get('accept')!r}")
        if self.headers.get("content-type") != "application/json":
            fail(f"pi-messages: bad content-type {self.headers.get('content-type')!r}")
        if not self.headers.get("user-agent", "").startswith("pi-cpp/0.1.0 ("):
            fail(f"pi-messages: bad user-agent {self.headers.get('user-agent')!r}")
        if self.headers.get("X-Custom") != "value":
            fail(f"pi-messages: bad custom header {self.headers.get('X-Custom')!r}")
        if data.get("model") != "clef-chat":
            fail(f"pi-messages: bad model {data.get('model')!r}")
        options = data.get("options") or {}
        if options.get("temperature") != 0.2:
            fail(f"pi-messages: bad temperature {options.get('temperature')!r}")
        if options.get("maxTokens") != 256:
            fail(f"pi-messages: bad maxTokens {options.get('maxTokens')!r}")
        if options.get("reasoning") != "high":
            fail(f"pi-messages: bad reasoning {options.get('reasoning')!r}")
        if options.get("sessionId") != "session-pm":
            fail(f"pi-messages: bad sessionId {options.get('sessionId')!r}")
        expected_choice = {"type": "function", "function": {"name": "lookup"}}
        if options.get("toolChoice") != expected_choice:
            fail(f"pi-messages: bad toolChoice {options.get('toolChoice')!r}")
        context = data.get("context") or {}
        messages = context.get("messages")
        if not isinstance(messages, list) or len(messages) != 4:
            fail(f"pi-messages: messages {messages!r}")
            return
        system, user, assistant, tool_result = messages
        if system.get("role") != "system" or system.get("content") != "Be precise":
            fail(f"pi-messages: system message {system!r}")
        tools_added = system.get("toolsAdded")
        if not isinstance(tools_added, list) or len(tools_added) != 1:
            fail(f"pi-messages: toolsAdded {tools_added!r}")
        elif tools_added[0].get("name") != "lookup" or tools_added[0].get("parameters", {}).get("required") != ["query"]:
            fail(f"pi-messages: tool declaration {tools_added[0]!r}")
        expected_user = {"role": "user", "content": [{"type": "text", "text": "describe"}], "timestamp": 111}
        if user != expected_user:
            fail(f"pi-messages: user message {user!r} != {expected_user!r}")
        if assistant.get("role") != "assistant" or assistant.get("stopReason") != "stop":
            fail(f"pi-messages: assistant message {assistant!r}")
        assistant_content = assistant.get("content") or []
        if [block.get("type") for block in assistant_content] != ["thinking", "text", "toolCall"]:
            fail(f"pi-messages: assistant content {assistant_content!r}")
        elif assistant_content[2].get("id") != "prev-call" or assistant_content[2].get("arguments") != {"query": "pi"}:
            fail(f"pi-messages: assistant tool call {assistant_content[2]!r}")
        if tool_result.get("role") != "toolResult" or tool_result.get("toolCallId") != "prev-call" or \
                tool_result.get("toolName") != "lookup" or tool_result.get("isError") is not False:
            fail(f"pi-messages: tool result {tool_result!r}")

        events = [
            'data: {"type":"start"}\n\n',
            'data: {"type":"thinking_start","contentIndex":0}\n\n',
            'data: {"type":"thinking_delta","contentIndex":0,"delta":"think"}\n\n',
            'data: {"type":"thinking_end","contentIndex":0,"content":"think","contentSignature":"sig-1"}\n\n',
            'data: {"type":"text_start","contentIndex":1}\n\n',
            'data: {"type":"text_delta","contentIndex":1,"delta":"Hello "}\n\n',
            'data: {"type":"text_delta","contentIndex":1,"delta":"radius"}\n\n',
            'data: {"type":"text_end","contentIndex":1,"content":"Hello radius"}\n\n',
            'data: {"type":"toolcall_start","contentIndex":2,"id":"call-1","toolName":"lookup"}\n\n',
            'data: {"type":"toolcall_delta","contentIndex":2,"delta":"{\\"query\\":"}\n\n',
            'data: {"type":"toolcall_delta","contentIndex":2,"delta":"\\"pi\\"}"}\n\n',
            'data: {"type":"toolcall_end","contentIndex":2,"toolCall":{"type":"toolCall","id":"call-1","name":"lookup","arguments":{"query":"pi"}}}\n\n',
            'data: {"type":"done","reason":"toolUse","usage":{"input":11,"output":7,"cacheRead":2,"cacheWrite":1,"totalTokens":21,"cost":{"input":0.001,"output":0.002,"cacheRead":0.0005,"cacheWrite":0,"total":0.0035}},"responseId":"resp-1","responseModel":"clef-chat-2026","providerThinkingLevel":"high","rewrite":{"policyId":"p1","policyVersion":2,"changed":true,"tokenCountChange":-5,"messageCountChange":0,"systemPromptChanged":false}}\n\n',
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_openai(self, data):
        if self.headers.get("Authorization") != "Bearer test-openai-key":
            fail(f"openai: bad auth header {self.headers.get('Authorization')!r}")
        if data.get("model") != "gpt-mock":
            fail(f"openai: unexpected model {data.get('model')!r}")
        if data.get("stream") is not True:
            fail("openai: stream must be true")
        if data.get("max_completion_tokens") != 321:
            fail(f"openai: unexpected max_completion_tokens {data.get('max_completion_tokens')!r}")
        if data.get("stream_options") != {"include_usage": True}:
            fail(f"openai: unexpected stream_options {data.get('stream_options')!r}")
        messages = data.get("messages")
        if not isinstance(messages, list) or len(messages) < 5:
            fail(f"openai: expected 5+ messages, got {messages!r}")
            return
        expected_roles = ["system", "user", "assistant", "tool", "user"]
        actual_roles = [m.get("role") for m in messages[:5]]
        if actual_roles != expected_roles:
            fail(f"openai: roles {actual_roles!r} != {expected_roles!r}")
        if messages[0].get("content") != "system prompt":
            fail(f"openai: system content {messages[0]!r}")
        if messages[2].get("tool_calls") is None:
            fail("openai: assistant message missing tool_calls")
        if messages[3].get("tool_call_id") != "call_prev":
            fail(f"openai: tool result id {messages[3]!r}")
        tools = data.get("tools")
        if not isinstance(tools, list) or tools[0].get("function", {}).get("name") != "read":
            fail(f"openai: tools {tools!r}")

        events = [
            'data: {"id":"chatcmpl-1","model":"gpt-mock-2025","choices":[{"index":0,"delta":{"reasoning_content":"think "}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{"reasoning_content":"more"}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{"content":"Hello "}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{"content":"world"}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"call_1","type":"function","function":{"name":"read","arguments":"{\\"path\\":"}}]}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"function":{"arguments":"\\"a.txt\\"}"}}]}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]}\n\n',
            'data: {"choices":[],"usage":{"prompt_tokens":100,"completion_tokens":20,"prompt_tokens_details":{"cached_tokens":10},"completion_tokens_details":{"reasoning_tokens":5}}}\n\n',
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_anthropic(self, data):
        if self.headers.get("x-api-key") != "test-anthropic-key":
            fail(f"anthropic: bad x-api-key {self.headers.get('x-api-key')!r}")
        if self.headers.get("anthropic-version") != "2023-06-01":
            fail(f"anthropic: bad version {self.headers.get('anthropic-version')!r}")
        if data.get("model") != "claude-mock":
            fail(f"anthropic: unexpected model {data.get('model')!r}")
        if data.get("max_tokens") != 512:
            fail(f"anthropic: unexpected max_tokens {data.get('max_tokens')!r}")
        if data.get("system") != [{"type": "text", "text": "system prompt",
                                   "cache_control": {"type": "ephemeral"}}]:
            fail(f"anthropic: unexpected system {data.get('system')!r}")
        if not isinstance(data.get("messages"), list) or len(data["messages"]) < 1:
            fail(f"anthropic: messages {data.get('messages')!r}")

        events = [
            'event: message_start\ndata: {"type":"message_start","message":{"id":"msg_1","model":"claude-mock-1","usage":{"input_tokens":50,"output_tokens":1,"cache_read_input_tokens":5,"cache_creation_input_tokens":2}}}\n\n',
            'event: content_block_start\ndata: {"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"plan"}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":0,"delta":{"type":"signature_delta","signature":"sig-1"}}\n\n',
            'event: content_block_stop\ndata: {"type":"content_block_stop","index":0}\n\n',
            'event: content_block_start\ndata: {"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"Hi "}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"there"}}\n\n',
            'event: content_block_stop\ndata: {"type":"content_block_stop","index":1}\n\n',
            'event: content_block_start\ndata: {"type":"content_block_start","index":2,"content_block":{"type":"tool_use","id":"toolu_1","name":"read","input":{}}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"{\\"path\\":"}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":2,"delta":{"type":"input_json_delta","partial_json":"\\"b.txt\\"}"}}\n\n',
            'event: content_block_stop\ndata: {"type":"content_block_stop","index":2}\n\n',
            'event: message_delta\ndata: {"type":"message_delta","delta":{"stop_reason":"tool_use"},"usage":{"output_tokens":30}}\n\n',
            'event: message_stop\ndata: {"type":"message_stop"}\n\n',
        ]
        self._send_sse(events)

    def _handle_anthropic_strict(self, data):
        if self.headers.get("x-api-key") != "test-anthropic-key":
            fail(f"anthropic strict: bad x-api-key {self.headers.get('x-api-key')!r}")
        tools = data.get("tools") or []
        strict_names = [t.get("name") for t in tools if t.get("strict") is True]
        if strict_names:
            self._send_json(400, {"type": "error", "error": {
                "type": "invalid_request_error",
                "message": "Too many strict tools (21). Reduce strict tools and retry.",
            }})
            return
        if not any(t.get("name") == "lookup" for t in tools):
            fail(f"anthropic strict: missing lookup tool {tools!r}")
        events = [
            'event: message_start\ndata: {"type":"message_start","message":{"id":"msg_strict","model":"claude-strict","usage":{"input_tokens":5,"output_tokens":0}}}\n\n',
            'event: content_block_start\ndata: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}\n\n',
            'event: content_block_delta\ndata: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"fallback ok"}}\n\n',
            'event: content_block_stop\ndata: {"type":"content_block_stop","index":0}\n\n',
            'event: message_delta\ndata: {"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":2}}\n\n',
            'event: message_stop\ndata: {"type":"message_stop"}\n\n',
        ]
        self._send_sse(events)

    def _handle_anthropic_schema(self, data):
        if self.headers.get("x-api-key") != "test-anthropic-key":
            fail(f"anthropic schema: bad x-api-key {self.headers.get('x-api-key')!r}")
        tools = data.get("tools") or []
        if not any(t.get("name") == "lookup" and t.get("strict") is True for t in tools):
            fail(f"anthropic schema: expected strict lookup {tools!r}")
        events = [
            'event: message_start\ndata: {"type":"message_start","message":{"id":"msg_schema","model":"claude-schema","usage":{"input_tokens":1,"output_tokens":0}}}\n\n',
            'event: message_delta\ndata: {"type":"message_delta","delta":{"stop_reason":"schema_enforcement_failed"},"usage":{"output_tokens":1}}\n\n',
            'event: message_stop\ndata: {"type":"message_stop"}\n\n',
        ]
        self._send_sse(events)

    def _handle_bedrock_strict(self, data):
        if self.headers.get("Authorization") != "Bearer bedrock-strict-key":
            fail(f"bedrock strict: bad auth {self.headers.get('Authorization')!r}")
        tools = data.get("toolConfig", {}).get("tools", [])
        strict_names = [t.get("toolSpec", {}).get("name") for t in tools
                        if t.get("toolSpec", {}).get("strict") is True]
        if strict_names:
            self._send_json(400, {"__type": "ValidationException",
                                  "message": "Too many strict tools (21)."})
            return
        if not any(t.get("toolSpec", {}).get("name") == "lookup" for t in tools):
            fail(f"bedrock strict: missing lookup {tools!r}")
        frames = [
            eventstream_frame("messageStart", {"role": "assistant"}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 0, "delta": {"text": "bedrock fallback"}}),
            eventstream_frame("contentBlockStop", {"contentBlockIndex": 0}),
            eventstream_frame("messageStop", {"stopReason": "end_turn"}),
            eventstream_frame("metadata", {"usage": {"inputTokens": 3, "outputTokens": 2}}),
        ]
        self._send_eventstream(frames)

    def _next_count(self, key):
        with self.server.count_lock:
            self.server.request_counts[key] = self.server.request_counts.get(key, 0) + 1
            return self.server.request_counts[key]

    def _handle_schema_resolver(self, path):
        if path == "/schema-resolver/point.json":
            count = self._next_count(path)
            if count > 1:
                fail(f"schema-resolver: cache miss for {path} ({count})")
            self._send_json(200, {
                "type": "object",
                "properties": {"x": {"type": "integer"}, "y": {"type": "integer"}},
                "required": ["x", "y"],
                "additionalProperties": False,
            })
            return
        if path == "/schema-resolver/tool.json":
            self._send_json(200, {
                "type": "object",
                "properties": {"path": {"type": "string", "const": "a.txt"}},
                "required": ["path"],
                "additionalProperties": False,
            })
            return
        if path == "/schema-resolver/missing.json":
            count = self._next_count(path)
            if count > 1:
                fail(f"schema-resolver: negative cache miss for {path} ({count})")
            self._send_json(404, {"error": {"message": "missing"}})
            return
        if path == "/schema-resolver/invalid.json":
            self._send_json_raw(200, b"{not valid json", "application/json")
            return
        if path == "/schema-resolver/big.json":
            self._send_json(200, {"description": "x" * 300})
            return
        if path == "/schema-resolver/slow.json":
            import time
            time.sleep(1.0)
            try:
                self._send_json(200, {"type": "string"})
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        fail(f"schema-resolver: unexpected path {path}")
        self._send_json(404, {"error": {"message": "not found"}})

    def _send_json_raw(self, status, body, content_type):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def _handle_agent_openai(self, data):
        count = self._next_count("/agent-openai/v1/chat/completions")
        if self.headers.get("Authorization") != "Bearer test-openai-key":
            fail(f"agent-openai: bad auth header {self.headers.get('Authorization')!r}")
        messages = data.get("messages")
        if not isinstance(messages, list):
            fail(f"agent-openai: missing messages {messages!r}")
            return
        roles = [m.get("role") for m in messages]
        if count == 1:
            if roles != ["system", "user"]:
                fail(f"agent-openai: first request roles {roles!r}")
            if messages[1].get("content") != "read a.txt":
                fail(f"agent-openai: first user content {messages[1]!r}")
            tools = data.get("tools")
            if not isinstance(tools, list) or tools[0].get("function", {}).get("name") != "read":
                fail(f"agent-openai: tools {tools!r}")
            chunk1 = {
                "id": "chatcmpl-agent-1",
                "choices": [{
                    "index": 0,
                    "delta": {
                        "tool_calls": [{
                            "index": 0,
                            "id": "call_agent_1",
                            "type": "function",
                            "function": {"name": "read", "arguments": "{\"path\":\"a.txt\"}"},
                        }]
                    },
                }],
            }
            events = [
                "data: " + json.dumps(chunk1) + "\n\n",
                'data: {"choices":[{"index":0,"delta":{},"finish_reason":"tool_calls"}]}\n\n',
                "data: [DONE]\n\n",
            ]
            self._send_sse(events)
        else:
            if roles != ["system", "user", "assistant", "tool"]:
                fail(f"agent-openai: second request roles {roles!r}")
            else:
                if messages[3].get("tool_call_id") != "call_agent_1":
                    fail(f"agent-openai: second request tool_call_id {messages[3]!r}")
                if messages[3].get("content") != "file contents":
                    fail(f"agent-openai: second request tool content {messages[3]!r}")
            events = [
                'data: {"id":"chatcmpl-agent-2","choices":[{"index":0,"delta":{"content":"done"}}]}\n\n',
                'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}\n\n',
                'data: {"choices":[],"usage":{"prompt_tokens":10,"completion_tokens":2}}\n\n',
                "data: [DONE]\n\n",
            ]
            self._send_sse(events)

    def _handle_google(self, data):
        if "alt=sse" not in self.path:
            fail(f"google: missing alt=sse in path {self.path!r}")
        if self.headers.get("x-goog-api-key") != "test-google-key":
            fail(f"google: bad x-goog-api-key {self.headers.get('x-goog-api-key')!r}")
        if self.headers.get("Authorization") is not None:
            fail("google: Authorization header must not be sent")
        system = data.get("systemInstruction")
        if system != {"parts": [{"text": "system prompt"}]}:
            fail(f"google: systemInstruction {system!r}")
        contents = data.get("contents")
        if not isinstance(contents, list) or len(contents) != 4:
            fail(f"google: contents {contents!r}")
        else:
            roles = [c.get("role") for c in contents]
            if roles != ["user", "model", "user", "user"]:
                fail(f"google: roles {roles!r}")
            if contents[1].get("parts", [])[1].get("functionCall", {}).get("name") != "read":
                fail(f"google: model functionCall {contents[1]!r}")
            fr = contents[2].get("parts", [{}])[0].get("functionResponse", {})
            if fr.get("name") != "read" or fr.get("response") != {"output": "result"}:
                fail(f"google: functionResponse {fr!r}")
            if contents[3].get("parts", [{}])[0].get("text") != "next":
                fail(f"google: last user text {contents[3]!r}")
        tools = data.get("tools")
        try:
            decl = tools[0]["functionDeclarations"][0]
        except Exception:  # noqa: BLE001
            decl = {}
        if decl.get("name") != "read" or decl.get("parametersJsonSchema", {}).get("type") != "object":
            fail(f"google: tools {tools!r}")
        config = data.get("generationConfig", {})
        if config.get("maxOutputTokens") != 321:
            fail(f"google: generationConfig {config!r}")

        events = [
            'data: {"responseId":"resp-google-1","modelVersion":"gemini-mock-2025","candidates":[{"content":{"parts":[{"text":"think ","thought":true,"thoughtSignature":"sig-think"}]}}]}\n\n',
            'data: {"candidates":[{"content":{"parts":[{"text":"more","thought":true}]}}]}\n\n',
            'data: {"candidates":[{"content":{"parts":[{"text":"Hello ","thoughtSignature":"sig-text"},{"text":"world"}]}}]}\n\n',
            'data: {"candidates":[{"content":{"parts":[{"functionCall":{"name":"read","args":{"path":"a.txt"}},"thoughtSignature":"sig-fc"}]},"finishReason":"STOP"}]}\n\n',
            'data: {"candidates":[],"usageMetadata":{"promptTokenCount":100,"cachedContentTokenCount":10,"candidatesTokenCount":20,"thoughtsTokenCount":5,"totalTokenCount":125}}\n\n',
        ]
        self._send_sse(events)

    def _handle_google_vertex(self, data):
        if "alt=sse" not in self.path:
            fail(f"vertex: missing alt=sse in path {self.path!r}")
        if self.headers.get("x-goog-api-key") != "test-vertex-key":
            fail(f"vertex: bad x-goog-api-key {self.headers.get('x-goog-api-key')!r}")
        if self.headers.get("Authorization") is not None:
            fail("vertex: Authorization header must not be sent")
        if data.get("systemInstruction") != {"parts": [{"text": "system prompt"}]}:
            fail(f"vertex: systemInstruction {data.get('systemInstruction')!r}")
        contents = data.get("contents")
        if not isinstance(contents, list) or not contents or contents[0].get("parts", [{}])[0].get("text") != "hi":
            fail(f"vertex: contents {contents!r}")
        events = [
            'data: {"responseId":"resp-vertex-1","candidates":[{"content":{"parts":[{"text":"vertex ok"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":5,"candidatesTokenCount":2,"totalTokenCount":7}}\n\n',
        ]
        self._send_sse(events)


    def _handle_google_vertex_adc(self, data):
        if "alt=sse" not in self.path:
            fail(f"vertex adc: missing alt=sse in path {self.path!r}")
        if self.headers.get("Authorization") != "Bearer adc-token":
            fail(f"vertex adc: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("x-goog-api-key") is not None:
            fail("vertex adc: x-goog-api-key must not be sent")
        if self.headers.get("x-goog-user-project") != "billing-q":
            fail(f"vertex adc: bad quota project {self.headers.get('x-goog-user-project')!r}")
        contents = data.get("contents")
        if not isinstance(contents, list) or not contents or contents[0].get("parts", [{}])[0].get("text") != "hi":
            fail(f"vertex adc: contents {contents!r}")
        self._send_sse([
            'data: {"responseId":"resp-vertex-adc","candidates":[{"content":{"parts":[{"text":"vertex adc ok"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":3,"candidatesTokenCount":2,"totalTokenCount":5}}\n\n',
        ])

    def _handle_google_vertex_sa(self, data):
        if self.headers.get("Authorization") != "Bearer sa-token":
            fail(f"vertex sa: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("x-goog-api-key") is not None:
            fail("vertex sa: x-goog-api-key must not be sent")
        if self.headers.get("x-goog-user-project") != "billing-project":
            fail(f"vertex sa: bad quota project {self.headers.get('x-goog-user-project')!r}")
        self._send_sse([
            'data: {"responseId":"resp-vertex-sa","candidates":[{"content":{"parts":[{"text":"vertex sa ok"}]},"finishReason":"STOP"}],"usageMetadata":{"promptTokenCount":3,"candidatesTokenCount":2,"totalTokenCount":5}}\n\n',
        ])

    def _codex_sse(self, obj):
        return "data: " + json.dumps(obj, separators=(",", ":")) + "\n\n"

    def _ws_read_exact(self, count):
        data = b""
        while len(data) < count:
            chunk = self.rfile.read(count - len(data))
            if not chunk:
                return None
            data += chunk
        return data

    def _ws_send_frame(self, opcode, payload=b""):
        header = bytearray([0x80 | opcode])
        length = len(payload)
        if length < 126:
            header.append(length)
        elif length < 65536:
            header.append(126)
            header += struct.pack("!H", length)
        else:
            header.append(127)
            header += struct.pack("!Q", length)
        self.wfile.write(bytes(header) + payload)
        self.wfile.flush()

    def _ws_send_text(self, text):
        self._ws_send_frame(0x1, text.encode("utf-8"))

    def _ws_read_frame(self):
        head = self._ws_read_exact(2)
        if head is None:
            return None, b""
        b1, b2 = head[0], head[1]
        opcode = b1 & 0x0F
        masked = (b2 & 0x80) != 0
        length = b2 & 0x7F
        if length == 126:
            ext = self._ws_read_exact(2)
            if ext is None:
                return None, b""
            length = struct.unpack("!H", ext)[0]
        elif length == 127:
            ext = self._ws_read_exact(8)
            if ext is None:
                return None, b""
            length = struct.unpack("!Q", ext)[0]
        mask = self._ws_read_exact(4) if masked else b""
        if masked and mask is None:
            return None, b""
        payload = self._ws_read_exact(length) if length else b""
        if payload is None:
            return None, b""
        if masked:
            payload = bytes(payload[i] ^ mask[i % 4] for i in range(len(payload)))
        return opcode, payload

    def _handle_codex_websocket(self, path):
        if path.startswith("/codex-fail-ws/"):
            with self.server.ws_fail_lock:
                if path in self.server.ws_fail_seen:
                    fail(f"codex ws fallback: websocket was retried after fallback ({path})")
                else:
                    self.server.ws_fail_seen.add(path)
            self.send_response(500)
            self.send_header("Content-Length", "0")
            self.send_header("Connection", "close")
            self.end_headers()
            return
        if self.headers.get("Upgrade", "").lower() != "websocket":
            fail(f"websocket: missing Upgrade header {dict(self.headers)!r}")
            self.send_response(400)
            self.end_headers()
            return
        key = self.headers.get("Sec-WebSocket-Key")
        if not key:
            fail("websocket: missing Sec-WebSocket-Key")
            self.send_response(400)
            self.end_headers()
            return
        accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        response = (
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n"
            "\r\n"
        )
        self.wfile.write(response.encode("ascii"))
        self.wfile.flush()
        self.close_connection = True
        session = self.headers.get("session-id")
        if not session:
            fail(f"websocket: missing session-id header {dict(self.headers)!r}")
        if self.headers.get("x-client-request-id") != session:
            fail(f"websocket: bad x-client-request-id {self.headers.get('x-client-request-id')!r} vs {session!r}")
        if self.headers.get("OpenAI-Beta") != "responses_websockets=2026-02-06":
            fail(f"websocket: bad OpenAI-Beta {self.headers.get('OpenAI-Beta')!r}")
        if self.headers.get("accept") not in (None, ""):
            fail(f"websocket: unexpected accept header {self.headers.get('accept')!r}")
        if self.headers.get("content-type") not in (None, ""):
            fail(f"websocket: unexpected content-type header {self.headers.get('content-type')!r}")
        last_response_id = None
        while True:
            opcode, payload = self._ws_read_frame()
            if opcode is None or opcode == 0x8:
                break
            if opcode == 0x9:
                self._ws_send_frame(0xA, payload)
                continue
            if opcode != 0x1:
                continue
            try:
                message = json.loads(payload.decode("utf-8"))
            except Exception as error:
                fail(f"websocket: invalid JSON frame: {error}")
                break
            if message.get("type") != "response.create":
                fail(f"websocket: first frame type {message.get('type')!r}")
                self._ws_send_text(json.dumps({"type": "error", "code": "invalid_request", "message": "bad frame type"}))
                continue
            data = {k: v for k, v in message.items() if k != "type"}
            continuation = bool(data.get("previous_response_id"))
            expected_session = session if session and len(session) <= 64 else None
            self._validate_codex_request(
                data,
                expected_session=expected_session,
                websocket=True,
                continuation=continuation,
                expected_user="second" if continuation else "hi",
            )
            if session == "ws-limit-session":
                with self.server.ws_limit_lock:
                    first_limit = session not in self.server.ws_limit_seen
                    self.server.ws_limit_seen.add(session)
                if first_limit:
                    self._ws_send_text(json.dumps({"type": "error", "code": "websocket_connection_limit_reached", "message": "limit"}, separators=(",", ":")))
                    break
            if session == "ws-missing-session" and continuation:
                self._ws_send_text(json.dumps({"type": "error", "code": "previous_response_not_found", "message": "previous response not found"}, separators=(",", ":")))
                break
            if continuation:
                if data.get("previous_response_id") != last_response_id:
                    fail(f"websocket continuation: previous_response_id {data.get('previous_response_id')!r} vs {last_response_id!r}")
                text_value = "WS second"
                response_id = "resp_ws_2"
            else:
                text_value = "WS hello"
                response_id = "resp_ws_1"
            last_response_id = response_id
            events = [
                {"type": "response.created", "response": {"id": response_id, "model": "gpt-codex-mock-2025"}},
                {"type": "response.output_item.added", "output_index": 0, "item": {"type": "message", "id": "msg_ws", "role": "assistant", "content": []}},
                {"type": "response.output_text.delta", "output_index": 0, "delta": text_value},
                {"type": "response.output_item.done", "output_index": 0, "item": {"type": "message", "id": "msg_ws", "role": "assistant", "status": "completed", "content": [{"type": "output_text", "text": text_value, "annotations": []}]}},
                {"type": "response.completed", "response": {"id": response_id, "model": "gpt-codex-mock-2025", "status": "completed", "output": [], "usage": {"input_tokens": 10, "output_tokens": 5, "total_tokens": 15}}},
            ]
            for event in events:
                self._ws_send_text(json.dumps(event, separators=(",", ":")))
        self._ws_send_frame(0x8, b"")

    def _validate_codex_request(self, data, expected_session=None, websocket=False,
                                continuation=False, expected_user="hi"):
        token = self.headers.get("Authorization", "")
        if not token.startswith("Bearer ") or token.count(".") != 2:
            fail(f"codex: missing bearer JWT {token!r}")
        if self.headers.get("chatgpt-account-id") != "acc_codex":
            fail(f"codex: bad account header {self.headers.get('chatgpt-account-id')!r}")
        expected_beta = "responses_websockets=2026-02-06" if websocket else "responses=experimental"
        if self.headers.get("OpenAI-Beta") != expected_beta:
            fail(f"codex: bad OpenAI-Beta {self.headers.get('OpenAI-Beta')!r}")
        if self.headers.get("originator") != "pi":
            fail(f"codex: bad originator {self.headers.get('originator')!r}")
        if self.headers.get("x-provider") != "yes":
            fail(f"codex: missing provider header {self.headers.get('x-provider')!r}")
        if not websocket:
            if self.headers.get("accept") != "text/event-stream" or self.headers.get("content-type") != "application/json":
                fail(f"codex: bad accept/content-type {dict(self.headers)!r}")
        if expected_session is not None:
            if len(expected_session) > 64:
                fail("codex: test expected_session too long")
            if self.headers.get("session-id") != expected_session or self.headers.get("x-client-request-id") != expected_session:
                fail(f"codex: bad session headers {dict(self.headers)!r}")
            if data.get("prompt_cache_key") != expected_session:
                fail(f"codex: bad prompt_cache_key {data.get('prompt_cache_key')!r}")
        if data.get("model") != "gpt-codex-mock":
            fail(f"codex: unexpected model {data.get('model')!r}")
        if data.get("stream") is not True or data.get("store") is not False:
            fail(f"codex: bad stream/store {data.get('stream')!r}/{data.get('store')!r}")
        if data.get("max_output_tokens") != 321:
            fail(f"codex: bad max_output_tokens {data.get('max_output_tokens')!r}")
        if data.get("text") != {"verbosity": "low"}:
            fail(f"codex: bad text {data.get('text')!r}")
        if data.get("include") != ["reasoning.encrypted_content"]:
            fail(f"codex: bad include {data.get('include')!r}")
        if data.get("tool_choice") != "auto" or data.get("parallel_tool_calls") is not True:
            fail(f"codex: bad tool choice flags {data.get('tool_choice')!r}/{data.get('parallel_tool_calls')!r}")
        if data.get("reasoning") != {"effort": "xhigh", "summary": "auto"}:
            fail(f"codex: bad reasoning {data.get('reasoning')!r}")
        items = data.get("input")
        if continuation:
            if not isinstance(items, list) or len(items) != 1:
                fail(f"codex: bad continuation input {items!r}")
            elif items[0].get("role") != "user" or items[0].get("content") != [{"type": "input_text", "text": expected_user}]:
                fail(f"codex: continuation user item {items[0]!r}")
        elif not isinstance(items, list) or len(items) < 2:
            fail(f"codex: bad input {items!r}")
        else:
            if items[0] != {"role": "developer", "content": "system prompt"}:
                fail(f"codex: instruction item {items[0]!r}")
            if items[1].get("role") != "user" or items[1].get("content") != [{"type": "input_text", "text": expected_user}]:
                fail(f"codex: user item {items[1]!r}")
        tools = data.get("tools")
        if not isinstance(tools, list) or not tools or tools[0].get("type") != "function" or tools[0].get("name") != "read" or "strict" in tools[0]:
            fail(f"codex: bad tools {tools!r}")

    def _handle_codex_responses(self, data):
        session = self.headers.get("session-id")
        if ZSTD is not None and (self.headers.get("Content-Encoding") or "").lower() != "zstd":
            fail(f"codex: expected zstd Content-Encoding, got {self.headers.get('Content-Encoding')!r}")
        self._validate_codex_request(data, expected_session=session)
        sse = self._codex_sse
        events = [
            sse({"type": "response.created", "response": {"id": "resp_codex", "model": "gpt-codex-mock-2025"}}),
            sse({"type": "response.output_item.added", "output_index": 0, "item": {"type": "message", "id": "msg_1", "role": "assistant", "content": []}}),
            sse({"type": "response.output_text.delta", "output_index": 0, "delta": "Hello codex"}),
            sse({"type": "response.output_item.done", "output_index": 0, "item": {"type": "message", "id": "msg_1", "role": "assistant", "status": "completed", "content": [{"type": "output_text", "text": "Hello codex", "annotations": []}]}}),
            sse({"type": "response.output_item.added", "output_index": 1, "item": {"type": "function_call", "id": "fc_9", "call_id": "call_9", "name": "read", "arguments": ""}}),
            sse({"type": "response.function_call_arguments.delta", "output_index": 1, "delta": "{\"path\":"}),
            sse({"type": "response.function_call_arguments.delta", "output_index": 1, "delta": "\"a.txt\"}"}),
            sse({"type": "response.function_call_arguments.done", "output_index": 1, "arguments": "{\"path\":\"a.txt\"}"}),
            sse({"type": "response.output_item.done", "output_index": 1, "item": {"type": "function_call", "id": "fc_9", "call_id": "call_9", "name": "read", "arguments": "{\"path\":\"a.txt\"}", "status": "completed"}}),
            sse({"type": "response.done", "response": {"id": "resp_codex", "model": "gpt-codex-mock-2025", "status": "completed", "output": [], "usage": {"input_tokens": 50, "output_tokens": 20, "total_tokens": 70, "input_tokens_details": {"cached_tokens": 5}}}}),
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_codex_incomplete(self, data):
        self._validate_codex_request(data)
        sse = self._codex_sse
        events = [
            sse({"type": "response.output_item.added", "output_index": 0, "item": {"type": "message", "id": "msg_1", "role": "assistant", "content": []}}),
            sse({"type": "response.output_text.delta", "output_index": 0, "delta": "partial"}),
            sse({"type": "response.output_item.done", "output_index": 0, "item": {"type": "message", "id": "msg_1", "role": "assistant", "status": "completed", "content": [{"type": "output_text", "text": "partial", "annotations": []}]}}),
            sse({"type": "response.done", "response": {"id": "resp_codex_inc", "model": "gpt-codex-mock-2025", "status": "incomplete", "incomplete_details": {"reason": "max_output_tokens"}, "usage": {"input_tokens": 10, "output_tokens": 5, "total_tokens": 15}}}),
        ]
        self._send_sse(events)

    def _handle_codex_error(self, data):
        self._validate_codex_request(data)
        self._send_sse([
            self._codex_sse({"type": "error", "code": "rate_limit_exceeded", "message": "slow down"}),
        ])

    def _handle_azure_responses(self, data):
        if self.path != "/azure-responses/openai/v1/responses?api-version=2025-04-01-preview":
            fail(f"azure responses: bad path/query {self.path!r}")
        if self.headers.get("api-key") != "azure-key":
            fail(f"azure responses: bad api-key {self.headers.get('api-key')!r}")
        if self.headers.get("Authorization") is not None:
            fail("azure responses: Authorization header must not be sent")
        if not self.headers.get("User-Agent", "").startswith("pi-cpp/0.1.0 ("):
            fail(f"azure responses: bad user-agent {self.headers.get('User-Agent')!r}")
        if data.get("model") != "mini-prod":
            fail(f"azure responses: unexpected deployment/model {data.get('model')!r}")
        if data.get("stream") is not True or data.get("store") is not False:
            fail(f"azure responses: stream/store flags {data.get('stream')!r}/{data.get('store')!r}")
        if data.get("prompt_cache_key") != "x" * 64:
            fail(f"azure responses: prompt_cache_key {data.get('prompt_cache_key')!r}")
        if data.get("max_output_tokens") != 4096:
            fail(f"azure responses: max_output_tokens {data.get('max_output_tokens')!r}")
        if data.get("reasoning") != {"effort": "high", "summary": "auto"}:
            fail(f"azure responses: reasoning {data.get('reasoning')!r}")
        if data.get("include") != ["reasoning.encrypted_content"]:
            fail(f"azure responses: include {data.get('include')!r}")
        items = data.get("input", [])
        if len(items) != 2:
            fail(f"azure responses: expected 2 input items, got {items!r}")
        else:
            if items[0] != {"role": "developer", "content": "Be brief"}:
                fail(f"azure responses: instruction item {items[0]!r}")
            if items[1].get("role") != "user" or items[1].get("content", [{}])[0].get("text") != "hello":
                fail(f"azure responses: user item {items[1]!r}")
        tools = data.get("tools", [])
        if len(tools) != 1 or tools[0].get("name") != "read" or tools[0].get("type") != "function":
            fail(f"azure responses: tools {tools!r}")
        sse = lambda obj: "data: " + json.dumps(obj, separators=(",", ":")) + "\n\n"
        self._send_sse([
            sse({"type": "response.created", "sequence_number": 0, "response": {"id": "resp_azure"}}),
            sse({"type": "response.output_item.added", "sequence_number": 1, "output_index": 0, "item": {"type": "message", "id": "msg_azure", "role": "assistant", "content": []}}),
            sse({"type": "response.output_text.delta", "sequence_number": 2, "output_index": 0, "delta": "Hello azure"}),
            sse({"type": "response.output_item.done", "sequence_number": 3, "output_index": 0, "item": {"type": "message", "id": "msg_azure", "role": "assistant", "content": [{"type": "output_text", "text": "Hello azure", "annotations": []}]}}),
            sse({"type": "response.completed", "sequence_number": 4, "response": {"id": "resp_azure", "model": "gpt-5-mini-2025", "status": "completed", "output": [], "usage": {"input_tokens": 12, "output_tokens": 3, "total_tokens": 15}}}),
        ])

    def _handle_openai_responses(self, data):
        if self.headers.get("Authorization") != "Bearer test-responses-key":
            fail(f"responses: bad auth header {self.headers.get('Authorization')!r}")
        if self.headers.get("session-id") != "sess-123" or self.headers.get("x-client-request-id") != "sess-123":
            fail(f"responses: missing session headers {dict(self.headers)!r}")
        if data.get("model") != "gpt-responses-mock":
            fail(f"responses: unexpected model {data.get('model')!r}")
        if data.get("stream") is not True or data.get("store") is not False:
            fail(f"responses: stream/store flags {data.get('stream')!r}/{data.get('store')!r}")
        if data.get("max_output_tokens") != 321:
            fail(f"responses: max_output_tokens {data.get('max_output_tokens')!r}")
        if data.get("prompt_cache_key") != "sess-123":
            fail(f"responses: prompt_cache_key {data.get('prompt_cache_key')!r}")
        reasoning = data.get("reasoning")
        if reasoning != {"effort": "high", "summary": "auto"}:
            fail(f"responses: reasoning {reasoning!r}")
        if data.get("include") != ["reasoning.encrypted_content"]:
            fail(f"responses: include {data.get('include')!r}")
        items = data.get("input")
        if not isinstance(items, list) or len(items) != 7:
            fail(f"responses: expected 7 input items, got {items!r}")
        else:
            if items[0] != {"role": "developer", "content": "system prompt"}:
                fail(f"responses: instruction item {items[0]!r}")
            if items[1] != {"role": "user", "content": [{"type": "input_text", "text": "hi"}]}:
                fail(f"responses: user item {items[1]!r}")
            if items[2].get("type") != "reasoning" or items[2].get("id") != "rs_prev":
                fail(f"responses: replayed reasoning {items[2]!r}")
            if items[3].get("type") != "message" or items[3].get("content", [{}])[0].get("text") != "prev":
                fail(f"responses: replayed assistant text {items[3]!r}")
            if items[4].get("type") != "function_call" or items[4].get("call_id") != "call_prev" or items[4].get("id") != "fc_prev" or items[4].get("name") != "read":
                fail(f"responses: replayed tool call {items[4]!r}")
            if items[5].get("type") != "function_call_output" or items[5].get("call_id") != "call_prev" or items[5].get("output") != "result":
                fail(f"responses: tool result {items[5]!r}")
            if items[6].get("role") != "user" or items[6].get("content", [{}])[0].get("text") != "next":
                fail(f"responses: final user {items[6]!r}")
        tools = data.get("tools")
        if not isinstance(tools, list) or tools[0].get("type") != "function" or tools[0].get("name") != "read" or "strict" in tools[0]:
            fail(f"responses: tools {tools!r}")

        def sse(obj):
            return "data: " + json.dumps(obj, separators=(",", ":")) + "\n\n"

        events = [
            sse({"type": "response.created", "response": {"id": "resp_1", "model": "gpt-responses-mock-2025"}}),
            sse({"type": "response.output_item.added", "output_index": 0, "item": {"type": "reasoning", "id": "rs_1"}}),
            sse({"type": "response.reasoning_summary_text.delta", "output_index": 0, "delta": "plan "}),
            sse({"type": "response.reasoning_summary_text.delta", "output_index": 0, "delta": "step"}),
            sse({"type": "response.reasoning_summary_part.done", "output_index": 0}),
            sse({"type": "response.output_item.done", "output_index": 0, "item": {"type": "reasoning", "id": "rs_1", "summary": [{"type": "summary_text", "text": "plan step"}], "encrypted_content": "enc_1"}}),
            sse({"type": "response.output_item.added", "output_index": 1, "item": {"type": "message", "id": "msg_1", "role": "assistant", "content": []}}),
            sse({"type": "response.output_text.delta", "output_index": 1, "delta": "Hello "}),
            sse({"type": "response.output_text.delta", "output_index": 1, "delta": "world"}),
            sse({"type": "response.output_item.done", "output_index": 1, "item": {"type": "message", "id": "msg_1", "role": "assistant", "status": "completed", "content": [{"type": "output_text", "text": "Hello world", "annotations": []}]}}),
            sse({"type": "response.output_item.added", "output_index": 2, "item": {"type": "function_call", "id": "fc_1", "call_id": "call_1", "name": "read", "arguments": ""}}),
            sse({"type": "response.function_call_arguments.delta", "output_index": 2, "delta": "{\"path\":"}),
            sse({"type": "response.function_call_arguments.delta", "output_index": 2, "delta": "\"a.txt\"}"}),
            sse({"type": "response.function_call_arguments.done", "output_index": 2, "arguments": "{\"path\":\"a.txt\"}"}),
            sse({"type": "response.output_item.done", "output_index": 2, "item": {"type": "function_call", "id": "fc_1", "call_id": "call_1", "name": "read", "arguments": "{\"path\":\"a.txt\"}", "status": "completed"}}),
            sse({"type": "response.completed", "response": {"id": "resp_1", "model": "gpt-responses-mock-2025", "status": "completed", "output": [], "usage": {"input_tokens": 100, "output_tokens": 30, "total_tokens": 130, "input_tokens_details": {"cached_tokens": 10, "cache_write_tokens": 2}, "output_tokens_details": {"reasoning_tokens": 7}}}}),
        ]
        self._send_sse(events)

    def _handle_google_interactions(self, data):
        def sse(obj):
            return "event: " + obj["event_type"] + "\ndata: " + json.dumps(obj, separators=(",", ":")) + "\n\n"
        if self.headers.get("Authorization") != "Bearer interactions-token":
            fail(f"google interactions: bad auth {self.headers.get('Authorization')!r}")
        if self.headers.get("User-Agent") in (None, ""):
            fail("google interactions: missing User-Agent")
        if data.get("model") != "gemini-4-hydrogen":
            fail(f"google interactions: model {data.get('model')!r}")
        if data.get("store") is not False or data.get("stream") is not True:
            fail(f"google interactions: store/stream {data.get('store')!r}/{data.get('stream')!r}")
        if data.get("system_instruction") != "system prompt":
            fail(f"google interactions: system {data.get('system_instruction')!r}")
        tools = data.get("tools")
        if (not isinstance(tools, list) or len(tools) != 1 or tools[0].get("type") != "function"
                or tools[0].get("name") != "read_file"
                or tools[0].get("description") != "Read a file"
                or tools[0].get("parameters", {}).get("type") != "object"):
            fail(f"google interactions: tools {tools!r}")
        generation = data.get("generation_config")
        if generation != {
            "thinking_level": "low",
            "thinking_summaries": "auto",
            "max_output_tokens": 321,
        }:
            fail(f"google interactions: generation_config {generation!r}")
        steps = data.get("input")
        if not isinstance(steps, list):
            fail(f"google interactions: input {steps!r}")
            return
        first_text = ""
        if steps and steps[0].get("type") == "user_input":
            content = steps[0].get("content", [])
            if content and content[0].get("type") == "text":
                first_text = content[0].get("text", "")
        if first_text == "foreign":
            expected = [
                {"type": "user_input", "content": [{"type": "text", "text": "foreign"}]},
                {"type": "thought", "signature": "skip_thought_signature_validator"},
                {"type": "function_call", "id": "call_f", "name": "read_file", "arguments": {"path": "b.py"}},
                {"type": "function_result", "call_id": "call_f", "name": "read_file", "result": "y = 2"},
            ]
            if steps != expected:
                fail(f"google interactions foreign steps: {steps!r}")
            events = [
                sse({"event_type": "step.start", "index": 0, "step": {"type": "model_output"}}),
                sse({"event_type": "step.delta", "index": 0, "delta": {"type": "text", "text": "ok"}}),
                sse({"event_type": "step.stop", "index": 0}),
                sse({"event_type": "interaction.completed", "interaction": {"id": "i_foreign", "status": "completed"}}),
                "event: done\ndata: [DONE]\n\n",
            ]
            self._send_sse(events)
            return
        expected = [
            {
                "type": "user_input",
                "content": [
                    {"type": "text", "text": "Hi"},
                    {"type": "image", "mime_type": "image/png", "data": "aGVsbG8="},
                ],
            },
            {
                "type": "thought",
                "signature": "sig-plan",
                "summary": [{"type": "text", "text": "plan"}],
            },
            {"type": "model_output", "content": [{"type": "text", "text": "prev"}]},
            {"type": "function_call", "id": "call_prev", "name": "read_file", "arguments": {"path": "a.py"}},
            {"type": "function_result", "call_id": "call_prev", "name": "read_file", "result": "x = 1"},
            {"type": "user_input", "content": [{"type": "text", "text": "next"}]},
        ]
        if steps != expected:
            fail(f"google interactions steps: {steps!r}")
        events = [
            sse({"event_type": "step.start", "index": 0, "step": {"type": "thought"}}),
            sse({"event_type": "step.delta", "index": 0, "delta": {"type": "thought_summary", "content": {"type": "text", "text": "Need the file."}}}),
            sse({"event_type": "step.delta", "index": 0, "delta": {"type": "thought_signature", "signature": "c2ln"}}),
            sse({"event_type": "step.stop", "index": 0}),
            sse({"event_type": "step.start", "index": 1, "step": {"type": "model_output"}}),
            sse({"event_type": "step.delta", "index": 1, "delta": {"type": "text", "text": "Reading it."}}),
            sse({"event_type": "step.stop", "index": 1}),
            sse({"event_type": "step.start", "index": 2, "step": {"type": "function_call", "id": "call_1", "name": "read_file", "arguments": {}}}),
            sse({"event_type": "step.delta", "index": 2, "delta": {"type": "arguments_delta", "arguments": '{"path":'}}),
            sse({"event_type": "step.delta", "index": 2, "delta": {"type": "arguments_delta", "arguments": '"a.py"}'}}),
            sse({"event_type": "step.stop", "index": 2}),
            sse({"event_type": "interaction.completed", "interaction": {
                "id": "inter-1",
                "status": "requires_action",
                "usage": {
                    "total_tokens": 184,
                    "total_input_tokens": 114,
                    "total_cached_tokens": 10,
                    "total_output_tokens": 26,
                    "total_thought_tokens": 44,
                },
            }}),
            "event: done\ndata: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_google_interactions_incomplete(self, data):
        def sse(obj):
            return "event: " + obj["event_type"] + "\ndata: " + json.dumps(obj, separators=(",", ":")) + "\n\n"
        if self.headers.get("Authorization") != "Bearer interactions-token":
            fail("google interactions incomplete: bad auth")
        self._send_sse([
            sse({"event_type": "step.start", "index": 0, "step": {"type": "model_output"}}),
            sse({"event_type": "step.delta", "index": 0, "delta": {"type": "text", "text": "Partial"}}),
        ])

    def _handle_google_interactions_sse_error(self, data):
        def sse(obj):
            return "event: " + obj["event_type"] + "\ndata: " + json.dumps(obj, separators=(",", ":")) + "\n\n"
        if self.headers.get("Authorization") != "Bearer interactions-token":
            fail("google interactions sse error: bad auth")
        self._send_sse([
            sse({"event_type": "error", "error": {"message": "Function call is missing a thought_signature."}}),
        ])

    def _handle_sts(self, raw_body):
        from urllib.parse import parse_qs
        form = {k: v[0] for k, v in parse_qs(raw_body, keep_blank_values=True).items()}
        action = form.get("Action")
        if action == "AssumeRole":
            auth = self.headers.get("Authorization", "")
            if not auth.startswith("AWS4-HMAC-SHA256 Credential=AKIABASE/"):
                fail(f"sts assume role: bad auth {auth!r}")
            if "/eu-west-1/sts/aws4_request" not in auth:
                fail(f"sts assume role: bad scope {auth!r}")
            if form.get("RoleArn") != "arn:aws:iam::123:role/app":
                fail(f"sts assume role: bad RoleArn {form.get('RoleArn')!r}")
            if form.get("ExternalId") != "ext 1":
                fail(f"sts assume role: bad ExternalId {form.get('ExternalId')!r}")
            if not form.get("RoleSessionName"):
                fail("sts assume role: missing session name")
            if form.get("DurationSeconds") != "3600":
                fail(f"sts assume role: bad duration {form.get('DurationSeconds')!r}")
        elif action == "AssumeRoleWithWebIdentity":
            if self.headers.get("Authorization") is not None:
                fail("sts web identity: Authorization must not be sent")
            if form.get("RoleArn") != "arn:aws:iam::1:role/web":
                fail(f"sts web identity: bad RoleArn {form.get('RoleArn')!r}")
            if form.get("WebIdentityToken") != "jwt-token":
                fail(f"sts web identity: bad token {form.get('WebIdentityToken')!r}")
            if form.get("RoleSessionName") != "pi":
                fail(f"sts web identity: bad session {form.get('RoleSessionName')!r}")
        else:
            fail(f"sts: unexpected action {action!r}")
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

    def _handle_bedrock_profile(self, data, body, path):
        authorization = self.headers.get("Authorization", "")
        if not authorization.startswith("AWS4-HMAC-SHA256 "):
            fail(f"bedrock profile: missing SigV4 authorization {authorization!r}")
            self._send_json(403, {"message": "missing auth"})
            return
        fields = {}
        for part in authorization[len("AWS4-HMAC-SHA256 "):].split(", "):
            key, _, value = part.partition("=")
            fields[key] = value
        scope_parts = fields.get("Credential", "").split("/")
        if len(scope_parts) != 5 or scope_parts[0] != "ASIAROLE" or scope_parts[2] != "eu-west-1" or scope_parts[3] != "bedrock":
            fail(f"bedrock profile: bad credential scope {fields.get('Credential')!r}")
        if self.headers.get("x-amz-security-token") != "role-token":
            fail(f"bedrock profile: bad session token {self.headers.get('x-amz-security-token')!r}")
        amz_date = self.headers.get("x-amz-date", "")
        date_stamp = amz_date[:8]
        signed_list = fields.get("SignedHeaders", "").split(";")
        canonical_headers = "".join(f"{name}:{self.headers.get(name, '').strip()}\n" for name in signed_list)
        canonical_request = (
            "POST\n" + path + "\n\n" + canonical_headers + "\n" + ";".join(signed_list) + "\n" +
            hashlib.sha256(body).hexdigest()
        )
        scope = "/".join(scope_parts[1:])
        string_to_sign = "AWS4-HMAC-SHA256\n" + amz_date + "\n" + scope + "\n" + hashlib.sha256(canonical_request.encode()).hexdigest()

        def sign(key, msg):
            return hmac.new(key, msg.encode(), hashlib.sha256).digest()

        k_date = sign(("AWS4" + "role&secret").encode(), date_stamp)
        k_region = sign(k_date, "eu-west-1")
        k_service = sign(k_region, "bedrock")
        k_signing = sign(k_service, "aws4_request")
        expected = hmac.new(k_signing, string_to_sign.encode(), hashlib.sha256).hexdigest()
        if expected != fields.get("Signature"):
            fail(f"bedrock profile: signature mismatch expected={expected} got={fields.get('Signature')}")
        first_content = data.get("messages", [{}])[0].get("content")
        if first_content not in ([{"text": "profile hi"}], [{"text": "PROFILEHI"}]):
            fail(f"bedrock profile: unexpected messages {data.get('messages')!r}")
        self._send_bedrock_sse("profile ok")
        return

    def _send_bedrock_sse(self, text):
        frames = [
            eventstream_frame("messageStart", {"role": "assistant"}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 0, "delta": {"text": text}}),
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

    def _handle_bedrock_sigv4(self, data, body, path):
        authorization = self.headers.get("Authorization", "")
        if not authorization.startswith("AWS4-HMAC-SHA256 "):
            fail(f"bedrock: missing SigV4 authorization {authorization!r}")
            self._send_json(403, {"message": "missing auth"})
            return
        fields = {}
        for part in authorization[len("AWS4-HMAC-SHA256 "):].split(", "):
            key, _, value = part.partition("=")
            fields[key] = value
        scope_parts = fields.get("Credential", "").split("/")
        if len(scope_parts) != 5 or scope_parts[0] != "AKIDTEST" or scope_parts[2] != "us-west-2" or scope_parts[3] != "bedrock" or scope_parts[4] != "aws4_request":
            fail(f"bedrock: bad credential scope {fields.get('Credential')!r}")
        amz_date = self.headers.get("x-amz-date", "")
        if not re.match(r"^\d{8}T\d{6}Z$", amz_date):
            fail(f"bedrock: bad x-amz-date {amz_date!r}")
        date_stamp = amz_date[:8]
        if scope_parts and scope_parts[1] != date_stamp:
            fail(f"bedrock: scope date mismatch {scope_parts[1]!r} vs {date_stamp!r}")
        if self.headers.get("x-amz-security-token") != "TOKENTEST":
            fail(f"bedrock: bad session token {self.headers.get('x-amz-security-token')!r}")
        if self.headers.get("x-custom") != "yes":
            fail(f"bedrock: missing custom header {self.headers.get('x-custom')!r}")
        if not self.headers.get("host"):
            fail("bedrock: missing host header")
        signed_headers = fields.get("SignedHeaders", "")
        signed_list = signed_headers.split(";")
        if "host" not in signed_list or "x-amz-date" not in signed_list or "x-amz-security-token" not in signed_list or "x-custom" not in signed_list:
            fail(f"bedrock: signed headers missing expected entries {signed_headers!r}")
        canonical_headers = "".join(
            f"{name}:{self.headers.get(name, '').strip()}\n" for name in signed_list
        )
        canonical_request = (
            "POST\n" + path + "\n\n" + canonical_headers + "\n" + signed_headers + "\n" +
            hashlib.sha256(body).hexdigest()
        )
        scope = "/".join(scope_parts[1:])
        string_to_sign = "AWS4-HMAC-SHA256\n" + amz_date + "\n" + scope + "\n" + hashlib.sha256(canonical_request.encode()).hexdigest()

        def sign(key, msg):
            return hmac.new(key, msg.encode(), hashlib.sha256).digest()

        k_date = sign(("AWS4" + "SECRETTEST").encode(), date_stamp)
        k_region = sign(k_date, "us-west-2")
        k_service = sign(k_region, "bedrock")
        k_signing = sign(k_service, "aws4_request")
        expected = hmac.new(k_signing, string_to_sign.encode(), hashlib.sha256).hexdigest()
        if expected != fields.get("Signature"):
            fail(f"bedrock: signature mismatch expected={expected} got={fields.get('Signature')}")
        if "modelId" in data:
            fail("bedrock: modelId must not be in body")
        if data.get("system") != [{"text": "system prompt"}]:
            fail(f"bedrock: system {data.get('system')!r}")
        messages = data.get("messages", [])
        roles = [m.get("role") for m in messages]
        if roles != ["user", "assistant", "user", "user"]:
            fail(f"bedrock: roles {roles!r}")
        else:
            assistant_blocks = messages[1].get("content", [])
            if not any("toolUse" in b and b["toolUse"].get("toolUseId") == "call_prev" and b["toolUse"].get("name") == "read" for b in assistant_blocks):
                fail(f"bedrock: assistant toolUse missing {assistant_blocks!r}")
            if not any(b.get("text") == "prev" for b in assistant_blocks):
                fail(f"bedrock: assistant text missing {assistant_blocks!r}")
            if not any(b.get("reasoningContent", {}).get("reasoningText") == {"text": "plan"} for b in assistant_blocks):
                fail(f"bedrock: assistant reasoning missing {assistant_blocks!r}")
            tool_result = messages[2].get("content", [{}])[0].get("toolResult", {})
            if tool_result.get("toolUseId") != "call_prev" or tool_result.get("status") != "success" or tool_result.get("content") != [{"text": "result"}]:
                fail(f"bedrock: toolResult {tool_result!r}")
            if messages[3].get("content") != [{"text": "next"}]:
                fail(f"bedrock: last user {messages[3]!r}")
        if data.get("inferenceConfig") != {"maxTokens": 321, "temperature": 0.5}:
            fail(f"bedrock: inferenceConfig {data.get('inferenceConfig')!r}")
        tool_specs = data.get("toolConfig", {}).get("tools", [])
        if not tool_specs or tool_specs[0].get("toolSpec", {}).get("name") != "read" or tool_specs[0].get("toolSpec", {}).get("inputSchema", {}).get("json", {}).get("type") != "object":
            fail(f"bedrock: tools {tool_specs!r}")
        if "additionalModelRequestFields" in data:
            fail(f"bedrock: unexpected additionalModelRequestFields {data['additionalModelRequestFields']!r}")

        frames = [
            eventstream_frame("messageStart", {"role": "assistant"}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 0, "delta": {"reasoningContent": {"text": "think "}}}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 0, "delta": {"reasoningContent": {"text": "more", "signature": "sig-think"}}}),
            eventstream_frame("contentBlockStop", {"contentBlockIndex": 0}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 1, "delta": {"text": "Hello "}}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 1, "delta": {"text": "world"}}),
            eventstream_frame("contentBlockStop", {"contentBlockIndex": 1}),
            eventstream_frame("contentBlockStart", {"contentBlockIndex": 2, "start": {"toolUse": {"toolUseId": "tool_1", "name": "read"}}}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 2, "delta": {"toolUse": {"input": "{\"path\":"}}}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 2, "delta": {"toolUse": {"input": "\"a.txt\"}"}}}),
            eventstream_frame("contentBlockStop", {"contentBlockIndex": 2}),
            eventstream_frame("messageStop", {"stopReason": "tool_use"}),
            eventstream_frame("metadata", {"usage": {"inputTokens": 100, "outputTokens": 30, "cacheReadInputTokens": 10, "cacheWriteInputTokens": 2, "totalTokens": 142, "cacheDetails": [{"ttl": "ONE_HOUR", "inputTokens": 1}]}}),
        ]
        self._send_eventstream(frames)

    def _handle_bedrock_bearer(self, data):
        if self.headers.get("Authorization") != "Bearer test-bearer-key":
            fail(f"bedrock bearer: bad auth {self.headers.get('Authorization')!r}")
        if "x-amz-date" in {k.lower() for k in self.headers.keys()}:
            fail("bedrock bearer: SigV4 headers should not be sent")
        if data.get("system") != [{"text": "sys"}]:
            fail(f"bedrock bearer: system {data.get('system')!r}")
        if data.get("messages") != [{"role": "user", "content": [{"text": "hi"}]}]:
            fail(f"bedrock bearer: messages {data.get('messages')!r}")
        if data.get("inferenceConfig") != {"maxTokens": 500}:
            fail(f"bedrock bearer: inferenceConfig {data.get('inferenceConfig')!r}")
        frames = [
            eventstream_frame("messageStart", {"role": "assistant"}),
            eventstream_frame("contentBlockDelta", {"contentBlockIndex": 0, "delta": {"text": "ok"}}),
            eventstream_frame("contentBlockStop", {"contentBlockIndex": 0}),
            eventstream_frame("messageStop", {"stopReason": "end_turn"}),
            eventstream_frame("metadata", {"usage": {"inputTokens": 5, "outputTokens": 2}}),
        ]
        self._send_eventstream(frames)

    def _handle_azure_chat(self, data):
        if self.headers.get("Authorization") != "Bearer azure-chat-key":
            fail(f"azure chat: bad Authorization {self.headers.get('Authorization')!r}")
        if self.headers.get("api-key") is not None:
            fail("azure chat: api-key header must not be sent for bearer chat auth")
        if data.get("model") != "deepseek-prod":
            fail(f"azure chat: unexpected model {data.get('model')!r}")
        if data.get("stream") is not True:
            fail("azure chat: stream must be true")
        if "prompt_cache_key" in data or "prompt_cache_retention" in data:
            fail(f"azure chat: prompt cache params must be omitted {data.get('prompt_cache_key')!r}/{data.get('prompt_cache_retention')!r}")
        messages = data.get("messages")
        if not isinstance(messages, list) or not messages:
            fail(f"azure chat: bad messages {messages!r}")
            return
        for message in messages:
            if message.get("role") == "developer":
                fail(f"azure chat: developer role must not be used {messages!r}")
        def content_text(value):
            if isinstance(value, str):
                return value
            if isinstance(value, list):
                parts = []
                for part in value:
                    if isinstance(part, dict) and part.get("type") == "text":
                        parts.append(str(part.get("text", "")))
                return "".join(parts)
            return ""

        contents = [content_text(m.get("content")) for m in messages]
        if "AZURE_HISTORY" in contents:
            roles = [m.get("role") for m in messages]
            if roles != ["system", "user", "assistant", "system", "user"]:
                fail(f"azure chat: history roles {roles!r}")
            if contents[0] != "sys" or contents[3] != "second" or contents[4] != "again":
                fail(f"azure chat: history contents {contents!r}")
            assistant = messages[2]
            if assistant.get("content") != "answer":
                fail(f"azure chat: assistant content {assistant!r}")
            if assistant.get("reasoning_content") != "internal reasoning":
                fail(f"azure chat: assistant reasoning_content {assistant!r}")
            if data.get("reasoning_effort") != "high":
                fail(f"azure chat: history reasoning_effort {data.get('reasoning_effort')!r}")
        last = contents[-1]
        if "AZURE_RPC_HIGH" in last:
            if data.get("reasoning_effort") != "high":
                fail(f"azure chat: high reasoning_effort {data.get('reasoning_effort')!r}")
        if "AZURE_RPC_OFF" in last:
            if "reasoning_effort" in data:
                fail(f"azure chat: reasoning_effort must be omitted when off, got {data.get('reasoning_effort')!r}")
        events = [
            'data: {"choices":[{"index":0,"delta":{"content":"azure chat ok"}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}\n\n',
            'data: {"choices":[],"usage":{"prompt_tokens":4,"completion_tokens":2}}\n\n',
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)

    def _handle_azure(self, data):
        if self.headers.get("api-key") != "test-azure-key":
            fail(f"azure: bad api-key {self.headers.get('api-key')!r}")
        if self.headers.get("Authorization") is not None:
            fail("azure: Authorization header must not be sent for api-key auth")
        if data.get("model") != "deployment-1":
            fail(f"azure: unexpected model {data.get('model')!r}")
        events = [
            'data: {"choices":[{"index":0,"delta":{"content":"ok"}}]}\n\n',
            'data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}\n\n',
            'data: {"choices":[],"usage":{"prompt_tokens":3,"completion_tokens":1}}\n\n',
            "data: [DONE]\n\n",
        ]
        self._send_sse(events)


def main():
    if len(sys.argv) < 2:
        print("usage: mock_http_test.py <test-binary> [more binaries...]", file=sys.stderr)
        return 2

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.request_counts = {}
    server.count_lock = threading.Lock()
    server.ws_fail_seen = set()
    server.ws_fail_lock = threading.Lock()
    server.ws_limit_seen = set()
    server.ws_limit_lock = threading.Lock()
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    returncode = 0
    try:
        for binary in sys.argv[1:]:
            completed = subprocess.run(
                [binary, f"http://127.0.0.1:{port}"],
                check=False,
            )
            if completed.returncode != 0:
                returncode = completed.returncode
    finally:
        server.shutdown()
        server.server_close()
    if FAILURES:
        for message in FAILURES:
            print(f"MOCK SERVER FAILURE: {message}", file=sys.stderr)
        return 1
    return returncode


if __name__ == "__main__":
    sys.exit(main())
