# InGameTranslator

<img src="https://github.com/pinting/InGameTranslator/raw/master/screenshot.png" width="800" />

Reads the text of a running game (OCR), translates it and draws the translation into the game.
A small client inside the game captures frames and draws the overlay; a local server does the
OCR and translation.

Built with:
- <a href="https://github.com/ocornut/imgui">ocornut/imgui</a>: the in-game overlay
- <a href="https://github.com/PaddlePaddle/PaddleOCR">PP-OCRv5</a> models (as packaged by <a href="https://github.com/RapidAI/RapidOCR">RapidOCR</a>) on <a href="https://onnxruntime.ai">ONNX Runtime</a>: OCR
- <a href="https://github.com/Helsinki-NLP/Opus-MT">Helsinki-NLP opus-mt</a> (ONNX exports by Xenova): offline translation
- <a href="https://github.com/TsudaKageyu/minhook">MinHook</a>: Direct3D hooks
- optional: <a href="https://github.com/ggml-org/llama.cpp">llama.cpp</a> `llama-server` with HY-MT1.5, any OpenAI-compatible LLM, or Google Translate

## Layout

```
src/core      shared client library: config, input, HTTP client, ImGui overlay
src/client    the in-game client
  hooks/        where frames are intercepted (vulkan.cpp, d3d9.cpp, dxgi.cpp)
  renderers/    overlay drawing + frame capture per API (vulkan, d3d9, d3d11, d3d12)
  proxies/      drop-in DLLs (d3d.cpp -> d3d9/10/11/12.dll, vulkan.cpp -> vulkan-1.dll)
  manifests/    Vulkan layer manifests
src/server    OCR + translation server (Rust)
scripts       model / runtime downloads, Windows VM helper
```

## Build

```sh
make            # Linux x64 + Windows x86/x64 clients, Linux + Windows x64 servers
make linux      # or only one platform
make windows
make models     # download the OCR + translation models into models/
make dist       # release folders + archives in dist/
make test       # unit tests, Vulkan e2e under Xvfb, Direct3D matrix (native + DXVK) on the VM
```

Linux needs CMake, Ninja, a C++17 compiler and Rust. Windows binaries are built with MSVC on a
Windows VM reached over SSH (`scripts/winvm.sh`): the VM sees this repository as `Z:` through a
VMware shared folder of `$HOME`, so outputs land directly in `build/`. Its connection settings go
in `.env` (`IGT_WIN_HOST`, `IGT_WIN_USER`, `IGT_WIN_KEY`), which is never committed. The VM needs
no internet: the Rust toolchain and all crates are handed over through the share. For the DXVK
tests it needs a Vulkan driver; the test VM uses Mesa's lavapipe (CPU) with the Khronos loader.

## Use

### Server

Copy the `server/` folder of a release anywhere and start it; everything it needs (ONNX Runtime,
models) sits next to the executable. It runs on the CPU.

```sh
./igt-server --source-lang es --dest-lang en          # Windows: igt-server.exe ...
./igt-server --help                                   # engines, ports, thresholds
```

Settings live in `igt-server.ini` next to the executable (command-line options override it).
OCR uses the small, fast PP-OCRv5 mobile models; lines they read with low confidence are re-read
by the larger server recognizer (`fallback_below`), and `det_model = server` swaps in the larger
detector for text the small one misses.

Offline translation needs the `models/opus-mt/<src>-<dst>` pair (`scripts/get-models.sh
--pairs fr-en`); without it the server falls back to Google Translate. Other engines:
`--translator online | llm | llama`.

Releases ship no models. Run `server/get-models.sh` (Windows: `get-models.bat`) once (it asks for
each language; only English and Spanish default to yes), and for
`llama` also `get-llama.sh` / `get-llama.bat`: it downloads `llama-server` (CUDA build if an NVIDIA
driver is installed, else CPU; or pass `cuda` / `cpu`) and the HY-MT1.5 GGUF model.
`llama_device` in `igt-server.ini` selects `auto`, `cpu` or `cuda`, falling back to the CPU
without a usable GPU.

### Client

- **Windows, Direct3D 9/10/11/12**: copy the matching `directx/d3dXX.dll` next to the game's
  executable.
- **Windows, Vulkan (also DXVK / VKD3D-Proton)**: copy the three files of `vulkan/` next to the
  game's executable. The `vulkan-1.dll` there forwards to the system loader and enables the layer
  for that game only. Alternatively, `install_layer_win.ps1` registers the layer for all apps.
- **Windows, Direct3D 8/9/10/11 through DXVK**: copy everything in `dxvk/` next to the game's
  executable. DXVK runs the game on Vulkan, and its `vulkan-1.dll` lookup picks up the bundled
  proxy, so the layer loads with no further setup (needs a Vulkan-capable GPU).
- **Linux (Vulkan, DXVK, Proton)**: run `client/install_layer.sh`, then start games with
  `ENABLE_INGAME_TRANSLATOR=1` (Steam: `ENABLE_INGAME_TRANSLATOR=1 %command%`).

The client connects to `127.0.0.1:8888`; settings come from `INGAME_TRANSLATOR_*` environment
variables (e.g. `INGAME_TRANSLATOR_HOST`, `INGAME_TRANSLATOR_PORT`, `INGAME_TRANSLATOR_GUI_MODE`).
The log goes to `ingame_translator.log` next to the DLL on Windows.

### Controls

By default, new on-screen text is automatically detected and shown with its translation in a compact feed window (skipping static frames).

- `M` — move the window to the next screen corner; after the fourth corner, switch the UI mode
  (`Feed` → `Feed+Overlay` → `Overlay`)

On Wayland, where global hotkeys don't reach games, bind `client/igt-ctl.sh <command>`
(`mode`, `pause`, `auto`, `force_scan`, `clear`) to compositor shortcuts instead.

### Appearance

`igt_overlay.ini`, next to the client library, sets the panel size (`window_w`, `window_h`) and
its colour, from which all other colours are derived:

```ini
color = #4775AD
[colors]
FalloutNV.exe = #B8792E
```

## Contribution

Feel free to contribute.

## License

All Rights Reserved.

Copyright (c) 2024 Dénes Tornyi.
