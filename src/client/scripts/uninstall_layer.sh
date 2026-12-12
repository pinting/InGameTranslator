#!/usr/bin/env bash
# Removes the Vulkan layer installed by install_layer.sh.
set -euo pipefail

rm -f "$HOME/.local/share/vulkan/implicit_layer.d/igt_layer.json" \
      "$HOME/.local/lib/ingame-translator/libigt_layer.so"
rmdir "$HOME/.local/lib/ingame-translator" 2>/dev/null || true
echo "Uninstalled VK_LAYER_INGAME_TRANSLATOR."
