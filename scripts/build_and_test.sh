#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WIN_SRC="$(wslpath -w "$REPO_ROOT")"

# Locate Visual Studio 2022 or 2019 vcvars64.bat via vswhere.exe or standard install paths
VCVARS=""
VSWHERE="/mnt/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
if [[ -f "$VSWHERE" ]]; then
    VS_PATH="$("$VSWHERE" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>/dev/null | tr -d '\r\n')"
    if [[ -n "$VS_PATH" ]]; then
        CAND="$(wslpath -u "$VS_PATH")/VC/Auxiliary/Build/vcvars64.bat"
        if [[ -f "$CAND" ]]; then
            VCVARS="$(wslpath -w "$CAND")"
        fi
    fi
fi

if [[ -z "$VCVARS" ]]; then
    for cand in \
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" \
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" \
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" \
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" \
        "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat" \
        "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat"; do
        if [[ -f "$(wslpath -u "$cand")" ]]; then
            VCVARS="$cand"
            break
        fi
    done
fi

if [[ -z "$VCVARS" ]]; then
    echo "Could not locate Visual Studio vcvars64.bat (VS 2019/2022 C++ Build Tools)." >&2
    exit 1
fi

cd /mnt/c/Windows
/mnt/c/Windows/System32/cmd.exe /q <<EOF
@echo off
pushd "${WIN_SRC}" || exit /b 1
call "${VCVARS}" >nul || exit /b 1
set BUILD_DIR=%TEMP%\open-framegen-build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -S . -B "%BUILD_DIR%" || exit /b 1
cmake --build "%BUILD_DIR%" -- -j 4 || exit /b 1
ctest --test-dir "%BUILD_DIR%" --output-on-failure || exit /b 1
popd
EOF
