#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="$(sed -n 's/^project(open_framegen VERSION \([0-9.]*\).*/\1/p' "${REPO_ROOT}/CMakeLists.txt" | head -n 1)"
if [[ -z "$VERSION" ]]; then
    echo "Could not determine project version from CMakeLists.txt" >&2
    exit 1
fi

BUILD_DIR="${REPO_ROOT}/build-linux"
OUT_DIR="${REPO_ROOT}/dist"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)
            BUILD_DIR="$2"
            shift 2
            ;;
        --out-dir)
            OUT_DIR="$2"
            shift 2
            ;;
        *)
            echo "Unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

ARCH="$(uname -m)"
if [[ "$ARCH" == "arm64" ]]; then
    ARCH="aarch64"
fi

if [[ ! -x "${BUILD_DIR}/open-framegen" || ! -x "${BUILD_DIR}/OpenFrameGen" || ! -x "${BUILD_DIR}/ofg-bench" ]]; then
    echo "Configuring and building OpenFrameGen v${VERSION} for Linux (${ARCH})..."
    GEN_ARGS=()
    if command -v ninja >/dev/null 2>&1; then
        GEN_ARGS=(-G Ninja)
    fi
    cmake "${GEN_ARGS[@]}" -DCMAKE_BUILD_TYPE=Release -DOFG_EMBED_BUILD_SHADER_PATH=OFF -S "${REPO_ROOT}" -B "${BUILD_DIR}"
    cmake --build "${BUILD_DIR}" -j "$(nproc 2>/dev/null || echo 4)"
fi

PKG_NAME="open-framegen-v${VERSION}-linux-${ARCH}"
STAGE_DIR="${OUT_DIR}/stage-${PKG_NAME}"
TAR_PATH="${OUT_DIR}/${PKG_NAME}.tar.gz"
SHA_PATH="${OUT_DIR}/${PKG_NAME}-SHA256.txt"

rm -rf "${STAGE_DIR}"
mkdir -p "${STAGE_DIR}/shaders/vulkan" "${OUT_DIR}"

cp -f "${BUILD_DIR}/OpenFrameGen" "${STAGE_DIR}/OpenFrameGen"
cp -f "${BUILD_DIR}/open-framegen" "${STAGE_DIR}/open-framegen"
cp -f "${BUILD_DIR}/ofg-bench" "${STAGE_DIR}/ofg-bench"
chmod +x "${STAGE_DIR}/OpenFrameGen" "${STAGE_DIR}/open-framegen" "${STAGE_DIR}/ofg-bench"

cp -f "${BUILD_DIR}/shaders/vulkan/"*.spv "${STAGE_DIR}/shaders/vulkan/"
cp -f "${REPO_ROOT}/shaders/vulkan/"*.comp "${STAGE_DIR}/shaders/vulkan/"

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

rm -f "${TAR_PATH}" "${SHA_PATH}"
tar -C "${STAGE_DIR}" -czf "${TAR_PATH}" .

(
    cd "${OUT_DIR}"
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "${PKG_NAME}.tar.gz" > "${SHA_PATH}"
    else
        shasum -a 256 "${PKG_NAME}.tar.gz" > "${SHA_PATH}"
    fi
)

rm -rf "${STAGE_DIR}"

echo "Linux release package created:"
ls -lh "${TAR_PATH}" "${SHA_PATH}"
cat "${SHA_PATH}"
