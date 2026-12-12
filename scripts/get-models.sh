#!/usr/bin/env bash
# Downloads the server models into a models/ folder next to the server executable (in the source
# tree: <repo>/models):
#
#   models/ocr/       PP-OCRv5 detection + recognition, mobile + server sizes (ONNX, from RapidOCR)
#   models/opus-mt/   Helsinki-NLP opus-mt translation models (ONNX, quantized, from Xenova)
#   models/gguf/      optional GGUF model for --translator llama
#
# Usage: get-models.sh [--dir DIR] [--pairs es-en,en-es] [--llama]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
[[ -f "$HERE/../CMakeLists.txt" ]] && HERE="$HERE/.."
DIR="$HERE/models"
PAIRS=es-en,en-es
LLAMA=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --dir) DIR="$2"; shift 2 ;;
        --pairs) PAIRS="$2"; shift 2 ;;
        --llama) LLAMA=1; shift ;;
        *) sed -n '2,10p' "$0"; exit 1 ;;
    esac
done

# fetch <url> <dest> [sha256]
fetch() {
    local url="$1" dest="$2" sum="${3:-}"
    if [[ -s "$dest" ]] && { [[ -z "$sum" ]] || echo "$sum  $dest" | sha256sum -c --quiet - 2>/dev/null; }; then
        return
    fi
    echo "  $(basename "$dest")"
    mkdir -p "$(dirname "$dest")"
    curl -fsSL --retry 3 -o "$dest.part" "$url"
    [[ -z "$sum" ]] || echo "$sum  $dest.part" | sha256sum -c --quiet -
    mv "$dest.part" "$dest"
}

echo "OCR (PP-OCRv5) -> $DIR/ocr"
RAPIDOCR=${OCR_URL:-https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5}
fetch "$RAPIDOCR/det/ch_PP-OCRv5_det_mobile.onnx" "$DIR/ocr/ch_PP-OCRv5_det_mobile.onnx" \
    4d97c44a20d30a81aad087d6a396b08f786c4635742afc391f6621f5c6ae78ae
fetch "$RAPIDOCR/rec/latin_PP-OCRv5_rec_mobile.onnx" "$DIR/ocr/latin_PP-OCRv5_rec_mobile.onnx" \
    b20bd37c168a570f583afbc8cd7925603890efbcdc000a59e22c269d160b5f5a
fetch "$RAPIDOCR/rec/en_PP-OCRv5_rec_mobile.onnx" "$DIR/ocr/en_PP-OCRv5_rec_mobile.onnx" \
    c3461add59bb4323ecba96a492ab75e06dda42467c9e3d0c18db5d1d21924be8
# Larger server models: fallback recognizer for unsure lines, optional detector
fetch "$RAPIDOCR/rec/ch_PP-OCRv5_rec_server.onnx" "$DIR/ocr/ch_PP-OCRv5_rec_server.onnx" \
    e09385400eaaaef34ceff54aeb7c4f0f1fe014c27fa8b9905d4709b65746562a
fetch "$RAPIDOCR/det/ch_PP-OCRv5_det_server.onnx" "$DIR/ocr/ch_PP-OCRv5_det_server.onnx" \
    0f8846b1d4bba223a2a2f9d9b44022fbc22cc019051a602b41a7fda9667e4cad

for pair in ${PAIRS//,/ }; do
    echo "Translation (opus-mt-$pair) -> $DIR/opus-mt/$pair"
    HF="${HF_URL:-https://huggingface.co/Xenova}/opus-mt-$pair/resolve/main"
    fetch "$HF/onnx/encoder_model_quantized.onnx" "$DIR/opus-mt/$pair/encoder.onnx"
    fetch "$HF/onnx/decoder_model_quantized.onnx" "$DIR/opus-mt/$pair/decoder.onnx"
    fetch "$HF/onnx/decoder_with_past_model_quantized.onnx" "$DIR/opus-mt/$pair/decoder_with_past.onnx"
    for f in tokenizer.json config.json generation_config.json; do
        fetch "$HF/$f" "$DIR/opus-mt/$pair/$f"
    done
done

if [[ $LLAMA == 1 ]]; then
    echo "LLM (HY-MT1.5-1.8B GGUF) -> $DIR/gguf"
    fetch https://huggingface.co/tencent/HY-MT1.5-1.8B-GGUF/resolve/main/HY-MT1.5-1.8B-Q4_K_M.gguf \
        "$DIR/gguf/HY-MT1.5-1.8B-Q4_K_M.gguf"
fi
echo "Models ready in $DIR"
