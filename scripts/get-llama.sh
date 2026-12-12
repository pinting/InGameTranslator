#!/usr/bin/env bash
# Downloads llama.cpp and its translation model for "translator = llama" (igt-server.ini).
# Usage: get-llama.sh [cuda|cpu]     Default: cuda if an NVIDIA driver is installed.
set -euo pipefail
cd "$(dirname "$0")"

BUILD=b13171
MODEL=HY-MT1.5-1.8B-Q4_K_M.gguf
LLAMA_URL="${LLAMA_URL:-https://github.com/ggml-org/llama.cpp/releases/download/$BUILD}"
MODEL_URL="${MODEL_URL:-https://huggingface.co/tencent/HY-MT1.5-1.8B-GGUF/resolve/main}"

MODE="${1:-$(command -v nvidia-smi >/dev/null && echo cuda || echo cpu)}"
case "$MODE" in
    cpu) FILES=(llama-$BUILD-bin-ubuntu-x64.tar.gz) ;;
    cuda) FILES=(llama-$BUILD-bin-ubuntu-cuda-12.8-x64.tar.gz cudart-llama-$BUILD-bin-ubuntu-cuda-12.8-x64.tar.gz) ;;
    *) echo "usage: get-llama.sh [cuda|cpu]" >&2; exit 1 ;;
esac

echo "Downloading llama.cpp $BUILD ($MODE)"
rm -rf llama.new && mkdir llama.new
for f in "${FILES[@]}"; do
    curl -fL --retry 3 -o llama.new/download.tar.gz "$LLAMA_URL/$f"
    # The archives wrap everything in one folder.
    tar -xzf llama.new/download.tar.gz -C llama.new --strip-components=1
    rm llama.new/download.tar.gz
done
rm -rf llama && mv llama.new llama

if [[ ! -s models/gguf/$MODEL ]]; then
    echo "Downloading $MODEL (1.1 GB)"
    mkdir -p models/gguf
    curl -fL --retry 3 -o "models/gguf/$MODEL.part" "$MODEL_URL/$MODEL"
    mv "models/gguf/$MODEL.part" "models/gguf/$MODEL"
fi
echo 'Done. Set "translator = llama" in igt-server.ini.'
