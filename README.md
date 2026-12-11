# InGameTranslator

<img src="https://github.com/pinting/InGameTranslator/raw/master/screenshot.png" width="800" />

Built using the following projects:
- <a href="https://github.com/ocornut/imgui">ocornut/imgui</a> (Dear ImGui live translation feed rendered inside a Vulkan / DXVK / VKD3D-Proton layer)
- <a href="https://github.com/RapidAI/RapidOCR">RapidAI/RapidOCR</a> (PP-OCRv5 ONNX Runtime, CUDA or 0-VRAM CPU)
- <a href="https://github.com/ggml-org/llama.cpp">ggml-org/llama.cpp</a> via <a href="https://github.com/abetlen/llama-cpp-python">llama-cpp-python</a> (`HY-MT1.5-1.8B-Q4_K_M`, ~1.7 GiB total VRAM with OCR)
- <a href="https://github.com/OpenNMT/CTranslate2">OpenNMT/CTranslate2</a> & <a href="https://github.com/nidhaloff/deep-translator">nidhaloff/deep-translator</a> (fast CPU / online translation alternatives)

## How to

### Build & Release (Linux + Windows Cross-Build)

All builds run on Linux and cross-compile to Windows (`mingw-w64`), releasing self-contained NVIDIA CUDA 13.5 bundles (standalone Python, CUDA/cuDNN, `llama-server`, prefetched `models/`, `server/`, and `client/`) for both Linux and Windows into `dist/`:

```bash
make
```

### Server (`src/server`)

Requires Python `3.11+` and [`uv`](https://docs.astral.sh/uv/) (with an up-to-date NVIDIA driver for CUDA acceleration, or `--cpu` for 0-VRAM CPU mode). Start the server with a single command — dependencies sync and models prefetch automatically into the gitignored `models/` folder:

```bash
# Linux
./run_server.sh

# Windows (from the dist/ingame-translator-win-x64 release bundle)
run_server.bat
```

### Client (`src/client`, Vulkan / DXVK / VKD3D-Proton Layer)

Build and install the implicit Vulkan layer on Linux (covers native Vulkan, DX8–DX11 via DXVK, and DX12 via VKD3D-Proton / Steam Proton — see [src/client/README.md](src/client/README.md) for cross-building Windows and all options):

```bash
make -C src/client linux install
ENABLE_INGAME_TRANSLATOR=1 ./your_game
```

### Controls

By default, new on-screen text is automatically detected and printed with its translation in the compact Dear ImGui feed window (skipping static frames).

- `G` — pause / resume auto-scan (or scan / clear in classic overlay mode)
- `H` — toggle showing source text alongside translations
- `M` — cycle UI mode (`ImGui Feed` → `Feed+Overlay` → `Overlay`)
- `F8` — toggle mouse interaction on the ImGui window (move, resize, click buttons)
- `F9` — clear feed history and reset deduplication

## Contribution

Feel free to contribute.

## License

All Rights Reserved.

Copyright (c) 2024 Dénes Tornyi.
