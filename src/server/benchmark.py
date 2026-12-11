#!/usr/bin/env python3
"""
Benchmark RapidOCR PP-OCRv5 (CUDA vs 0-VRAM CPU), local CTranslate2 INT8 translation,
and raw vs BMP bridge decode overhead on a game screenshot.
"""

import argparse
import subprocess
import time
from pathlib import Path

import cv2

from ocr_engines import RapidOCREngine, decode_image_bytes
from translators import CTranslate2OpusTranslator, LlamaCppTranslator


def gpu_vram_used_mb() -> int:
    try:
        out = subprocess.check_output(
            ["nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader,nounits"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        return int(out.splitlines()[0])
    except Exception:
        return -1


def main() -> int:
    parser = argparse.ArgumentParser(description="Benchmark InGameTranslator OCR + Translation pipeline")
    parser.add_argument(
        "--image",
        default=str(Path(__file__).resolve().parents[2] / "screenshot.png"),
        help="Path to test screenshot (default: ../screenshot.png)",
    )
    parser.add_argument("--source-lang", default="es")
    parser.add_argument("--dest-lang", default="en")
    parser.add_argument("--runs", type=int, default=8)
    parser.add_argument("--max-vram-mb", type=int, default=1024)
    parser.add_argument(
        "--include-llama",
        action="store_true",
        help="Also benchmark in-process llama.cpp (HY-MT1.5-1.8B-Q4_K_M.gguf)",
    )
    args = parser.parse_args()

    img = cv2.imread(args.image)
    if img is None:
        raise SystemExit(f"Could not read image: {args.image}")
    h, w = img.shape[:2]
    print(f"Benchmark image: {args.image} ({w}x{h})")

    # 1. Bridge decode overhead
    _, bmp = cv2.imencode(".bmp", img)
    bmp_bytes = bmp.tobytes()
    raw_bytes = img.tobytes()

    t0 = time.perf_counter()
    for _ in range(20):
        decode_image_bytes(bmp_bytes)
    bmp_ms = (time.perf_counter() - t0) * 1000.0 / 20.0

    t0 = time.perf_counter()
    for _ in range(20):
        decode_image_bytes(raw_bytes, raw_width=w, raw_height=h, raw_format="bgr24")
    raw_ms = (time.perf_counter() - t0) * 1000.0 / 20.0
    print(
        f"\n[Bridge Decode] BMP={bmp_ms:.2f} ms ({len(bmp_bytes) / 1e6:.2f} MB) | Raw zero-copy={raw_ms:.4f} ms"
    )

    # 2. OCR benchmark (auto CUDA with VRAM cap + CPU)
    for dev in ("auto", "cpu"):
        v0 = gpu_vram_used_mb()
        eng = RapidOCREngine(source_lang=args.source_lang, device=dev, max_vram_mb=args.max_vram_mb)
        items = eng.readtext(img)  # warmup
        v1 = gpu_vram_used_mb()
        times = []
        for _ in range(args.runs):
            t = time.perf_counter()
            items = eng.readtext(img)
            times.append((time.perf_counter() - t) * 1000.0)
        times.sort()
        med = times[len(times) // 2]
        vram_delta = max(0, v1 - v0) if (v0 >= 0 and v1 >= 0) else 0
        print(
            f"\n[OCR {eng.name}] median={med:.1f} ms (min={times[0]:.1f} ms) | "
            f"VRAM delta=+{vram_delta} MiB | boxes={len(items)}"
        )

    # 3. Local CTranslate2 INT8 translation benchmark (0 MiB VRAM on CPU)
    tr = CTranslate2OpusTranslator(source_lang=args.source_lang, dest_lang=args.dest_lang, device="cpu")
    samples = [
        "Personal de Vault-Tec",
        "No te preocupes. En cuanto instalemos los últimos, cerraremos esa puerta para mantener fuera esa molesta radiación.",
        "Presiona E para abrir la puerta.",
    ]
    _ = tr.translate_batch_uncached([samples[0]])  # warmup
    times = []
    for _ in range(args.runs):
        t = time.perf_counter()
        outs = tr.translate_batch_uncached(samples)
        times.append((time.perf_counter() - t) * 1000.0)
    times.sort()
    print(
        f"\n[Translator {tr.name}] batch({len(samples)} lines) median={times[len(times) // 2]:.1f} ms (0 MiB VRAM)"
    )
    for s, o in zip(samples, outs, strict=True):
        print(f"  {s!r} -> {o!r}")

    if args.include_llama:
        llama_tr = LlamaCppTranslator(source_lang=args.source_lang, dest_lang=args.dest_lang)
        _ = llama_tr.translate_batch_uncached([samples[0]])  # warmup
        llama_times = []
        llama_outs = []
        for _ in range(min(args.runs, 3)):
            t = time.perf_counter()
            llama_outs = llama_tr.translate_batch_uncached(samples)
            llama_times.append((time.perf_counter() - t) * 1000.0)
        llama_times.sort()
        print(
            f"\n[Translator {llama_tr.name}] batch({len(samples)} lines) "
            f"median={llama_times[len(llama_times) // 2]:.1f} ms"
        )
        for s, o in zip(samples, llama_outs, strict=True):
            print(f"  {s!r} -> {o!r}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
