#!/usr/bin/env python3
"""End-to-end test of VK_LAYER_INGAME_TRANSLATOR (Linux, headless).

Runs test_vk_app on Mesa lavapipe under Xvfb with the layer and VK_LAYER_KHRONOS_validation,
against an in-process mock translation server, and verifies:
  * automatic capture posts a raw BGR24 frame that contains the app's white text
  * frame-diff skips unchanged frames
  * hotkeys (X11) and control-socket commands work, including across swapchain recreation
  * the ImGui feed is drawn into the presented image (overlay dump)
  * zero validation errors

Usage: run_e2e_test.py [BUILD_DIR]   (default: build/linux)
"""

import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from igt_test_support import APP_H, APP_W, MockServer, count_pixels, is_translation_blue, read_bmp, start_mock_server

REPO_ROOT = Path(__file__).resolve().parents[3]


def send_ctl(path: str, cmd: str):
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
        s.sendto(cmd.encode(), path)


def wait_for(cond, timeout, proc=None):
    deadline = time.time() + timeout
    while time.time() < deadline and not cond():
        if proc is not None and proc.poll() is not None:
            break
        time.sleep(0.05)
    return cond()


def main() -> int:
    build = Path(sys.argv[1] if len(sys.argv) > 1 else REPO_ROOT / "build" / "linux").resolve()
    client = build / "src" / "client"
    app_bin = client / "test_vk_app"
    for f in (app_bin, client / "igt_layer.json"):
        assert f.exists(), f"missing {f} (build first: make linux)"
    for tool in ("Xvfb", "xdotool"):
        assert shutil.which(tool), f"{tool} is required"

    httpd = start_mock_server()
    display = ":97"
    xvfb = subprocess.Popen(["Xvfb", display, "-screen", "0", "1024x768x24"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.5)

    with tempfile.TemporaryDirectory(prefix="igt_e2e_") as tmp:
        sock = f"{tmp}/igt.sock"
        overlay_bmp = Path(tmp) / "overlay.bmp"
        env = dict(os.environ,
                   DISPLAY=display,
                   VK_ICD_FILENAMES="/usr/share/vulkan/icd.d/lvp_icd.json",
                   VK_ADD_IMPLICIT_LAYER_PATH=str(client),
                   ENABLE_INGAME_TRANSLATOR="1",
                   VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
                   INGAME_TRANSLATOR_HOST="127.0.0.1",
                   INGAME_TRANSLATOR_PORT=str(httpd.server_address[1]),
                   INGAME_TRANSLATOR_CONTROL_SOCKET=sock,
                   INGAME_TRANSLATOR_GUI_MODE="feed",
                   INGAME_TRANSLATOR_AUTO_SCAN="1",
                   INGAME_TRANSLATOR_INTERVAL_MS="200",
                   INGAME_TRANSLATOR_WIN_W="460",
                   INGAME_TRANSLATOR_WIN_H="210",
                   INGAME_TRANSLATOR_DEBUG="1",
                   INGAME_TRANSLATOR_DUMP_OVERLAY=str(overlay_bmp))
        app = subprocess.Popen([str(app_bin), "--frames", "160", "--sleep-ms", "25", "--test-resize"],
                               env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            ok = wait_for(lambda: MockServer.frames and overlay_bmp.exists(), 15, app)
            if not ok:
                app.terminate()
                out, err = app.communicate(timeout=10)
                print(f"--- stdout ---\n{out}\n--- stderr ---\n{err}")
                print("FAIL: no automatic capture / overlay dump")
                return 1
            print(f"[e2e] first capture: {MockServer.frames[0]}")

            before = len(MockServer.frames)
            time.sleep(0.7)
            assert len(MockServer.frames) == before, "frame diff did not skip static frames"
            print("[e2e] frame diff skipped static frames")

            # Keys are polled once per frame: hold the key like a human would.
            subprocess.run(["xdotool", "keydown", "h", "sleep", "0.15", "keyup", "h"], env=env, check=True)
            time.sleep(0.15)
            for cmd in ("mode", "mode", "mode", "interact", "clear"):
                send_ctl(sock, cmd)
                time.sleep(0.12)
            time.sleep(1.8)  # past the swapchain recreation (~frame 80)
            send_ctl(sock, "force_scan")

            out, err = app.communicate(timeout=30)
        finally:
            if app.poll() is None:
                app.kill()
            xvfb.terminate()
            httpd.shutdown()

        if app.returncode != 0:
            print(f"--- stdout ---\n{out}\n--- stderr ---\n{err}")
            print(f"FAIL: app exited with {app.returncode}")
            return 1
        errors = [l for l in err.splitlines() if "Validation Error" in l or "VUID-" in l]
        if errors:
            print("FAIL: validation errors:\n  " + "\n  ".join(errors))
            return 1
        print("[e2e] zero validation errors")

        first = MockServer.frames[0]
        assert (first["w"], first["h"]) == (APP_W, APP_H), first
        assert first["white"] > 500, f"captured frame lacks the white text: {first}"
        assert len(MockServer.frames) >= 2, "force_scan after resize never reached the server"
        assert MockServer.resets >= 1, "clear did not reset the server"
        for needle in ("Dear ImGui Vulkan overlay initialized", "Toggled feed source text",
                       "ImGui mouse interaction: ON", "GUI mode: Overlay"):
            assert needle in err, f"missing log line: {needle}\n" + "\n".join(l for l in err.splitlines() if "InGameTranslator" in l)
        assert "Recreated swapchain" in out

        if os.environ.get("IGT_E2E_KEEP"):  # keep the overlay screenshot for inspection
            shutil.copy(overlay_bmp, os.environ["IGT_E2E_KEEP"])
        w, h, _ = read_bmp(overlay_bmp)
        assert (w, h) == (APP_W, APP_H)
        blue = count_pixels(overlay_bmp, (320, 170, 790, 390), is_translation_blue)
        print(f"[e2e] translation-coloured pixels in the feed window: {blue}")
        assert blue > 200, "ImGui feed window not visible in the presented image"

    print("[e2e] ALL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
