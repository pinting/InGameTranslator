# CONFIG
HOST                  = "0.0.0.0"
PORT                  = 8888
SOURCE_LANG           = "es"
DEST_LANG             = "en"
USE_GPU               = True
BATCH_SIZE            = 1
WORKERS               = 4
MIN_CONFIDENCE        = 0.2
# Merges overlappings on the X axis. Sometimes better, sometimes worse.
MERGE_X_OVERLAPPING   = False
MERGE_MAX_Y_DIFF      = 20
REPORT_FILE_PATH      = "report.txt"
# END OF CONFIG

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
import threading
import time


class TranslatorService:
    """Shared OCR + translation service (reuses EasyOCR Reader across requests)."""

    def __init__(
        self,
        source_lang=SOURCE_LANG,
        dest_lang=DEST_LANG,
        use_gpu=USE_GPU,
        batch_size=BATCH_SIZE,
        workers=WORKERS,
        min_confidence=MIN_CONFIDENCE,
        merge_x_overlapping=MERGE_X_OVERLAPPING,
        merge_max_y_diff=MERGE_MAX_Y_DIFF,
        report_file_path=REPORT_FILE_PATH,
        reader=None,
        translator=None,
    ):
        self.source_lang = source_lang
        self.dest_lang = dest_lang
        self.use_gpu = use_gpu
        self.batch_size = batch_size
        self.workers = workers
        self.min_confidence = min_confidence
        self.merge_x_overlapping = merge_x_overlapping
        self.merge_max_y_diff = merge_max_y_diff
        self.report_file_path = report_file_path

        self._reader = reader
        self._translator = translator
        self._lock = threading.Lock()
        self._report_lock = threading.Lock()

    def ensure_reader(self):
        if self._reader is None:
            import easyocr

            langs = [self.source_lang]
            if "en" not in langs:
                langs.append("en")
            print(f"Initializing EasyOCR reader (langs={langs}, gpu={self.use_gpu})...", flush=True)
            self._reader = easyocr.Reader(langs, gpu=self.use_gpu)
        return self._reader

    def ensure_translator(self):
        if self._translator is None:
            from deep_translator import GoogleTranslator

            self._translator = GoogleTranslator(source="auto", target=self.dest_lang)
        return self._translator

    def process_image(self, image_bytes):
        with self._lock:
            reader = self.ensure_reader()
            return reader.readtext(
                image_bytes,
                batch_size=self.batch_size,
                workers=self.workers,
            )

    @staticmethod
    def map_item(item):
        # item = [ box [ p1 [ x, y ], p2 [ x, y ], p3 [ x, y ], p4 [ x, y ] ], text, confidence ]
        box = item[0]
        xs = [int(round(p[0])) for p in box]
        ys = [int(round(p[1])) for p in box]
        x = min(xs)
        y = min(ys)
        w = max(1, max(xs) - x)
        h = max(1, max(ys) - y)

        source_text = str(item[1]).strip()
        confidence = float(item[2])
        return x, y, w, h, source_text, confidence

    @staticmethod
    def create_entry(x, y, w, h, message, translation):
        return {
            "x": int(x),
            "y": int(y),
            "w": int(w),
            "h": int(h),
            "message": message,
            "translation": translation,
        }

    def translate(self, text):
        try:
            translator = self.ensure_translator()
            result = translator.translate(text)
            return result if result else ""
        except Exception as exc:
            print(f"Translation failed for '{text}': {exc}", flush=True)
            return text

    def process_item(self, item):
        x, y, w, h, source_text, confidence = self.map_item(item)
        if confidence < self.min_confidence or not source_text:
            return None

        translated_text = self.translate(source_text)
        if not translated_text or len(translated_text) <= 1:
            translated_text = ""

        return self.create_entry(x, y, w, h, source_text, translated_text)

    def process_items(self, items):
        entries = []
        for item in items:
            entry = self.process_item(item)
            if entry:
                entries.append(entry)
        return entries

    def merge_x_overlapping_entries(self, entries):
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
                    entry_source["translation"] = f"{entry_source['translation']} {entry['translation']}".strip()
                    x1 = min(entry_source["x"], entry["x"])
                    y1 = min(entry_source["y"], entry["y"])
                    x2 = max(entry_source["x"] + entry_source["w"], entry["x"] + entry["w"])
                    y2 = max(entry_source["y"] + entry_source["h"], entry["y"] + entry["h"])
                    entry_source["x"] = x1
                    entry_source["y"] = y1
                    entry_source["w"] = x2 - x1
                    entry_source["h"] = y2 - y1
                    entry["message"] = ""

        return [entry for entry in entries if len(entry["message"]) > 0]

    def dump_entries(self, entries):
        if not entries:
            return
        with self._report_lock:
            if self.report_file_path:
                with open(self.report_file_path, "a", encoding="utf-8") as f:
                    for entry in entries:
                        f.write(f"{entry['message']}\n{entry['translation']}\n\n")
            for entry in entries:
                print(f"{entry['message']} -> {entry['translation']}", flush=True)

    def create_entries(self, post_body):
        t0 = time.monotonic()
        items = self.process_image(post_body)
        entries = self.process_items(items)
        entries = self.merge_x_overlapping_entries(entries)
        self.dump_entries(entries)
        elapsed_ms = (time.monotonic() - t0) * 1000.0
        print(f"Processed frame ({len(post_body)} bytes) -> {len(entries)} entries in {elapsed_ms:.0f} ms", flush=True)
        return entries


