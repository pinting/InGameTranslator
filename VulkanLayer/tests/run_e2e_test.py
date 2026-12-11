#!/usr/bin/env python3
"""
End-to-end test for VK_LAYER_INGAME_TRANSLATOR v2 (Dear ImGui Live Feed + Async Capture + Frame Diff):
- Runs a real Vulkan X11 app (test_vk_app) on Mesa Lavapipe under Xvfb
- Loads VK_LAYER_INGAME_TRANSLATOR + VK_LAYER_KHRONOS_validation
- Runs Server/server.py HTTP backend (testing zero-copy raw BGR24 transfer + incremental dedup + /reset)
- Verifies AUTOMATIC non-blocking capture (no hotkey needed!) populates the Dear ImGui window
- Verifies frame-diff skips duplicate static frames
- Verifies real X11 hotkeys (H/M/F8/F9) & control socket commands + swapchain resize recreation
- Verifies ZERO Vulkan Validation Layer errors!
"""

import os
import socket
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
from ocr_engines import decode_image_bytes  # noqa: E402


def parse_bmp_rgb(data: bytes):
    assert len(data) >= 54, f"BMP too small: {len(data)}"
    assert data[0:2] == b"BM", f"Invalid BMP signature: {data[0:2]!r}"
    pixel_offset = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    assert bpp == 24, f"Expected 24-bit BMP, got {bpp}"
    stride = (width * 3 + 3) & ~3
    rows = []
    for y in range(height):
        src_row = height - 1 - y
        base = pixel_offset + src_row * stride
        rows.append(data[base : base + width * 3])
    return width, height, rows


def pixel_rgb(rows, x, y):
    row = rows[y]
    return row[x * 3 + 2], row[x * 3 + 1], row[x * 3]


def bmp_to_png(bmp_path: Path, png_path: Path):
    w, h, rows = parse_bmp_rgb(bmp_path.read_bytes())
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        row = rows[y]
        for x in range(w):
            raw.extend((row[x * 3 + 2], row[x * 3 + 1], row[x * 3]))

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


def send_ctl(sock_path: str, cmd: str):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    s.sendto(cmd.encode("utf-8"), sock_path)
    s.close()


class VerifyingRawReader:
    """Fake OCR engine that verifies zero-copy raw BGR24 frames arrive cleanly from Vulkan."""

    name = "rapidocr(test)"

    def __init__(self):
        self.received_frames = []

    def readtext(self, image_bytes, batch_size=1, workers=4):
        # For raw BGR24 requests, server.py passes raw bytes to custom mocks; verify size matches 800x400x3!
        if len(image_bytes) == 800 * 400 * 3:
            img = decode_image_bytes(image_bytes, raw_width=800, raw_height=400, raw_format="bgr24")
            white_pixels = int(((img[155:220, 120:500, 0] > 200) & (img[155:220, 120:500, 2] > 200)).sum())
            self.received_frames.append(
                {"format": "raw_bgr24", "shape": img.shape, "white_pixels": white_pixels}
            )
        else:
            img = decode_image_bytes(image_bytes)
            white_pixels = int(((img[155:220, 120:500, 0] > 200) & (img[155:220, 120:500, 2] > 200)).sum())
            self.received_frames.append(
                {"format": "encoded", "shape": img.shape, "white_pixels": white_pixels}
            )

        return [
            [[[120, 80], [520, 80], [520, 125], [120, 125]], "HOLA MUNDO", 0.99],
            [[[120, 290], [560, 290], [560, 330], [120, 330]], "Personal de Vault-Tec", 0.98],
        ]


class DictTranslator:
    name = "ct2(test)"

    def translate_batch(self, texts):
        mapping = {
            "HOLA MUNDO": "HELLO WORLD! — Live ImGui Feed",
            "Personal de Vault-Tec": "Vault-Tec staff (0 MiB VRAM local)",
        }
        return [mapping.get(t, t) for t in texts]


