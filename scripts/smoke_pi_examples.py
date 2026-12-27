#!/usr/bin/env python3
"""Smoke-load official pi examples sequentially (M5 ecosystem sampling).

Copies every top-level *.ts extension from the pi examples directory into a
temporary project and starts one RPC process to load them all, then asserts no
extension load failures were reported on stderr. Does not modify the examples
directory. Exits 0 on success, 1 on load failure, 2 if the examples dir is
missing.
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pi-cpp", default="./build/pi-cpp")
    parser.add_argument(
        "--examples-dir",
        default="tmp/pi-1.11.0/packages/coding-agent/examples/extensions",
    )
    parser.add_argument("--runtime", default="quickjs", choices=["quickjs", "node", "auto"])
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()

    examples = sorted(glob.glob(os.path.join(args.examples_dir, "*.ts")))
    if not examples:
        print(f"no examples found in {args.examples_dir}", file=sys.stderr)
        return 2
    temp = tempfile.mkdtemp(prefix="pi-cpp-examples-smoke-")
    try:
        work = os.path.join(temp, "work")
        agent = os.path.join(temp, "agent")
        ext_root = os.path.join(work, ".pi", "extensions")
        os.makedirs(ext_root)
        os.makedirs(agent)
        for source in examples:
            name = os.path.splitext(os.path.basename(source))[0]
            target = os.path.join(ext_root, name)
            os.makedirs(target)
            shutil.copy(source, os.path.join(target, "index.ts"))
        process = subprocess.Popen(
            [
                os.path.abspath(args.pi_cpp),
                "--mode", "rpc",
                "--cwd", work,
                "--agent-dir", agent,
                "--approve",
                "--no-session",
                "--extension-runtime", args.runtime,
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        out, err = process.communicate('{"id":"1","type":"get_commands"}\n', timeout=120)
        commands = 0
        for line in out.splitlines():
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if record.get("type") == "response" and record.get("command") == "get_commands":
                commands = len(record.get("data", {}).get("commands", []))
                break
        load_failures = [
            line for line in err.splitlines() if "failed to load extension" in line
        ]
        event_errors = [
            line for line in err.splitlines()
            if "handler error" in line or "dispatch failed" in line
        ]
        print(f"examples={len(examples)} loaded={len(examples) - len(load_failures)} "
              f"load_failures={len(load_failures)} commands={commands} "
              f"runtime={args.runtime} event_errors={len(event_errors)}")
        for line in load_failures:
            print(line, file=sys.stderr)
        for line in event_errors:
            print("event_error: " + line, file=sys.stderr)
        return 0 if not load_failures else 1
    finally:
        if args.keep:
            print(f"kept temp dir: {temp}")
        else:
            shutil.rmtree(temp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
