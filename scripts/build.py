#!/usr/bin/env python3
"""
Build self-contained, single-command NVIDIA CUDA 13.5 InGameTranslator release bundles
for BOTH Linux x64 and Windows x64 (built on Linux and cross-built to Windows!).

Each bundle contains:
  - Relocatable standalone CPython 3.12 runtime (python-build-standalone)
  - Platform-specific Python wheels (RapidOCR, ONNX Runtime GPU + CUDA 13 / cuDNN 9,
    CTranslate2, Transformers, OpenCV, NumPy, deep-translator, huggingface-hub)
  - Official ggml-org/llama.cpp NVIDIA CUDA 13.5 llama-server + CUDA runtime libs
  - Prefetched offline models/ (HY-MT1.5-1.8B-Q4_K_M.gguf, RapidOCR PP-OCRv5 ONNX, CT2 INT8)
  - Prebuilt client (.so on Linux, .dll on Windows)
  - server/ and single-command launcher (run_server.sh / run_server.bat)
"""

from __future__ import annotations

import argparse
import os
import shutil
import stat
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parents[1]
DIST_DIR = ROOT_DIR / "dist"
CACHE_DIR = DIST_DIR / ".cache"

LLAMA_CPP_RELEASE = "b13171"
PYTHON_VERSION = "3.12"

STANDALONE_PYTHON_URLS: dict[str, str] = {
    "linux": (
        "https://releases.astral.sh/github/python-build-standalone/releases/download/"
        "20261124/cpython-3.12.16%2B20261124-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz"
    ),
    "windows": (
        "https://releases.astral.sh/github/python-build-standalone/releases/download/"
        "20261124/cpython-3.12.16%2B20261124-x86_64-pc-windows-msvc-install_only_stripped.tar.gz"
    ),
}

LLAMA_CPP_ASSETS: dict[str, list[str]] = {
    "linux": [
        f"https://github.com/ggml-org/llama.cpp/releases/download/{LLAMA_CPP_RELEASE}/"
        f"llama-{LLAMA_CPP_RELEASE}-bin-ubuntu-cuda-13.5-x64.tar.gz",
        f"https://github.com/ggml-org/llama.cpp/releases/download/{LLAMA_CPP_RELEASE}/"
        f"cudart-llama-{LLAMA_CPP_RELEASE}-bin-ubuntu-cuda-13.5-x64.tar.gz",
    ],
    "windows": [
        f"https://github.com/ggml-org/llama.cpp/releases/download/{LLAMA_CPP_RELEASE}/"
        f"llama-{LLAMA_CPP_RELEASE}-bin-win-cuda-13.5-x64.zip",
        f"https://github.com/ggml-org/llama.cpp/releases/download/{LLAMA_CPP_RELEASE}/"
        "cudart-llama-bin-win-cuda-13.5-x64.zip",
    ],
}

UV_PLATFORMS: dict[str, str] = {
    "linux": "x86_64-unknown-linux-gnu",
    "windows": "x86_64-pc-windows-msvc",
}

BUNDLE_PACKAGES = [
    "ctranslate2>=4.5.0",
    "deep-translator>=1.11.4",
    "huggingface-hub>=0.25.0",
    "numpy>=1.26.0",
    "onnxruntime-gpu[cuda,cudnn]>=1.24.0",
    "opencv-python-headless>=4.10.0",
    "rapidocr>=3.4.0",
    "sentencepiece>=0.2.0",
    "transformers>=4.45.0",
]

SERVER_FILES = [
    "__init__.py",
    "cuda_runtime.py",
    "ocr_engines.py",
    "prefetch_models.py",
    "server.py",
    "text_tracker.py",
    "translators.py",
]


def download_cached(url: str) -> Path:
    CACHE_DIR.mkdir(parents=True, exist_ok=True)
    name = url.rsplit("/", 1)[-1].replace("%2B", "+")
    dest = CACHE_DIR / name
    if dest.is_file() and dest.stat().st_size > 100_000:
        print(f"[Build] Using cached {dest.name} ({dest.stat().st_size / 1e6:.1f} MB)", flush=True)
        return dest

    tmp = dest.with_suffix(dest.suffix + ".part")
    print(f"[Build] Downloading {url}...", flush=True)
    req = urllib.request.Request(url, headers={"User-Agent": "InGameTranslator-Builder"})
    with urllib.request.urlopen(req, timeout=120) as resp, open(tmp, "wb") as out:
        shutil.copyfileobj(resp, out, length=1024 * 1024)
    tmp.replace(dest)
    print(f"[Build] Downloaded {dest.name} ({dest.stat().st_size / 1e6:.1f} MB)", flush=True)
    return dest


