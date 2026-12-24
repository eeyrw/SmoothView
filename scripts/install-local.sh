#!/usr/bin/env bash
# Build and install SmoothView into the user's local menu (default ~/.local).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX="${1:-$HOME/.local}"
BUILD_DIR="${SMOOTHVIEW_BUILD_DIR:-$ROOT/build}"
cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX"
cmake --build "$BUILD_DIR" -j"${JOBS:-$(nproc)}"
cmake --install "$BUILD_DIR"
echo
echo "Installed SmoothView into: $PREFIX"
echo "Desktop entry: $PREFIX/share/applications/smoothview.desktop"
echo "If the application menu does not refresh immediately, run:"
echo "  update-desktop-database \"$PREFIX/share/applications\""
echo "or log out and back in."
