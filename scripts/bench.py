#!/usr/bin/env python3
"""Performance/memory baseline for pi-cpp (no thresholds, records only).

Scenarios (median of N runs):
  version      --version process launch (wall time + maxrss)
  list_models  --list-models full catalog enumeration
  rpc_startup  RPC mode start -> get_state -> clean EOF shutdown

Usage:
  scripts/bench.py --binary build/pi-cpp [--runs 3] [--output bench.json]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


def run_once(binary: str, args: list[str]) -> dict:
    start = time.monotonic()
    proc = subprocess.Popen(
        [binary, *args],
        stdin=subprocess.PIPE,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    proc.stdin.close()
    proc.wait()
    wall = time.monotonic() - start
    # maxrss via resource module requires waiting on our own children.
    return {"wall_s": round(wall, 4), "rc": proc.returncode}


def run_with_rusage(binary: str, args: list[str]) -> dict:
    import resource

    start = time.monotonic()
    pid = os.fork()
    if pid == 0:
        fd = os.open("/dev/null", os.O_WRONLY)
        os.dup2(fd, 1)
        os.dup2(fd, 2)
        os.execv(binary, [binary, *args])
    _, status, usage = os.wait4(pid, 0)
    wall = time.monotonic() - start
    return {
        "wall_s": round(wall, 4),
        "maxrss_kb": usage.ru_maxrss,
        "rc": os.waitstatus_to_exitcode(status),
    }


def rpc_scenario(binary: str) -> dict:
    start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="pi-cpp-bench-") as agent:
        proc = subprocess.Popen(
            [binary, "--mode", "rpc", "--no-session", "--agent-dir", agent, "--approve"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
        )
        proc.stdin.write('{"id":"1","type":"get_state"}\n')
        proc.stdin.flush()
        got_state = False
        deadline = time.monotonic() + 30
        for line in proc.stdout:
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if record.get("type") == "response" and record.get("id") == "1":
                got_state = True
                break
            if time.monotonic() > deadline:
                break
        proc.stdin.close()
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        wall = time.monotonic() - start
        return {"wall_s": round(wall, 4), "rc": proc.returncode, "got_state": got_state}


def binary_size_metrics(binary: str) -> dict:
    """Binary footprint baseline (original size, stripped copy size, sections)."""
    out: dict = {
        "bytes": os.path.getsize(binary),
        "stripped_bytes": None,
        "sha256": None,
        "sections": None,
    }
    try:
        with open(binary, "rb") as fh:
            out["sha256"] = hashlib.sha256(fh.read()).hexdigest()
    except OSError:
        pass
    strip = shutil.which("strip")
    if strip and sys.platform.startswith("linux"):
        with tempfile.TemporaryDirectory(prefix="pi-cpp-bench-strip-") as tmp:
            copy = os.path.join(tmp, "pi-cpp-stripped")
            try:
                shutil.copy2(binary, copy)
                subprocess.run([strip, copy], check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                out["stripped_bytes"] = os.path.getsize(copy)
            except (OSError, subprocess.CalledProcessError):
                out["stripped_bytes"] = None
    size_tool = shutil.which("size")
    if size_tool and sys.platform.startswith("linux"):
        try:
            proc = subprocess.run([size_tool, binary], capture_output=True, text=True, check=True)
            lines = [line for line in proc.stdout.splitlines() if line.strip()]
            if len(lines) >= 2:
                fields = lines[-1].split()
                if len(fields) >= 4 and all(field.isdigit() for field in fields[:4]):
                    out["sections"] = {
                        "text": int(fields[0]),
                        "data": int(fields[1]),
                        "bss": int(fields[2]),
                        "total": int(fields[3]),
                    }
        except (OSError, subprocess.CalledProcessError, ValueError):
            out["sections"] = None
    return out


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default="./build/pi-cpp")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--output", default="-")
    args = parser.parse_args()
    binary = os.path.abspath(args.binary)
    if not os.path.exists(binary):
        print(f"binary not found: {binary}", file=sys.stderr)
        return 2

    result: dict = {
        "binary": binary,
        "runs": args.runs,
        "binary_size": binary_size_metrics(binary),
    }
    for name, runner in [
        ("version", lambda: run_with_rusage(binary, ["--version"])),
        ("list_models", lambda: run_with_rusage(binary, ["--list-models"])),
    ]:
        runs = [runner() for _ in range(args.runs)]
        result[name] = {
            "wall_s_median": round(statistics.median(r["wall_s"] for r in runs), 4),
            "wall_s_min": round(min(r["wall_s"] for r in runs), 4),
            "maxrss_kb_median": statistics.median(r["maxrss_kb"] for r in runs),
            "rc_ok": all(r["rc"] == 0 for r in runs),
        }
    rpc_runs = [rpc_scenario(binary) for _ in range(args.runs)]
    result["rpc_startup"] = {
        "wall_s_median": round(statistics.median(r["wall_s"] for r in rpc_runs), 4),
        "wall_s_min": round(min(r["wall_s"] for r in rpc_runs), 4),
        "all_got_state": all(r["got_state"] for r in rpc_runs),
        "rc_ok": all(r["rc"] == 0 for r in rpc_runs),
    }
    payload = json.dumps(result, indent=2)
    if args.output == "-":
        print(payload)
    else:
        with open(args.output, "w") as fh:
            fh.write(payload + "\n")
    ok = result["version"]["rc_ok"] and result["list_models"]["rc_ok"] and result["rpc_startup"]["rc_ok"] and result["rpc_startup"]["all_got_state"]
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
