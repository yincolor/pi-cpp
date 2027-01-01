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
import threading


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

        # RPC clients must answer `extension_ui_request` dialogs (e.g. the
        # project-trust example calls ctx.ui.select). Respond "cancelled" so the
        # extension sees a neutral answer; the built-in flow then decides via
        # --approve. Once the get_commands response arrives, close stdin: the
        # server takes EOF and shutdown unblocks any late pending UI dialog.
        commands = 0
        got_commands = threading.Event()
        ui_lock = threading.Lock()
        stderr_lines: list[str] = []

        def send(obj: dict) -> None:
            try:
                process.stdin.write(json.dumps(obj) + "\n")
                process.stdin.flush()
            except (BrokenPipeError, ValueError, OSError):
                pass

        def on_stdout(line: str) -> None:
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                return
            rtype = record.get("type")
            if rtype == "extension_ui_request":
                with ui_lock:
                    response = {"type": "extension_ui_response",
                                "id": record.get("id"), "cancelled": True}
                    if record.get("method") == "confirm":
                        response["confirmed"] = False
                    send(response)
            elif rtype == "response" and record.get("command") == "get_commands":
                nonlocal commands
                data = record.get("data") or {}
                command_list = data.get("commands") or []
                commands = len(command_list) if isinstance(command_list, list) else 0
                got_commands.set()

        def read_stream(stream, sink) -> None:
            for line in stream:
                sink.append(line)
                if stream is process.stdout:
                    on_stdout(line)

        out_lines: list[str] = []
        out_thread = threading.Thread(target=read_stream,
                                      args=(process.stdout, out_lines), daemon=True)
        err_thread = threading.Thread(target=read_stream,
                                      args=(process.stderr, stderr_lines), daemon=True)
        out_thread.start()
        err_thread.start()
        send({"id": "1", "type": "get_commands"})
        if not got_commands.wait(timeout=120):
            print("smoke_pi_examples: no get_commands response within 120s", file=sys.stderr)
        try:
            process.stdin.close()
        except (BrokenPipeError, ValueError, OSError):
            pass
        try:
            process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        out_thread.join(timeout=5)
        err_thread.join(timeout=5)
        err = "".join(stderr_lines)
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
