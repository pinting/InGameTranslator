# client (`VK_LAYER_INGAME_TRANSLATOR`)

Cross-platform Vulkan implicit layer with a Dear ImGui live translation feed. Built on Linux (native `.so`) and cross-compiled to Windows (`.dll` via `mingw-w64`). Works with native Vulkan, DirectX 8–11 (DXVK), and DirectX 12 (VKD3D-Proton).

## Build

**Both Linux & Windows cross-build** (C++17, Make, CMake, Ninja, `libvulkan-dev`, `glslc`, `mingw-w64`):
```bash
make -C src/client
```

**Linux only** and install locally:
```bash
make -C src/client linux install
```

**Windows cross-compile from Linux** (`mingw-w64`):
```bash
make -C src/client windows
```

## Run

1. Start the server from the repo root: `./run_server.sh` (or `make -C src/server run`).
2. Launch any Vulkan / DXVK / Proton game:
   ```bash
   ENABLE_INGAME_TRANSLATOR=1 ./your_game
   # Steam Launch Options: ENABLE_INGAME_TRANSLATOR=1 %command%
   ```

## Controls & Config

- `G` pause/resume auto-scan · `H` toggle source text · `M` cycle UI mode · `F8` toggle mouse interaction · `F9` clear feed
- Wayland / Steam Deck: `./src/client/scripts/igt-ctl.sh <scan|auto|pause|toggle|mode|interact|clear>`
- Config file: `~/.config/ingame-translator/config.ini` (`%APPDATA%\InGameTranslator\config.ini` on Windows) or `INGAME_TRANSLATOR_*` env vars (`HOST`, `PORT`, `GUI_MODE`, `AUTO_SCAN`, `INTERVAL_MS`, `DIFF_THRESHOLD`, `FONT`, `DEBUG`).

## Tests

```bash
make -C src/client test
```
