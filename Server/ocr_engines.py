"""Modern OCR engine backends with strict VRAM budgeting for parallel gaming."""

from __future__ import annotations

import base64
import ctypes
import gc
import glob
import json
import os
import urllib.request
from pathlib import Path
from typing import Any

import cv2
import numpy as np

from cuda_runtime import ensure_cuda_runtime_loaded, get_default_models_dir

# Standard detection tuple: (box_4pts, text, confidence)
OcrItem = tuple[list[list[float]], str, float]


def preload_cuda_libraries() -> None:
    """Preload pip/uv-installed NVIDIA CUDA & cuDNN shared libraries so ONNX Runtime CUDA EP works cleanly."""
    ensure_cuda_runtime_loaded()
    try:
        import onnxruntime as ort

        if hasattr(ort, "preload_dlls"):
            try:
                ort.preload_dlls()
            except Exception:
                pass
        site_packages = os.path.dirname(os.path.dirname(ort.__file__))
        for pattern in (
            os.path.join(site_packages, "nvidia", "*", "lib", "libcudnn*.so*"),
            os.path.join(site_packages, "nvidia", "*", "lib", "libcublas*.so*"),
        ):
            for path in sorted(glob.glob(pattern)):
                try:
                    ctypes.CDLL(path, mode=ctypes.RTLD_GLOBAL)
                except OSError:
                    pass
    except Exception:
        pass


def decode_image_bytes(
    data: bytes,
    raw_width: int | None = None,
    raw_height: int | None = None,
    raw_format: str | None = None,
) -> np.ndarray:
    """Decode either zero-copy raw pixel buffers or standard BMP/PNG/JPEG payloads into a BGR ndarray."""
    if raw_width and raw_height and raw_format:
        fmt = raw_format.lower().strip()
        if fmt == "bgr24":
            expected = raw_width * raw_height * 3
            if len(data) < expected:
                raise ValueError(f"Truncated bgr24 payload: {len(data)} < {expected}")
            return np.frombuffer(data, dtype=np.uint8, count=expected).reshape((raw_height, raw_width, 3))
        if fmt == "rgb24":
            expected = raw_width * raw_height * 3
            if len(data) < expected:
                raise ValueError(f"Truncated rgb24 payload: {len(data)} < {expected}")
            arr = np.frombuffer(data, dtype=np.uint8, count=expected).reshape((raw_height, raw_width, 3))
            return cv2.cvtColor(arr, cv2.COLOR_RGB2BGR)
        if fmt == "bgra32":
            expected = raw_width * raw_height * 4
            if len(data) < expected:
                raise ValueError(f"Truncated bgra32 payload: {len(data)} < {expected}")
            arr = np.frombuffer(data, dtype=np.uint8, count=expected).reshape((raw_height, raw_width, 4))
            return arr[:, :, :3]
        if fmt == "rgba32":
            expected = raw_width * raw_height * 4
            if len(data) < expected:
                raise ValueError(f"Truncated rgba32 payload: {len(data)} < {expected}")
            arr = np.frombuffer(data, dtype=np.uint8, count=expected).reshape((raw_height, raw_width, 4))
            return cv2.cvtColor(arr, cv2.COLOR_RGBA2BGR)

    buf = np.frombuffer(data, dtype=np.uint8)
    img = cv2.imdecode(buf, cv2.IMREAD_COLOR)
    if img is None:
        raise ValueError("Failed to decode image payload")
    return img


def _rapidocr_rec_lang(source_lang: str):
    from rapidocr import LangRec

    lang = source_lang.lower().split("-")[0]
    latin_langs = {
        "es",
        "fr",
        "de",
        "it",
        "pt",
        "nl",
        "pl",
        "ro",
        "cs",
        "hu",
        "sv",
        "da",
        "fi",
        "no",
        "tr",
        "vi",
        "id",
        "ms",
        "ca",
        "gl",
        "hr",
        "sk",
    }
    if lang == "en":
        return LangRec.EN
    if lang in latin_langs:
        return LangRec.LATIN
    if lang in ("ja", "jp", "jpn"):
        return LangRec.JAPAN
    if lang in ("ko", "kr", "kor"):
        return LangRec.KOREAN
    if lang in ("ru", "uk", "bg", "sr", "be"):
        return LangRec.CYRILLIC
    if lang in ("ar", "fa", "ur"):
        return LangRec.ARABIC
    return LangRec.CH


