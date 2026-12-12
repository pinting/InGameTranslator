#!/usr/bin/env python3
"""End-to-end test of the Direct3D proxy DLLs on the Windows build VM.

For every architecture and API it stages test_dx_app.exe next to one proxy DLL, runs it on the
VM's desktop session (scripts/winvm.sh interactive) against a mock translation server reached
through a reverse SSH tunnel, and verifies:
  * a captured frame arrives with the app's white block in it
  * the overlay is drawn into the presented image (dump_overlay)

Usage: run_dx_test.py [x64] [x86] [--api 9,10,11,12]   (build first: make windows)
"""

import argparse
import shutil
import subprocess
import sys
import time
from pathlib import Path

from igt_test_support import APP_H, APP_W, MockServer, count_pixels, is_translation_blue, start_mock_server

REPO_ROOT = Path(__file__).resolve().parents[3]
WINVM = str(REPO_ROOT / "scripts" / "winvm.sh")
PORT = 18888
FRAMES = 240


def winvm(*args, check=True):
    return subprocess.run([WINVM, *args], text=True, capture_output=True, check=check)


# DXVK translates these Direct3D versions to Vulkan; it needs these of its DLLs.
DXVK_DLLS = {9: ["d3d9.dll"], 10: ["d3d10core.dll", "d3d11.dll", "dxgi.dll"], 11: ["d3d11.dll", "dxgi.dll"]}


def run_case(arch: str, api: int, dxvk: bool = False) -> bool:
    # The VM sees the repo through the VMware shared folder: stage, run and read results in place.
    name = f"{arch}-d3d{api}" + ("-dxvk" if dxvk else "")
    stage = REPO_ROOT / "build" / "dxtest" / name
    shutil.rmtree(stage, ignore_errors=True)
    stage.mkdir(parents=True)
    build = REPO_ROOT / "build" / f"win-{arch}" / "src" / "client"
    shutil.copy(build / "test_dx_app.exe", stage)
    if dxvk:
        # The Vulkan route: DXVK's DLLs + the drop-in vulkan-1.dll that loads our layer.
        dxvk_dir = REPO_ROOT / "build" / "deps" / "dxvk" / ("x64" if arch == "x64" else "x32")
        for dll in DXVK_DLLS[api]:
            shutil.copy(dxvk_dir / dll, stage)
        for f in ("vulkan-1.dll", "igt_layer.dll", "igt_layer.json"):
            shutil.copy(build / f, stage)
    else:
        shutil.copy(build / f"d3d{api}.dll", stage)
    (stage / "run.bat").write_text("\r\n".join([
        "@echo off",
        "pushd %~dp0",
        f"set INGAME_TRANSLATOR_PORT={PORT}",
        "set INGAME_TRANSLATOR_DEBUG=1",
        "set INGAME_TRANSLATOR_LOG_FILE=%~dp0ingame_translator.log",
        "set INGAME_TRANSLATOR_INTERVAL_MS=200",
        "set INGAME_TRANSLATOR_WIN_W=460",
        "set INGAME_TRANSLATOR_WIN_H=210",
        "set INGAME_TRANSLATOR_DUMP_OVERLAY=%~dp0overlay.bmp",
        f"test_dx_app.exe {api} {FRAMES}",
        "echo exit=%errorlevel%",
    ]) + "\r\n")
    before = len(MockServer.frames)
    out = winvm("interactive", str(stage / "run.bat"), "90", check=False).stdout
    frames = MockServer.frames[before:]

    ok = True

    def check(cond, what):
        nonlocal ok
        print(f"  [{'ok' if cond else 'FAIL'}] {what}")
        ok &= bool(cond)

    print(f"== {name}")
    check("exit=0" in out, "app ran to completion")
    check(frames and (frames[0]["w"], frames[0]["h"]) == (APP_W, APP_H), f"frame captured {frames[:1]}")
    check(frames and frames[0]["white"] > 10000, "captured frame contains the white block")
    dump = stage / "overlay.bmp"
    blue = count_pixels(dump, (320, 170, 790, 390), is_translation_blue) if dump.exists() else 0
    check(blue > 200, f"overlay drawn into the presented frame ({blue} translation pixels)")
    if not ok:
        log = stage / "ingame_translator.log"
        print(out, log.read_text(errors="replace") if log.exists() else "(no log)")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("arch", nargs="*", default=["x64", "x86"])
    ap.add_argument("--api", default=None, help="comma-separated Direct3D versions")
    ap.add_argument("--dxvk", action="store_true", help="run through DXVK + the Vulkan layer (needs Vulkan on the VM)")
    args = ap.parse_args()

    httpd = start_mock_server(PORT)
    tunnel = subprocess.Popen([WINVM, "tunnel", str(PORT)])
    time.sleep(1.5)
    try:
        apis = args.api or ("9,10,11" if args.dxvk else "9,10,11,12")
        results = [run_case(arch, int(api), args.dxvk) for arch in args.arch for api in apis.split(",")]
    finally:
        tunnel.terminate()
        httpd.shutdown()
    print(f"{sum(results)}/{len(results)} Direct3D cases passed")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
