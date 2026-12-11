#!/usr/bin/env python3
"""Unit and integration tests for src/server/server.py, ocr_engines.py, translators.py, and text_tracker.py."""

import json
import os
import tempfile
import threading
import unittest
from pathlib import Path
from urllib.request import Request, urlopen

import numpy as np

import server.server as server
from ocr_engines import decode_image_bytes
from text_tracker import IncrementalTextTracker, group_multiline_blocks, is_meaningful_text
from translators import LlamaCppTranslator, language_full_name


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
            {
                "x": 450,
                "y": 840,
                "w": 900,
                "h": 34,
                "message": "No te preocupes. En cuanto instalemos",
                "translation": "",
            },
            {
                "x": 580,
                "y": 880,
                "w": 640,
                "h": 34,
                "message": "los últimos, cerraremos esa puerta.",
                "translation": "",
            },
            {"x": 50, "y": 100, "w": 160, "h": 28, "message": "VAULT-TEC", "translation": ""},
        ]
        grouped = group_multiline_blocks(entries)
        self.assertEqual(len(grouped), 2)
        sub = next(g for g in grouped if "No te preocupes" in g["message"])
        self.assertEqual(
            sub["message"],
            "No te preocupes. En cuanto instalemos los últimos, cerraremos esa puerta.",
        )

    def test_overlapping_subtitle_boxes_merge_and_numbered_choices_split(self):
        # RapidOCR padded boxes often slightly overlap vertically (vertical_gap < 0)
        # while numbered RPG dialogue choices ("1. ...", "2. ...") should stay separate.
        entries = [
            {"x": 420, "y": 640, "w": 900, "h": 34, "message": "Es ist schon Monate her,", "translation": ""},
            {
                "x": 420,
                "y": 670,
                "w": 880,
                "h": 34,
                "message": "dass ich ein neues Gesicht sah.",
                "translation": "",
            },
            {
                "x": 420,
                "y": 710,
                "w": 520,
                "h": 32,
                "message": "1. Was gibt es zu wissen?",
                "translation": "",
            },
            {
                "x": 420,
                "y": 745,
                "w": 560,
                "h": 32,
                "message": "2. Erzähl mir von den Jägern.",
                "translation": "",
            },
        ]
        grouped = group_multiline_blocks(entries)
        self.assertEqual(len(grouped), 3)
        self.assertEqual(grouped[0]["message"], "Es ist schon Monate her, dass ich ein neues Gesicht sah.")
        self.assertEqual(grouped[1]["message"], "1. Was gibt es zu wissen?")
        self.assertEqual(grouped[2]["message"], "2. Erzähl mir von den Jägern.")

    def test_short_words_preserved_before_noise_filter(self):
        # Regression test: 1-2 letter words ("La", "al", "o", "de") detected as separate
        # OCR boxes on the same line must be stitched into sentences before HUD noise filtering.
        reader = FakeReader(
            [
                [[[40, 120], [180, 120], [180, 148], [40, 148]], "Bienvenido", 0.99],
                [[[190, 120], [218, 120], [218, 148], [190, 148]], "al", 0.98],
                [[[228, 120], [340, 120], [340, 148], [228, 148]], "Refugio!", 0.99],
                [[[40, 160], [72, 160], [72, 188], [40, 188]], "La", 0.99],
                [[[82, 160], [260, 160], [260, 188], [82, 188]], "puerta esta cerrada.", 0.99],
                [
                    [[120, 16], [148, 16], [148, 38], [120, 38]],
                    "95",
                    0.99,
                ],  # standalone HUD number -> filtered
            ]
        )
        translator = FakeTranslator(
            {
                "Bienvenido al Refugio! La puerta esta cerrada.": "Welcome to the Shelter! The door is closed.",
            }
        )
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
            reader = FakeReader(
                [
                    [[[100, 50], [300, 50], [300, 90], [100, 90]], "Hola mundo", 0.95],
                    [[[10, 10], [50, 10], [50, 30], [10, 30]], "noise", 0.05],  # below min_confidence
                    [[[100, 220], [260, 220], [260, 255], [100, 255]], "¿Cómo estás?", 0.88],
                    [[[10, 300], [30, 300], [30, 320], [10, 320]], "05", 0.99],  # HUD number noise
                ]
            )
            translator = FakeTranslator(
                {
                    "Hola mundo": "Hello world",
                    "¿Cómo estás?": "How are you?",
                }
            )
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

            with open(report, encoding="utf-8") as f:
                content = f.read()
            self.assertIn("Hola mundo\nHello world", content)

    def test_http_endpoints_and_reset(self):
        with tempfile.TemporaryDirectory() as td:
            report = os.path.join(td, "report.txt")
            reader = FakeReader(
                [
                    [[[120, 160], [420, 160], [420, 210], [120, 210]], "HOLA MUNDO", 0.99],
                ]
            )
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


