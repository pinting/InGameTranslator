#!/usr/bin/env python3
"""
Full ZERO-MOCK integration test using the Vulkan mini-game (mini_game_demo):
  1. Launches the REAL Python backend (RapidOCR PP-OCRv5 + local CTranslate2 INT8 es->en)
  2. Launches the animated Vulkan RPG mini-game under Xvfb (Mesa Lavapipe) with:
     - VK_LAYER_INGAME_TRANSLATOR (Dear ImGui live feed, auto-scan, raw BGR24 transfer)
     - VK_LAYER_KHRONOS_validation (verifies ZERO Vulkan validation errors/warnings!)
  3. Mini-game cycles through 3 Spanish RPG dialogue scenes automatically
  4. Verifies REAL RapidOCR reads all 3 scenes from the Vulkan swapchain,
     REAL CTranslate2 translates each scene locally into English,
     and the Dear ImGui live translation window renders the scrolling feed cleanly!
"""

import os
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "Server"))
import server as igt_server  # noqa: E402


def bmp_to_png(bmp_path: Path, png_path: Path):
    data = bmp_path.read_bytes()
    off = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    stride = (w * 3 + 3) & ~3
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        src = off + (h - 1 - y) * stride
        for x in range(w):
            raw.extend((data[src + x * 3 + 2], data[src + x * 3 + 1], data[src + x * 3]))

    def chunk(tag, payload):
        return (
            struct.pack(">I", len(payload))
            + tag
            + payload
            + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)
        )

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + chunk(b"IEND", b"")
    )
    png_path.write_bytes(png)


def main() -> int:
    build_dir = REPO_ROOT / "VulkanLayer" / "build"
    game_bin = build_dir / "mini_game_demo"
    assert game_bin.exists(), f"Missing {game_bin}. Build VulkanLayer first."

    save_png = os.environ.get("IGT_MINIGAME_SAVE_PNG", "")

    with tempfile.TemporaryDirectory(prefix="igt_minigame_") as tmpdir:
        tmp = Path(tmpdir)
        report_txt = tmp / "report.txt"
        overlay_bmp = tmp / "minigame_overlay.bmp"
        sock_path = str(tmp / "minigame.sock")

        # 1. Start REAL RapidOCR PP-OCRv5 + REAL local CTranslate2 INT8 es->en backend (zero mocks!)
        print(
            "[INT] Preloading REAL RapidOCR PP-OCRv5 + REAL local CTranslate2 INT8 (es -> en)...", flush=True
        )
        svc = igt_server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            ocr_engine="rapidocr",
            translator_engine="local",
            ocr_device="auto",
            translator_device="cpu",
            max_vram_mb=1024,
            report_file_path=str(report_txt),
        )
        svc.preload()

        httpd = igt_server.create_server("127.0.0.1", 0, svc)
        port = httpd.server_address[1]
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        print(f"[INT] Real backend listening on 127.0.0.1:{port} ({svc.engine_summary()})", flush=True)

        # 2. Start Xvfb
        display = ":91"
        xvfb = subprocess.Popen(
            ["Xvfb", display, "-screen", "0", "1280x720x24"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        time.sleep(0.5)

        try:
            env = os.environ.copy()
            env.update(
                {
                    "DISPLAY": display,
                    "VK_ICD_FILENAMES": "/usr/share/vulkan/icd.d/lvp_icd.json",
                    "VK_ADD_IMPLICIT_LAYER_PATH": str(build_dir),
                    "ENABLE_INGAME_TRANSLATOR": "1",
                    "VK_INSTANCE_LAYERS": "VK_LAYER_KHRONOS_validation",
                    "INGAME_TRANSLATOR_HOST": "127.0.0.1",
                    "INGAME_TRANSLATOR_PORT": str(port),
                    "INGAME_TRANSLATOR_CONTROL_SOCKET": sock_path,
                    "INGAME_TRANSLATOR_GUI_MODE": "imgui_feed",
                    "INGAME_TRANSLATOR_AUTO_SCAN": "1",
                    "INGAME_TRANSLATOR_INTERVAL_MS": "350",
                    "INGAME_TRANSLATOR_DIFF_THRESHOLD": "1.0",
                    "INGAME_TRANSLATOR_RAW_TRANSFER": "1",
                    "INGAME_TRANSLATOR_WIN_W": "460",
                    "INGAME_TRANSLATOR_WIN_H": "275",
                    "INGAME_TRANSLATOR_DEBUG": "1",
                    "INGAME_TRANSLATOR_DUMP_OVERLAY": str(overlay_bmp),
                }
            )

            # Run 3 Spanish RPG scenes (2.5s each = ~7.5s total)
            proc = subprocess.Popen(
                [str(game_bin), "--scenes", "3", "--scene-ms", "2600", "--sleep-ms", "25"],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            stdout, stderr = proc.communicate(timeout=45)
            if proc.returncode != 0:
                print("--- GAME STDOUT ---\n", stdout)
                print("--- GAME STDERR ---\n", stderr)
                return 1

            # 3. Verify ZERO Vulkan validation errors or warnings
            val_issues = [
                line
                for line in stderr.splitlines()
                if "Validation Error" in line or "Validation Warning" in line or "VUID-" in line
            ]
            if val_issues:
                print("[INT] FAIL: Vulkan Validation issues:")
                for v in val_issues:
                    print("  ", v)
                return 1
            print("[INT] PASS: ZERO Vulkan Validation errors and ZERO warnings!", flush=True)

            # 4. Verify REAL OCR + REAL local CTranslate2 translated all 3 RPG scenes!
            assert report_txt.exists(), "Backend report.txt was not written!"
            report = report_txt.read_text(encoding="utf-8")
            print("\n=== REAL OCR + LOCAL CTRANSLATE2 OUTPUT ===")
            print(report.strip())
            print("===========================================\n", flush=True)

            low = report.lower()
            # Scene 1: Guardia del Refugio / Bienvenido / puerta / seguridad
            assert "welcome" in low or "shelter" in low or "refuge" in low or "door" in low, (
                f"Scene 1 translation missing from report:\n{report}"
            )
            # Scene 2: Comerciante / suministros / medicinas / viaje
            assert (
                "supplies" in low
                or "medicine" in low
                or "merchant" in low
                or "trader" in low
                or "journey" in low
            ), f"Scene 2 translation missing from report:\n{report}"
            # Scene 3: Terminal de Seguridad / boton rojo / abrir / compuerta
            assert (
                "red button" in low or "open" in low or "security" in low or "gate" in low or "hatch" in low
            ), f"Scene 3 translation missing from report:\n{report}"

            # Verify HUD noise "95" was filtered out
            lines = [ln.strip() for ln in report.splitlines() if ln.strip()]
            assert "95" not in lines, f"Expected HUD number '95' to be filtered out, got: {lines}"

            # 5. Verify ImGui overlay dump exists
            assert overlay_bmp.exists(), "Post-overlay Dear ImGui screenshot was not created!"
            if save_png:
                bmp_to_png(overlay_bmp, Path(save_png))
                print(f"[INT] Saved live mini-game + Dear ImGui screenshot to {save_png}", flush=True)

            print(
                "[INT] ALL REAL VULKAN MINI-GAME + RAPIDOCR + CTRANSLATE2 + DEAR IMGUI CHECKS PASSED!",
                flush=True,
            )
            return 0
        finally:
            xvfb.terminate()
            xvfb.wait(timeout=5)
            httpd.shutdown()
            httpd.server_close()


if __name__ == "__main__":
    raise SystemExit(main())
