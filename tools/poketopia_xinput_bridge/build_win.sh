#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
WIN_TEMP="$(/mnt/c/Windows/System32/cmd.exe /c echo %TEMP% 2>/dev/null | tr -d "\r\n")"
WIN_TMP_DIR="${WIN_TEMP}\\poketopia_xinput_bridge_build"
WSL_TMP_DIR="$(wslpath -u "$WIN_TMP_DIR")"
mkdir -p "$WSL_TMP_DIR"
trap "rm -rf \"$WSL_TMP_DIR\"" EXIT
cp -f "$SCRIPT_DIR/poketopia_xinput_bridge.c" "$WSL_TMP_DIR/poketopia_xinput_bridge.c"
cat << "BAT" > "$WSL_TMP_DIR/do_build.bat"
@echo off
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W4 /MT poketopia_xinput_bridge.c /Fe:poketopia_xinput_bridge.exe
exit /b %ERRORLEVEL%
BAT
/mnt/c/Windows/System32/cmd.exe /c "$WIN_TMP_DIR\\do_build.bat"
mkdir -p "$REPO_ROOT/build"
cp -f "$WSL_TMP_DIR/poketopia_xinput_bridge.exe" "$REPO_ROOT/build/poketopia_xinput_bridge.exe"
chmod +x "$REPO_ROOT/build/poketopia_xinput_bridge.exe"
cmp -s "$WSL_TMP_DIR/poketopia_xinput_bridge.exe" "$REPO_ROOT/build/poketopia_xinput_bridge.exe"

# Also mirror to user-local shared libexec so linked worktrees and standalone builds find it automatically
SHARED_DIR="${POKE_XINPUT_BRIDGE_INSTALL_DIR:-$HOME/.local/libexec}"
mkdir -p "$SHARED_DIR"
cp -f "$WSL_TMP_DIR/poketopia_xinput_bridge.exe" "$SHARED_DIR/poketopia_xinput_bridge.exe"
chmod +x "$SHARED_DIR/poketopia_xinput_bridge.exe"
cmp -s "$WSL_TMP_DIR/poketopia_xinput_bridge.exe" "$SHARED_DIR/poketopia_xinput_bridge.exe"

file "$REPO_ROOT/build/poketopia_xinput_bridge.exe" "$SHARED_DIR/poketopia_xinput_bridge.exe"
