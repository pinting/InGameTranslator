#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT_DIR"

export IGT_MODELS_DIR="${IGT_MODELS_DIR:-$ROOT_DIR/models}"

# Ensure dependencies are synced (fast no-op once installed)
if [[ ! -d "$ROOT_DIR/.venv" ]]; then
    uv sync
fi

# Prefetch default GGUF + RapidOCR models into gitignored models/ if not present yet
if [[ ! -f "$IGT_MODELS_DIR/gguf/HY-MT1.5-1.8B-Q4_K_M.gguf" ]] || [[ ! -d "$IGT_MODELS_DIR/rapidocr" ]]; then
    uv run igt-prefetch --models-dir "$IGT_MODELS_DIR"
fi

exec uv run igt-server --models-dir "$IGT_MODELS_DIR" "$@"
