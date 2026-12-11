"""CUDA / cuDNN runtime library discovery for Linux and Windows portable/venv installs."""

from __future__ import annotations

import ctypes
import glob
import os
import sys
from pathlib import Path

_INITIALIZED = False


def get_default_models_dir() -> Path:
    """
    Resolve the gitignored local models/ directory.

    Priority:
    1. IGT_MODELS_DIR environment variable (if set)
    2. Existing models/ in parent of server/ (bundle) or repo root (src/server/)
    """
    env_dir = os.environ.get("IGT_MODELS_DIR", "").strip()
    if env_dir:
        return Path(env_dir).expanduser().resolve()
    here = Path(__file__).resolve()
    for root in (here.parents[1], here.parents[2]):
        candidate = root / "models"
        if candidate.is_dir():
            return candidate.resolve()
    fallback_root = here.parents[2] if here.parents[1].name == "src" else here.parents[1]
    return (fallback_root / "models").resolve()


def ensure_cuda_runtime_loaded() -> list[str]:
    """
    Make pip/uv-installed NVIDIA CUDA & cuDNN shared libraries discoverable by both
    ONNX Runtime (RapidOCR CUDA EP) and llama-cpp-python on Linux and Windows.

    Returns a list of directories/libraries registered.
    """
    global _INITIALIZED
    if _INITIALIZED:
        return []
    _INITIALIZED = True

    loaded: list[str] = []

    # Candidate site-packages roots (venv + portable bundle lib/)
    roots: list[Path] = []
    for p in sys.path:
        if not p:
            continue
        path = Path(p)
        if (path / "nvidia").is_dir():
            roots.append(path / "nvidia")
        if (path / "llama_cpp" / "lib").is_dir():
            roots.append(path / "llama_cpp" / "lib")

    # De-duplicate while preserving order
    seen: set[Path] = set()
    unique_roots: list[Path] = []
    for r in roots:
        try:
            res = r.resolve()
        except OSError:
            res = r
        if res not in seen:
            seen.add(res)
            unique_roots.append(res)

    if sys.platform == "win32":
        add_dll_dir = getattr(os, "add_dll_directory", None)
        path_entries: list[str] = []
        for root in unique_roots:
            candidate_dirs = [root]
            if root.name == "nvidia":
                candidate_dirs = [
                    p for pattern in ("*/bin", "*/bin/*") for p in root.glob(pattern) if p.is_dir()
                ]
            for d in candidate_dirs:
                s = str(d)
                if add_dll_dir is not None:
                    try:
                        add_dll_dir(s)
                        loaded.append(s)
                    except OSError:
                        pass
                path_entries.append(s)
        if path_entries:
            os.environ["PATH"] = os.pathsep.join(path_entries) + os.pathsep + os.environ.get("PATH", "")
    elif sys.platform.startswith("linux"):
        # Preload core CUDA/cuDNN libs with RTLD_GLOBAL so dlopen('libcudnn.so') in ORT succeeds
        preferred_order = [
            "libcudart.so*",
            "libnvrtc.so*",
            "libcublasLt.so*",
            "libcublas.so*",
            "libcufft.so*",
            "libcurand.so*",
            "libcudnn.so*",
            "libcudnn_ops.so*",
            "libcudnn_cnn.so*",
            "libcudnn_adv.so*",
            "libcudnn_graph.so*",
            "libcudnn_engines_runtime_compiled.so*",
            "libcudnn_engines_precompiled.so*",
            "libcudnn_heuristic.so*",
        ]
        lib_dirs: list[Path] = []
        for root in unique_roots:
            if root.name == "nvidia":
                lib_dirs.extend(p for p in root.glob("*/lib") if p.is_dir())
            else:
                lib_dirs.append(root)

        # Also update LD_LIBRARY_PATH for any child subprocesses (e.g. llama-server)
        if lib_dirs:
            extra = os.pathsep.join(str(d) for d in lib_dirs)
            cur = os.environ.get("LD_LIBRARY_PATH", "")
            os.environ["LD_LIBRARY_PATH"] = f"{extra}{os.pathsep}{cur}" if cur else extra

        loaded_files: set[str] = set()
        for pattern in preferred_order:
            for d in lib_dirs:
                matches = sorted(glob.glob(str(d / pattern)))
                for m in matches:
                    if m in loaded_files:
                        continue
                    try:
                        ctypes.CDLL(m, mode=ctypes.RTLD_GLOBAL)
                        loaded_files.add(m)
                        loaded.append(m)
                    except OSError:
                        pass

    return loaded
