import argparse
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from cuda_runtime import ensure_cuda_runtime_loaded, get_default_models_dir
from ocr_engines import (
    EasyOCREngine,
    OpenAIVLMEngine,
    RapidOCREngine,
    decode_image_bytes,
)
from text_tracker import IncrementalTextTracker, group_multiline_blocks, is_meaningful_text
from translators import (
    DEFAULT_LLAMA_FILE,
    DEFAULT_LLAMA_REPO,
    BaseTranslator,
    CTranslate2OpusTranslator,
    HybridFallbackTranslator,
    LlamaCppTranslator,
    OnlineGoogleTranslator,
    OpenAILLMTranslator,
)

# CONFIG
HOST = "0.0.0.0"
PORT = 8888
SOURCE_LANG = "es"
DEST_LANG = "en"
OCR_ENGINE = "rapidocr"  # rapidocr | easyocr | vlm
TRANSLATOR_ENGINE = "llamacpp"  # llamacpp | auto | local | online | llm
OCR_DEVICE = "auto"  # auto (cuda w/ cap -> cpu) | cuda | cpu
TRANSLATOR_DEVICE = "cpu"  # cpu (0 MiB VRAM!) | cuda
MAX_VRAM_MB = 1024  # Hard ORT CUDA arena cap (keeps >= 6 GB free on 12 GB GPUs)
BATCH_SIZE = 1
WORKERS = 4
MIN_CONFIDENCE = 0.45
GROUP_LINES = True
FILTER_HUD_NOISE = True
# Legacy option kept for backwards compatibility
MERGE_X_OVERLAPPING = False
MERGE_MAX_Y_DIFF = 20
REPORT_FILE_PATH = "report.txt"
# END OF CONFIG


