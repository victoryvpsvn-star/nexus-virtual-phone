#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Nexus Android Emulator - cross-compile Windows x64 binaries with MinGW-w64.
#
# Usage:
#   ./scripts/build_windows.sh [build-dir]
#
# Produces: <build-dir>/nexus.exe (CLI), <build-dir>/NexusAndroid.exe (GUI)
# ---------------------------------------------------------------------------
set -euo pipefail

cd "$(dirname "$0")/.."

CROSS_CC="${CROSS_CC:-x86_64-w64-mingw32-gcc}"
BUILD_DIR="${1:-build-windows}"

if ! command -v "${CROSS_CC}" >/dev/null 2>&1; then
    echo "ERROR: cross compiler '${CROSS_CC}' not found in PATH." >&2
    echo "" >&2
    echo "Install MinGW-w64 first, e.g.:" >&2
    echo "  Debian/Ubuntu : sudo apt install mingw-w64" >&2
    echo "  Fedora        : sudo dnf install mingw64-gcc" >&2
    echo "  Arch          : sudo pacman -S mingw-w64-gcc" >&2
    echo "" >&2
    echo "Or set CROSS_CC to your compiler if it has another name:" >&2
    echo "  CROSS_CC=<compiler> $0" >&2
    exit 1
fi

echo "==> Nexus Android Emulator - Windows x64 cross build (${CROSS_CC})"
echo "    source dir : $(pwd)"
echo "    build dir  : ${BUILD_DIR}"

echo "==> Configuring"
cmake -S . -B "${BUILD_DIR}" \
    -DCMAKE_SYSTEM_NAME=Windows \
    -DCMAKE_C_COMPILER="${CROSS_CC}"

echo "==> Building (parallel)"
cmake --build "${BUILD_DIR}" --parallel

echo "==> Artifacts"
for f in nexus.exe NexusAndroid.exe; do
    if [ -f "${BUILD_DIR}/${f}" ]; then
        ls -l "${BUILD_DIR}/${f}"
    else
        echo "WARNING: expected ${BUILD_DIR}/${f} but it was not produced" >&2
    fi
done

echo "==> Done. Copy the two .exe files to a Windows machine (or run under Wine)."
