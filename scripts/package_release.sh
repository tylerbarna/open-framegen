#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="$(sed -n 's/^project(open_framegen VERSION \([0-9.]*\).*/\1/p' "${REPO_ROOT}/CMakeLists.txt" | head -n 1)"
if [[ -z "$VERSION" ]]; then
    echo "Could not determine project version from CMakeLists.txt" >&2
    exit 1
fi

resolve_win_dir() {
    local var_name="$1"
    local val
    val="$(cd /mnt/c/Windows && /mnt/c/Windows/System32/cmd.exe /q /c "echo %${var_name}%" < /dev/null 2>/dev/null | tr -d '\r\n')"
    if [[ -n "$val" && "$val" != "%${var_name}%" ]]; then
        wslpath -u "$val"
    fi
}

echo "Building and testing OpenFrameGen v${VERSION}..."
bash "${REPO_ROOT}/scripts/build_and_test.sh"

TEMP_DIR="$(resolve_win_dir TEMP)"
BUILD_DIR="${TEMP_DIR}/open-framegen-build"
DIST_DIR="${REPO_ROOT}/dist"
PKG_NAME="open-framegen-v${VERSION}-win64"
STAGE_DIR="${DIST_DIR}/stage"
ZIP_PATH="${DIST_DIR}/${PKG_NAME}.zip"
SHA_PATH="${DIST_DIR}/${PKG_NAME}-SHA256.txt"

rm -rf "$STAGE_DIR"
mkdir -p "${STAGE_DIR}/shaders/neural" "${DIST_DIR}"

cp -f "${BUILD_DIR}/OpenFrameGen.exe" "${STAGE_DIR}/OpenFrameGen.exe"
cp -f "${BUILD_DIR}/open-framegen.exe" "${STAGE_DIR}/open-framegen.exe"
cp -f "${BUILD_DIR}/ofg-bench.exe" "${STAGE_DIR}/ofg-bench.exe"
cp -f "${BUILD_DIR}/shaders/"*.cso "${STAGE_DIR}/shaders/"
cp -f "${BUILD_DIR}/shaders/"*.hlsl "${STAGE_DIR}/shaders/"
cp -f "${BUILD_DIR}/shaders/"*.hlsli "${STAGE_DIR}/shaders/"
cp -f "${BUILD_DIR}/shaders/neural/"*.cso "${STAGE_DIR}/shaders/neural/"
if [[ -d "${REPO_ROOT}/profiles/community" ]]; then
    mkdir -p "${STAGE_DIR}/profiles/community"
    cp -f "${REPO_ROOT}/profiles/community/"*.json "${STAGE_DIR}/profiles/community/"
fi
if [[ -d "${REPO_ROOT}/docs" ]]; then
    mkdir -p "${STAGE_DIR}/docs"
    cp -f "${REPO_ROOT}/docs/"*.md "${STAGE_DIR}/docs/"
fi
cp -f "${REPO_ROOT}/README.md" "${STAGE_DIR}/README.md"
cp -f "${REPO_ROOT}/LICENSE" "${STAGE_DIR}/LICENSE"
if [[ -f "${REPO_ROOT}/CHANGELOG.md" ]]; then
    cp -f "${REPO_ROOT}/CHANGELOG.md" "${STAGE_DIR}/CHANGELOG.md"
fi
cp -f "${REPO_ROOT}/packaging/Install.ps1" "${STAGE_DIR}/Install.ps1"
cp -f "${REPO_ROOT}/packaging/Uninstall.ps1" "${STAGE_DIR}/Uninstall.ps1"

rm -f "$ZIP_PATH" "$SHA_PATH"
(
    cd "${STAGE_DIR}"
    zip -r -9 "${ZIP_PATH}" .
)

# Optional Inno Setup installer if iscc.exe is available on PATH or default location
ISCC_PATH=""
for candidate in \
    "/mnt/c/Program Files (x86)/Inno Setup 6/ISCC.exe" \
    "/mnt/c/Program Files/Inno Setup 6/ISCC.exe"; do
    if [[ -f "$candidate" ]]; then
        ISCC_PATH="$candidate"
        break
    fi
done
if [[ -n "$ISCC_PATH" ]]; then
    WIN_ISS="$(wslpath -w "${REPO_ROOT}/packaging/OpenFrameGen.iss")"
    WIN_STAGE="$(wslpath -w "${STAGE_DIR}")"
    WIN_DIST="$(wslpath -w "${DIST_DIR}")"
    (cd /mnt/c/Windows && "$ISCC_PATH" "/DMyAppVersion=${VERSION}" "/DStageDir=${WIN_STAGE}" "/DOutputDir=${WIN_DIST}" "$WIN_ISS" < /dev/null)
fi

(
    cd "${DIST_DIR}"
    sha256sum "${PKG_NAME}.zip" > "${SHA_PATH}"
    if [[ -f "OpenFrameGen-v${VERSION}-win64-Setup.exe" ]]; then
        sha256sum "OpenFrameGen-v${VERSION}-win64-Setup.exe" >> "${SHA_PATH}"
    fi
)

rm -rf "$STAGE_DIR"

echo "Release package created:"
ls -lh "${DIST_DIR}/${PKG_NAME}"* "${DIST_DIR}/OpenFrameGen-v${VERSION}-win64-Setup.exe" 2>/dev/null || true
cat "${SHA_PATH}"