class _FakeLlamaModel:
    def __init__(self, responses):
        self.responses = responses
        self.calls = 0

    def create_chat_completion(self, messages, **_kwargs):
        self.calls += 1
        user_msg = messages[-1]["content"]
        for k, v in self.responses.items():
            if k in user_msg:
                return {"choices": [{"message": {"content": v}}]}
        return {"choices": [{"message": {"content": "EN:" + user_msg}}]}


class TestLlamaCppTranslator(unittest.TestCase):
    def test_language_full_name(self):
        self.assertEqual(language_full_name("es"), "Spanish")
        self.assertEqual(language_full_name("en"), "English")
        self.assertEqual(language_full_name("zh-CN"), "Chinese")
        self.assertEqual(language_full_name("ja"), "Japanese")
        self.assertEqual(language_full_name("klingon"), "klingon")

    def test_prompt_templates_hymt_vs_general(self):
        hymt = LlamaCppTranslator(source_lang="es", dest_lang="en")
        self.assertTrue(hymt._is_hymt_model())
        msgs = hymt._build_messages("Guardia del Refugio")
        self.assertEqual(len(msgs), 1)
        self.assertEqual(msgs[0]["role"], "user")
        self.assertIn("Translate the following segment into English", msgs[0]["content"])
        self.assertIn("Guardia del Refugio", msgs[0]["content"])

        qwen = LlamaCppTranslator(
            source_lang="es",
            dest_lang="en",
            repo_id="Qwen/Qwen2.5-1.5B-Instruct-GGUF",
            filename="qwen2.5-1.5b-instruct-q4_k_m.gguf",
        )
        self.assertFalse(qwen._is_hymt_model())
        qmsgs = qwen._build_messages("Hola")
        self.assertEqual(len(qmsgs), 2)
        self.assertEqual(qmsgs[0]["role"], "system")
        self.assertEqual(qmsgs[1]["content"], "Hola")

    def test_clean_output_strips_markdown_quotes_and_normalizes_ascii(self):
        self.assertEqual(
            LlamaCppTranslator._clean_output('```\n"It\u2019s safe\u2026"\n```'),
            "It's safe...",
        )
        self.assertEqual(
            LlamaCppTranslator._clean_output("\u201cHello \u2014 world\u201d"),
            "Hello - world",
        )

    def test_inprocess_caching_and_service_wiring(self):
        tr = LlamaCppTranslator(source_lang="es", dest_lang="en")
        fake_llm = _FakeLlamaModel({"Comerciante": '"Merchant"'})
        tr._llm = fake_llm
        tr.active_gpu_layers = 0

        self.assertEqual(tr.translate_batch(["Comerciante"]), ["Merchant"])
        self.assertEqual(tr.translate_batch(["Comerciante"]), ["Merchant"])
        self.assertEqual(fake_llm.calls, 1)

        svc = server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            translator_engine="llamacpp",
            llama_gpu_layers=0,
            llama_ctx=512,
            report_file_path="",
            reader=FakeReader([]),
        )
        tr_inst = svc.ensure_translator()
        self.assertIsInstance(tr_inst, LlamaCppTranslator)
        self.assertEqual(tr_inst.n_gpu_layers, 0)
        self.assertEqual(tr_inst.n_ctx, 512)

        svc_alias = server.TranslatorService(
            source_lang="es",
            dest_lang="en",
            translator_engine="llama",
            report_file_path="",
            reader=FakeReader([]),
        )
        self.assertIsInstance(svc_alias.ensure_translator(), LlamaCppTranslator)

    def test_real_llamacpp_translation_if_cached(self):
        """Run a real llama-cpp-python inference if the default GGUF is already cached locally."""
        try:
            import llama_cpp  # noqa: F401
            from huggingface_hub import try_to_load_from_cache
        except ImportError:
            self.skipTest("llama_cpp or huggingface_hub not installed")

        cached = try_to_load_from_cache(
            repo_id="tencent/HY-MT1.5-1.8B-GGUF",
            filename="HY-MT1.5-1.8B-Q4_K_M.gguf",
        )
        if not isinstance(cached, str) or not Path(cached).exists():
            self.skipTest("HY-MT1.5-1.8B-Q4_K_M.gguf not in local HF cache")

        tr = LlamaCppTranslator(source_lang="es", dest_lang="en", model_path=cached, n_gpu_layers=0)
        out = tr.translate_batch(["Comerciante"])[0]
        self.assertIn("merchant", out.lower())


if __name__ == "__main__":
    unittest.main()