class TranslatorService:
    """
    High-speed, low-VRAM OCR + translation service designed to run in parallel
    with GPU-heavy games (default < 0.6 GB VRAM on CUDA, or 0 MB VRAM on CPU).
    """

    def __init__(
        self,
        source_lang: str = SOURCE_LANG,
        dest_lang: str = DEST_LANG,
        ocr_engine: str = OCR_ENGINE,
        translator_engine: str = TRANSLATOR_ENGINE,
        ocr_device: str = OCR_DEVICE,
        translator_device: str = TRANSLATOR_DEVICE,
        max_vram_mb: int = MAX_VRAM_MB,
        use_gpu: bool = True,
        batch_size: int = BATCH_SIZE,
        workers: int = WORKERS,
        min_confidence: float = MIN_CONFIDENCE,
        group_lines: bool = GROUP_LINES,
        filter_hud_noise: bool = FILTER_HUD_NOISE,
        merge_x_overlapping: bool = MERGE_X_OVERLAPPING,
        merge_max_y_diff: int = MERGE_MAX_Y_DIFF,
        report_file_path: str = REPORT_FILE_PATH,
        llm_base_url: str = "http://127.0.0.1:11434/v1",
        llm_model: str = "qwen2.5:3b",
        vlm_model: str = "qwen2.5vl:3b",
        local_model: str | None = None,
        llama_model: str | None = None,
        llama_repo: str = DEFAULT_LLAMA_REPO,
        llama_file: str = DEFAULT_LLAMA_FILE,
        llama_gpu_layers: int = -1,
        llama_ctx: int = 1024,
        llama_server_bin: str | None = None,
        models_dir: str | Path | None = None,
        reader: Any = None,
        translator: Any = None,
    ):
        self.source_lang = source_lang
        self.dest_lang = dest_lang
        self.ocr_engine_name = ocr_engine
        self.translator_engine_name = translator_engine
        self.ocr_device = "cpu" if not use_gpu else ocr_device
        self.translator_device = translator_device
        self.max_vram_mb = max_vram_mb
        self.batch_size = batch_size
        self.workers = workers
        self.min_confidence = min_confidence
        self.group_lines = group_lines
        self.filter_hud_noise = filter_hud_noise
        self.merge_x_overlapping = merge_x_overlapping
        self.merge_max_y_diff = merge_max_y_diff
        self.report_file_path = report_file_path
        self.llm_base_url = llm_base_url
        self.llm_model = llm_model
        self.vlm_model = vlm_model
        self.local_model = local_model
        self.llama_model = llama_model
        self.llama_repo = llama_repo
        self.llama_file = llama_file
        self.llama_gpu_layers = 0 if not use_gpu else llama_gpu_layers
        self.llama_ctx = llama_ctx
        self.llama_server_bin = llama_server_bin
        self.models_dir = Path(models_dir) if models_dir else get_default_models_dir()

        self._reader = reader
        self._translator = translator
        self._tracker = IncrementalTextTracker()
        self._lock = threading.Lock()
        self._report_lock = threading.Lock()
        self.last_stats: dict[str, Any] = {
            "ocr_ms": 0.0,
            "translate_ms": 0.0,
            "total_ms": 0.0,
            "engine": self.engine_summary(),
        }

    def ensure_reader(self):
        if self._reader is None:
            if self.ocr_engine_name == "rapidocr":
                self._reader = RapidOCREngine(
                    source_lang=self.source_lang,
                    device=self.ocr_device,
                    max_vram_mb=self.max_vram_mb,
                    cpu_threads=self.workers,
                    models_dir=self.models_dir,
                )
            elif self.ocr_engine_name == "easyocr":
                self._reader = EasyOCREngine(
                    source_lang=self.source_lang,
                    use_gpu=(self.ocr_device != "cpu"),
                    batch_size=self.batch_size,
                    workers=self.workers,
                )
            elif self.ocr_engine_name == "vlm":
                self._reader = OpenAIVLMEngine(
                    base_url=self.llm_base_url,
                    model=self.vlm_model,
                    source_lang=self.source_lang,
                    dest_lang=self.dest_lang,
                )
            else:
                raise ValueError(f"Unknown OCR engine: {self.ocr_engine_name}")
        return self._reader

    def ensure_translator(self):
        if self._translator is None:
            if self.translator_engine_name == "local":
                self._translator = CTranslate2OpusTranslator(
                    source_lang=self.source_lang,
                    dest_lang=self.dest_lang,
                    device=self.translator_device,
                    model_id=self.local_model,
                    threads=self.workers,
                    cache_dir=str(self.models_dir / "ct2"),
                )
            elif self.translator_engine_name == "online":
                self._translator = OnlineGoogleTranslator(
                    source_lang="auto",
                    dest_lang=self.dest_lang,
                )
            elif self.translator_engine_name in ("llamacpp", "llama"):
                self._translator = LlamaCppTranslator(
                    source_lang=self.source_lang,
                    dest_lang=self.dest_lang,
                    model_path=self.llama_model,
                    repo_id=self.llama_repo,
                    filename=self.llama_file,
                    n_gpu_layers=self.llama_gpu_layers,
                    n_ctx=self.llama_ctx,
                    n_threads=self.workers,
                    server_bin=self.llama_server_bin,
                    models_dir=self.models_dir,
                )
            elif self.translator_engine_name == "llm":
                self._translator = OpenAILLMTranslator(
                    source_lang=self.source_lang,
                    dest_lang=self.dest_lang,
                    base_url=self.llm_base_url,
                    model=self.llm_model,
                )
            elif self.translator_engine_name == "auto":
                local_tr = CTranslate2OpusTranslator(
                    source_lang=self.source_lang,
                    dest_lang=self.dest_lang,
                    device=self.translator_device,
                    model_id=self.local_model,
                    threads=self.workers,
                    cache_dir=str(self.models_dir / "ct2"),
                )
                online_tr = OnlineGoogleTranslator(
                    source_lang="auto",
                    dest_lang=self.dest_lang,
                )
                self._translator = HybridFallbackTranslator(local_tr, online_tr)
            else:
                raise ValueError(f"Unknown translator engine: {self.translator_engine_name}")
        return self._translator

    def engine_summary(self) -> str:
        ocr_name = getattr(self._reader, "name", self.ocr_engine_name)
        if self.ocr_engine_name == "vlm":
            return str(ocr_name)
        tr_name = getattr(self._translator, "name", self.translator_engine_name)
        return f"{ocr_name}+{tr_name}"

    def reset_history(self) -> None:
        with self._lock:
            self._tracker.reset()

    def preload(self) -> None:
        with self._lock:
            r = self.ensure_reader()
            if hasattr(r, "ensure_loaded"):
                r.ensure_loaded()
            if self.ocr_engine_name != "vlm":
                t = self.ensure_translator()
                if hasattr(t, "primary") and hasattr(t.primary, "ensure_loaded"):
                    try:
                        t.primary.ensure_loaded()
                    except Exception as exc:
                        print(f"[Preload] Local translator preload skipped ({exc})", flush=True)
                elif hasattr(t, "ensure_loaded"):
                    t.ensure_loaded()

    @staticmethod
    def map_item(item) -> tuple[int, int, int, int, str, float]:
        box = item[0]
        xs = [round(p[0]) for p in box]
        ys = [round(p[1]) for p in box]
        x = min(xs)
        y = min(ys)
        w = max(1, max(xs) - x)
        h = max(1, max(ys) - y)
        return x, y, w, h, str(item[1]).strip(), float(item[2])

    @staticmethod
    def create_entry(x: int, y: int, w: int, h: int, message: str, translation: str) -> dict[str, Any]:
        return {
            "x": int(x),
            "y": int(y),
            "w": int(w),
            "h": int(h),
            "message": message,
            "translation": translation,
        }

    def merge_x_overlapping_entries(self, entries: list[dict[str, Any]]) -> list[dict[str, Any]]:
        if not self.merge_x_overlapping:
            return entries
        for entry_source in entries:
            if not entry_source["message"]:
                continue
            for entry in entries:
                if entry is entry_source or not entry["message"]:
                    continue
                if (
                    abs(entry_source["y"] - entry["y"]) < self.merge_max_y_diff
                    and entry["x"] < entry_source["x"] + entry_source["w"]
                    and entry["x"] + entry["w"] > entry_source["x"]
                    and entry["y"] < entry_source["y"] + entry_source["h"]
                    and entry["y"] + entry["h"] > entry_source["y"]
                ):
                    entry_source["message"] = f"{entry_source['message']} {entry['message']}".strip()
                    entry_source["translation"] = (
                        f"{entry_source['translation']} {entry['translation']}".strip()
                    )
                    x1 = min(entry_source["x"], entry["x"])
                    y1 = min(entry_source["y"], entry["y"])
                    x2 = max(entry_source["x"] + entry_source["w"], entry["x"] + entry["w"])
                    y2 = max(entry_source["y"] + entry_source["h"], entry["y"] + entry["h"])
                    entry_source["x"], entry_source["y"], entry_source["w"], entry_source["h"] = (
                        x1,
                        y1,
                        x2 - x1,
                        y2 - y1,
                    )
                    entry["message"] = ""
        return [e for e in entries if len(e["message"]) > 0]

    def dump_entries(self, entries: list[dict[str, Any]]) -> None:
        new_entries = [e for e in entries if e.get("is_new", True)]
        if not new_entries:
            return
        with self._report_lock:
            if self.report_file_path:
                with open(self.report_file_path, "a", encoding="utf-8") as f:
                    for entry in new_entries:
                        f.write(f"{entry['message']}\n{entry['translation']}\n\n")
            for entry in new_entries:
                print(f"[NEW] {entry['message']} -> {entry['translation']}", flush=True)

    def _translate_texts(self, texts: list[str]) -> list[str]:
        if not texts:
            return []
        tr = self.ensure_translator()
        if isinstance(tr, BaseTranslator) or hasattr(tr, "translate_batch"):
            return tr.translate_batch(texts)
        return [tr.translate(t) or "" for t in texts]

    def create_entries(
        self,
        post_body: bytes,
        raw_width: int | None = None,
        raw_height: int | None = None,
        raw_format: str | None = None,
    ) -> list[dict[str, Any]]:
        t_start = time.perf_counter()

        with self._lock:
            reader = self.ensure_reader()

            # Support both modern ndarray readers (RapidOCR/EasyOCR/VLM) and legacy/mock bytes readers
            is_custom_mock = not isinstance(reader, (RapidOCREngine, EasyOCREngine, OpenAIVLMEngine))
            t_ocr0 = time.perf_counter()
            if isinstance(reader, OpenAIVLMEngine):
                img = decode_image_bytes(post_body, raw_width, raw_height, raw_format)
                entries = reader.readtext_and_translate(img)
                ocr_ms = (time.perf_counter() - t_ocr0) * 1000.0
                tr_ms = 0.0
            else:
                if is_custom_mock:
                    raw_items = reader.readtext(post_body, batch_size=self.batch_size, workers=self.workers)
                else:
                    img = decode_image_bytes(post_body, raw_width, raw_height, raw_format)
                    raw_items = reader.readtext(img)
                ocr_ms = (time.perf_counter() - t_ocr0) * 1000.0

                entries = []
                for item in raw_items:
                    x, y, w, h, src_text, conf = self.map_item(item)
                    if conf < self.min_confidence or not src_text:
                        continue
                    entries.append(self.create_entry(x, y, w, h, src_text, ""))

                # Group horizontal fragments into full lines BEFORE filtering short HUD noise
                # so 1-2 letter words inside sentences ("al", "La", "de", "o") are preserved!
                if self.group_lines and not self.merge_x_overlapping:
                    entries = group_multiline_blocks(entries)

                if self.filter_hud_noise:
                    entries = [e for e in entries if is_meaningful_text(e["message"])]

                t_tr0 = time.perf_counter()
                texts = [e["message"] for e in entries]
                translations = self._translate_texts(texts)
                for e, tr in zip(entries, translations, strict=False):
                    e["translation"] = tr if (tr and len(tr) > 1) else ""
                tr_ms = (time.perf_counter() - t_tr0) * 1000.0

                if self.merge_x_overlapping:
                    entries = self.merge_x_overlapping_entries(entries)

            self._tracker.annotate(entries)
            total_ms = (time.perf_counter() - t_start) * 1000.0
            self.last_stats = {
                "ocr_ms": round(ocr_ms, 1),
                "translate_ms": round(tr_ms, 1),
                "total_ms": round(total_ms, 1),
                "engine": self.engine_summary(),
            }

        self.dump_entries(entries)
        new_cnt = sum(1 for e in entries if e.get("is_new"))
        print(
            f"Frame ({len(post_body)} B) -> {len(entries)} lines ({new_cnt} new) | "
            f"OCR={ocr_ms:.1f}ms, TR={tr_ms:.1f}ms, Total={total_ms:.1f}ms [{self.last_stats['engine']}]",
            flush=True,
        )
        return entries


