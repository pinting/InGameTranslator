# InGameTranslator — Vulkan / DXVK / VKD3D-Proton Layer (Dear ImGui Live Feed)

A cross-platform Khronos Vulkan Implicit Layer (`VK_LAYER_INGAME_TRANSLATOR`) featuring a sleek **Dear ImGui** live translation window that automatically detects, deduplicates, and prints **new** on-screen game text alongside its translation — with zero frame stalls and strict VRAM budgeting for parallel gaming.

## Supported Graphics APIs

Because **DXVK** translates DirectX 8/9/10/11 to Vulkan and **VKD3D-Proton** translates DirectX 12 to Vulkan, this single Vulkan layer covers:

| Game Graphics API | Linux (Native / Wine / Proton / Steam Deck) | Windows |
| --- | --- | --- |
| **Vulkan** | Native (`ENABLE_INGAME_TRANSLATOR=1`) | Native (`ENABLE_INGAME_TRANSLATOR=1`) |
| **DirectX 8 / 9 / 10 / 11** | Via **DXVK** (default in Proton/Wine) | Via **DXVK** (`d3d9.dll`/`d3d11.dll`/`dxgi.dll`) or legacy `DirectXHook` (DX11) |
| **DirectX 12** | Via **VKD3D-Proton** (default in Proton) | Via legacy `DirectXHook` (DX12) |

## Key Features

- **Dear ImGui Live Feed Window** (default): Compact, dark translucent scrolling window in the bottom-right corner that automatically prints each new detected text piece (green) + its translation (sky-blue), shows live OCR/translation latency and engine in the title bar, and stays click-through during gameplay (press `F8` to interact/drag/resize).
- **100% Asynchronous GPU Capture + Frame-Diff**:
  - Issues `vkCmdCopyImageToBuffer` before overlay rendering without calling `vkWaitForFences` on the game's present thread (0 ms stall).
  - Harvests completed frames via non-blocking `vkGetFenceStatus` and runs a `<0.15 ms` 64×36 luminance diff check — static frames skip OCR completely (0% GPU/CPU load).
- **Zero-Copy Raw BGR24 Bridge**: Sends tight BGR24 pixels directly (`X-Image-Format: bgr24`) for `0.0016 ms` `np.frombuffer` decoding in Python.
- **Zero External Runtime Dependencies**:
  - Linux (`libVkLayer_ingame_translator.so`): links only standard C/C++ runtime (`libc`, `libstdc++`, `libm`, `libgcc_s`); `libX11.so.6` is loaded dynamically via `dlopen`, and Dear ImGui symbols are hidden so there is zero collision with games using ImGui.
  - Windows (`VkLayer_ingame_translator.dll`): links only Windows system DLLs (`KERNEL32`, `msvcrt`, `SHELL32`, `USER32`, `WINHTTP`).

## Build (Linux)

Dependencies: C++17 compiler, CMake, Ninja/Make, Vulkan headers (`libvulkan-dev`), `glslc` (or `glslangValidator`), and Python 3.

```bash
cd VulkanLayer
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./scripts/install_layer.sh
```

Uninstall later with `./scripts/uninstall_layer.sh`.

## Build (Windows x64)

### Native Windows (MSVC / Visual Studio + Vulkan SDK)
```powershell
cd VulkanLayer
cmake -B build-win -DCMAKE_BUILD_TYPE=Release
cmake --build build-win --config Release
.\scripts\install_layer_win.ps1 -BuildDir .\build-win\Release
```

### Cross-Compile from Linux (MinGW-w64)
```bash
cd VulkanLayer
mkdir -p build-win/vk-headers
ln -sfn /usr/include/vulkan build-win/vk-headers/vulkan
ln -sfn /usr/include/vk_video build-win/vk-headers/vk_video
cmake -B build-win -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DVULKAN_INCLUDE_DIR="$(pwd)/build-win/vk-headers" \
  -DIGT_BUILD_TESTS=OFF
cmake --build build-win
```

## Usage

1. Start the high-speed Python backend via `uv` (`pyproject.toml` at repo root):
   ```bash
   uv sync --dev
   # Fastest local setup (RapidOCR PP-OCRv5 + local CTranslate2 INT8):
   uv run python Server/server.py --source-lang es --dest-lang en --preload

   # Or highest-quality local neural MT via in-process llama.cpp (HY-MT1.5-1.8B-Q4_K_M.gguf):
   uv run python Server/server.py --source-lang es --dest-lang en --translator llamacpp --preload
   ```
   - Default uses **RapidOCR PP-OCRv5 on CUDA** (~90 ms on 1080p, **~566 MiB VRAM**, hard-capped via `--max-vram-mb 1024`, auto-falling back to 0-VRAM CPU if GPU VRAM is tight) + **CTranslate2 INT8 on CPU** (~19 ms/line, **0 MiB VRAM**, zero API rate limits).
   - For **in-process `llama.cpp` GGUF translation** (`tencent/HY-MT1.5-1.8B-GGUF`, 1.13 GB, 33 languages): add `--translator llamacpp` (runs at 0 MiB VRAM on CPU by default, or ~1.4 GiB VRAM if rebuilt with `CMAKE_ARGS="-DGGML_CUDA=on" uv sync --reinstall-package llama-cpp-python`).
   - For **0 MiB VRAM** total (100% GPU reserved for the game): add `--cpu`.
   - For online Google Translate instead of local translation: add `--translator online`.
   - For an external OpenAI-compatible Ollama / `llama-server` LLM or VLM (<= 3 GB VRAM): add `--translator llm --llm-model qwen2.5:3b` or `--ocr-engine vlm --vlm-model qwen2.5vl:3b`.

