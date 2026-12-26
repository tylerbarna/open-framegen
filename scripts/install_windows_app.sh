#!/usr/bin/env bash
set -euo pipefail

resolve_win_dir() {
    local var_name="$1"
    local val
    val="$(cd /mnt/c/Windows && /mnt/c/Windows/System32/cmd.exe /q /c "echo %${var_name}%" < /dev/null 2>/dev/null | tr -d '\r\n')"
    if [[ -n "$val" && "$val" != "%${var_name}%" ]]; then
        wslpath -u "$val"
    fi
}

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TEMP_DIR="$(resolve_win_dir TEMP)"
LOCALAPPDATA_DIR="$(resolve_win_dir LOCALAPPDATA)"
APPDATA_DIR="$(resolve_win_dir APPDATA)"

BUILD_DIR="${TEMP_DIR}/open-framegen-build"
INSTALL_DIR="${LOCALAPPDATA_DIR}/Programs/OpenFrameGen"
START_MENU_DIR="${APPDATA_DIR}/Microsoft/Windows/Start Menu/Programs"
LNK_PATH="${START_MENU_DIR}/OpenFrameGen.lnk"

if [[ ! -f "${BUILD_DIR}/OpenFrameGen.exe" ]]; then
    echo "Missing ${BUILD_DIR}/OpenFrameGen.exe. Run scripts/build_and_test.sh first." >&2
    exit 1
fi

mkdir -p "${INSTALL_DIR}/shaders/neural"
cp -f "${BUILD_DIR}/OpenFrameGen.exe" "${INSTALL_DIR}/OpenFrameGen.exe"
cp -f "${BUILD_DIR}/open-framegen.exe" "${INSTALL_DIR}/open-framegen.exe"
if [[ -f "${BUILD_DIR}/ofg-bench.exe" ]]; then
    cp -f "${BUILD_DIR}/ofg-bench.exe" "${INSTALL_DIR}/ofg-bench.exe"
fi
cp -f "${BUILD_DIR}/shaders/"*.cso "${INSTALL_DIR}/shaders/"
cp -f "${BUILD_DIR}/shaders/"*.hlsl "${INSTALL_DIR}/shaders/"
cp -f "${BUILD_DIR}/shaders/"*.hlsli "${INSTALL_DIR}/shaders/"
cp -f "${BUILD_DIR}/shaders/neural/"*.cso "${INSTALL_DIR}/shaders/neural/"
if [[ -d "${BUILD_DIR}/profiles/community" ]]; then
    mkdir -p "${INSTALL_DIR}/profiles/community"
    cp -f "${BUILD_DIR}/profiles/community/"*.json "${INSTALL_DIR}/profiles/community/"
fi
if [[ -d "${REPO_ROOT}/docs" ]]; then
    mkdir -p "${INSTALL_DIR}/docs"
    cp -f "${REPO_ROOT}/docs/"*.md "${INSTALL_DIR}/docs/"
fi
cp -f "${REPO_ROOT}/README.md" "${INSTALL_DIR}/README.md"
cp -f "${REPO_ROOT}/LICENSE" "${INSTALL_DIR}/LICENSE"
if [[ -f "${REPO_ROOT}/CHANGELOG.md" ]]; then
    cp -f "${REPO_ROOT}/CHANGELOG.md" "${INSTALL_DIR}/CHANGELOG.md"
fi

VBS_WSL="/tmp/ofg_create_lnk_$$.vbs"
trap 'rm -f "$VBS_WSL"' EXIT

WIN_EXE="$(wslpath -w "${INSTALL_DIR}/OpenFrameGen.exe")"
WIN_DIR="$(wslpath -w "${INSTALL_DIR}")"
WIN_LNK="$(wslpath -w "${LNK_PATH}")"

cat > "$VBS_WSL" <<EOF
Set shell = CreateObject("WScript.Shell")
Set sc = shell.CreateShortcut("${WIN_LNK}")
sc.TargetPath = "${WIN_EXE}"
sc.WorkingDirectory = "${WIN_DIR}"
sc.IconLocation = "${WIN_EXE},0"
sc.Description = "OpenFrameGen - Zero-injection D3D11 frame generation"
sc.Save
EOF

WIN_VBS="$(wslpath -w "$VBS_WSL")"
(cd /mnt/c/Windows && /mnt/c/Windows/System32/cscript.exe //NoLogo "$WIN_VBS" < /dev/null)

test -f "${INSTALL_DIR}/OpenFrameGen.exe"
test -f "${LNK_PATH}"
echo "Installed OpenFrameGen to ${WIN_DIR}"
echo "Created Start Menu shortcut at ${WIN_LNK}"

timeout 6 "${INSTALL_DIR}/OpenFrameGen.exe" --self-test-gui < /dev/null
echo "Installed OpenFrameGen.exe --self-test-gui passed cleanly."
