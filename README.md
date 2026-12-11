# InGameTranslator

<a href="https://www.youtube.com/watch?v=tOIljr3YTzo">
<img src="https://github.com/pinting/InGameTranslator/raw/master/screenshot.png" width="600" />
</a>

Watch a [recording](https://www.youtube.com/watch?v=tOIljr3YTzo) about the experiment!

Real-time in-game OCR and translation overlay for **Vulkan, DXVK (DX8–DX11), VKD3D-Proton (DX12)**, and legacy Windows DX11/DX12.

Built using:
- <a href="https://github.com/ocornut/imgui">Dear ImGui</a> (compact live translation feed window rendered inside the Vulkan layer)
- <a href="https://github.com/RapidAI/RapidOCR">RapidOCR (PP-OCRv5 ONNX Runtime)</a> (lightning-fast neural OCR, <600 MiB VRAM on CUDA or 0 MiB on CPU)
- <a href="https://github.com/ggml-org/llama.cpp">llama.cpp</a> via <a href="https://github.com/abetlen/llama-cpp-python">llama-cpp-python</a> (`tencent/HY-MT1.5-1.8B-GGUF` 1.13 GB Q4_K_M, high-quality local neural MT in Python)
- <a href="https://github.com/OpenNMT/CTranslate2">CTranslate2</a> + Helsinki-NLP Opus-MT INT8 (ultra-fast local translation at ~19 ms/line, 0 MiB VRAM on CPU)
- <a href="https://github.com/nidhaloff/deep-translator">deep-translator</a> (optional online Google Translate with LRU cache)
- <a href="https://docs.astral.sh/uv/">uv</a> & <a href="https://docs.astral.sh/ruff/">Ruff</a> (`pyproject.toml` + `uv.lock` Python dependency management, linting, and formatting)
- <a href="https://github.com/JaidedAI/EasyOCR">EasyOCR</a> (legacy OCR engine, still supported via `--ocr-engine easyocr`)
- <a href="https://github.com/techiew/DirectXHook">techiew/DirectXHook</a> (legacy Windows DX11/DX12 hook)

## Performance & 6 GB Parallel VRAM Budget (Measured on RTX 3060 12 GB)

Designed to run continuously **in parallel** alongside a game needing 6+ GB VRAM on a 12 GB GPU:

| Stage | Engine / Model | Measured Latency (1080p) | VRAM Used | Parallelism |
| --- | --- | --- | --- | --- |
| **GPU Capture + Diff** | Async `vkCmdCopyImageToBuffer` + 64×36 luma diff | **0 ms present stall** (~0.15 ms diff) | ~8 MiB | Non-blocking `vkGetFenceStatus`; skips static screens |
| **C++ → Python Bridge** | Raw BGR24 HTTP (`X-Image-Format: bgr24`) | **~1.5 ms** (`0.0016 ms` decode) | 0 MiB | Native C++ ORT + CTranslate2 / llama.cpp do >97% of compute |
| **OCR (Default GPU)** | **RapidOCR PP-OCRv5 Mobile (ONNX Runtime CUDA)** | **~86–92 ms** (full 1920×1080) | **~566 MiB** (hard-capped, auto CPU fallback) | 25×–40× faster than EasyOCR; fits easily in 6 GB budget |
| **OCR (0-VRAM CPU)** | **RapidOCR PP-OCRv5 Mobile (ONNX Runtime CPU)** | ~294 ms (540p) / ~508 ms (1080p) | **0 MiB** | Runs purely on spare CPU cores |
| **Local MT (Fastest)** | **CTranslate2 INT8 (`opus-mt-*`, CPU)** | **~19 ms / line** (~72 ms batch of 4) | **0 MiB** | Zero API rate limits, runs in parallel with GPU game |
| **Local MT (`llama.cpp`)** | **In-process `llama-cpp-python` (`HY-MT1.5-1.8B-Q4_K_M.gguf`)** | **~91–580 ms / line** (~311 ms mean, 4 CPU threads) | **0 MiB** (CPU) or **~1.4 GiB** (CUDA) | Dedicated 33-language MT model, auto CPU fallback on OOM |
| **External LLM / VLM** | External OpenAI-compatible Ollama / `llama-server` (`Qwen2.5-3B` / `Qwen2.5-VL-3B`) | ~150 ms (LLM) / ~0.5–1.5 s (VLM) | ~2.2–2.6 GiB | Fits under 6 GB budget for contextual RPG dialogue |

**Combined default (`rapidocr:cuda` + `ct2:cpu`)**: **~110 ms total end-to-end**, **~0.57 GiB VRAM** (leaving **>11.4 GiB** on a 12 GB GPU!).

## Quick Start

### 1. Start the Python Backend (`uv` + `pyproject.toml`)

```bash
# Install all runtime + dev dependencies (including llama-cpp-python, RapidOCR, CTranslate2, Ruff, pytest)
uv sync --dev

# Default: RapidOCR PP-OCRv5 + local CTranslate2 INT8 (0 MiB VRAM translation)
uv run python Server/server.py --source-lang es --dest-lang en --preload

# High-quality local GGUF translation via in-process llama.cpp (auto-downloads HY-MT1.5-1.8B-Q4_K_M.gguf, 1.13 GB)
uv run python Server/server.py --source-lang es --dest-lang en --translator llamacpp --preload
```

Optional CUDA offload build for `llama-cpp-python` (if you want ~40–90 ms GPU inference using ~1.4 GiB VRAM instead of 0-VRAM CPU):
```bash
CMAKE_ARGS="-DGGML_CUDA=on" uv sync --reinstall-package llama-cpp-python
```

Key flags:
- `--ocr-engine rapidocr|easyocr|vlm` (default: `rapidocr` PP-OCRv5)
- `--translator auto|local|llamacpp|online|llm` (default: `auto` = local CTranslate2 INT8 with online fallback; `llamacpp` = in-process `llama-cpp-python` GGUF)
- `--llama-model /path/to/model.gguf` or `--llama-repo <repo> --llama-file <file.gguf>` (default: `tencent/HY-MT1.5-1.8B-GGUF` / `HY-MT1.5-1.8B-Q4_K_M.gguf`)
- `--llama-gpu-layers -1|0|N` & `--llama-ctx 1024` (auto-falls back to `0` VRAM CPU if GPU offload isn't built or VRAM is tight)
- `--llama-server-bin /path/to/llama-server` (optional managed `llama-server` subprocess mode instead of in-process `llama-cpp-python`)
- `--ocr-device auto|cuda|cpu` & `--max-vram-mb 1024` (hard CUDA memory arena cap; auto-falls back to 0-VRAM CPU if GPU memory is exhausted)
- `--cpu` (forces 0 MiB VRAM total across OCR + translation)
- `--llm-url` / `--llm-model` / `--vlm-model` (external OpenAI-compatible Ollama or `llama-server`)
- Lint, format, test, and benchmark:
  ```bash
  uv run ruff check .
  uv run ruff format --check .
  uv run pytest -v
  uv run python Server/benchmark.py --include-llama
  ```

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
