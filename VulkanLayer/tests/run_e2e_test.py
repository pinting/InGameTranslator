#!/usr/bin/env python3
"""
End-to-end test for VK_LAYER_INGAME_TRANSLATOR:
- Runs a real Vulkan X11 app (test_vk_app) on Mesa Lavapipe under Xvfb
- Loads VK_LAYER_INGAME_TRANSLATOR + VK_LAYER_KHRONOS_validation
- Runs Server/server.py HTTP backend
- Triggers scan via real X11 keypress (xdotool) AND via Unix control socket (after swapchain resize)
- Verifies captured pre-overlay BMP, rendered post-overlay BMP pixels, toggle/clear, and ZERO Vulkan validation errors!
"""
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "Server"))
import server as igt_server  # noqa: E402


def parse_bmp_rgb(data: bytes):
    assert len(data) >= 54, f"BMP too small: {len(data)}"
    assert data[0:2] == b"BM", f"Invalid BMP signature: {data[0:2]!r}"
    pixel_offset = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    assert bpp == 24, f"Expected 24-bit BMP, got {bpp}"
    assert width > 0 and height > 0, f"Unexpected BMP dimensions {width}x{height}"
    stride = (width * 3 + 3) & ~3
    assert len(data) >= pixel_offset + stride * height

    # Convert bottom-up BGR to top-down RGB bytes
    rows = []
    for y in range(height):
        src_row = height - 1 - y
        base = pixel_offset + src_row * stride
        row_bgr = data[base : base + width * 3]
        rows.append(row_bgr)
    return width, height, rows


def pixel_rgb(rows, x, y):
    row = rows[y]
    b, g, r = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
    return r, g, b


def send_ctl(sock_path: str, cmd: str):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    s.sendto(cmd.encode("utf-8"), sock_path)
    s.close()


class VerifyingReader:
    def __init__(self):
        self.received_frames = []

    def readtext(self, image_bytes, batch_size=1, workers=4):
        w, h, rows = parse_bmp_rgb(image_bytes)
        # Count white text pixels in the "HOLA MUNDO" region (x=120..500, y=155..220)
        white_pixels = 0
        for y in range(155, min(220, h)):
            for x in range(120, min(500, w)):
                r, g, b = pixel_rgb(rows, x, y)
                if r > 200 and g > 200 and b > 200:
                    white_pixels += 1
        # Verify top-left status badge (x=8..35, y=8..32) is clean background (not LightGreen 'R')
        green_badge_pixels = 0
        for y in range(8, min(32, h)):
            for x in range(8, min(35, w)):
                r, g, b = pixel_rgb(rows, x, y)
                if g > 180 and r > 100 and b < 170:
                    green_badge_pixels += 1

        self.received_frames.append({
            "width": w,
            "height": h,
            "white_pixels": white_pixels,
            "green_badge_pixels": green_badge_pixels,
        })
        return [
            [[[120, 160], [520, 160], [520, 215], [120, 215]], "HOLA MUNDO", 0.98],
        ]


class DictTranslator:
    def translate(self, text):
        return {"HOLA MUNDO": "HELLO WORLD!"}.get(text, text)