class TranslatorRequestHandler(BaseHTTPRequestHandler):
    service: TranslatorService | None = None

    def log_message(self, format: str, *args) -> None:
        # Keep stdout clean during high-frequency auto-scan
        pass

    def _send_json(self, status_code: int, obj: Any, extra_headers: dict[str, str] | None = None) -> None:
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status_code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()

    def do_GET(self):
        if self.path == "/health":
            svc = self.service
            self._send_json(
                200,
                {
                    "status": "ok",
                    "engine": svc.engine_summary() if svc else OCR_ENGINE,
                    "source_lang": svc.source_lang if svc else SOURCE_LANG,
                    "dest_lang": svc.dest_lang if svc else DEST_LANG,
                    "max_vram_mb": svc.max_vram_mb if svc else MAX_VRAM_MB,
                    "last_stats": svc.last_stats if svc else {},
                },
            )
            return
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_PUT(self):
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_POST(self):
        if self.path == "/reset":
            if self.service:
                self.service.reset_history()
            self._send_json(200, {"status": "reset"})
            return

        try:
            content_len = int(self.headers.get("content-length", 0))
        except ValueError:
            self._send_json(400, {"error": "Invalid Content-Length"})
            return

        if content_len <= 0:
            self._send_json(400, {"error": "Empty request body"})
            return

        raw_w = self.headers.get("X-Image-Width")
        raw_h = self.headers.get("X-Image-Height")
        raw_fmt = self.headers.get("X-Image-Format")
        rw = int(raw_w) if raw_w and raw_w.isdigit() else None
        rh = int(raw_h) if raw_h and raw_h.isdigit() else None

        req_body = self.rfile.read(content_len)
        try:
            entries = self.service.create_entries(req_body, raw_width=rw, raw_height=rh, raw_format=raw_fmt)
        except Exception as exc:
            print(f"Error processing image: {exc}", flush=True)
            self._send_json(500, {"error": str(exc)})
            return

        stats = self.service.last_stats
        self._send_json(
            200,
            entries,
            extra_headers={
                "X-IGT-OCR-Ms": str(stats.get("ocr_ms", 0.0)),
                "X-IGT-Translate-Ms": str(stats.get("translate_ms", 0.0)),
                "X-IGT-Total-Ms": str(stats.get("total_ms", 0.0)),
                "X-IGT-Engine": str(stats.get("engine", "")),
            },
        )


