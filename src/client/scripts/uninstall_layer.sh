#!/usr/bin/env bash
set -euo pipefail

rm -f "${HOME}/.local/share/vulkan/implicit_layer.d/VkLayer_ingame_translator.json"
rm -f "${HOME}/.local/lib/ingame-translator/libVkLayer_ingame_translator.so"
rmdir "${HOME}/.local/lib/ingame-translator" 2>/dev/null || true
echo "Uninstalled VK_LAYER_INGAME_TRANSLATOR from ~/.local"