def extract_python(archive: Path, bundle_dir: Path) -> None:
    target = bundle_dir / "python"
    if target.exists():
        shutil.rmtree(target)
    print(f"[Build] Extracting standalone Python -> {target}...", flush=True)
    with tarfile.open(archive, "r:gz") as tf:
        tf.extractall(bundle_dir, filter="data")
    if not target.is_dir():
        raise RuntimeError(f"Expected 'python/' directory after extracting {archive}")


def extract_llama_cpp(archives: list[Path], target_os: str, bundle_dir: Path) -> None:
    rt_dir = bundle_dir / "runtime" / "llama-cpp"
    if rt_dir.exists():
        shutil.rmtree(rt_dir)
    rt_dir.mkdir(parents=True, exist_ok=True)

    keep_exe = "llama-server.exe" if target_os == "windows" else "llama-server"
    print(f"[Build] Extracting NVIDIA CUDA 13.5 llama.cpp ({LLAMA_CPP_RELEASE}) -> {rt_dir}...", flush=True)

    def should_keep(filename: str) -> bool:
        low = filename.lower()
        if low == keep_exe:
            return True
        if target_os == "windows":
            return low.endswith(".dll")
        return ".so" in low

    for arc in archives:
        if arc.suffix == ".zip":
            with zipfile.ZipFile(arc, "r") as zf:
                for info in zf.infolist():
                    if info.is_dir():
                        continue
                    fname = Path(info.filename).name
                    if not should_keep(fname):
                        continue
                    dest = rt_dir / fname
                    with zf.open(info, "r") as src, open(dest, "wb") as dst:
                        shutil.copyfileobj(src, dst)
        else:
            with tarfile.open(arc, "r:gz") as tf:
                for member in tf.getmembers():
                    if member.isdir():
                        continue
                    fname = Path(member.name).name
                    if not should_keep(fname):
                        continue
                    dest = rt_dir / fname
                    if member.issym() or member.islnk():
                        target_name = Path(member.linkname).name
                        if dest.exists() or dest.is_symlink():
                            dest.unlink()
                        os.symlink(target_name, dest)
                    else:
                        extracted = tf.extractfile(member)
                        if extracted is None:
                            continue
                        with extracted, open(dest, "wb") as dst:
                            shutil.copyfileobj(extracted, dst)
                        if fname == keep_exe:
                            dest.chmod(dest.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    exe_path = rt_dir / keep_exe
    if not exe_path.is_file():
        raise RuntimeError(f"Missing {keep_exe} after extracting llama.cpp archives into {rt_dir}")
    count = sum(1 for _ in rt_dir.iterdir())
    print(f"[Build] Installed {keep_exe} + {count - 1} runtime libraries in {rt_dir}", flush=True)


def install_site_packages(target_os: str, bundle_dir: Path) -> None:
    sp_dir = bundle_dir / "site-packages"
    if sp_dir.exists():
        shutil.rmtree(sp_dir)
    sp_dir.mkdir(parents=True, exist_ok=True)

    uv_bin = shutil.which("uv")
    if not uv_bin:
        raise RuntimeError("'uv' executable not found on PATH")

    cmd = [
        uv_bin,
        "pip",
        "install",
        "--target",
        str(sp_dir),
        "--python-platform",
        UV_PLATFORMS[target_os],
        "--python-version",
        PYTHON_VERSION,
        "--only-binary",
        ":all:",
        *BUNDLE_PACKAGES,
    ]
    print(f"[Build] Installing {target_os} x64 Python + CUDA 13 wheels -> {sp_dir}...", flush=True)
    subprocess.run(cmd, check=True)


def copy_server_and_models(bundle_dir: Path, models_dir: Path, link_models: bool) -> None:
    srv_dst = bundle_dir / "server"
    if srv_dst.exists():
        shutil.rmtree(srv_dst)
    legacy_srv = bundle_dir / "Server"
    if legacy_srv.exists():
        shutil.rmtree(legacy_srv)
    srv_dst.mkdir(parents=True, exist_ok=True)
    for fname in SERVER_FILES:
        shutil.copy2(ROOT_DIR / "src" / "server" / fname, srv_dst / fname)

    models_dst = bundle_dir / "models"
    if models_dst.exists() or models_dst.is_symlink():
        if models_dst.is_symlink():
            models_dst.unlink()
        else:
            shutil.rmtree(models_dst)

    print(f"[Build] Populating prefetched models/ -> {models_dst}...", flush=True)
    if link_models and sys.platform != "win32":
        # Hardlink files on the same filesystem so bundles are 100% standalone copies without duplicating 1.2 GB
        for src in models_dir.rglob("*"):
            rel = src.relative_to(models_dir)
            dst = models_dst / rel
            if src.is_dir():
                dst.mkdir(parents=True, exist_ok=True)
            elif src.is_file():
                dst.parent.mkdir(parents=True, exist_ok=True)
                try:
                    os.link(src, dst)
                except OSError:
                    shutil.copy2(src, dst)
    else:
        shutil.copytree(models_dir, models_dst)


def copy_injected_client(target_os: str, bundle_dir: Path) -> None:
    client_dst = bundle_dir / "client"
    if client_dst.exists():
        shutil.rmtree(client_dst)
    client_dst.mkdir(parents=True, exist_ok=True)
    for legacy_name in ("VulkanLayer", "InjectedClient"):
        legacy_dst = bundle_dir / legacy_name
        if legacy_dst.exists():
            shutil.rmtree(legacy_dst)

    if target_os == "linux":
        build_dir = ROOT_DIR / "src" / "client" / "build"
        so = build_dir / "libVkLayer_ingame_translator.so"
        if not so.is_file():
            raise RuntimeError(f"Missing {so}. Run 'make -C src/clientvk linux' first.")
        shutil.copy2(so, client_dst / so.name)
        manifest_in = ROOT_DIR / "src" / "client" / "manifests" / "VkLayer_ingame_translator.json.in"
        manifest_txt = manifest_in.read_text(encoding="utf-8").replace(
            "@IGT_LAYER_LIBRARY_PATH@", "./libVkLayer_ingame_translator.so"
        )
        (client_dst / "VkLayer_ingame_translator.json").write_text(manifest_txt, encoding="utf-8")
        for script_name in ("install_layer.sh", "uninstall_layer.sh", "igt-ctl.sh"):
            script = ROOT_DIR / "src" / "client" / "scripts" / script_name
            if script.is_file():
                shutil.copy2(script, client_dst / script.name)
        print(f"[Build] Bundled Linux client: {so.name}", flush=True)
    else:
        build_dir = ROOT_DIR / "src" / "client" / "build-win"
        dll = build_dir / "VkLayer_ingame_translator.dll"
        if not dll.is_file():
            raise RuntimeError(f"Missing {dll}. Run 'make -C src/clientvk windows' first.")
        shutil.copy2(dll, client_dst / dll.name)
        manifest = build_dir / "VkLayer_ingame_translator.json"
        if not manifest.is_file():
            raise RuntimeError(f"Missing {manifest}. Run 'make -C src/clientvk windows' first.")
        shutil.copy2(manifest, client_dst / manifest.name)
        installer = ROOT_DIR / "src" / "client" / "scripts" / "install_layer_win.ps1"
        if installer.is_file():
            shutil.copy2(installer, client_dst / installer.name)
        print(f"[Build] Bundled Windows client: {dll.name}", flush=True)


def write_launcher(target_os: str, bundle_dir: Path) -> None:
    if target_os == "linux":
        launcher = bundle_dir / "run_server.sh"
        launcher.write_text(
            """#!/usr/bin/env bash
set -euo pipefail

BUNDLE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PYTHONPATH="$BUNDLE_DIR/site-packages:$BUNDLE_DIR/server${PYTHONPATH:+:$PYTHONPATH}"
export IGT_MODELS_DIR="${IGT_MODELS_DIR:-$BUNDLE_DIR/models}"

# Add bundled NVIDIA CUDA 13 + cuDNN 9 + llama.cpp shared libraries
EXTRA_LD="$BUNDLE_DIR/runtime/llama-cpp"
for d in "$BUNDLE_DIR"/site-packages/nvidia/*/lib; do
    if [[ -d "$d" ]]; then
        EXTRA_LD="$EXTRA_LD:$d"
    fi
done
export LD_LIBRARY_PATH="$EXTRA_LD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

exec "$BUNDLE_DIR/python/bin/python3" "$BUNDLE_DIR/server/server.py" --models-dir "$IGT_MODELS_DIR" "$@"
""",
            encoding="utf-8",
        )
        launcher.chmod(launcher.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    else:
        launcher = bundle_dir / "run_server.bat"
        launcher.write_text(
            """@echo off
setlocal
set "BUNDLE_DIR=%~dp0"
if "%BUNDLE_DIR:~-1%"=="\\" set "BUNDLE_DIR=%BUNDLE_DIR:~0,-1%"

set "PYTHONPATH=%BUNDLE_DIR%\\site-packages;%BUNDLE_DIR%\\server"
if "%IGT_MODELS_DIR%"=="" set "IGT_MODELS_DIR=%BUNDLE_DIR%\\models"
set "PATH=%BUNDLE_DIR%\\runtime\\llama-cpp;%PATH%"

"%BUNDLE_DIR%\\python\\python.exe" "%BUNDLE_DIR%\\server\\server.py" --models-dir "%IGT_MODELS_DIR%" %*
""",
            encoding="utf-8",
            newline="\r\n",
        )


def build_target(target_os: str, models_dir: Path, hardlink_models: bool) -> Path:
    suffix = "linux-x64" if target_os == "linux" else "win-x64"
    legacy_dir = DIST_DIR / f"ingame-translator-server-{suffix}"
    if legacy_dir.exists():
        shutil.rmtree(legacy_dir)
    bundle_dir = DIST_DIR / f"ingame-translator-{suffix}"
    bundle_dir.mkdir(parents=True, exist_ok=True)
    print(f"\n=== Building {target_os.upper()} x64 NVIDIA CUDA 13.5 Release Bundle ===", flush=True)

    py_arc = download_cached(STANDALONE_PYTHON_URLS[target_os])
    llama_arcs = [download_cached(u) for u in LLAMA_CPP_ASSETS[target_os]]

    extract_python(py_arc, bundle_dir)
    install_site_packages(target_os, bundle_dir)
    extract_llama_cpp(llama_arcs, target_os, bundle_dir)
    copy_server_and_models(bundle_dir, models_dir, link_models=hardlink_models)
    copy_injected_client(target_os, bundle_dir)
    write_launcher(target_os, bundle_dir)

    size_mb = sum(p.stat().st_size for p in bundle_dir.rglob("*") if p.is_file() and not p.is_symlink()) / 1e6
    print(f"[Build] DONE {target_os}: {bundle_dir} ({size_mb:.1f} MB)", flush=True)
    return bundle_dir


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build standalone NVIDIA CUDA 13.5 InGameTranslator release bundles for Linux and Windows"
    )
    parser.add_argument(
        "--targets",
        default="linux,windows",
        help="Comma-separated targets: linux,windows (default: linux,windows)",
    )
    parser.add_argument(
        "--models-dir",
        default=str(ROOT_DIR / "models"),
        help="Path to prefetched models/ directory (default: <repo>/models)",
    )
    parser.add_argument(
        "--copy-models",
        action="store_true",
        help="Copy model files instead of hardlinking from models/ on Linux",
    )
    args = parser.parse_args()

    models_dir = Path(args.models_dir).resolve()
    if not (models_dir / "gguf").is_dir() or not (models_dir / "rapidocr").is_dir():
        print("[Build] Prefetching models into models/ first...", flush=True)
        subprocess.run(
            [
                sys.executable,
                str(ROOT_DIR / "src" / "server" / "prefetch_models.py"),
                "--models-dir",
                str(models_dir),
            ],
            check=True,
        )

    targets = [t.strip().lower() for t in args.targets.split(",") if t.strip()]
    for t in targets:
        if t not in ("linux", "windows"):
            raise SystemExit(f"Unsupported target: {t} (expected linux or windows)")
        build_target(t, models_dir, hardlink_models=not args.copy_models)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
