#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WIN_SRC="$(wslpath -w "$REPO_ROOT")"

cd /mnt/c/Windows
/mnt/c/Windows/System32/cmd.exe /q <<EOF
@echo off
pushd "${WIN_SRC}" || exit /b 1
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set BUILD_DIR=%TEMP%\open-framegen-build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B "%BUILD_DIR%" || exit /b 1
cmake --build "%BUILD_DIR%" -- -j 4 || exit /b 1
ctest --test-dir "%BUILD_DIR%" --output-on-failure || exit /b 1
popd
EOF
