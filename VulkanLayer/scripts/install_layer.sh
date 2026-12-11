#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LAYER_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${1:-${LAYER_ROOT}/build}"

SO_PATH="${BUILD_DIR}/libVkLayer_ingame_translator.so"
if [[ ! -f "${SO_PATH}" ]]; then
    echo "Error: ${SO_PATH} not found. Build VulkanLayer first with CMake." >&2
    exit 1
fi

INSTALL_LIB_DIR="${HOME}/.local/lib/ingame-translator"
INSTALL_MANIFEST_DIR="${HOME}/.local/share/vulkan/implicit_layer.d"
mkdir -p "${INSTALL_LIB_DIR}" "${INSTALL_MANIFEST_DIR}"

cp -f "${SO_PATH}" "${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so"

sed "s|@IGT_LAYER_LIBRARY_PATH@|${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so|g" \
    "${LAYER_ROOT}/manifests/VkLayer_ingame_translator.json.in" \
    > "${INSTALL_MANIFEST_DIR}/VkLayer_ingame_translator.json"

echo "Installed Vulkan layer:"
echo "  Library:  ${INSTALL_LIB_DIR}/libVkLayer_ingame_translator.so"
echo "  Manifest: ${INSTALL_MANIFEST_DIR}/VkLayer_ingame_translator.json"
echo ""
echo "Usage:"
echo "  ENABLE_INGAME_TRANSLATOR=1 <your-vulkan-or-dxvk-or-proton-game>"
echo "  Steam launch option: ENABLE_INGAME_TRANSLATOR=1 %command%"
