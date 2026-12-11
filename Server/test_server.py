#!/usr/bin/env python3
"""Unit and HTTP integration tests for Server/server.py."""
import json
import os
import tempfile
import threading
import unittest
from urllib.request import Request, urlopen

import server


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


class TestServer(unittest.TestCase):
    def test_service_reuses_reader_and_maps_entries(self):
        with tempfile.TemporaryDirectory() as td:
            report = os.path.join(td, "report.txt")
            reader = FakeReader([
                [[[100, 50], [300, 50], [300, 90], [100, 90]], "Hola mundo", 0.95],
                [[[10, 10], [50, 10], [50, 30], [10, 30]], "noise", 0.05],  # below min_confidence
                [[[100, 120], [260, 120], [260, 155], [100, 155]], "¿Cómo estás?", 0.88],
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
            self.assertEqual(entries[0], {
                "x": 100, "y": 50, "w": 200, "h": 40,
                "message": "Hola mundo", "translation": "Hello world",
            })
            self.assertEqual(entries[1]["message"], "¿Cómo estás?")
            self.assertEqual(entries[1]["translation"], "How are you?")

            with open(report, "r", encoding="utf-8") as f:
                content = f.read()
            self.assertIn("Hola mundo\nHello world", content)

    def test_merge_x_overlapping(self):
        svc = server.TranslatorService(merge_x_overlapping=True, report_file_path="")
        entries = [
            {"x": 10, "y": 50, "w": 100, "h": 30, "message": "Hola", "translation": "Hello"},
            {"x": 90, "y": 55, "w": 80, "h": 30, "message": "mundo", "translation": "world"},
        ]
        merged = svc.merge_x_overlapping_entries(entries)
        self.assertEqual(len(merged), 1)
        self.assertEqual(merged[0]["message"], "Hola mundo")
        self.assertEqual(merged[0]["translation"], "Hello world")
        self.assertEqual(merged[0]["x"], 10)
        self.assertEqual(merged[0]["w"], 160)

    def test_http_endpoints(self):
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
                # GET /health
                with urlopen(f"http://127.0.0.1:{port}/health", timeout=5) as resp:
                    self.assertEqual(resp.status, 200)
                    data = json.loads(resp.read().decode("utf-8"))
                    self.assertEqual(data["status"], "ok")
                    self.assertEqual(data["engine"], "easyocr")

                # POST /
                req = Request(
                    f"http://127.0.0.1:{port}/",
                    data=b"BM00000000",
                    headers={"Content-Type": "image/bmp"},
                    method="POST",
                )
                with urlopen(req, timeout=5) as resp:
                    self.assertEqual(resp.status, 200)
                    entries = json.loads(resp.read().decode("utf-8"))
                    self.assertEqual(len(entries), 1)
                    self.assertEqual(entries[0]["translation"], "HELLO WORLD")
            finally:
                httpd.shutdown()
                httpd.server_close()
                t.join(timeout=2)


if __name__ == "__main__":
    unittest.main()
