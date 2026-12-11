# InGameTranslator

<a href="https://www.youtube.com/watch?v=tOIljr3YTzo">
<img src="https://github.com/pinting/InGameTranslator/raw/master/screenshot.png" width="600" />
</a>

Watch a [recording](https://www.youtube.com/watch?v=tOIljr3YTzo) about the experiment!

Real-time in-game OCR and translation overlay for **Vulkan, DXVK (DX8–DX11), VKD3D-Proton (DX12)**, and legacy Windows DX11/DX12.

Built using:
- <a href="https://github.com/ocornut/imgui">Dear ImGui</a> (compact live translation feed window rendered inside the Vulkan layer)
- <a href="https://github.com/RapidAI/RapidOCR">RapidOCR (PP-OCRv5 ONNX Runtime)</a> (lightning-fast neural OCR, <600 MiB VRAM on CUDA or 0 MiB on CPU)
- <a href="https://github.com/OpenNMT/CTranslate2">CTranslate2</a> + Helsinki-NLP Opus-MT INT8 (ultra-fast local translation at ~20 ms/line, 0 MiB VRAM on CPU)
- <a href="https://github.com/nidhaloff/deep-translator">deep-translator</a> (optional online Google Translate with LRU cache)
- <a href="https://github.com/JaidedAI/EasyOCR">EasyOCR</a> (legacy OCR engine, still supported via `--ocr-engine easyocr`)
- <a href="https://github.com/techiew/DirectXHook">techiew/DirectXHook</a> (legacy Windows DX11/DX12 hook)

## Performance & 6 GB Parallel VRAM Budget (Measured on RTX 3060 12 GB)

Designed to run continuously **in parallel** alongside a game needing 6+ GB VRAM on a 12 GB GPU:

| Stage | Engine / Model | Measured Latency (1080p) | VRAM Used | Parallelism |
| --- | --- | --- | --- | --- |
| **GPU Capture + Diff** | Async `vkCmdCopyImageToBuffer` + 64×36 luma diff | **0 ms present stall** (~0.15 ms diff) | ~8 MiB | Non-blocking `vkGetFenceStatus`; skips static screens |
| **C++ → Python Bridge** | Raw BGR24 HTTP (`X-Image-Format: bgr24`) | **~1.5 ms** (`0.0016 ms` decode) | 0 MiB | Native C++ ORT + CTranslate2 do >97% of compute |
| **OCR (Default GPU)** | **RapidOCR PP-OCRv5 Mobile (ONNX Runtime CUDA)** | **~86–92 ms** (full 1920×1080) | **~566 MiB** (hard-capped, auto CPU fallback) | 25×–40× faster than EasyOCR; fits easily in 6 GB budget |
| **OCR (0-VRAM CPU)** | **RapidOCR PP-OCRv5 Mobile (ONNX Runtime CPU)** | ~294 ms (540p) / ~508 ms (1080p) | **0 MiB** | Runs purely on spare CPU cores |
| **Local Translation** | **CTranslate2 INT8 (`opus-mt-*`, CPU)** | **~19 ms / line** (~72 ms batch of 4) | **0 MiB** | Zero API rate limits, runs in parallel with GPU game |
| **Optional LLM / VLM** | Local Ollama / `llama.cpp` (`Qwen2.5-3B` / `Qwen2.5-VL-3B` Q4) | ~150 ms (LLM) / ~0.5–1.5 s (VLM) | ~2.2–2.6 GiB | Fits under 6 GB budget for contextual RPG dialogue |

**Combined default (`rapidocr:cuda` + `ct2:cpu`)**: **~110 ms total end-to-end**, **~0.57 GiB VRAM** (leaving **>11.4 GiB** on a 12 GB GPU!).

## Quick Start

### 1. Start the Python Backend (`Server/`)

```bash
cd Server
pip install -r requirements.txt
python3 server.py --source-lang es --dest-lang en --preload
```

Key flags:
- `--ocr-engine rapidocr|easyocr|vlm` (default: `rapidocr` PP-OCRv5)
- `--translator auto|local|online|llm` (default: `auto` = local CTranslate2 INT8 with online fallback)
- `--ocr-device auto|cuda|cpu` & `--max-vram-mb 1024` (hard CUDA memory arena cap; auto-falls back to 0-VRAM CPU if GPU memory is exhausted)
- `--cpu` (forces 0 MiB VRAM total across OCR + translation)
- `--llm-url` / `--llm-model` / `--vlm-model` (OpenAI-compatible Ollama or `llama.cpp` server)
- Run `python3 Server/benchmark.py` to measure latency and VRAM on your hardware.

### 2. Build & Enable the Vulkan / DXVK / VKD3D-Proton Layer (`VulkanLayer/`)

```bash
cd VulkanLayer
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./scripts/install_layer.sh
```

Launch any native Vulkan game, DX8–DX11 game (via DXVK), or DX12 game (via VKD3D-Proton / Steam Proton):

```bash
ENABLE_INGAME_TRANSLATOR=1 ./your_game
# Or in Steam Launch Options:
ENABLE_INGAME_TRANSLATOR=1 %command%
```

See [VulkanLayer/README.md](VulkanLayer/README.md) for Windows builds (`VkLayer_ingame_translator.dll`), Wayland shortcuts (`igt-ctl.sh`), and all configuration options.

## Controls (Dear ImGui Live Feed)

- **`G`**: Pause / resume automatic scanning (or scan/clear in classic Overlay mode).
- **`H`**: Toggle showing detected source text alongside translations.
- **`M`**: Cycle GUI mode (`ImGui Feed` → `Feed+Overlay` → `Overlay`).
- **`F8`**: Toggle mouse interaction on the ImGui window (move, resize, click `Auto`/`Scan`/`Src`/`Clear`).
- **`F9`**: Clear translation feed and reset server deduplication.

## Legacy Windows DirectX 11 / 12 Hook (`DirectXHook/`)

Prebuilt `font.spritefont` and `d3d11.dll` remain available in `build/`. To rebuild, run `MSBuild -t:restore,build /p:Configuration=Release /p:RestorePackagesConfig=true` inside `DirectXHook/` and copy `d3d11.dll` next to a DX11/DX12 executable.

## Contribution

Feel free to contribute.

## License

All Rights Reserved.

Copyright (c) 2024 Dénes Tornyi.