class RapidOCREngine:
    """
    Lightning-fast PP-OCRv5 (ONNX Runtime) engine.
    - CUDA mode: ~85-95 ms on 1080p, ~550 MiB VRAM (explicitly capped via gpu_mem_limit)
    - CPU mode:  0 MiB VRAM (runs on spare CPU threads in parallel with GPU-heavy games)
    """

    def __init__(
        self,
        source_lang: str = "es",
        device: str = "auto",
        max_vram_mb: int = 1024,
        limit_side_len: int = 736,
        cpu_threads: int = 4,
        models_dir: str | Path | None = None,
    ):
        self.source_lang = source_lang
        self.requested_device = device
        self.max_vram_mb = max(256, int(max_vram_mb))
        self.limit_side_len = limit_side_len
        self.cpu_threads = max(1, int(cpu_threads))
        self.models_dir = Path(models_dir) if models_dir else get_default_models_dir()
        self.active_device = "cpu"
        self._engine = None

    @property
    def name(self) -> str:
        return f"rapidocr({self.active_device})"

    def _build_engine(self, use_cuda: bool):
        from rapidocr import ModelType, OCRVersion, RapidOCR

        rec_lang = _rapidocr_rec_lang(self.source_lang)
        rapidocr_dir = self.models_dir / "rapidocr"
        rapidocr_dir.mkdir(parents=True, exist_ok=True)
        params: dict[str, Any] = {
            "Global.use_cls": False,
            "Global.model_root_dir": str(rapidocr_dir),
            "Det.model_root_dir": str(rapidocr_dir),
            "Rec.model_root_dir": str(rapidocr_dir),
            "Det.ocr_version": OCRVersion.PPOCRV5,
            "Det.model_type": ModelType.MOBILE,
            "Det.limit_side_len": self.limit_side_len,
            "Rec.lang_type": rec_lang,
            "Rec.ocr_version": OCRVersion.PPOCRV5,
            "Rec.model_type": ModelType.MOBILE,
        }
        if use_cuda:
            preload_cuda_libraries()
            params["EngineConfig.onnxruntime.use_cuda"] = True
            params["EngineConfig.onnxruntime.cuda_ep_cfg.gpu_mem_limit"] = self.max_vram_mb * 1024 * 1024
            params["EngineConfig.onnxruntime.cuda_ep_cfg.arena_extend_strategy"] = "kSameAsRequested"
        else:
            params["EngineConfig.onnxruntime.use_cuda"] = False
            params["EngineConfig.onnxruntime.intra_op_num_threads"] = self.cpu_threads

        return RapidOCR(params=params)

    def _can_use_cuda(self) -> bool:
        try:
            import onnxruntime as ort

            return "CUDAExecutionProvider" in ort.get_available_providers()
        except Exception:
            return False

    def ensure_loaded(self) -> None:
        if self._engine is not None:
            return
        want_cuda = self.requested_device == "cuda" or (
            self.requested_device == "auto" and self._can_use_cuda()
        )
        if want_cuda:
            try:
                eng = self._build_engine(use_cuda=True)
                # Probe with realistic text at detection resolution so BOTH det and rec ONNX
                # sessions warm up on CUDA and any VRAM shortfall is caught at startup.
                probe = np.full((416, 736, 3), 24, dtype=np.uint8)
                cv2.putText(
                    probe, "HELLO WORLD 12345", (60, 200), cv2.FONT_HERSHEY_SIMPLEX, 1.5, (255, 255, 255), 3
                )
                _ = eng(probe)
                self._engine = eng
                self.active_device = "cuda"
                print(
                    f"[OCR] Initialized RapidOCR PP-OCRv5 on CUDA (VRAM cap: {self.max_vram_mb} MiB, lang={self.source_lang})",
                    flush=True,
                )
                return
            except Exception as exc:
                print(f"[OCR] CUDA init failed ({exc}); falling back to 0-VRAM CPU mode", flush=True)
                gc.collect()

        self._engine = self._build_engine(use_cuda=False)
        self.active_device = "cpu"
        print(
            f"[OCR] Initialized RapidOCR PP-OCRv5 on CPU (0 MiB VRAM, threads={self.cpu_threads}, lang={self.source_lang})",
            flush=True,
        )

    def readtext(self, img: np.ndarray) -> list[OcrItem]:
        self.ensure_loaded()
        try:
            res = self._engine(img)
        except Exception as exc:
            if self.active_device == "cuda" and self.requested_device != "cuda":
                print(f"[OCR] CUDA runtime error ({exc}); switching to 0-VRAM CPU fallback", flush=True)
                self._engine = None
                gc.collect()
                self._engine = self._build_engine(use_cuda=False)
                self.active_device = "cpu"
                res = self._engine(img)
            else:
                raise
        if res is None or not getattr(res, "txts", None):
            return []
        items: list[OcrItem] = []
        for box, txt, score in zip(res.boxes, res.txts, res.scores, strict=False):
            pts = [[float(p[0]), float(p[1])] for p in box]
            items.append((pts, str(txt), float(score)))
        return items


