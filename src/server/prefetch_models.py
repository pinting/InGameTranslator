#!/usr/bin/env python3
"""
Prefetch all OCR (RapidOCR PP-OCRv5) and translation (llama.cpp GGUF + CTranslate2 INT8)
models into the local gitignored `models/` folder so the server starts instantly and runs offline.
"""

from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

_SERVER_DIR = str(Path(__file__).resolve().parent)
if _SERVER_DIR not in sys.path:
    sys.path.insert(0, _SERVER_DIR)

from cuda_runtime import get_default_models_dir  # noqa: E402
from ocr_engines import RapidOCREngine  # noqa: E402
from translators import (  # noqa: E402
    DEFAULT_LLAMA_FILE,
    DEFAULT_LLAMA_REPO,
    CTranslate2OpusTranslator,
)


def prefetch_gguf(models_dir: Path, repo_id: str, filename: str) -> Path:
    gguf_dir = models_dir / "gguf"
    gguf_dir.mkdir(parents=True, exist_ok=True)
    target = gguf_dir / filename
    if target.is_file() and target.stat().st_size > 1_000_000:
        print(f"[Prefetch] GGUF already present: {target} ({target.stat().st_size / 1e6:.1f} MB)")
        return target

    from huggingface_hub import hf_hub_download, try_to_load_from_cache

    cached = try_to_load_from_cache(repo_id=repo_id, filename=filename)
    if isinstance(cached, str) and Path(cached).is_file():
        print(f"[Prefetch] Copying cached GGUF {repo_id}/{filename} -> {target}...")
        shutil.copy2(cached, target)
    else:
        print(f"[Prefetch] Downloading GGUF {repo_id}/{filename} -> {target}...")
        hf_hub_download(repo_id=repo_id, filename=filename, local_dir=str(gguf_dir))
    print(f"[Prefetch] Ready: {target} ({target.stat().st_size / 1e6:.1f} MB)")
    return target


def prefetch_rapidocr(models_dir: Path, source_lang: str) -> Path:
    import cv2
    import numpy as np

    rapidocr_dir = models_dir / "rapidocr"
    rapidocr_dir.mkdir(parents=True, exist_ok=True)
    print(f"[Prefetch] Ensuring RapidOCR PP-OCRv5 models for '{source_lang}' in {rapidocr_dir}...")
    # Instantiate on CPU and run one synthetic probe so both det and rec ONNX files are downloaded
    eng = RapidOCREngine(source_lang=source_lang, device="cpu", models_dir=models_dir)
    probe = np.full((128, 384, 3), 24, dtype=np.uint8)
    cv2.putText(probe, "HELLO WORLD", (24, 80), cv2.FONT_HERSHEY_SIMPLEX, 1.4, (255, 255, 255), 3)
    _ = eng.readtext(probe)
    for f in sorted(rapidocr_dir.glob("*.onnx")):
        print(f"[Prefetch] Ready: {f} ({f.stat().st_size / 1e6:.1f} MB)")
    return rapidocr_dir


def prefetch_ct2(models_dir: Path, source_lang: str, dest_lang: str) -> Path:
    ct2_dir = models_dir / "ct2"
    ct2_dir.mkdir(parents=True, exist_ok=True)
    print(f"[Prefetch] Ensuring CTranslate2 INT8 model ({source_lang}->{dest_lang}) in {ct2_dir}...")
    tr = CTranslate2OpusTranslator(
        source_lang=source_lang,
        dest_lang=dest_lang,
        device="cpu",
        cache_dir=str(ct2_dir),
    )
    tr.ensure_loaded()
    total_mb = sum(p.stat().st_size for p in ct2_dir.rglob("*") if p.is_file()) / 1e6
    print(f"[Prefetch] Ready: {ct2_dir} ({total_mb:.1f} MB total)")
    return ct2_dir


def prefetch_all(
    models_dir: Path | None = None,
    source_lang: str = "es",
    dest_lang: str = "en",
    llama_repo: str = DEFAULT_LLAMA_REPO,
    llama_file: str = DEFAULT_LLAMA_FILE,
    include_ct2: bool = True,
) -> Path:
    root = (models_dir or get_default_models_dir()).resolve()
    root.mkdir(parents=True, exist_ok=True)
    print(f"[Prefetch] Target models directory: {root}")
    prefetch_gguf(root, llama_repo, llama_file)
    prefetch_rapidocr(root, source_lang)
    if include_ct2:
        try:
            prefetch_ct2(root, source_lang, dest_lang)
        except Exception as exc:
            print(f"[Prefetch] Optional CTranslate2 prefetch skipped ({exc})")
    total_mb = sum(p.stat().st_size for p in root.rglob("*") if p.is_file()) / 1e6
    print(f"[Prefetch] All models prefetched in {root} ({total_mb:.1f} MB total)")
    return root


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Prefetch InGameTranslator OCR and translation models into models/"
    )
    parser.add_argument(
        "--models-dir",
        default=None,
        help="Destination models directory (default: <repo>/models or IGT_MODELS_DIR)",
    )
    parser.add_argument("--source-lang", default="es")
    parser.add_argument("--dest-lang", default="en")
    parser.add_argument("--llama-repo", default=DEFAULT_LLAMA_REPO)
    parser.add_argument("--llama-file", default=DEFAULT_LLAMA_FILE)
    parser.add_argument(
        "--skip-ct2",
        action="store_true",
        help="Skip prefetching optional CTranslate2 Opus-MT INT8 fallback model",
    )
    args = parser.parse_args()
    prefetch_all(
        models_dir=Path(args.models_dir) if args.models_dir else None,
        source_lang=args.source_lang,
        dest_lang=args.dest_lang,
        llama_repo=args.llama_repo,
        llama_file=args.llama_file,
        include_ct2=not args.skip_ct2,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
