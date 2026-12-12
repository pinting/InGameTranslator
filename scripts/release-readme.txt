InGameTranslator
================

Reads the text of a running game, translates it and draws the translation into the game.
Two parts: the server (OCR + translation, runs on the CPU) and a small client inside the game.

1. Download the models (once, needs internet)
   Windows: server\get-models.bat          Linux: server/get-models.sh
   It asks for each language; just press Enter to take English and Spanish only.
   Then set source_lang / dest_lang in server/igt-server.ini and start the server
   server/igt-server (Windows: server\igt-server.exe). Settings are in server/igt-server.ini:
   languages (es -> en and en -> es work offline), port, translation engine, OCR speed.
   The server folder is self-contained and can be moved anywhere.
   There is also an offline LLM translator (HY-MT1.5 with llama.cpp): run
   server\get-llama.bat (Linux: server/get-llama.sh) once, then set translator = llama in the
   ini. It is slower than the default but handles context better. It uses an NVIDIA GPU when
   there is one; set llama_device = cpu or cuda in the ini to choose. Without a usable GPU it
   runs on the CPU.

2. Add the client to a game
   Windows, Direct3D 9/10/11/12 games:
     copy the matching DLL from client-x64\directx (64-bit games) or client-x86\directx
     (32-bit games) next to the game's .exe, e.g. d3d11.dll for a Direct3D 11 game.
   Windows, Vulkan games:
     copy the three files vulkan-1.dll, igt_layer.dll and igt_layer.json from
     client-x64\vulkan (or client-x86\vulkan) next to the game's .exe.
   Windows, Direct3D 8/9/10/11 games through DXVK (alternative to directx\, needs a
   Vulkan-capable GPU): copy everything in client-x64\dxvk (or client-x86\dxvk) next to the
   game's .exe. DXVK runs the game on Vulkan and the overlay loads automatically.
   Linux (Vulkan, DXVK, Proton):
     run client/install_layer.sh once, then start games with ENABLE_INGAME_TRANSLATOR=1
     (Steam launch options: ENABLE_INGAME_TRANSLATOR=1 %command%).

   To remove the client, delete the copied files (Linux: client/uninstall_layer.sh).

3. Keys in game
   M  move the window to the next screen corner; after the fourth, switch the display mode

   Panel size and colour (also per game executable) are set in igt_overlay.ini, which sits
   next to the client DLL / .so.

   The client connects to the server at 127.0.0.1:8888. To use another machine, set
   INGAME_TRANSLATOR_HOST (and INGAME_TRANSLATOR_PORT) in the game's environment.
   Windows clients log to ingame_translator.log next to the DLL.
