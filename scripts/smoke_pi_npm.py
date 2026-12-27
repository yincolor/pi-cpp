#!/usr/bin/env python3
"""Sample-load real npm pi-package extensions into pi-cpp (M5 ecosystem sampling).

Fetches packages from the npm registry (metadata + tarball, never runs package
lifecycle scripts), extracts them into an isolated temp project, optionally
installs runtime dependencies with `npm install --ignore-scripts`, then starts
pi-cpp in RPC mode and asks `get_commands`. Each package runs in its own temp
cwd/agent dir with a scrubbed environment and a hard timeout.

SECURITY: package extension code is arbitrary third-party code. This script
only disables npm lifecycle scripts and isolates paths/env; it does not sandbox
the process. Review packages first or run in a disposable VM/container.
"""
import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import queue
import select
import urllib.parse
from concurrent.futures import ThreadPoolExecutor
import urllib.request

# Prefer IPv4 for registry access: some environments have an unreachable IPv6
# route, which makes urllib stall until the per-attempt timeout. Fall back to
# the default address resolution if IPv4 yields nothing.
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

HOST_PEERS = {
    "@earendil-works/pi-ai",
    "@earendil-works/pi-agent-core",
    "@earendil-works/pi-coding-agent",
    "@earendil-works/pi-tui",
    "@mariozechner/pi-ai",
    "@mariozechner/pi-agent-core",
    "@mariozechner/pi-coding-agent",
    "@mariozechner/pi-tui",
    "typebox",
    "@sinclair/typebox",
}
INDEX_NAMES = ("index.ts", "index.js", "index.mts", "index.cts", "index.mjs", "index.cjs")


def log(msg: str) -> None:
    print(msg, flush=True)


def http_get(url: str, timeout: int = 45, attempts: int = 2):
    last_error = None
    for attempt in range(attempts):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "pi-cpp-npm-smoke/1.0"})
            return urllib.request.urlopen(req, timeout=timeout)
        except Exception as exc:  # noqa: BLE001
            last_error = exc
            if attempt + 1 < attempts:
                time.sleep(1.5 * (attempt + 1))
    raise last_error


def fetch_search(query: str, size: int, timeout: int = 45):
    url = "https://registry.npmjs.org/-/v1/search?text=" + urllib.parse.quote(query) + f"&size={size}"
    with http_get(url, timeout) as res:
        data = json.load(res)
    return data.get("objects", [])


def fetch_manifest(name: str, timeout: int = 20):
    enc = name.replace("/", "%2f")
    url = f"https://registry.npmjs.org/{enc}"
    with http_get(url, timeout) as res:
        data = json.load(res)
    latest = data.get("dist-tags", {}).get("latest", "")
    if not latest:
        versions = data.get("versions", {})
        if not versions:
            raise RuntimeError("no versions in registry metadata")
        latest = list(versions.keys())[-1]
    manifest = data.get("versions", {}).get(latest)
    if not manifest:
        raise RuntimeError(f"version {latest} missing from registry metadata")
    return latest, manifest


def safe_extract_tgz(data: bytes, dest: str) -> None:
    os.makedirs(dest, exist_ok=True)
    with tarfile.open(fileobj=__import__("io").BytesIO(data), mode="r:gz") as tf:
        for member in tf.getmembers():
            if member.issym() or member.islnk():
                continue
            name = member.name
            if not name.startswith("package/"):
                continue
            rel = name[len("package/"):]
            if not rel:
                continue
            norm = os.path.normpath(rel)
            if norm.startswith("..") or os.path.isabs(norm):
                continue
            target = os.path.join(dest, norm)
            if member.isdir():
                os.makedirs(target, exist_ok=True)
            elif member.isfile():
                os.makedirs(os.path.dirname(target), exist_ok=True)
                src = tf.extractfile(member)
                if src is None:
                    continue
                with open(target, "wb") as out:
                    shutil.copyfileobj(src, out)


