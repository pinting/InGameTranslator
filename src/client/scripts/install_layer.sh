#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
if [[ -n "${1:-}" ]]; then
    BUILD_DIR="$1"
elif [[ -f "${SCRIPT_DIR}/libVkLayer_ingame_translator.so" ]]; then
    BUILD_DIR="${SCRIPT_DIR}"
else
    BUILD_DIR="${LAYER_ROOT}/build"
fi

SO_PATH="${BUILD_DIR}/libVkLayer_ingame_translator.so"
if [[ ! -f "${SO_PATH}" ]]; then
    echo "Error: ${SO_PATH} not found. Build client first with 'make'." >&2
    exit 1
fi

INSTALL_LIB_DIR="${HOME}/.local/lib/ingame-translator"
INSTALL_MANIFEST_DIR="${HOME}/.local/share/vulkan/implicit_layer.d"
mkdir -p "${INSTALL_LIB_DIR}" "${INSTALL_MANIFEST_DIR}"

cp -f "${SO_PATH}" "${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so"

TEMPLATE_IN="${LAYER_ROOT}/manifests/VkLayer_ingame_translator.json.in"
if [[ -f "${TEMPLATE_IN}" ]]; then
    sed "s|@IGT_LAYER_LIBRARY_PATH@|${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so|g" \
        "${TEMPLATE_IN}" \
        > "${INSTALL_MANIFEST_DIR}/VkLayer_ingame_translator.json"
elif [[ -f "${BUILD_DIR}/VkLayer_ingame_translator.json" ]]; then
    sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so\"|g" \
        "${BUILD_DIR}/VkLayer_ingame_translator.json" \
        > "${INSTALL_MANIFEST_DIR}/VkLayer_ingame_translator.json"
else
    echo "Error: VkLayer_ingame_translator.json manifest template not found." >&2
    exit 1
fi

echo "Installed Vulkan layer:"
echo "  Library:  ${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so"
echo "  Manifest: ${INSTALL_MANIFEST_DIR}/VkLayer_ingame_translator.json"
echo ""
echo "Usage:"
echo "  ENABLE_INGAME_TRANSLATOR=1 <your-vulkan-or-dxvk-or-proton-game>"
echo "  Steam launch option: ENABLE_INGAME_TRANSLATOR=1 %command%"
