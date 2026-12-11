#!/usr/bin/env python3
"""Unit and integration tests for Server/server.py, ocr_engines.py, translators.py, and text_tracker.py."""
import json
import os
from pathlib import Path
import tempfile
import threading
import unittest
from urllib.request import Request, urlopen

import numpy as np

import server
from ocr_engines import decode_image_bytes
from text_tracker import IncrementalTextTracker, group_multiline_blocks, is_meaningful_text


class FakeReader:
    def __init__(self, items):
        self.items = items
        self.calls = 0
        self.last_bytes = None

    def readtext(self, image_bytes, batch_size=1, workers=4):
        self.calls += 1
        self.last_bytes = image_bytes
        return self.items


class FakeTranslator:
    def __init__(self, mapping):
        self.mapping = mapping
        self.calls = 0

    def translate(self, text):
        self.calls += 1
        return self.mapping.get(text, f"EN:{text}")


class TestTextTracker(unittest.TestCase):
    def test_hud_noise_filter(self):
        self.assertFalse(is_meaningful_text("03"))
        self.assertFalse(is_meaningful_text("S"))
        self.assertFalse(is_meaningful_text("67"))
        self.assertTrue(is_meaningful_text("Hola"))
        self.assertTrue(is_meaningful_text("Personal de Vault-Tec"))

    def test_multiline_subtitle_grouping(self):
        entries = [
            {"x": 450, "y": 840, "w": 900, "h": 34, "message": "No te preocupes. En cuanto instalemos", "translation": ""},
            {"x": 580, "y": 880, "w": 640, "h": 34, "message": "los últimos, cerraremos esa puerta.", "translation": ""},
            {"x": 50, "y": 100, "w": 160, "h": 28, "message": "VAULT-TEC", "translation": ""},
        ]
        grouped = group_multiline_blocks(entries)
        self.assertEqual(len(grouped), 2)
        sub = [g for g in grouped if "No te preocupes" in g["message"]][0]
        self.assertEqual(
            sub["message"],
            "No te preocupes. En cuanto instalemos los últimos, cerraremos esa puerta.",
        )

    def test_short_words_preserved_before_noise_filter(self):
        # Regression test: 1-2 letter words ("La", "al", "o", "de") detected as separate
        # OCR boxes on the same line must be stitched into sentences before HUD noise filtering.
        reader = FakeReader([
            [[[40, 120], [180, 120], [180, 148], [40, 148]], "Bienvenido", 0.99],
            [[[190, 120], [218, 120], [218, 148], [190, 148]], "al", 0.98],
            [[[228, 120], [340, 120], [340, 148], [228, 148]], "Refugio!", 0.99],
            [[[40, 160], [72, 160], [72, 188], [40, 188]], "La", 0.99],
            [[[82, 160], [260, 160], [260, 188], [82, 188]], "puerta esta cerrada.", 0.99],
            [[[120, 16], [148, 16], [148, 38], [120, 38]], "95", 0.99],  # standalone HUD number -> filtered
        ])
        translator = FakeTranslator({
            "Bienvenido al Refugio! La puerta esta cerrada.": "Welcome to the Shelter! The door is closed.",
        })
        svc = server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            report_file_path="",
            reader=reader,
            translator=translator,
        )
        entries = svc.create_entries(b"BMfake")
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0]["message"], "Bienvenido al Refugio! La puerta esta cerrada.")
        self.assertEqual(entries[0]["translation"], "Welcome to the Shelter! The door is closed.")

    def test_incremental_fuzzy_dedup(self):
        tracker = IncrementalTextTracker()
        batch1 = [{"message": "Personal de Vault-Tec", "translation": "Vault-Tec staff"}]
        tracker.annotate(batch1)
        self.assertTrue(batch1[0]["is_new"])
        self.assertEqual(batch1[0]["id"], 1)

        # Minor OCR jitter (trailing colon) should NOT be marked new
        batch2 = [
            {"message": "Personal de Vault-Tec:", "translation": "Vault-Tec staff"},
            {"message": "Presiona E para abrir la puerta.", "translation": "Press E to open the door."},
        ]
        tracker.annotate(batch2)
        self.assertFalse(batch2[0]["is_new"])
        self.assertTrue(batch2[1]["is_new"])
        self.assertEqual(batch2[1]["id"], 2)

        tracker.reset()
        batch3 = [{"message": "Personal de Vault-Tec", "translation": "Vault-Tec staff"}]
        tracker.annotate(batch3)
        self.assertTrue(batch3[0]["is_new"])


