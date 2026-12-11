# InGameTranslator

<a href="https://www.youtube.com/watch?v=tOIljr3YTzo">
<img src="screenshot_imgui.png" width="600" />
</a>

Watch a [recording](https://www.youtube.com/watch?v=tOIljr3YTzo) about the original experiment!

Built using the following projects:
- <a href="https://github.com/ocornut/imgui">ocornut/imgui</a> (Dear ImGui live translation feed rendered inside a Vulkan / DXVK / VKD3D-Proton layer)
- <a href="https://github.com/RapidAI/RapidOCR">RapidAI/RapidOCR</a> (PP-OCRv5 ONNX Runtime, CUDA or 0-VRAM CPU)
- <a href="https://github.com/ggml-org/llama.cpp">ggml-org/llama.cpp</a> via <a href="https://github.com/abetlen/llama-cpp-python">llama-cpp-python</a> (`HY-MT1.5-1.8B-Q4_K_M`, ~1.7 GiB total VRAM with OCR)
- <a href="https://github.com/OpenNMT/CTranslate2">OpenNMT/CTranslate2</a> & <a href="https://github.com/nidhaloff/deep-translator">nidhaloff/deep-translator</a> (fast CPU / online translation alternatives)
- <a href="https://github.com/techiew/DirectXHook">techiew/DirectXHook</a> (legacy Windows DX11/DX12 hook)

## How to

### Server

Requires Python `3.11+` and [`uv`](https://docs.astral.sh/uv/) (with an up-to-date NVIDIA driver for CUDA acceleration, or `--cpu` for 0-VRAM CPU mode). Start the server with a single command — dependencies sync and models prefetch automatically into the gitignored `models/` folder:

```bash
# Linux
./run_server.sh

# Windows
run_server.bat
```

_(optional)_ Build self-contained NVIDIA CUDA 13.5 server bundles (standalone Python, CUDA/cuDNN, `llama-server`, prefetched `models/`, and Vulkan layer) for both Linux and Windows into `dist/`:

```bash
uv run python scripts/build_server.py --targets linux,windows
```

### Vulkan / DXVK / VKD3D-Proton Layer (Linux & Windows)

Build and install the implicit Vulkan layer (covers native Vulkan, DX8–DX11 via DXVK, and DX12 via VKD3D-Proton / Steam Proton — see [VulkanLayer/README.md](VulkanLayer/README.md) for Windows builds and all options):

```bash
cd VulkanLayer && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build && ./scripts/install_layer.sh
ENABLE_INGAME_TRANSLATOR=1 ./your_game
```

_(legacy)_ Prebuilt Windows DX11/DX12 `font.spritefont` and `d3d11.dll` remain in `DirectXHook/build/`.

### Controls

By default, new on-screen text is automatically detected and printed with its translation in the compact Dear ImGui feed window (typically ~200–300 ms on GPU, skipping static frames).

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
