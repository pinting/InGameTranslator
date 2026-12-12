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
scripts       model / llama.cpp downloaders, runtime downloads, Windows VM helper
```

## Build

```sh
make            # Linux x64 + Windows x86/x64 clients, Linux + Windows x64 servers
make linux      # or only one platform
make windows
make models     # download the default (English + Spanish) models into models/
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

### Quick start

1. Download the models (once, needs internet): `server/get-models.sh`, on Windows
   `server\get-models.bat`.
2. Set `source_lang` and `dest_lang` in `server/igt-server.ini` and start `igt-server`.
3. Add the client to the game (see [Client](#client)) and play.

### Server

The `server/` folder of a release holds the server, its settings, ONNX Runtime and the download
scripts; copy it anywhere. Releases ship no models.

```sh
./igt-server --source-lang es --dest-lang en          # Windows: igt-server.exe ...
./igt-server --help                                   # engines, ports, thresholds
```

Settings live in `igt-server.ini` next to the executable (command-line options override it).
OCR uses the small, fast PP-OCRv5 mobile models; lines they read with low confidence are re-read
by the larger server recognizer (`fallback_below`, Latin and CJK scripts only), and
`det_model = server` swaps in the larger detector for text the small one misses.

### Models and languages

`get-models` asks for each language; only English and Spanish default to yes. For every chosen
language it downloads the recognizer of its script and the offline translation to and from
English where opus-mt has one.

| Languages | Offline translation |
|---|---|
| Spanish, French, German, Italian, Dutch, Swedish, Danish, Finnish, Czech, Hungarian, Indonesian, Vietnamese, Afrikaans, Russian, Ukrainian, Chinese, Hindi, Arabic | to and from English |
| Polish, Turkish, Estonian, Japanese, Korean, Thai | into English only |
| Romanian | from English only |
| Portuguese, Norwegian, Bulgarian, Greek, Tamil, Telugu | none (read offline, translated online) |

To skip the questions:

```sh
./get-models.sh --defaults                  # Windows: get-models.bat /defaults
./get-models.sh --pairs fr-en,en-fr         # Windows: get-models.bat fr-en en-fr
```

Without the `<src>-<dst>` pair in `models/opus-mt/`, the server falls back to Google Translate.

### LLM translator (optional)

Slower than opus-mt, but handles context better. Run `get-llama.sh` (Windows: `get-llama.bat`)
once, then set in `igt-server.ini`:

```ini
translator = llama
llama_device = auto     ; auto | cpu | cuda
```

The script downloads llama.cpp and the HY-MT1.5 model (1.1 GB). It takes the CUDA build if an
NVIDIA driver is installed, else the CPU build; pass `cuda` or `cpu` to choose. Without a usable
GPU the server runs llama.cpp on the CPU. On Windows the CUDA build needs driver 551 or newer.

Other engines: `translator = online` (Google Translate) or `llm` (any OpenAI-compatible API,
`llm_url` / `llm_model`).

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

New on-screen text is detected automatically (static frames are skipped) and shown with its
translation in a panel docked to the screen edge. There is one hotkey:

- `M`: move the panel to the next corner (bottom right, bottom left, top left, top right); after
  the fourth, switch the mode (`Feed` → `Feed+Overlay` → `Overlay`)

`client/igt-ctl.sh <command>` (Linux) sends `mode`, `pause`, `auto`, `force_scan` or `clear` to a
running game. On Wayland, where global hotkeys don't reach games, bind it to compositor shortcuts.

### Appearance

`igt_overlay.ini`, next to the client library, sets the panel's size and colour. All other colours
of the overlay are derived from that one, and each game can have its own:

```ini
window_w = 460
window_h = 480
color = #4775AD             # default

[colors]
FalloutNV.exe = #B8792E     # by executable name, case-insensitive
```

The overlay font covers Latin, Greek and Cyrillic. For a Japanese, Chinese or Korean target
language also set `font_glyphs = japanese`, `chinese` or `korean` (and `font_path` if the system
font lacks those characters). Arabic and Indic scripts are not rendered properly yet.

The per-user `config.ini` (`~/.config/ingame-translator/`, on Windows
`%APPDATA%\InGameTranslator\`) and `INGAME_TRANSLATOR_*` variables override this file.

## Contribution

Feel free to contribute.

## License

All Rights Reserved.

Copyright (c) 2024 Dénes Tornyi.
