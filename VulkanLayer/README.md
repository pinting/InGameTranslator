# InGameTranslator — Vulkan / DXVK / VKD3D-Proton Layer

A cross-platform Khronos Vulkan Implicit Layer (`VK_LAYER_INGAME_TRANSLATOR`) that intercepts `vkQueuePresentKHR` to capture the game framebuffer before overlay composition, sends it asynchronously to the Python OCR/translation backend (`Server/server.py`), and renders translated UTF-8 text directly onto the Vulkan swapchain.

## Supported Graphics APIs

Because **DXVK** translates DirectX 8/9/10/11 to Vulkan and **VKD3D-Proton** translates DirectX 12 to Vulkan, this single Vulkan layer covers:

| Game Graphics API | Linux (Native / Wine / Proton / Steam Deck) | Windows |
| --- | --- | --- |
| **Vulkan** | Native (`ENABLE_INGAME_TRANSLATOR=1`) | Native (`ENABLE_INGAME_TRANSLATOR=1`) |
| **DirectX 8 / 9 / 10 / 11** | Via **DXVK** (default in Proton/Wine) | Via **DXVK** (`d3d9.dll`/`d3d11.dll`/`dxgi.dll`) or legacy `DirectXHook` (DX11) |
| **DirectX 12** | Via **VKD3D-Proton** (default in Proton) | Via legacy `DirectXHook` (DX12) |

## Key Properties

- **Zero external runtime dependencies**:
  - Linux (`libVkLayer_ingame_translator.so`): links only standard C/C++ runtime (`libc`, `libstdc++`, `libm`, `libgcc_s`). `libX11.so.6` is loaded dynamically via `dlopen` only when `$DISPLAY` is present, so it loads cleanly inside Steam Linux Runtime / Proton containers.
  - Windows (`VkLayer_ingame_translator.dll`): links only Windows system DLLs (`KERNEL32`, `msvcrt`, `USER32`, `WINHTTP`).
- **Core Vulkan 1.0**: Works with NVIDIA, AMD RADV, Intel ANV, Mesa Lavapipe, DXVK, and VKD3D-Proton without requiring extra device extensions.
- **Format support**: Handles `BGRA8`/`RGBA8` (UNORM & sRGB with automatic sRGB gamma handling), 10-bit `A2B10G10R10`/`A2R10G10B10`, HDR `RGBA16F` (tonemapped), plus `vkCmdBlitImage` fallback for other formats.
- **UTF-8 text rendering**: Dynamic `stb_truetype` glyph atlas with automatic system TTF discovery and an embedded bitmap fallback font.

## Build (Linux)

Dependencies: C++17 compiler, CMake, Ninja/Make, Vulkan headers (`libvulkan-dev`), `glslc` (or `glslangValidator`), and Python 3.

```bash
cd VulkanLayer
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Install the implicit layer for the current user (`~/.local/share/vulkan/implicit_layer.d`):

```bash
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
Then copy `build-win/VkLayer_ingame_translator.dll` and `build-win/VkLayer_ingame_translator.json` to Windows and register via `scripts/install_layer_win.ps1`.

## Usage

1. Start the Python OCR/translation backend:
   ```bash
   cd Server
   python3 server.py --source-lang es --dest-lang en
   ```
   (Use `--cpu` if you don't have CUDA GPU acceleration, and `--preload` to load EasyOCR models on startup.)

2. Launch any Vulkan, DXVK, or Proton/Steam game with `ENABLE_INGAME_TRANSLATOR=1`:
   - **Native Vulkan / Wine / DXVK**:
     ```bash
     ENABLE_INGAME_TRANSLATOR=1 ./your_game
     ```
   - **Steam / Proton (DX9–DX12 via DXVK/VKD3D-Proton & Vulkan)** — set Launch Options to:
     ```
     ENABLE_INGAME_TRANSLATOR=1 %command%
     ```
   - **Without installing** (direct from build directory):
     ```bash
     VK_ADD_IMPLICIT_LAYER_PATH=/path/to/InGameTranslator/VulkanLayer/build \
     ENABLE_INGAME_TRANSLATOR=1 ./your_game
     ```

3. Controls:
   - **`G`**: Capture screen & translate; press `G` again to clear the overlay.
   - **`H`**: Toggle between translated text (LightSkyBlue) and OCR source text (LightGreen).
   - **Status badge (top-left)**: `R` (green) = Ready, `...` (yellow) = Processing, `D` (red) = Done, `E` (orange-red) = Backend error.
   - **Wayland / Steam Deck / Compositor shortcuts**: Bind a global shortcut to:
     ```bash
     ./VulkanLayer/scripts/igt-ctl.sh scan
     ./VulkanLayer/scripts/igt-ctl.sh toggle
     ./VulkanLayer/scripts/igt-ctl.sh clear
     ```

## Configuration

Settings can be placed in `~/.config/ingame-translator/config.ini` (`%APPDATA%\InGameTranslator\config.ini` on Windows) or overridden via environment variables:

| Env Variable | INI Key | Default | Description |
| --- | --- | --- | --- |
| `INGAME_TRANSLATOR_HOST` | `host` | `127.0.0.1` | Python backend host |
| `INGAME_TRANSLATOR_PORT` | `port` | `8888` | Python backend port |
| `INGAME_TRANSLATOR_KEY` | `translate_key` | `G` | Scan / clear hotkey |
| `INGAME_TRANSLATOR_TOGGLE_KEY` | `toggle_key` | `H` | Toggle translation / source hotkey |
| `INGAME_TRANSLATOR_FONT` | `font` | auto-detect | Path to `.ttf`/`.otf` font file |
| `INGAME_TRANSLATOR_FONT_SIZE` | `font_size` | `32` | Base atlas rasterization size |
| `INGAME_TRANSLATOR_SHADOW_RADIUS` | `shadow_radius` | `2.0` | Text outline thickness in pixels |
| `INGAME_TRANSLATOR_BACKDROP` | `backdrop` | `true` | Draw dark backdrop behind translated text |
| `INGAME_TRANSLATOR_STRETCH` | `stretch` | `false` | Stretch text to exact OCR box (legacy mode) |
| `INGAME_TRANSLATOR_STATUS_BADGE` | `status_badge` | `true` | Show top-left `R`/`...`/`D` indicator |
| `INGAME_TRANSLATOR_CONTROL_SOCKET` | `control_socket` | `/tmp/ingame_translator.sock` | Unix datagram control socket (Linux) |
| `INGAME_TRANSLATOR_EVDEV` | `allow_evdev` | `false` | Optional `/dev/input/event*` polling on Wayland |
| `INGAME_TRANSLATOR_DEBUG` | `debug` | `false` | Print diagnostic logs to stderr |
| `INGAME_TRANSLATOR_LOG_FILE` | `log_file` | *(none)* | Optional log file path |

## Running Tests

```bash
# C++ unit tests (BMP encoder, UTF-8/FontAtlas, config, JSON, HTTP client, control socket)
ctest --test-dir VulkanLayer/build --output-on-failure

# Python backend unit & HTTP tests
python3 -m unittest discover -s Server -p 'test_*.py' -v

# End-to-end Vulkan + Khronos Validation Layers + Xvfb + X11 keypress + swapchain resize test
python3 VulkanLayer/tests/run_e2e_test.py
```
