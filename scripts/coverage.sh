#!/usr/bin/env bash
# Build with gcov instrumentation, run tests, and summarize coverage with lcov.
# Usage: scripts/coverage.sh [ctest args...]  (e.g. -LE pty)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build-coverage"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS="--coverage" -DCMAKE_C_FLAGS="--coverage" \
  -DCMAKE_EXE_LINKER_FLAGS="--coverage"
cmake --build "$BUILD" -j"$(nproc)"
ctest --test-dir "$BUILD" --output-on-failure "$@"
lcov --capture --directory "$BUILD" --output-file "$BUILD/coverage.info" --no-external \
  --ignore-errors inconsistent
lcov --remove "$BUILD/coverage.info" '/usr/*' '*/third_party/*' '*/_deps/*' \
  --ignore-errors inconsistent --output-file "$BUILD/coverage-filtered.info"
lcov --summary "$BUILD/coverage-filtered.info"
echo "filtered report: $BUILD/coverage-filtered.info (genhtml to render HTML)"