class TranslatorRequestHandler(BaseHTTPRequestHandler):
    service = None

    def _send_json(self, status_code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status_code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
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
                    "engine": "easyocr",
                    "source_lang": svc.source_lang if svc else SOURCE_LANG,
                    "dest_lang": svc.dest_lang if svc else DEST_LANG,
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
        try:
            content_len = int(self.headers.get("content-length", 0))
        except ValueError:
            self._send_json(400, {"error": "Invalid Content-Length"})
            return

        if content_len <= 0:
            self._send_json(400, {"error": "Empty request body"})
            return

        req_body = self.rfile.read(content_len)
        try:
            entries = self.service.create_entries(req_body)
        except Exception as exc:
            print(f"Error processing image: {exc}", flush=True)
            self._send_json(500, {"error": str(exc)})
            return

        self._send_json(200, entries)


def create_server(host, port, service):
    class BoundHandler(TranslatorRequestHandler):
        pass

    BoundHandler.service = service
    return ThreadingHTTPServer((host, port), BoundHandler)


def parse_args():
    parser = argparse.ArgumentParser(description="InGameTranslator OCR & Translation Backend (EasyOCR)")
    parser.add_argument("--host", default=os.environ.get("IGT_SERVER_HOST", HOST))
    parser.add_argument("--port", type=int, default=int(os.environ.get("IGT_SERVER_PORT", PORT)))
    parser.add_argument("--source-lang", default=os.environ.get("IGT_SOURCE_LANG", SOURCE_LANG))
    parser.add_argument("--dest-lang", default=os.environ.get("IGT_DEST_LANG", DEST_LANG))
    parser.add_argument("--cpu", action="store_true", help="Force CPU mode instead of GPU for EasyOCR")
    parser.add_argument("--batch-size", type=int, default=BATCH_SIZE)
    parser.add_argument("--workers", type=int, default=WORKERS)
    parser.add_argument("--min-confidence", type=float, default=MIN_CONFIDENCE)
    parser.add_argument("--merge-x", action="store_true", default=MERGE_X_OVERLAPPING)
    parser.add_argument("--report", default=REPORT_FILE_PATH)
    parser.add_argument("--preload", action="store_true", help="Preload EasyOCR model on startup")
    return parser.parse_args()


def main():
    args = parse_args()

    if args.report:
        if not os.path.exists(args.report):
            open(args.report, "a", encoding="utf-8").close()
        else:
            print("Report exists, resuming")

    service = TranslatorService(
        source_lang=args.source_lang,
        dest_lang=args.dest_lang,
        use_gpu=(USE_GPU and not args.cpu),
        batch_size=args.batch_size,
        workers=args.workers,
        min_confidence=args.min_confidence,
        merge_x_overlapping=args.merge_x,
        report_file_path=args.report,
    )

    if args.preload:
        service.ensure_reader()

    server = create_server(args.host, args.port, service)
    print(f"Listening on {args.host}:{args.port} ({args.source_lang} -> {args.dest_lang})", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("Interrupted, exiting")
