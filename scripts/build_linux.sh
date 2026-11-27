#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Nexus Android Emulator - native Linux build.
#
# Usage:
#   ./scripts/build_linux.sh [build-dir]
#
# Produces: <build-dir>/nexus, <build-dir>/nexus-gui, <build-dir>/nexus_tests
# ---------------------------------------------------------------------------
set -euo pipefail

cd "$(dirname "$0")/.."

BUILD_DIR="${1:-build}"

if ! command -v cmake >/dev/null 2>&1; then
    echo "ERROR: cmake not found in PATH." >&2
    echo "Install it first, e.g.:" >&2
    echo "  Debian/Ubuntu : sudo apt install cmake build-essential" >&2
    echo "  Fedora        : sudo dnf install cmake gcc" >&2
    echo "  Arch          : sudo pacman -S cmake gcc" >&2
    exit 1
fi

echo "==> Nexus Android Emulator - Linux build"
echo "    source dir : $(pwd)"
echo "    build dir  : ${BUILD_DIR}"

echo "==> Configuring (Release)"
cmake -S . -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release

echo "==> Building (parallel)"
cmake --build "${BUILD_DIR}" --parallel

echo "==> Artifacts"
for f in nexus nexus-gui nexus_tests; do
    if [ -f "${BUILD_DIR}/${f}" ]; then
        ls -l "${BUILD_DIR}/${f}"
    fi
done

echo "==> Done. Quick check:"
echo "    ./${BUILD_DIR}/nexus version"
echo "    ./${BUILD_DIR}/nexus doctor"