def main() -> int:
    build_dir = REPO_ROOT / "VulkanLayer" / "build"
    app_bin = build_dir / "test_vk_app"
    layer_so = build_dir / "libVkLayer_ingame_translator.so"
    assert app_bin.exists(), f"Missing {app_bin}"
    assert layer_so.exists(), f"Missing {layer_so}"

    with tempfile.TemporaryDirectory(prefix="igt_e2e_") as tmpdir:
        tmp = Path(tmpdir)
        sock_path = str(tmp / "igt.sock")
        captured_bmp = tmp / "captured.bmp"
        overlay_bmp = tmp / "overlay.bmp"
        report_txt = tmp / "report.txt"

        # 1. Start Python backend
        reader = VerifyingReader()
        svc = igt_server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            report_file_path=str(report_txt),
            reader=reader,
            translator=DictTranslator(),
        )
        httpd = igt_server.create_server("127.0.0.1", 0, svc)
        port = httpd.server_address[1]
        srv_thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        srv_thread.start()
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
            env["DISPLAY"] = display
            env["VK_ICD_FILENAMES"] = "/usr/share/vulkan/icd.d/lvp_icd.json"
            env["VK_ADD_IMPLICIT_LAYER_PATH"] = str(build_dir)
            env["ENABLE_INGAME_TRANSLATOR"] = "1"
            env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
            env["INGAME_TRANSLATOR_HOST"] = "127.0.0.1"
            env["INGAME_TRANSLATOR_PORT"] = str(port)
            env["INGAME_TRANSLATOR_CONTROL_SOCKET"] = sock_path
            env["INGAME_TRANSLATOR_DEBUG"] = "1"
            env["INGAME_TRANSLATOR_DUMP_SCREENSHOT"] = str(captured_bmp)
            env["INGAME_TRANSLATOR_DUMP_OVERLAY"] = str(overlay_bmp)

            app = subprocess.Popen(
                [str(app_bin), "--frames", "140", "--sleep-ms", "30", "--test-resize"],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )

            # Wait for control socket to come up (layer attached & rendering)
            deadline = time.time() + 10.0
            while not os.path.exists(sock_path) and time.time() < deadline:
                if app.poll() is not None:
                    break
                time.sleep(0.05)
            assert os.path.exists(sock_path), "Layer control socket never appeared!"
            print("[E2E] Layer attached and control socket active", flush=True)

            # 3. Trigger first scan via real X11 keypress ('g') using xdotool (realistic 150ms hold)
            time.sleep(0.3)
            subprocess.run(["xdotool", "key", "--delay", "150", "g"], env=env, check=True)
            print("[E2E] Sent real X11 'g' keypress via xdotool", flush=True)

            # Wait for Python backend to receive frame #1 and overlay BMP to be dumped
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
            assert len(reader.received_frames) >= 1, "Backend never received screenshot after X11 'g' keypress!"
            assert captured_bmp.exists(), "Captured BMP was not written!"
            assert overlay_bmp.exists(), "Post-overlay BMP was not written!"
            print(f"[E2E] Frame #1 captured: {reader.received_frames[0]}", flush=True)

            # 4. Send toggle & clear via control socket
            send_ctl(sock_path, "toggle")
            time.sleep(0.15)
            send_ctl(sock_path, "clear")
            time.sleep(0.15)

            # 5. Wait past mid-run swapchain recreation (~frame 70 @ 30ms = ~2.1s), then trigger scan #2 via control socket!
            time.sleep(2.2)
            send_ctl(sock_path, "scan")
            print("[E2E] Sent post-resize 'scan' via control socket", flush=True)

            stdout, stderr = app.communicate(timeout=20)
            print("[E2E] test_vk_app exit code:", app.returncode, flush=True)
            if app.returncode != 0:
                print("--- STDOUT ---\n", stdout)
                print("--- STDERR ---\n", stderr)
                return 1

            # 6. Verify ZERO Vulkan Validation Layer errors!
            val_errors = [
                line for line in stderr.splitlines()
                if "Validation Error" in line or "VUID-" in line
            ]
            if val_errors:
                print("[E2E] FAIL: Vulkan Validation Errors detected:")
                for err in val_errors:
                    print("  ", err)
                return 1
            print("[E2E] PASS: ZERO Vulkan Validation Layer errors!", flush=True)

            # 7. Verify captured pre-overlay frame content
            assert len(reader.received_frames) >= 2, (
                f"Expected >= 2 captures (pre-resize X11 + post-resize control socket), got {len(reader.received_frames)}"
            )
            f0 = reader.received_frames[0]
            assert f0["width"] == 800 and f0["height"] == 400, f"Unexpected capture dims: {f0}"
            assert f0["white_pixels"] > 500, f"Expected crisp white text pixels in capture, got {f0['white_pixels']}"
            assert f0["green_badge_pixels"] == 0, (
                f"Pre-overlay capture should NOT contain status badge pixels, got {f0['green_badge_pixels']}"
            )

            # 8. Verify rendered post-overlay BMP contains LightSkyBlue translated text & IndianRed 'D' badge!
            ow, oh, orows = parse_bmp_rgb(overlay_bmp.read_bytes())
            assert ow == 800 and oh == 400
            skyblue_pixels = 0
            for y in range(150, 230):
                for x in range(110, 600):
                    r, g, b = pixel_rgb(orows, x, y)
                    # LightSkyBlue ~ (135, 206, 250)
                    if b > 200 and g > 160 and r < 180 and (b - r) > 50:
                        skyblue_pixels += 1

            red_badge_pixels = 0
            for y in range(4, 42):
                for x in range(4, 42):
                    r, g, b = pixel_rgb(orows, x, y)
                    # IndianRed ~ (204, 92, 92)
                    if r > 150 and g < 130 and b < 130 and (r - g) > 50:
                        red_badge_pixels += 1

            print(
                f"[E2E] Overlay pixel check: skyblue_translation_pixels={skyblue_pixels}, "
                f"red_done_badge_pixels={red_badge_pixels}",
                flush=True,
            )
            assert skyblue_pixels > 300, f"Expected LightSkyBlue translated overlay pixels, got {skyblue_pixels}"
            assert red_badge_pixels > 20, f"Expected IndianRed 'D' status badge pixels, got {red_badge_pixels}"
            assert "Toggled overlay text mode: source text" in stderr, "Toggle command was not logged!"
            assert "Recreated swapchain" in stdout, "Swapchain recreation did not execute!"

            print("[E2E] ALL END-TO-END VULKAN + VALIDATION + OCR PROTOCOL CHECKS PASSED!", flush=True)
            return 0
        finally:
            xvfb.terminate()
            xvfb.wait(timeout=5)
            httpd.shutdown()
            httpd.server_close()


if __name__ == "__main__":
    raise SystemExit(main())