class EasyOCREngine:
    """Legacy EasyOCR backend kept for backwards compatibility."""

    def __init__(self, source_lang: str = "es", use_gpu: bool = True, batch_size: int = 1, workers: int = 4):
        self.source_lang = source_lang
        self.use_gpu = use_gpu
        self.batch_size = batch_size
        self.workers = workers
        self._reader = None

    @property
    def name(self) -> str:
        return f"easyocr({'cuda' if self.use_gpu else 'cpu'})"

    def ensure_loaded(self) -> None:
        if self._reader is None:
            import easyocr

            langs = [self.source_lang]
            if "en" not in langs:
                langs.append("en")
            print(f"[OCR] Initializing EasyOCR (langs={langs}, gpu={self.use_gpu})...", flush=True)
            self._reader = easyocr.Reader(langs, gpu=self.use_gpu)

    def readtext(self, img: np.ndarray) -> list[OcrItem]:
        self.ensure_loaded()
        raw = self._reader.readtext(img, batch_size=self.batch_size, workers=self.workers)
        return [([[float(p[0]), float(p[1])] for p in item[0]], str(item[1]), float(item[2])) for item in raw]


class OpenAIVLMEngine:
    """
    Optional modern Vision-Language Model backend via OpenAI-compatible API
    (e.g., llama.cpp server or Ollama running Qwen2.5-VL-3B-Q4 ~2.6 GB VRAM).
    Performs joint OCR + translation in a single pass when paired with VLM mode.
    """

    def __init__(
        self,
        base_url: str = "http://127.0.0.1:11434/v1",
        model: str = "qwen2.5vl:3b",
        api_key: str = "local",
        source_lang: str = "es",
        dest_lang: str = "en",
        timeout_s: float = 30.0,
    ):
        self.base_url = base_url.rstrip("/")
        self.model = model
        self.api_key = api_key
        self.source_lang = source_lang
        self.dest_lang = dest_lang
        self.timeout_s = timeout_s

    @property
    def name(self) -> str:
        return f"vlm({self.model})"

    def ensure_loaded(self) -> None:
        pass

    def readtext_and_translate(self, img: np.ndarray) -> list[dict[str, Any]]:
        h, w = img.shape[:2]
        # Downscale gently to keep VLM vision tokens fast
        scale = min(1.0, 1280.0 / max(w, h))
        send_img = cv2.resize(img, (int(w * scale), int(h * scale))) if scale < 1.0 else img
        ok, jpg = cv2.imencode(".jpg", send_img, [int(cv2.IMWRITE_JPEG_QUALITY), 85])
        if not ok:
            return []
        b64 = base64.b64encode(jpg.tobytes()).decode("ascii")

        prompt = (
            f"Extract all readable on-screen game dialogue, subtitles, and UI text in {self.source_lang} "
            f"and translate each into natural {self.dest_lang}. "
            'Return ONLY a JSON array of objects: [{"message": "...", "translation": "..."}]. '
            "Ignore tiny numbers or compass letters."
        )
        payload = {
            "model": self.model,
            "temperature": 0.1,
            "messages": [
                {
                    "role": "user",
                    "content": [
                        {"type": "text", "text": prompt},
                        {"type": "image_url", "image_url": {"url": f"data:image/jpeg;base64,{b64}"}},
                    ],
                }
            ],
        }
        req = urllib.request.Request(
            f"{self.base_url}/chat/completions",
            data=json.dumps(payload).encode("utf-8"),
            headers={
                "Content-Type": "application/json",
                "Authorization": f"Bearer {self.api_key}",
            },
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=self.timeout_s) as resp:
            body = json.loads(resp.read().decode("utf-8"))
        content = body["choices"][0]["message"]["content"].strip()
        # Strip optional markdown code fences
        if content.startswith("```"):
            content = content.split("\n", 1)[-1].rsplit("```", 1)[0].strip()
        parsed = json.loads(content)
        entries = []
        for idx, item in enumerate(parsed):
            msg = str(item.get("message", "")).strip()
            tr = str(item.get("translation", "")).strip()
            if msg:
                entries.append(
                    {
                        "x": int(w * 0.1),
                        "y": int(h * 0.72) + idx * 36,
                        "w": int(w * 0.8),
                        "h": 32,
                        "message": msg,
                        "translation": tr,
                    }
                )
        return entries

    def readtext(self, img: np.ndarray) -> list[OcrItem]:
        entries = self.readtext_and_translate(img)
        return [
            (
                [
                    [e["x"], e["y"]],
                    [e["x"] + e["w"], e["y"]],
                    [e["x"] + e["w"], e["y"] + e["h"]],
                    [e["x"], e["y"] + e["h"]],
                ],
                e["message"],
                0.95,
            )
            for e in entries
        ]