def resolve_extension_entries(pkg_root: str, manifest: dict):
    """Approximate upstream pi package extension entry discovery (read-only)."""
    entries = []
    pi = manifest.get("pi") if isinstance(manifest.get("pi"), dict) else {}
    declared = pi.get("extensions") if isinstance(pi.get("extensions"), list) else None
    if declared is not None:
        for item in declared:
            if not isinstance(item, str) or not item or item.startswith("!") or "*" in item:
                continue
            candidate = os.path.normpath(os.path.join(pkg_root, item))
            if os.path.isfile(candidate) and candidate.endswith((".ts", ".js", ".mts", ".cts", ".mjs", ".cjs")):
                entries.append(os.path.relpath(candidate, pkg_root))
            elif os.path.isdir(candidate):
                for idx in INDEX_NAMES:
                    full = os.path.join(candidate, idx)
                    if os.path.isfile(full):
                        entries.append(os.path.relpath(full, pkg_root))
                        break
        return entries
    # Convention: extensions/<file or subdir/index.*>, then root index.*
    ext_dir = os.path.join(pkg_root, "extensions")
    if os.path.isdir(ext_dir):
        for name in sorted(os.listdir(ext_dir)):
            full = os.path.join(ext_dir, name)
            if os.path.isfile(full) and name.endswith((".ts", ".js", ".mts", ".cts", ".mjs", ".cjs")):
                entries.append(os.path.relpath(full, pkg_root))
            elif os.path.isdir(full):
                for idx in INDEX_NAMES:
                    if os.path.isfile(os.path.join(full, idx)):
                        entries.append(os.path.relpath(os.path.join(full, idx), pkg_root))
                        break
        if entries:
            return entries
    for idx in INDEX_NAMES:
        if os.path.isfile(os.path.join(pkg_root, idx)):
            return [idx]
    return entries


def sanitized_env(home: str, agent: str, npm_cache: str = "", extra=None):
    keep_exact = {"PATH", "SYSTEMROOT", "WINDIR", "PATHEXT", "COMSPEC", "TMPDIR", "TEMP", "TMP",
                  "LANG", "LC_ALL", "USER", "LOGNAME", "PI_CPP_BASH", "PI_NODE_EXECUTABLE"}
    env = {k: v for k, v in os.environ.items() if k in keep_exact or k.startswith("LC_")}
    env.setdefault("PATH", os.defpath)
    env["HOME"] = home
    env["PI_CPP_AGENT_DIR"] = agent
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["npm_config_cache"] = npm_cache or os.path.join(home, ".npm")
    env["npm_config_update_notifier"] = "false"
    env.setdefault("NODE_OPTIONS", "--dns-result-order=ipv4first --no-network-family-autoselection")
    if extra:
        env.update(extra)
    return env


