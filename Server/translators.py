"""Fast local (CTranslate2 INT8, OpenAI-compat LLM) and cached online translators."""

from __future__ import annotations

from collections import OrderedDict
import json
import os
from pathlib import Path
import threading
from typing import Dict, List, Optional
import urllib.request


# Well-known Helsinki-NLP Opus-MT models for fast INT8 CTranslate2 translation
OPUS_MT_OVERRIDES: Dict[tuple[str, str], str] = {
    ("ja", "en"): "Helsinki-NLP/opus-mt-jap-en",
    ("zh", "en"): "Helsinki-NLP/opus-mt-zh-en",
    ("ko", "en"): "Helsinki-NLP/opus-mt-ko-en",
    ("pt", "en"): "Helsinki-NLP/opus-mt-ROMANCE-en",
    ("es", "en"): "Helsinki-NLP/opus-mt-es-en",
    ("fr", "en"): "Helsinki-NLP/opus-mt-fr-en",
    ("de", "en"): "Helsinki-NLP/opus-mt-de-en",
    ("it", "en"): "Helsinki-NLP/opus-mt-it-en",
    ("ru", "en"): "Helsinki-NLP/opus-mt-ru-en",
    ("pl", "en"): "Helsinki-NLP/opus-mt-pl-en",
    ("uk", "en"): "Helsinki-NLP/opus-mt-uk-en",
    ("ar", "en"): "Helsinki-NLP/opus-mt-ar-en",
}


class LRUCache:
    def __init__(self, max_size: int = 2048):
        self.max_size = max_size
        self._data: OrderedDict[str, str] = OrderedDict()
        self._lock = threading.Lock()

    def get(self, key: str) -> Optional[str]:
        with self._lock:
            val = self._data.get(key)
            if val is not None:
                self._data.move_to_end(key)
            return val

    def put(self, key: str, value: str) -> None:
        with self._lock:
            self._data[key] = value
            self._data.move_to_end(key)
            while len(self._data) > self.max_size:
                self._data.popitem(last=False)


class BaseTranslator:
    name = "base"

    def __init__(self, cache_size: int = 2048):
        self._cache = LRUCache(cache_size)

    def translate_batch_uncached(self, texts: List[str]) -> List[str]:
        raise NotImplementedError

    def translate_batch(self, texts: List[str]) -> List[str]:
        if not texts:
            return []
        results: List[Optional[str]] = [None] * len(texts)
        missing_indices: List[int] = []
        missing_texts: List[str] = []

        for i, text in enumerate(texts):
            cached = self._cache.get(text)
            if cached is not None:
                results[i] = cached
            else:
                missing_indices.append(i)
                missing_texts.append(text)

        if missing_texts:
            translated = self.translate_batch_uncached(missing_texts)
            for idx, src, dst in zip(missing_indices, missing_texts, translated):
                clean = dst.strip() if dst else ""
                if clean:
                    self._cache.put(src, clean)
                results[idx] = clean

        return [r if r is not None else "" for r in results]

    def translate(self, text: str) -> str:
        res = self.translate_batch([text])
        return res[0] if res else ""


class CTranslate2OpusTranslator(BaseTranslator):
    """
    Ultra-fast local NMT using CTranslate2 INT8 on Helsinki-NLP/opus-mt models.
    - ~15-25 ms per sentence on CPU (0 MiB VRAM!)
    - ~70 ms for a 4-sentence batch on CPU
    - Automatically downloads & converts once into ~/.cache/ingame-translator/ct2/
    """

    def __init__(
        self,
        source_lang: str = "es",
        dest_lang: str = "en",
        device: str = "cpu",
        model_id: Optional[str] = None,
        threads: int = 4,
        cache_dir: Optional[str] = None,
    ):
        super().__init__()
        self.source_lang = source_lang.lower().split("-")[0]
        self.dest_lang = dest_lang.lower().split("-")[0]
        self.device = device
        self.threads = max(1, int(threads))
        self.model_id = model_id or self._resolve_model_id(self.source_lang, self.dest_lang)
        default_cache = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "ingame-translator" / "ct2"
        self.cache_root = Path(cache_dir) if cache_dir else default_cache
        self._translator = None
        self._tokenizer = None
        self._lock = threading.Lock()

    @property
    def name(self) -> str:
        return f"ct2({self.device})"

    @staticmethod
    def _resolve_model_id(src: str, dst: str) -> str:
        if (src, dst) in OPUS_MT_OVERRIDES:
            return OPUS_MT_OVERRIDES[(src, dst)]
        return f"Helsinki-NLP/opus-mt-{src}-{dst}"

    def ensure_loaded(self) -> None:
        if self._translator is not None:
            return
        with self._lock:
            if self._translator is not None:
                return
            import ctranslate2
            from ctranslate2.converters import TransformersConverter
            from transformers import AutoTokenizer

            slug = self.model_id.replace("/", "__") + "_int8"
            out_dir = self.cache_root / slug
            out_dir.mkdir(parents=True, exist_ok=True)
            model_bin = out_dir / "model.bin"

            if not model_bin.exists():
                print(
                    f"[Translator] Converting {self.model_id} -> CTranslate2 INT8 ({out_dir})...",
                    flush=True,
                )
                TransformersConverter(self.model_id).convert(
                    str(out_dir), quantization="int8", force=True
                )

            self._tokenizer = AutoTokenizer.from_pretrained(self.model_id)
            compute_type = "int8" if self.device == "cpu" else "int8_float16"
            self._translator = ctranslate2.Translator(
                str(out_dir),
                device=self.device,
                compute_type=compute_type,
                intra_threads=self.threads if self.device == "cpu" else 1,
            )
            print(
                f"[Translator] Loaded local CTranslate2 INT8 ({self.model_id} on {self.device})",
                flush=True,
            )

    def translate_batch_uncached(self, texts: List[str]) -> List[str]:
        self.ensure_loaded()
        with self._lock:
            batch_tokens = [
                self._tokenizer.convert_ids_to_tokens(self._tokenizer.encode(t))
                for t in texts
            ]
            results = self._translator.translate_batch(
                batch_tokens,
                beam_size=1,
                max_decoding_length=192,
                repetition_penalty=1.15,
            )
            outputs: List[str] = []
            for r in results:
                ids = self._tokenizer.convert_tokens_to_ids(r.hypotheses[0])
                outputs.append(self._tokenizer.decode(ids, skip_special_tokens=True).strip())
            return outputs


