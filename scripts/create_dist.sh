#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Nexus Android Emulator - build portable distribution archives.
#
# Usage:
#   ./scripts/create_dist.sh
#
# Produces under dist/:
#   nexus-android-emulator-<version>-linux/   (nexus, nexus-gui, docs, ...)
#   nexus-android-emulator-<version>-linux.tar.gz
#   nexus-android-emulator-<version>-win64/   (NexusAndroid.exe, nexus.exe,
#                                              docs, Launch-GUI.bat, ...)
#   nexus-android-emulator-<version>-win64.zip
#
# The Windows layout is always created; the .exe files are copied only if a
# Windows cross build exists (a warning is printed otherwise).
# ---------------------------------------------------------------------------
set -euo pipefail

cd "$(dirname "$0")/.."

VERSION="$(tr -d ' \t\r\n' < VERSION 2>/dev/null || true)"
if [ -z "${VERSION}" ]; then
    VERSION="3.0.0"
    echo "WARNING: VERSION file missing or empty, falling back to ${VERSION}" >&2
fi

DIST_DIR="dist"
LINUX_NAME="nexus-android-emulator-${VERSION}-linux"
WIN_NAME="nexus-android-emulator-${VERSION}-win64"
LINUX_DIR="${DIST_DIR}/${LINUX_NAME}"
WIN_DIR="${DIST_DIR}/${WIN_NAME}"

echo "==> Nexus Android Emulator ${VERSION} - creating portable dist"

# ---------------------------------------------------------------- #
# 1. Build Linux binaries (always)                                 #
# ---------------------------------------------------------------- #
echo "==> Building Linux binaries"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel

# ---------------------------------------------------------------- #
# 2. Linux layout                                                  #
# ---------------------------------------------------------------- #
echo "==> Preparing ${LINUX_DIR}"
rm -rf "${LINUX_DIR}"
mkdir -p "${LINUX_DIR}/docs"
cp build/nexus build/nexus-gui "${LINUX_DIR}/"
chmod +x "${LINUX_DIR}/nexus" "${LINUX_DIR}/nexus-gui"
if [ -f build/nexus_tests ]; then
    cp build/nexus_tests "${LINUX_DIR}/"
    chmod +x "${LINUX_DIR}/nexus_tests"
fi
cp README.md LICENSE VERSION "${LINUX_DIR}/" 2>/dev/null || \
    cp README.md "${LINUX_DIR}/"