def create_server(host: str, port: int, service: TranslatorService) -> ThreadingHTTPServer:
    class BoundHandler(TranslatorRequestHandler):
        pass

    BoundHandler.service = service
    return ThreadingHTTPServer((host, port), BoundHandler)


def parse_args():
    parser = argparse.ArgumentParser(
        description="InGameTranslator High-Speed OCR & Translation Backend (RapidOCR PP-OCRv5 + CTranslate2 INT8)"
    )
    parser.add_argument("--host", default=os.environ.get("IGT_SERVER_HOST", HOST))
    parser.add_argument("--port", type=int, default=int(os.environ.get("IGT_SERVER_PORT", PORT)))
    parser.add_argument("--source-lang", default=os.environ.get("IGT_SOURCE_LANG", SOURCE_LANG))
    parser.add_argument("--dest-lang", default=os.environ.get("IGT_DEST_LANG", DEST_LANG))
    parser.add_argument(
        "--ocr-engine",
        choices=["rapidocr", "easyocr", "vlm"],
        default=os.environ.get("IGT_OCR_ENGINE", OCR_ENGINE),
        help="OCR engine (default: rapidocr PP-OCRv5 ONNX)",
    )
    parser.add_argument(
        "--translator",
        choices=["auto", "local", "llamacpp", "llama", "online", "llm"],
        default=os.environ.get("IGT_TRANSLATOR", TRANSLATOR_ENGINE),
        help="Translation engine (auto=ct2->online, local=ct2, llamacpp=in-process GGUF, online=Google, llm=external API)",
    )
    parser.add_argument(
        "--ocr-device",
        choices=["auto", "cuda", "cpu"],
        default=os.environ.get("IGT_OCR_DEVICE", OCR_DEVICE),
        help="Device for OCR (default: auto = CUDA w/ VRAM cap, fallback to 0-VRAM CPU)",
    )
    parser.add_argument(
        "--translator-device",
        choices=["cpu", "cuda"],
        default=os.environ.get("IGT_TRANSLATOR_DEVICE", TRANSLATOR_DEVICE),
        help="Device for local CTranslate2 translator (default: cpu = 0 MiB VRAM, ~20ms/line)",
    )
    parser.add_argument(
        "--max-vram-mb",
        type=int,
        default=int(os.environ.get("IGT_MAX_VRAM_MB", MAX_VRAM_MB)),
        help="Hard ONNX Runtime CUDA memory arena limit in MiB (default: 1024)",
    )
    parser.add_argument(
        "--cpu", action="store_true", help="Force 0-VRAM CPU mode for both OCR and translation"
    )
    parser.add_argument("--workers", type=int, default=WORKERS)
    parser.add_argument("--min-confidence", type=float, default=MIN_CONFIDENCE)
    parser.add_argument("--no-group-lines", action="store_true", help="Disable multi-line subtitle grouping")
    parser.add_argument("--no-filter-noise", action="store_true", help="Keep short 1-2 char HUD elements")
    parser.add_argument("--merge-x", action="store_true", default=MERGE_X_OVERLAPPING)
    parser.add_argument("--local-model", default=None, help="Override HuggingFace model ID for CTranslate2")
    parser.add_argument(
        "--llama-model",
        default=os.environ.get("IGT_LLAMA_MODEL"),
        help="Local path to a .gguf file for --translator llamacpp",
    )
    parser.add_argument(
        "--llama-repo",
        default=os.environ.get("IGT_LLAMA_REPO", DEFAULT_LLAMA_REPO),
        help="HuggingFace repo ID for auto-downloading GGUF (default: tencent/HY-MT1.5-1.8B-GGUF)",
    )
    parser.add_argument(
        "--llama-file",
        default=os.environ.get("IGT_LLAMA_FILE", DEFAULT_LLAMA_FILE),
        help="GGUF filename inside --llama-repo (default: HY-MT1.5-1.8B-Q4_K_M.gguf)",
    )
    parser.add_argument(
        "--llama-gpu-layers",
        type=int,
        default=int(os.environ.get("IGT_LLAMA_GPU_LAYERS", "-1")),
        help="GPU layers to offload in llama.cpp (-1=all, 0=CPU 0-VRAM)",
    )
    parser.add_argument(
        "--llama-ctx",
        type=int,
        default=int(os.environ.get("IGT_LLAMA_CTX", "1024")),
        help="Context window size for llama.cpp (default: 1024)",
    )
    parser.add_argument(
        "--llama-server-bin",
        default=os.environ.get("IGT_LLAMA_SERVER_BIN"),
        help="Optional path to llama-server binary (if set, Python manages it as a subprocess)",
    )
    parser.add_argument("--llm-url", default=os.environ.get("IGT_LLM_URL", "http://127.0.0.1:11434/v1"))
    parser.add_argument("--llm-model", default=os.environ.get("IGT_LLM_MODEL", "qwen2.5:3b"))
    parser.add_argument("--vlm-model", default=os.environ.get("IGT_VLM_MODEL", "qwen2.5vl:3b"))
    parser.add_argument(
        "--models-dir",
        default=os.environ.get("IGT_MODELS_DIR"),
        help="Directory for prefetched OCR/GGUF/CT2 models (default: <repo>/models)",
    )
    parser.add_argument("--report", default=REPORT_FILE_PATH)
    parser.add_argument(
        "--preload",
        action="store_true",
        default=True,
        help="Preload OCR and translation models at startup (default: enabled)",
    )
    parser.add_argument(
        "--no-preload",
        action="store_true",
        help="Defer loading OCR and translation models until the first frame arrives",
    )
    return parser.parse_args()


