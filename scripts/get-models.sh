#!/usr/bin/env bash
# Downloads the server models into a models/ folder next to the server executable (in the source
# tree: <repo>/models):
#
#   models/ocr/       PP-OCRv5 detection + recognition, mobile + server sizes (ONNX, from RapidOCR)
#   models/opus-mt/   Helsinki-NLP opus-mt translation models (ONNX, quantized, from Xenova)
#   models/gguf/      optional GGUF model for --translator llama
#
# Usage: get-models.sh [--dir DIR] [--defaults] [--pairs es-en,fr-en] [--llama]
#   Asks for each language (only English and Spanish default to yes). --defaults takes the
#   defaults without asking; --pairs downloads exactly those translation pairs.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
[[ -f "$HERE/../CMakeLists.txt" ]] && HERE="$HERE/.."
DIR="$HERE/models"
PAIRS=
ASK=1
LLAMA=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --dir) DIR="$2"; shift 2 ;;
        --pairs) PAIRS="$2"; shift 2 ;;
        --llama) LLAMA=1; shift ;;
        --defaults) ASK=0; shift ;;
        *) sed -n '2,13p' "$0"; exit 1 ;;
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

# code, name, OCR recognizer, has <code>-en model, has en-<code> model
LANGUAGES="
es Spanish latin 1 1
fr French latin 1 1
de German latin 1 1
it Italian latin 1 1
pt Portuguese latin 0 0
nl Dutch latin 1 1
sv Swedish latin 1 1
da Danish latin 1 1
no Norwegian latin 0 0
fi Finnish latin 1 1
pl Polish latin 1 0
cs Czech latin 1 1
hu Hungarian latin 1 1
ro Romanian latin 0 1
tr Turkish latin 1 0
id Indonesian latin 1 1
vi Vietnamese latin 1 1
et Estonian latin 1 0
af Afrikaans latin 1 1
ru Russian eslav 1 1
uk Ukrainian eslav 1 1
bg Bulgarian cyrillic 0 0
el Greek el 0 0
ja Japanese ch 1 0
zh Chinese ch 1 1
ko Korean korean 1 0
th Thai th 1 0
hi Hindi devanagari 1 1
ar Arabic arabic 1 1
ta Tamil ta 0 0
te Telugu te 0 0
"

# ask <name> <default y|n>
ask() {
    local answer=
    [[ $ASK == 0 ]] || read -r -p "Download $1? $([[ $2 == y ]] && echo '[Y/n]' || echo '[y/N]') " answer <&3 || true
    [[ ${answer:-$2} == [yY]* ]]
}

RAPIDOCR=${OCR_URL:-https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5}

# rec <script>: the OCR recognizer for one writing system
rec() {
    local sum
    case "$1" in
        arabic) sum=c1192e632d0baa9146ae5b756a0e635e3dc63c1733737ebfd1629e87144e9295 ;;
        ch) sum=5825fc7ebf84ae7a412be049820b4d86d77620f204a041697b0494669b1742c5 ;;
        cyrillic) sum=90f761b4bfcce0c8c561c0cb5c887b0971d3ec01c32164bdf7374a35b0982711 ;;
        devanagari) sum=d6f0a906580e3fa6b324a318718f1f31f268b6ea8ef985f91c2012a37f52c91e ;;
        el) sum=b4368bccd557123c702b7549fee6cd1e94b581337d1c9b65310f109131542b7f ;;
        en) sum=c3461add59bb4323ecba96a492ab75e06dda42467c9e3d0c18db5d1d21924be8 ;;
        eslav) sum=08705d6721849b1347d26187f15a5e362c431963a2a62bfff4feac578c489aab ;;
        korean) sum=cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b ;;
        latin) sum=b20bd37c168a570f583afbc8cd7925603890efbcdc000a59e22c269d160b5f5a ;;
        ta) sum=a42448808b7dea87597336f12438935f40353f1949e8360acd9e06b4da21bfe1 ;;
        te) sum=a3690451b50028a09a3316a1274f7c05728151ea3f8fd392696397a7fefcbd92 ;;
        th) sum=de541dd83161c241ff426f7ecfd602a0ba77d686cf3ab9a6c255ea82fd08006e ;;
    esac
    fetch "$RAPIDOCR/rec/${1}_PP-OCRv5_rec_mobile.onnx" "$DIR/ocr/${1}_PP-OCRv5_rec_mobile.onnx" "$sum"
}

# Choose everything first, then download.
exec 3<&0
SCRIPTS=()
if [[ -n $PAIRS ]]; then
    for pair in ${PAIRS//,/ }; do
        src=${pair%-*}
        [[ $src == en ]] && SCRIPTS+=(en)
        while read -r code _ script _; do
            [[ $code == "$src" ]] && SCRIPTS+=("$script")
        done <<< "$LANGUAGES"
    done
else
    ENGLISH=0
    if ask English y; then ENGLISH=1; SCRIPTS+=(en); fi
    while read -r code name script to_en from_en; do
        [[ -n $code ]] || continue
        default=n
        [[ $code == es ]] && default=y
        note=
        [[ $to_en$from_en == 00 ]] && note=" (reading only, translates online)"
        ask "$name$note" $default || continue
        SCRIPTS+=("$script")
        [[ $to_en == 1 ]] && PAIRS+=" $code-en"
        [[ $from_en == 1 && $ENGLISH == 1 ]] && PAIRS+=" en-$code"
    done <<< "$LANGUAGES"
fi

echo "OCR (PP-OCRv5) -> $DIR/ocr"
fetch "$RAPIDOCR/det/ch_PP-OCRv5_det_mobile.onnx" "$DIR/ocr/ch_PP-OCRv5_det_mobile.onnx" \
    4d97c44a20d30a81aad087d6a396b08f786c4635742afc391f6621f5c6ae78ae
# Larger server models: fallback recognizer for unsure lines, optional detector
fetch "$RAPIDOCR/rec/ch_PP-OCRv5_rec_server.onnx" "$DIR/ocr/ch_PP-OCRv5_rec_server.onnx" \
    e09385400eaaaef34ceff54aeb7c4f0f1fe014c27fa8b9905d4709b65746562a
fetch "$RAPIDOCR/det/ch_PP-OCRv5_det_server.onnx" "$DIR/ocr/ch_PP-OCRv5_det_server.onnx" \
    0f8846b1d4bba223a2a2f9d9b44022fbc22cc019051a602b41a7fda9667e4cad
for script in ${SCRIPTS[@]+"${SCRIPTS[@]}"}; do
    rec "$script"
done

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