def install_dependencies(pkg_root: str, manifest: dict, env: dict, timeout: int):
    deps = manifest.get("dependencies") if isinstance(manifest.get("dependencies"), dict) else {}
    runtime_deps = {k: v for k, v in deps.items() if k not in HOST_PEERS}
    if not runtime_deps:
        return "none", ""
    npm = shutil.which("npm")
    if not npm:
        return "failed", "npm executable not found"
    cmd = [npm, "install", "--ignore-scripts", "--no-audit", "--no-fund",
           "--omit=dev", "--omit=optional", "--legacy-peer-deps", "--loglevel=error"]
    try:
        proc = subprocess.run(cmd, cwd=pkg_root, env=env, capture_output=True,
                              text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return "timeout", f"npm install exceeded {timeout}s"
    if proc.returncode != 0:
        err = (proc.stderr or proc.stdout or "").strip().splitlines()
        return "failed", " | ".join(err[-3:])[:400]
    return "installed", ""


SAFE_RUNTIME_COMMANDS = {
    "context", "mcp", "lens-health", "lens-perf", "lens-tools",
    "permission-system:rules", "permission-system:settings", "agents",
}
READONLY_RPC_REQUESTS = (
    ("2", "get_state"),
    ("3", "get_messages"),
    ("4", "get_available_models"),
    ("5", "get_available_thinking_levels"),
    ("6", "get_mcp_status"),
    ("7", "get_entries"),
    ("8", "get_tree"),
    ("9", "get_session_stats"),
    ("10", "get_ui_settings"),
)


def _read_stream(stream, out_queue, lines_out):
    try:
        for line in stream:
            lines_out.append(line)
            out_queue.put(line)
    except Exception:  # noqa: BLE001
        pass
    finally:
        out_queue.put(None)


def run_rpc_capture(pi_cpp: str, runtime: str, work: str, agent: str, env: dict,
                    timeout: int, runtime_smoke: bool):
    """Run pi-cpp RPC interactively; execute readonly RPCs and safe commands."""
    proc = subprocess.Popen(
        [os.path.abspath(pi_cpp), "--mode", "rpc", "--cwd", work, "--agent-dir", agent,
         "--approve", "--no-session", "--extension-runtime", runtime],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, cwd=work, env=env,
    )
    out_q: queue.Queue = queue.Queue()
    out_lines: list[str] = []
    err_lines: list[str] = []
    out_thread = threading.Thread(target=_read_stream, args=(proc.stdout, out_q, out_lines), daemon=True)
    err_thread = threading.Thread(target=_read_stream, args=(proc.stderr, queue.Queue(), err_lines), daemon=True)
    out_thread.start()
    err_thread.start()
    responses: dict[str, dict] = {}
    deadline = time.time() + timeout
    timed_out = False

    def send(obj):
        try:
            proc.stdin.write(json.dumps(obj) + "\n")
            proc.stdin.flush()
        except Exception:  # noqa: BLE001
            pass

    def wait_for(ids: set[str], until: float):
        while time.time() < until and not ids.issubset(responses.keys()):
            remaining = max(0.0, until - time.time())
            if remaining <= 0:
                break
            try:
                item = out_q.get(timeout=min(0.25, remaining))
            except queue.Empty:
                if proc.poll() is not None:
                    break
                continue
            if item is None:
                break
            try:
                rec = json.loads(item)
            except json.JSONDecodeError:
                continue
            if rec.get("type") == "extension_ui_request":
                # Cancel interactive dialogs so read-only smoke commands that
                # open a selector/input/custom view return instead of waiting.
                method = str(rec.get("method", ""))
                req_id = rec.get("id")
                if method == "custom" and rec.get("customId") is not None:
                    send({"id": "ui-cancel-" + str(rec.get("customId")), "type": "custom_ui_cancel",
                          "customId": rec.get("customId")})
                elif req_id is not None and method in ("select", "input", "confirm", "editor"):
                    reply = {"type": "extension_ui_response", "id": req_id, "cancelled": True}
                    if method == "confirm":
                        reply["confirmed"] = False
                    send(reply)
                continue
            if rec.get("type") == "response" and rec.get("id") is not None:
                responses[str(rec.get("id"))] = rec

    try:
        send({"id": "1", "type": "get_commands"})
        wait_for({"1"}, min(deadline, time.time() + max(5, timeout * 0.6)))
        commands = []
        if "1" in responses and responses["1"].get("success"):
            commands = responses["1"].get("data", {}).get("commands", [])
        if runtime_smoke and "1" in responses:
            for rid, rtype in READONLY_RPC_REQUESTS:
                send({"id": rid, "type": rtype})
            wait_for({rid for rid, _ in READONLY_RPC_REQUESTS}, min(deadline, time.time() + max(5, timeout * 0.4)))
            safe_names = []
            for cmd in commands:
                name = str(cmd.get("name", ""))
                if name in SAFE_RUNTIME_COMMANDS:
                    safe_names.append(name)
            for idx, name in enumerate(safe_names[:2]):
                rid = f"safe-{idx}"
                send({"id": rid, "type": "prompt", "message": "/" + name})
                wait_for({rid}, min(deadline, time.time() + 10))
                if rid in responses:
                    send({"id": f"abort-{idx}", "type": "abort"})
            if safe_names:
                wait_for({f"abort-{idx}" for idx in range(min(len(safe_names), 2))},
                         min(deadline, time.time() + 3))
        if time.time() > deadline:
            timed_out = True
        try:
            proc.stdin.close()
        except Exception:  # noqa: BLE001
            pass
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
    except Exception:  # noqa: BLE001
        try:
            proc.kill()
        except Exception:  # noqa: BLE001
            pass
    out_thread.join(timeout=1)
    err_thread.join(timeout=1)
    return {
        "responses": responses,
        "stdout": "".join(out_lines),
        "stderr": "".join(err_lines),
        "timed_out": timed_out,
        "commands": commands,
    }


def run_package(pi_cpp: str, runtime: str, name: str, version: str, manifest: dict,
                tarball_bytes: bytes, temp_root: str, install_timeout: int,
                process_timeout: int, keep: bool, npm_cache: str = "",
                runtime_smoke: bool = False):
    result = {
        "name": name,
        "version": version,
        "dependencies": len((manifest.get("dependencies") or {})
                            if isinstance(manifest.get("dependencies"), dict) else {}),
        "entries": [],
        "install": "none",
        "status": "error",
        "commands": 0,
        "runtime_ok": False,
        "message": "",
        "stderr": [],
    }
    slug = re.sub(r"[^A-Za-z0-9._-]", "_", name)
    pkg_case = os.path.join(temp_root, slug)
    work = os.path.join(pkg_case, "work")
    agent = os.path.join(pkg_case, "agent")
    home = os.path.join(pkg_case, "home")
    pkg_root = os.path.join(work, ".pi", "extensions", slug)
    os.makedirs(pkg_root, exist_ok=True)
    os.makedirs(agent, exist_ok=True)
    os.makedirs(home, exist_ok=True)
    safe_extract_tgz(tarball_bytes, pkg_root)
    entries = resolve_extension_entries(pkg_root, manifest)
    result["entries"] = entries
    if not entries:
        result["status"] = "no_extension"
        result["message"] = "package declares no extension entry"
        return result
    env = sanitized_env(home, agent, npm_cache)
    install_status, install_msg = install_dependencies(pkg_root, manifest, env, install_timeout)
    result["install"] = install_status
    if install_status in ("failed", "timeout"):
        result["message"] = "dependency install failed: " + install_msg
        result["status"] = "install_failed"
        return result
    try:
        captured = run_rpc_capture(pi_cpp, runtime, work, agent, env, process_timeout, runtime_smoke)
    except Exception as exc:  # noqa: BLE001
        result["status"] = "error"
        result["message"] = f"rpc smoke error: {exc}"
        return result
    if captured["timed_out"]:
        result["status"] = "timeout"
        result["message"] = f"pi-cpp exceeded {process_timeout}s"
        result["stderr"] = captured["stderr"].strip().splitlines()[-5:]
        return result
    responses = captured["responses"]
    commands_ok = False
    state_ok = False
    messages_ok = False
    extra_checks = {}
    safe_run = []
    safe_failed = []
    if "1" in responses and responses["1"].get("success"):
        result["commands"] = len(responses["1"].get("data", {}).get("commands", []))
        commands_ok = True
    if "2" in responses and responses["2"].get("success"):
        state = responses["2"].get("data", {})
        state_ok = state.get("isStreaming") is False and "sessionId" in state
    if "3" in responses and responses["3"].get("success"):
        messages_ok = isinstance(responses["3"].get("data", {}).get("messages"), list)
    if runtime_smoke:
        for rid, rtype in READONLY_RPC_REQUESTS:
            rec = responses.get(rid)
            extra_checks[rtype] = bool(rec and rec.get("success"))
        for idx, name in enumerate([str(c.get("name")) for c in captured["commands"]
                                    if str(c.get("name")) in SAFE_RUNTIME_COMMANDS][:2]):
            rid = f"safe-{idx}"
            rec = responses.get(rid)
            if rec and rec.get("success"):
                safe_run.append(name)
                err_text = str(rec.get("error", ""))
                if err_text:
                    safe_failed.append(name + ": " + err_text)
            elif rec:
                safe_failed.append(name + ": " + str(rec.get("error", "failed")))
            else:
                safe_failed.append(name + ": no response")
        result["runtime_checks"] = extra_checks
        result["safe_commands"] = safe_run
        result["safe_command_errors"] = safe_failed
    result["runtime_ok"] = bool(
        commands_ok
        and (not runtime_smoke or (
            state_ok and messages_ok and not safe_failed
            and all(extra_checks.get(rt, False) for _, rt in READONLY_RPC_REQUESTS)
        ))
    )
    err = captured["stderr"]
    err_lines = (err or "").splitlines()
    load_failures = [l for l in err_lines if "failed to load extension" in l]
    runtime_errors = [l for l in err_lines if "extension runtime error" in l or "load failed" in l]
    result["stderr"] = [l for l in err_lines if l.strip()][-8:]
    if load_failures or runtime_errors:
        result["status"] = "load_failed"
        result["message"] = (load_failures + runtime_errors)[0][:500]
    elif runtime_smoke and not result["runtime_ok"]:
        result["status"] = "runtime_failed"
        result["message"] = "runtime smoke failed (get_commands/get_state/get_messages)"
    else:
        result["status"] = "loaded"
    return result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pi-cpp", default="./build/pi-cpp")
    parser.add_argument("--runtime", default="quickjs", choices=["quickjs", "node", "auto"])
    parser.add_argument("--count", type=int, default=12)
    parser.add_argument("--search", default="keywords:pi-package")
    parser.add_argument("--packages", default="", help="comma-separated explicit npm package names")
    parser.add_argument("--install-timeout", type=int, default=120)
    parser.add_argument("--process-timeout", type=int, default=45)
    parser.add_argument("--max-tarball-mb", type=int, default=40)
    parser.add_argument("--max-deps", type=int, default=25,
                        help="skip packages with more runtime dependencies than this")
    parser.add_argument("--npm-cache", default="", help="persistent npm cache dir (optional)")
    parser.add_argument("--json-out", default="")
    parser.add_argument("--runtime-smoke", action="store_true",
                        help="also verify get_state/get_messages RPC responses after loading")
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()

    if args.packages:
        names = [x.strip() for x in args.packages.split(",") if x.strip()]
        entries = []

        def fetch_named(name):
            try:
                version, manifest = fetch_manifest(name)
                return (name, version, manifest, None, None)
            except Exception as exc:  # noqa: BLE001
                return (name, None, None, None, str(exc))

        with ThreadPoolExecutor(max_workers=6) as pool:
            fetched = list(pool.map(fetch_named, names))
        for name, version, manifest, downloads, error in fetched:
            if error:
                log(f"metadata failed for {name}: {error}")
            else:
                entries.append((name, version, manifest, downloads))
        if not entries:
            return 2
    else:
        objs = fetch_search(args.search, max(args.count * 2, 20))
        objs.sort(key=lambda o: o.get("downloads", {}).get("monthly", 0), reverse=True)
        entries = []
        for obj in objs:
            if len(entries) >= args.count:
                break
            p = obj.get("package", {})
            name = p.get("name")
            if not name:
                continue
            try:
                version, manifest = fetch_manifest(name)
                entries.append((name, version, manifest, obj.get("downloads", {}).get("monthly", 0)))
            except Exception as exc:  # noqa: BLE001
                log(f"metadata failed for {name}: {exc}")
        if not entries:
            return 2

    temp_root = tempfile.mkdtemp(prefix="pi-cpp-npm-smoke-")
    results = []
    try:
        log(f"sampling {len(entries)} npm packages runtime={args.runtime} (isolated temp dirs)")
        for idx, (name, version, manifest, downloads) in enumerate(entries, 1):
            log(f"[{idx}/{len(entries)}] {name}@{version}")
            dep_map = manifest.get("dependencies") if isinstance(manifest.get("dependencies"), dict) else {}
            if len(dep_map) > args.max_deps:
                results.append({
                    "name": name, "version": version,
                    "downloads": downloads or 0, "status": "skipped_heavy",
                    "entries": [], "install": "none", "commands": 0,
                    "message": f"{len(dep_map)} dependencies exceeds max-deps={args.max_deps}",
                    "stderr": [],
                })
                log(f"    -> status=skipped_heavy deps={len(dep_map)}")
                continue
            tarball = manifest.get("dist", {}).get("tarball", "")
            try:
                with http_get(tarball, timeout=90) as res:
                    data = res.read()
            except Exception as exc:  # noqa: BLE001
                results.append({
                    "name": name, "version": version,
                    "downloads": downloads or 0, "status": "download_failed",
                    "entries": [], "install": "none", "commands": 0,
                    "message": str(exc)[:300], "stderr": [],
                })
                continue
            if len(data) > args.max_tarball_mb * 1024 * 1024:
                results.append({
                    "name": name, "version": version,
                    "downloads": downloads or 0, "status": "skipped_large",
                    "entries": [], "install": "none", "commands": 0,
                    "message": f"tarball {len(data)} bytes exceeds limit",
                    "stderr": [],
                })
                continue
            started = time.time()
            res = run_package(args.pi_cpp, args.runtime, name, version, manifest, data, temp_root,
                              args.install_timeout, args.process_timeout, args.keep, args.npm_cache,
                              args.runtime_smoke)
            res["downloads"] = downloads or 0
            res["seconds"] = round(time.time() - started, 1)
            results.append(res)
            log(f"    -> status={res['status']} install={res['install']} "
                f"entries={len(res['entries'])} commands={res['commands']} runtime={'ok' if res.get('runtime_ok') else '--'} "
                f"seconds={res['seconds']}")
            if res.get("message"):
                log(f"       {res['message'][:240]}")
    finally:
        if args.keep:
            log(f"kept temp dir: {temp_root}")
        else:
            shutil.rmtree(temp_root, ignore_errors=True)

    counts = {}
    for r in results:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
    summary = {
        "runtime": args.runtime,
        "total": len(results),
        "counts": counts,
        "results": results,
    }
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=2)
    log("summary: " + " ".join(f"{k}={v}" for k, v in sorted(counts.items())))
    for r in results:
        log(f"- {r['name']}@{r['version']}: {r['status']} install={r['install']} "
            f"entries={len(r['entries'])} commands={r['commands']}"
            + (f" :: {r['message']}" if r.get("message") else ""))
    # Success criterion for sampling smoke: no unexpected pi-cpp crash/timeout;
    # loaded is reported, load_failed is allowed as ecosystem compatibility data.
    fatal = [r for r in results if r["status"] in ("timeout", "error")]
    return 0 if not fatal else 1


if __name__ == "__main__":
    raise SystemExit(main())