class TestServer(unittest.TestCase):
    def test_raw_bgr_zero_copy_decode(self):
        arr = np.zeros((16, 24, 3), dtype=np.uint8)
        arr[4, 5] = [10, 20, 30]
        decoded = decode_image_bytes(arr.tobytes(), raw_width=24, raw_height=16, raw_format="bgr24")
        self.assertEqual(decoded.shape, (16, 24, 3))
        self.assertEqual(tuple(decoded[4, 5]), (10, 20, 30))

    def test_service_reuses_reader_and_maps_entries(self):
        with tempfile.TemporaryDirectory() as td:
            report = os.path.join(td, "report.txt")
            reader = FakeReader([
                [[[100, 50], [300, 50], [300, 90], [100, 90]], "Hola mundo", 0.95],
                [[[10, 10], [50, 10], [50, 30], [10, 30]], "noise", 0.05],  # below min_confidence
                [[[100, 220], [260, 220], [260, 255], [100, 255]], "¿Cómo estás?", 0.88],
                [[[10, 300], [30, 300], [30, 320], [10, 320]], "05", 0.99],  # HUD number noise
            ])
            translator = FakeTranslator({
                "Hola mundo": "Hello world",
                "¿Cómo estás?": "How are you?",
            })
            svc = server.TranslatorService(
                source_lang="es",
                dest_lang="en",
                report_file_path=report,
                reader=reader,
                translator=translator,
            )

            entries = svc.create_entries(b"BMfakeimage")
            self.assertEqual(reader.calls, 1)
            self.assertEqual(len(entries), 2)
            self.assertEqual(entries[0]["message"], "Hola mundo")
            self.assertEqual(entries[0]["translation"], "Hello world")
            self.assertTrue(entries[0]["is_new"])
            self.assertEqual(entries[1]["message"], "¿Cómo estás?")
            self.assertEqual(entries[1]["translation"], "How are you?")

            # Second identical frame: entries marked is_new=False
            entries2 = svc.create_entries(b"BMfakeimage")
            self.assertFalse(entries2[0]["is_new"])
            self.assertFalse(entries2[1]["is_new"])

            with open(report, "r", encoding="utf-8") as f:
                content = f.read()
            self.assertIn("Hola mundo\nHello world", content)

    def test_http_endpoints_and_reset(self):
        with tempfile.TemporaryDirectory() as td:
            report = os.path.join(td, "report.txt")
            reader = FakeReader([
                [[[120, 160], [420, 160], [420, 210], [120, 210]], "HOLA MUNDO", 0.99],
            ])
            translator = FakeTranslator({"HOLA MUNDO": "HELLO WORLD"})
            svc = server.TranslatorService(
                source_lang="es",
                dest_lang="en",
                report_file_path=report,
                reader=reader,
                translator=translator,
            )
            httpd = server.create_server("127.0.0.1", 0, svc)
            port = httpd.server_address[1]
            t = threading.Thread(target=httpd.serve_forever, daemon=True)
            t.start()
            try:
                with urlopen(f"http://127.0.0.1:{port}/health", timeout=5) as resp:
                    self.assertEqual(resp.status, 200)
                    data = json.loads(resp.read().decode("utf-8"))
                    self.assertEqual(data["status"], "ok")

                req = Request(
                    f"http://127.0.0.1:{port}/",
                    data=b"BM00000000",
                    headers={"Content-Type": "image/bmp"},
                    method="POST",
                )
                with urlopen(req, timeout=5) as resp:
                    self.assertEqual(resp.status, 200)
                    self.assertIsNotNone(resp.headers.get("X-IGT-Total-Ms"))
                    entries = json.loads(resp.read().decode("utf-8"))
                    self.assertEqual(len(entries), 1)
                    self.assertEqual(entries[0]["translation"], "HELLO WORLD")
                    self.assertTrue(entries[0]["is_new"])

                # Repeat -> is_new False
                with urlopen(req, timeout=5) as resp:
                    entries = json.loads(resp.read().decode("utf-8"))
                    self.assertFalse(entries[0]["is_new"])

                # POST /reset -> next frame is_new True again
                reset_req = Request(f"http://127.0.0.1:{port}/reset", data=b"", method="POST")
                with urlopen(reset_req, timeout=5) as resp:
                    self.assertEqual(resp.status, 200)

                with urlopen(req, timeout=5) as resp:
                    entries = json.loads(resp.read().decode("utf-8"))
                    self.assertTrue(entries[0]["is_new"])
            finally:
                httpd.shutdown()
                httpd.server_close()
                t.join(timeout=2)

    def test_real_rapidocr_and_ct2_on_screenshot(self):
        """Smoke-test real RapidOCR PP-OCRv5 + real local CTranslate2 INT8 on screenshot.png."""
        screenshot = Path(__file__).resolve().parents[1] / "screenshot.png"
        if not screenshot.exists():
            self.skipTest("screenshot.png missing")
        try:
            import rapidocr  # noqa: F401
            import ctranslate2  # noqa: F401
            import transformers  # noqa: F401
        except ImportError:
            self.skipTest("rapidocr/ctranslate2/transformers not installed")

        svc = server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            ocr_engine="rapidocr",
            translator_engine="local",
            ocr_device="auto",
            translator_device="cpu",
            max_vram_mb=512,
            report_file_path="",
        )
        svc.preload()
        entries = svc.create_entries(screenshot.read_bytes())
        self.assertGreaterEqual(len(entries), 2)
        joined = " ".join(e["message"] for e in entries)
        self.assertIn("Vault-Tec", joined)
        self.assertTrue(all(e["is_new"] for e in entries))
        self.assertLess(svc.last_stats["total_ms"], 3000.0)


if __name__ == "__main__":
    unittest.main()