class OnlineGoogleTranslator(BaseTranslator):
    """Online GoogleTranslator via deep-translator with batching and LRU caching."""

    def __init__(self, source_lang: str = "auto", dest_lang: str = "en"):
        super().__init__()
        self.source_lang = source_lang
        self.dest_lang = dest_lang
        self._translator = None
        self._lock = threading.Lock()

    @property
    def name(self) -> str:
        return "online(google)"

    def _ensure(self):
        if self._translator is None:
            from deep_translator import GoogleTranslator

            self._translator = GoogleTranslator(source=self.source_lang, target=self.dest_lang)
        return self._translator

    def translate_batch_uncached(self, texts: List[str]) -> List[str]:
        with self._lock:
            tr = self._ensure()
            outputs: List[str] = []
            for t in texts:
                try:
                    res = tr.translate(t)
                    outputs.append(res if res else t)
                except Exception as exc:
                    print(f"[Translator] Online translation failed for '{t}': {exc}", flush=True)
                    outputs.append(t)
            return outputs


class OpenAILLMTranslator(BaseTranslator):
    """
    Local/remote OpenAI-compatible LLM translator (e.g. llama.cpp / Ollama running
    HY-MT-1.8B-Q4 ~1.5 GB VRAM or Qwen2.5-3B-Q4 ~2.2 GB VRAM for contextual RPG dialogue).
    """

    def __init__(
        self,
        source_lang: str = "es",
        dest_lang: str = "en",
        base_url: str = "http://127.0.0.1:11434/v1",
        model: str = "qwen2.5:3b",
        api_key: str = "local",
        timeout_s: float = 20.0,
    ):
        super().__init__()
        self.source_lang = source_lang
        self.dest_lang = dest_lang
        self.base_url = base_url.rstrip("/")
        self.model = model
        self.api_key = api_key
        self.timeout_s = timeout_s

    @property
    def name(self) -> str:
        return f"llm({self.model})"

    def translate_batch_uncached(self, texts: List[str]) -> List[str]:
        prompt = (
            f"Translate each video game text line from {self.source_lang} to natural {self.dest_lang}. "
            "Return ONLY a JSON array of translated strings in the exact same order, with no commentary.\n"
            f"Input JSON: {json.dumps(texts, ensure_ascii=False)}"
        )
        payload = {
            "model": self.model,
            "temperature": 0.1,
            "messages": [{"role": "user", "content": prompt}],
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
        try:
            with urllib.request.urlopen(req, timeout=self.timeout_s) as resp:
                body = json.loads(resp.read().decode("utf-8"))
            content = body["choices"][0]["message"]["content"].strip()
            if content.startswith("```"):
                content = content.split("\n", 1)[-1].rsplit("```", 1)[0].strip()
            parsed = json.loads(content)
            if isinstance(parsed, list) and len(parsed) == len(texts):
                return [str(x).strip() for x in parsed]
        except Exception as exc:
            print(f"[Translator] LLM batch translation failed: {exc}", flush=True)
        return list(texts)


class HybridFallbackTranslator(BaseTranslator):
    """Uses primary local translator (CTranslate2 INT8), gracefully falling back to online if unavailable."""

    def __init__(self, primary: BaseTranslator, fallback: BaseTranslator):
        super().__init__()
        self.primary = primary
        self.fallback = fallback
        self._using_fallback = False

    @property
    def name(self) -> str:
        return self.fallback.name if self._using_fallback else self.primary.name

    def translate_batch_uncached(self, texts: List[str]) -> List[str]:
        if not self._using_fallback:
            try:
                return self.primary.translate_batch_uncached(texts)
            except Exception as exc:
                print(
                    f"[Translator] Primary {self.primary.name} failed ({exc}); falling back to {self.fallback.name}",
                    flush=True,
                )
                self._using_fallback = True
        return self.fallback.translate_batch_uncached(texts)