def main():
    ensure_cuda_runtime_loaded()
    args = parse_args()

    if args.report:
        if not os.path.exists(args.report):
            open(args.report, "a", encoding="utf-8").close()
        else:
            print("Report exists, resuming")

    ocr_dev = "cpu" if args.cpu else args.ocr_device
    tr_dev = "cpu" if args.cpu else args.translator_device

    service = TranslatorService(
        source_lang=args.source_lang,
        dest_lang=args.dest_lang,
        ocr_engine=args.ocr_engine,
        translator_engine=args.translator,
        ocr_device=ocr_dev,
        translator_device=tr_dev,
        max_vram_mb=args.max_vram_mb,
        use_gpu=not args.cpu,
        workers=args.workers,
        min_confidence=args.min_confidence,
        group_lines=not args.no_group_lines,
        filter_hud_noise=not args.no_filter_noise,
        merge_x_overlapping=args.merge_x,
        local_model=args.local_model,
        llama_model=args.llama_model,
        llama_repo=args.llama_repo,
        llama_file=args.llama_file,
        llama_gpu_layers=args.llama_gpu_layers,
        llama_ctx=args.llama_ctx,
        llama_server_bin=args.llama_server_bin,
        models_dir=args.models_dir,
        llm_base_url=args.llm_url,
        llm_model=args.llm_model,
        vlm_model=args.vlm_model,
        report_file_path=args.report,
    )

    if args.preload and not args.no_preload:
        service.preload()

    server = create_server(args.host, args.port, service)
    print(
        f"Listening on {args.host}:{args.port} "
        f"({args.source_lang} -> {args.dest_lang} | engine={service.engine_summary()} | "
        f"models={service.models_dir} | vram_cap={args.max_vram_mb} MiB)",
        flush=True,
    )
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("Interrupted, exiting")
    finally:
        if hasattr(service._translator, "close"):
            service._translator.close()


if __name__ == "__main__":
    main()
