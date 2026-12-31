#!/usr/bin/env sh
# Build and install pi-cpp into a prefix without network access.
# Usage: scripts/install.sh [--prefix DIR] [--build-dir DIR] [--no-build] [--uninstall]
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
PREFIX="${HOME:-/tmp}/.local"
BUILD_DIR="$ROOT/build"
DO_BUILD=1
UNINSTALL=0

while [ $# -gt 0 ]; do
  case "$1" in
    --prefix) PREFIX=$2; shift 2 ;;
    --prefix=*) PREFIX=${1#--prefix=}; shift ;;
    --build-dir) BUILD_DIR=$2; shift 2 ;;
    --build-dir=*) BUILD_DIR=${1#--build-dir=}; shift ;;
    --no-build) DO_BUILD=0; shift ;;
    --uninstall) UNINSTALL=1; shift ;;
    -h|--help)
      echo "Usage: $0 [--prefix DIR] [--build-dir DIR] [--no-build] [--uninstall]"
      exit 0 ;;
    *) echo "install.sh: unknown option: $1" >&2; exit 2 ;;
  esac
done

if [ "$UNINSTALL" -eq 1 ]; then
  rm -f "$PREFIX/bin/pi-cpp"
  rm -f "$PREFIX/share/pi-cpp/install.sh"
  rm -rf "$PREFIX/libexec/pi-cpp"
  rm -rf "$PREFIX/share/doc/pi-cpp"
  echo "Removed pi-cpp from $PREFIX"
  exit 0
fi

if [ "$DO_BUILD" -eq 1 ]; then
  cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$BUILD_DIR" -j"${JOBS:-4}"
fi
cmake --install "$BUILD_DIR" --prefix "$PREFIX"
echo "Installed pi-cpp to $PREFIX/bin/pi-cpp"
