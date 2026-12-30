#!/usr/bin/env bash
# Record or refresh the upstream `pi` RPC baseline used by compare_rpc.py.
#
# The baseline lets `scripts/compare_rpc.py --baseline ...` gate pi-cpp against
# upstream pi 1.11.0 without needing the upstream executable at comparison
# time, so the acceptance gate also runs offline.
#
# Usage:
#   scripts/install_pi_baseline.sh                 # install upstream pi into tmp/
#   scripts/install_pi_baseline.sh --record        # install, then re-record the baseline
#   scripts/install_pi_baseline.sh --print-path    # only print the upstream pi path
#
# Environment:
#   PI_BASELINE_DIR   install location (default: tmp/pi-baseline)
#   PI_BASELINE_VERSION  upstream package version (default: 1.11.0)

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BASELINE_DIR="${PI_BASELINE_DIR:-$ROOT/tmp/pi-baseline}"
BASELINE_VERSION="${PI_BASELINE_VERSION:-1.11.0}"
PACKAGE="@earendil-works/pi-coding-agent@${BASELINE_VERSION}"
BASELINE_JSON="$ROOT/tests/fixtures/rpc-baseline/default.json"

RECORD=0
PRINT_PATH=0
for arg in "$@"; do
  case "$arg" in
    --record) RECORD=1 ;;
    --print-path) PRINT_PATH=1 ;;
    *) echo "unknown option: $arg" >&2; exit 2 ;;
  esac
done

if ! command -v npm >/dev/null 2>&1; then
  echo "error: npm is required to install the upstream pi baseline" >&2
  exit 2
fi

if ! command -v node >/dev/null 2>&1; then
  echo "error: node is required to run the upstream pi baseline" >&2
  exit 2
fi

mkdir -p "$BASELINE_DIR"

if [ ! -x "$BASELINE_DIR/node_modules/.bin/pi" ]; then
  echo "installing $PACKAGE into $BASELINE_DIR"
  (cd "$BASELINE_DIR" && npm install "$PACKAGE" --no-audit --no-fund --silent)
fi

PI_BIN="$BASELINE_DIR/node_modules/.bin/pi"
if [ ! -x "$PI_BIN" ]; then
  echo "error: upstream pi not found at $PI_BIN" >&2
  exit 2
fi

if [ "$PRINT_PATH" = "1" ]; then
  echo "$PI_BIN"
  exit 0
fi

echo "upstream pi: $("$PI_BIN" --version 2>/dev/null || echo unknown)"

if [ "$RECORD" = "1" ]; then
  if [ ! -x "$ROOT/build/pi-cpp" ]; then
    echo "error: build/pi-cpp not found; build it before recording a baseline" >&2
    exit 2
  fi
  mkdir -p "$(dirname "$BASELINE_JSON")"
  echo "recording baseline -> $BASELINE_JSON"
  (cd "$ROOT" && PATH="$BASELINE_DIR/node_modules/.bin:$PATH" \
    python3 scripts/compare_rpc.py \
      --pi-bin "$PI_BIN" \
      --pi-cpp-bin ./build/pi-cpp \
      --record "$BASELINE_JSON" \
      --timeout 30)
  echo "baseline recorded"
fi

echo "use with: scripts/compare_rpc.py --baseline $BASELINE_JSON --pi-cpp-bin ./build/pi-cpp"
