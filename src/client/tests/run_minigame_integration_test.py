#!/usr/bin/env python3
"""
Full integration test: the real server (build/server-linux, PP-OCRv5 + opus-mt es->en) and the
Vulkan mini-game (mini_game_demo) under Xvfb with Mesa lavapipe, the layer and the Khronos
validation layer. The game cycles through 3 Spanish dialogue scenes; the test checks that every
scene is read and translated, HUD noise is filtered and the validation layer stays silent.
"""

import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def main() -> int:
    build_dir = REPO_ROOT / "build" / "linux" / "src" / "client"
    game_bin = build_dir / "mini_game_demo"
    server_bin = REPO_ROOT / "build" / "server-linux" / "release" / "igt-server"
    for f in (game_bin, server_bin):
        assert f.exists(), f"Missing {f}: run 'make linux' first."

    with tempfile.TemporaryDirectory(prefix="igt_minigame_") as tmpdir:
        tmp = Path(tmpdir)
        report_txt = tmp / "report.txt"
        overlay_bmp = tmp / "minigame_overlay.bmp"
        sock_path = str(tmp / "minigame.sock")

        # 1. Real server, CPU only.
        port = free_port()
        server = subprocess.Popen(
            [str(server_bin), "--host", "127.0.0.1", "--port", str(port), "--report", str(report_txt)],
            stdout=subprocess.DEVNULL,
        )
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        print(f"[INT] Server listening on 127.0.0.1:{port}", flush=True)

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
                    "INGAME_TRANSLATOR_GUI_MODE": "feed",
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

            # 4. Every scene read and translated
            assert report_txt.exists(), "The server wrote no report"
            report = report_txt.read_text(encoding="utf-8")
            print("\n=== SERVER REPORT ===")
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

            print(
                "[INT] ALL CHECKS PASSED",
                flush=True,
            )
            return 0
        finally:
            xvfb.terminate()
            xvfb.wait(timeout=5)
            server.terminate()
            server.wait(timeout=5)


if __name__ == "__main__":
    raise SystemExit(main())
