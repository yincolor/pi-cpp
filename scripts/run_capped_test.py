#!/usr/bin/env python3
"""Run a test command and cap its combined output.

CTest's `--output-on-failure` can dump a failed test's complete output to the
console.  Some CTest versions truncate the stored/logged copy only after
printing it (see cmCTestRunTest::Run), and this project's tests can produce
large diagnostics on failure.  This runner drains the child continuously so it
cannot block, keeps only a bounded head/tail window, prints that capped output,
and propagates the child's exit status.
"""

from __future__ import annotations

import argparse
import signal
import subprocess
import sys
import threading


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--limit", type=int, default=8192,
                        help="maximum combined output bytes to emit")
    parser.add_argument("cmd", nargs=argparse.REMAINDER)
    args = parser.parse_args()

    cmd = args.cmd
    if cmd and cmd[0] == "--":
        cmd = cmd[1:]
    if not cmd:
        parser.error("missing command after --")

    limit = max(256, args.limit)
    head_limit = limit // 2
    tail_limit = limit - head_limit

    head = bytearray()
    tail = bytearray()
    total = 0

    try:
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
        )
    except OSError as exc:
        print(f"failed to launch test command {cmd!r}: {exc}", file=sys.stderr)
        return 127

    stream = proc.stdout
    assert stream is not None

    def forward_signal(_signum: int, _frame: object) -> None:
        try:
            proc.terminate()
        except OSError:
            pass

    # SIGHUP is POSIX-only; SIGBREAK is Windows-only. Register what exists.
    for name in ("SIGTERM", "SIGHUP", "SIGBREAK"):
        sig = getattr(signal, name, None)
        if sig is not None:
            signal.signal(sig, forward_signal)

    def consume(chunk: bytes) -> None:
        nonlocal total
        total += len(chunk)
        room = head_limit - len(head)
        if room > 0:
            head.extend(chunk[:room])
            chunk = chunk[room:]
        if chunk:
            tail.extend(chunk)
            if len(tail) > tail_limit:
                del tail[:len(tail) - tail_limit]

    def reader() -> None:
        while True:
            chunk = stream.read(8192)
            if not chunk:
                break
            consume(chunk)

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()

    try:
        rc = proc.wait()
    except KeyboardInterrupt:
        proc.terminate()
        try:
            rc = proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            rc = proc.wait()
        thread.join(timeout=2)

    thread.join(timeout=5)
    if thread.is_alive():
        try:
            stream.close()
        except OSError:
            pass
        thread.join(timeout=1)

    out = sys.stdout.buffer
    if total <= limit:
        out.write(head)
        out.write(tail)
    else:
        omitted = total - limit
        marker = (
            f"\n...[test output truncated: {total} bytes total, {omitted} omitted; "
            f"showing first {head_limit} and last {tail_limit} bytes]...\n"
        )
        out.write(head)
        out.write(marker.encode("ascii"))
        out.write(tail)
    out.flush()

    if rc < 0:
        return 128 - rc
    return rc


if __name__ == "__main__":
    sys.exit(main())
