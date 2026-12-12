#!/usr/bin/env bash
# Installs the Vulkan layer for the current user (~/.local). Run it from the release folder, or
# pass the folder that holds libigt_layer.so + igt_layer.json.
# Afterwards: ENABLE_INGAME_TRANSLATOR=1 <game>   (Steam: ENABLE_INGAME_TRANSLATOR=1 %command%)
set -euo pipefail

SRC="${1:-$(cd "$(dirname "$0")" && pwd)}"
LIB_DIR="$HOME/.local/lib/ingame-translator"
MANIFEST_DIR="$HOME/.local/share/vulkan/implicit_layer.d"

for f in libigt_layer.so igt_layer.json; do
    [[ -f "$SRC/$f" ]] || { echo "error: $SRC/$f not found" >&2; exit 1; }
done
mkdir -p "$LIB_DIR" "$MANIFEST_DIR"
cp -f "$SRC/libigt_layer.so" "$LIB_DIR/"
# Keep the user's edits on reinstall.
[[ -f "$LIB_DIR/igt_overlay.ini" || ! -f "$SRC/igt_overlay.ini" ]] || cp "$SRC/igt_overlay.ini" "$LIB_DIR/"
sed "s|\"library_path\": \"[^\"]*\"|\"library_path\": \"$LIB_DIR/libigt_layer.so\"|" \
    "$SRC/igt_layer.json" > "$MANIFEST_DIR/igt_layer.json"
echo "Installed VK_LAYER_INGAME_TRANSLATOR. Enable it per game with ENABLE_INGAME_TRANSLATOR=1."