cp docs/*.md "${LINUX_DIR}/docs/"

# ---------------------------------------------------------------- #
# 3. Windows layout                                                #
# ---------------------------------------------------------------- #
echo "==> Preparing ${WIN_DIR}"
rm -rf "${WIN_DIR}"
mkdir -p "${WIN_DIR}/docs"

if [ -f build-windows/nexus.exe ] && [ -f build-windows/NexusAndroid.exe ]; then
    cp build-windows/nexus.exe build-windows/NexusAndroid.exe "${WIN_DIR}/"
else
    if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
        echo "==> Windows binaries not built yet - cross-compiling now (MinGW-w64)"
        ./scripts/build_windows.sh
        if [ -f build-windows/nexus.exe ] && [ -f build-windows/NexusAndroid.exe ]; then
            cp build-windows/nexus.exe build-windows/NexusAndroid.exe "${WIN_DIR}/"
        else
            echo "WARNING: cross build finished but expected .exe files are missing." >&2
            echo "WARNING: ${WIN_DIR} will ship without binaries." >&2
        fi
    else
        echo "WARNING: Windows binaries not built (x86_64-w64-mingw32-gcc not found)." >&2
        echo "WARNING: ${WIN_DIR} will contain docs only." >&2
        echo "WARNING: to include them, run ./scripts/build_windows.sh first" >&2
        echo "WARNING: (sudo apt install mingw-w64), then re-run this script." >&2
    fi
fi

cat > "${WIN_DIR}/Launch-GUI.bat" <<'EOF'
@echo off
rem ================================================================
rem Nexus Android Emulator - GUI launcher v3.3 (hardened)
rem ================================================================
rem NEXUS_PORTABLE=1 keeps all data in this folder instead of
rem %LOCALAPPDATA%. The --gui flag forces GUI mode even if some
rem other argument sneaks in; the exe also defaults to the GUI when
rem launched with no arguments at all (double-click works too).
setlocal
set "NEXUS_PORTABLE=1"
set "HERE=%~dp0"
set "EXE=%HERE%NexusAndroid.exe"

rem --- 0. say hi (so a double-click does not look dead) -----------
title Nexus Android Emulator - Launcher
echo Nexus Android Emulator - Launcher
echo =================================
echo.

rem --- 1. the exe must exist ---------------------------------------
if not exist "%EXE%" (
    echo [LOI] Khong tim thay: %EXE%
    echo [EN ] Missing file   : %EXE%
    echo.
    echo Hay giai nen TOAN BO file zip vao 1 thu muc roi chay lai.
    echo Extract the WHOLE zip to a folder first, then run this again.
    echo.
    pause
    exit /b 1
)

rem --- 2. best-effort unblock (files downloaded from the internet --
rem are tagged "blocked"; SmartScreen can silently kill the exe).
rem Powershell is optional; errors are ignored on purpose.
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "try { Get-ChildItem -LiteralPath $env:HERE -Recurse -File | Unblock-File -ErrorAction SilentlyContinue } catch {}" >nul 2>&1

rem --- 3. launch the GUI (direct, no `start`: we want the exit code
rem and any error message in THIS window) --------------------------
echo Dang mo giao dien... / Opening the GUI...
echo (Cua so nay giu lai de bao loi neu co - no tu dong dong khi ban dong GUI)
echo (This window stays for error reporting - it closes when you close the GUI)
echo.
"%EXE%" --gui
set "RC=%ERRORLEVEL%"

rem --- 4. report ---------------------------------------------------
if not "%RC%"=="0" (
    echo.
    echo [LOI] NexusAndroid.exe thoat voi ma %RC% - Giao dien chua mo duoc.
    echo [EN ] NexusAndroid.exe exited with code %RC% - the GUI did not open.
    echo.
    if exist "%HERE%logs\gui-boot.log" (
        echo Nhat ky khoi dong / boot log:
        echo ------------------------------------------------------------
        type "%HERE%logs\gui-boot.log"
        echo ------------------------------------------------------------
    )
    echo.
    echo Thu cac buoc sau / try these steps:
    echo  1. Chuot phai NexusAndroid.exe ^> Properties ^> tick "Unblock" ^> OK
    echo  2. Them Windows Defender exclusion cho thu muc nay
    echo  3. Chay tu cmd: cd /d "%HERE%" ^& NexusAndroid.exe --gui
    echo  4. Gui file logs\gui-boot.log cho ho tro
    echo.
    pause
    exit /b %RC%
)

rem --- 5. all good: the GUI ran and was closed normally ------------
endlocal
exit /b 0
EOF

cp README.md LICENSE VERSION "${WIN_DIR}/" 2>/dev/null || \
    cp README.md "${WIN_DIR}/"
cp docs/*.md "${WIN_DIR}/docs/"

# ---------------------------------------------------------------- #
# 4. Checksums                                                     #
# ---------------------------------------------------------------- #
echo "==> Writing checksums.sha256"
(
    cd "${LINUX_DIR}"
    find . -type f ! -name checksums.sha256 -print0 | sort -z \
        | xargs -0 sha256sum > checksums.sha256
)
(
    cd "${WIN_DIR}"
    find . -type f ! -name checksums.sha256 -print0 | sort -z \
        | xargs -0 sha256sum > checksums.sha256
)

# ---------------------------------------------------------------- #
# 5. Archives                                                      #
# ---------------------------------------------------------------- #
echo "==> Creating archives"
tar -czf "${DIST_DIR}/${LINUX_NAME}.tar.gz" -C "${DIST_DIR}" "${LINUX_NAME}"

if command -v zip >/dev/null 2>&1; then
    ( cd "${DIST_DIR}" && zip -qr "${WIN_NAME}.zip" "${WIN_NAME}" )
else
    echo "WARNING: 'zip' not found - Windows folder created but .zip skipped" >&2
    echo "WARNING: install 'zip' (e.g. sudo apt install zip) and re-run" >&2
fi

echo "==> Done. Contents of ${DIST_DIR}:"
ls -l "${DIST_DIR}" | grep -E "${LINUX_NAME}|${WIN_NAME}" || true

echo ""
echo "Portable layouts:"
echo "  ${LINUX_DIR}/   -> ${LINUX_NAME}.tar.gz"
echo "  ${WIN_DIR}      -> ${WIN_NAME}.zip"
