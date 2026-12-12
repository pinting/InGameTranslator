#!/usr/bin/env bash
# Downloads the ONNX Runtime shared library the server loads at runtime.
# Usage: fetch_onnxruntime.sh <linux|windows> <dest-dir>
set -euo pipefail

VERSION=1.32.0
OS="${1:?usage: $0 <linux|windows> <dest-dir>}"
DEST="${2:?usage: $0 <linux|windows> <dest-dir>}"
URL=https://github.com/microsoft/onnxruntime/releases/download/v$VERSION

case "$OS" in
    linux)   PKG=onnxruntime-linux-x64-$VERSION; ARCHIVE=$PKG.tgz; LIBS=(libonnxruntime.so.$VERSION) ;;
    windows) PKG=onnxruntime-win-x64-$VERSION; ARCHIVE=$PKG.zip; LIBS=(onnxruntime.dll onnxruntime_providers_shared.dll) ;;
    *) echo "unknown OS '$OS'" >&2; exit 1 ;;
esac

mkdir -p "$DEST"
STAMP="$DEST/.onnxruntime-$OS-$VERSION"
[[ -f "$STAMP" ]] && exit 0

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
echo "Downloading ONNX Runtime $VERSION ($OS)"
curl -fsSL --retry 3 -o "$TMP/$ARCHIVE" "$URL/$ARCHIVE"
if [[ "$ARCHIVE" == *.zip ]]; then
    (cd "$TMP" && python3 -I -m zipfile -e "$ARCHIVE" .)
else
    tar -xzf "$TMP/$ARCHIVE" -C "$TMP"
fi
for lib in "${LIBS[@]}"; do
    cp "$TMP/$PKG/lib/$lib" "$DEST/"
done
# The server opens the unversioned name.
[[ "$OS" == linux ]] && mv "$DEST/libonnxruntime.so.$VERSION" "$DEST/libonnxruntime.so"
touch "$STAMP"