2. Launch any Vulkan, DXVK, or Proton/Steam game with `ENABLE_INGAME_TRANSLATOR=1`:
   ```bash
   ENABLE_INGAME_TRANSLATOR=1 ./your_game
   # Steam Launch Options:
   ENABLE_INGAME_TRANSLATOR=1 %command%
   ```

3. Controls:
   - **`G`**: Pause / resume automatic scanning (in classic overlay mode, triggers manual scan / clear).
   - **`H`**: Toggle showing source text above translations.
   - **`M`**: Cycle GUI mode (`ImGui Feed` -> `Feed+Overlay` -> `Overlay`).
   - **`F8`**: Toggle ImGui mouse interaction (drag/resize window, click `Auto`/`Scan`/`Src`/`Clear` buttons).
   - **`F9`**: Clear feed history and reset server deduplication (`POST /reset`).
   - **Wayland / Steam Deck shortcuts**: `./VulkanLayer/scripts/igt-ctl.sh <scan|force_scan|auto|pause|toggle|mode|interact|clear>`.

## Configuration

Place settings in `~/.config/ingame-translator/config.ini` (`%APPDATA%\InGameTranslator\config.ini` on Windows) or override via environment variables:

| Env Variable | INI Key | Default | Description |
| --- | --- | --- | --- |
| `INGAME_TRANSLATOR_HOST` | `host` | `127.0.0.1` | Python backend host |
| `INGAME_TRANSLATOR_PORT` | `port` | `8888` | Python backend port |
| `INGAME_TRANSLATOR_GUI_MODE` | `gui_mode` | `imgui_feed` | `imgui_feed`, `both`, or `overlay` |
| `INGAME_TRANSLATOR_AUTO_SCAN` | `auto_scan` | `true` | Continuously capture & print new text |
| `INGAME_TRANSLATOR_INTERVAL_MS` | `scan_interval_ms` | `400` | Auto-scan interval in ms |
| `INGAME_TRANSLATOR_DIFF_THRESHOLD` | `diff_threshold` | `3.0` | Min luminance delta (0..255) to trigger OCR |
| `INGAME_TRANSLATOR_RAW_TRANSFER` | `raw_transfer` | `true` | Zero-copy raw BGR24 HTTP transfer |
| `INGAME_TRANSLATOR_MAX_ITEMS` | `feed_max_items` | `60` | Max history items in ImGui feed |
| `INGAME_TRANSLATOR_SHOW_SOURCE` | `show_source` | `true` | Print source text alongside translation |
| `INGAME_TRANSLATOR_WIN_X/Y/W/H` | `window_x/y/w/h` | auto / `460x240` | Initial ImGui window rect |
| `INGAME_TRANSLATOR_WIN_ALPHA` | `window_alpha` | `0.90` | ImGui window background opacity |
| `INGAME_TRANSLATOR_KEY` | `translate_key` | `G` | Auto-scan / manual scan hotkey |
| `INGAME_TRANSLATOR_TOGGLE_KEY` | `toggle_key` | `H` | Toggle source text hotkey |
| `INGAME_TRANSLATOR_MODE_KEY` | `mode_key` | `M` | Cycle GUI mode hotkey |
| `INGAME_TRANSLATOR_INTERACT_KEY` | `interact_key` | `F8` | Toggle ImGui mouse interaction |
| `INGAME_TRANSLATOR_CLEAR_KEY` | `clear_key` | `F9` | Clear feed & reset dedup |
| `INGAME_TRANSLATOR_FONT` | `font` | auto-detect | Path to `.ttf`/`.otf` font file |
| `INGAME_TRANSLATOR_CONTROL_SOCKET` | `control_socket` | `/tmp/ingame_translator.sock` | Unix datagram control socket (Linux) |
| `INGAME_TRANSLATOR_DEBUG` | `debug` | `false` | Print diagnostic logs to stderr |

## Running Tests & Linting

```bash
# Lint & format Python with Ruff
uv run ruff check .
uv run ruff format --check .

# C++ unit tests
ctest --test-dir VulkanLayer/build --output-on-failure

# Python backend unit + real RapidOCR/CTranslate2/llama.cpp tests
uv run pytest -v

# End-to-end Dear ImGui + Vulkan + Khronos Validation Layers + Xvfb test
uv run python VulkanLayer/tests/run_e2e_test.py

# Zero-mock Vulkan RPG mini-game integration test (real RapidOCR + real local CTranslate2 + Dear ImGui + Validation)
uv run python VulkanLayer/tests/run_minigame_integration_test.py

# Or play the Vulkan mini-game interactively on your desktop with the live ImGui feed:
ENABLE_INGAME_TRANSLATOR=1 ./VulkanLayer/build/mini_game_demo --interactive

# Reproducible OCR + Translation latency/VRAM benchmark
uv run python Server/benchmark.py --include-llama
```