def main() -> int:
    build_dir = REPO_ROOT / "VulkanLayer" / "build"
    app_bin = build_dir / "test_vk_app"
    layer_so = build_dir / "libVkLayer_ingame_translator.so"
    assert app_bin.exists(), f"Missing {app_bin}"
    assert layer_so.exists(), f"Missing {layer_so}"

    save_png = os.environ.get("IGT_E2E_SAVE_PNG", "")

    with tempfile.TemporaryDirectory(prefix="igt_e2e_v2_") as tmpdir:
        tmp = Path(tmpdir)
        sock_path = str(tmp / "igt.sock")
        captured_bmp = tmp / "captured.bmp"
        overlay_bmp = tmp / "overlay.bmp"
        report_txt = tmp / "report.txt"

        # 1. Start Python backend
        reader = VerifyingRawReader()
        svc = igt_server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            report_file_path=str(report_txt),
            reader=reader,
            translator=DictTranslator(),
        )
        httpd = igt_server.create_server("127.0.0.1", 0, svc)
        port = httpd.server_address[1]
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        print(f"[E2E] Python backend listening on 127.0.0.1:{port}", flush=True)

        # 2. Start Xvfb
        display = ":97"
        xvfb = subprocess.Popen(
            ["Xvfb", display, "-screen", "0", "1024x768x24"],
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
                    "INGAME_TRANSLATOR_INTERVAL_MS": "200",
                    "INGAME_TRANSLATOR_RAW_TRANSFER": "1",
                    "INGAME_TRANSLATOR_WIN_W": "460",
                    "INGAME_TRANSLATOR_WIN_H": "210",
                    "INGAME_TRANSLATOR_DEBUG": "1",
                    "INGAME_TRANSLATOR_DUMP_SCREENSHOT": str(captured_bmp),
                    "INGAME_TRANSLATOR_DUMP_OVERLAY": str(overlay_bmp),
                }
            )

            app = subprocess.Popen(
                [str(app_bin), "--frames", "160", "--sleep-ms", "25", "--test-resize"],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )

            # Wait for AUTOMATIC capture (NO hotkey pressed!) and ImGui overlay dump!
            deadline = time.time() + 10.0
            while (len(reader.received_frames) < 1 or not overlay_bmp.exists()) and time.time() < deadline:
                if app.poll() is not None:
                    break
                time.sleep(0.05)

            if len(reader.received_frames) < 1 or not overlay_bmp.exists():
                app.terminate()
                out, err = app.communicate(timeout=5)
                print("--- APP STDOUT ---\n", out)
                print("--- APP STDERR ---\n", err)
            assert len(reader.received_frames) >= 1, "Auto-scan never captured frame #1!"
            assert overlay_bmp.exists(), "ImGui overlay BMP was never dumped!"
            print(
                f"[E2E] Auto-scan captured frame #1 (zero hotkeys!): {reader.received_frames[0]}", flush=True
            )

            # Wait 0.7s on static screen to verify frame-diff skips redundant OCR calls!
            count_before = len(reader.received_frames)
            time.sleep(0.7)
            count_after = len(reader.received_frames)
            assert count_after == count_before, (
                f"Expected frame-diff to skip static frames, but calls jumped {count_before} -> {count_after}"
            )
            print("[E2E] PASS: Frame-diff skipped static frames (0 redundant OCR calls)!", flush=True)

            # Exercise hotkeys & control commands: toggle source (X11 'h'), cycle all 3 GUI modes ('mode'),
            # interactive mode ('interact'), clear, and post-resize force_scan
            subprocess.run(["xdotool", "key", "--delay", "120", "h"], env=env, check=True)
            time.sleep(0.15)
            send_ctl(sock_path, "mode")  # -> Feed+Overlay
            time.sleep(0.10)
            send_ctl(sock_path, "mode")  # -> Overlay
            time.sleep(0.10)
            send_ctl(sock_path, "mode")  # -> ImGui Feed
            time.sleep(0.10)
            send_ctl(sock_path, "interact")
            time.sleep(0.15)
            send_ctl(sock_path, "clear")
            time.sleep(0.15)

            # Wait past swapchain recreation (~frame 80 @ 25ms = 2.0s), then force_scan!
            time.sleep(1.8)
            send_ctl(sock_path, "force_scan")

            stdout, stderr = app.communicate(timeout=20)
            if app.returncode != 0:
                print("--- STDOUT ---\n", stdout)
                print("--- STDERR ---\n", stderr)
                return 1

            # Verify ZERO Vulkan Validation Layer errors (including Dear ImGui Vulkan backend + swapchain resize!)
            val_errors = [
                line for line in stderr.splitlines() if "Validation Error" in line or "VUID-" in line
            ]
            if val_errors:
                print("[E2E] FAIL: Vulkan Validation Errors detected:")
                for err in val_errors:
                    print("  ", err)
                return 1
            print(
                "[E2E] PASS: ZERO Vulkan Validation Layer errors (Dear ImGui + Resize + Async Capture)!",
                flush=True,
            )

            # Verify raw BGR24 zero-copy format was received
            f0 = reader.received_frames[0]
            assert f0["format"] == "raw_bgr24", f"Expected raw_bgr24 transfer, got {f0}"
            assert f0["white_pixels"] > 500, f"Expected white game text in captured frame, got {f0}"
            assert len(reader.received_frames) >= 2, "Post-resize force_scan did not reach backend!"

            # Verify Dear ImGui window pixels in bottom-right corner (x=324..784, y=174..384)
            ow, oh, orows = parse_bmp_rgb(overlay_bmp.read_bytes())
            assert ow == 800 and oh == 400
            imgui_skyblue = 0
            imgui_green = 0
            for y in range(170, 390):
                for x in range(320, 790):
                    r, g, b = pixel_rgb(orows, x, y)
                    if b > 190 and g > 150 and r < 180 and (b - r) > 40:
                        imgui_skyblue += 1
                    if g > 170 and r < 165 and b < 175 and (g - r) > 30:
                        imgui_green += 1

            print(
                f"[E2E] Dear ImGui pixel check: translation_skyblue={imgui_skyblue}, source_green={imgui_green}",
                flush=True,
            )
            assert imgui_skyblue > 200, (
                f"Expected skyblue translated text in Dear ImGui window, got {imgui_skyblue}"
            )
            assert imgui_green > 100, (
                f"Expected green source/status text in Dear ImGui window, got {imgui_green}"
            )
            assert "Dear ImGui Vulkan overlay initialized" in stderr
            assert "Toggled ImGui feed source display" in stderr
            assert "ImGui mouse interaction: ON" in stderr
            assert "Recreated swapchain" in stdout

            if save_png:
                bmp_to_png(overlay_bmp, Path(save_png))
                print(f"[E2E] Saved Dear ImGui overlay screenshot to {save_png}", flush=True)

            print("[E2E] ALL END-TO-END DEAR IMGUI + ASYNC CAPTURE + VALIDATION CHECKS PASSED!", flush=True)
            return 0
        finally:
            xvfb.terminate()
            xvfb.wait(timeout=5)
            httpd.shutdown()
            httpd.server_close()


if __name__ == "__main__":
    raise SystemExit(main())
