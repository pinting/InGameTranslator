"""Fast local (llama.cpp GGUF, CTranslate2 INT8, OpenAI-compat LLM) and cached online translators."""

from __future__ import annotations

import atexit
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.request
from collections import OrderedDict
from pathlib import Path

from cuda_runtime import ensure_cuda_runtime_loaded, get_default_models_dir

# Well-known Helsinki-NLP Opus-MT models for fast INT8 CTranslate2 translation
OPUS_MT_OVERRIDES: dict[tuple[str, str], str] = {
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

LANGUAGE_NAMES: dict[str, str] = {
    "en": "English",
    "es": "Spanish",
    "fr": "French",
    "de": "German",
    "it": "Italian",
    "pt": "Portuguese",
    "ru": "Russian",
    "ja": "Japanese",
    "ko": "Korean",
    "zh": "Chinese",
    "zh-hant": "Traditional Chinese",
    "pl": "Polish",
    "cs": "Czech",
    "nl": "Dutch",
    "tr": "Turkish",
    "uk": "Ukrainian",
    "ar": "Arabic",
    "vi": "Vietnamese",
    "th": "Thai",
    "id": "Indonesian",
    "hi": "Hindi",
    "hu": "Hungarian",
    "sv": "Swedish",
    "ro": "Romanian",
}

DEFAULT_LLAMA_REPO = "tencent/HY-MT1.5-1.8B-GGUF"
DEFAULT_LLAMA_FILE = "HY-MT1.5-1.8B-Q4_K_M.gguf"


def language_full_name(code: str) -> str:
    low = code.lower().strip()
    if low in LANGUAGE_NAMES:
        return LANGUAGE_NAMES[low]
    short = low.split("-")[0]
    return LANGUAGE_NAMES.get(short, code)


class LRUCache:
    def __init__(self, max_size: int = 2048):
        self.max_size = max_size
        self._data: OrderedDict[str, str] = OrderedDict()
        self._lock = threading.Lock()

    def get(self, key: str) -> str | None:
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

    def translate_batch_uncached(self, texts: list[str]) -> list[str]:
        raise NotImplementedError

    def translate_batch(self, texts: list[str]) -> list[str]:
        if not texts:
            return []
        results: list[str | None] = [None] * len(texts)
        missing_indices: list[int] = []
        missing_texts: list[str] = []

        for i, text in enumerate(texts):
            cached = self._cache.get(text)
            if cached is not None:
                results[i] = cached
            else:
                missing_indices.append(i)
                missing_texts.append(text)

        if missing_texts:
            translated = self.translate_batch_uncached(missing_texts)
            for idx, src, dst in zip(missing_indices, missing_texts, translated, strict=False):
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
    - ~19-35 ms per sentence on CPU (0 MiB VRAM!)
    - Automatically downloads & converts once into ~/.cache/ingame-translator/ct2/
    """

    def __init__(
        self,
        source_lang: str = "es",
        dest_lang: str = "en",
        device: str = "cpu",
        model_id: str | None = None,
        threads: int = 4,
        cache_dir: str | None = None,
    ):
        super().__init__()
        self.source_lang = source_lang.lower().split("-")[0]
        self.dest_lang = dest_lang.lower().split("-")[0]
        self.device = device
        self.threads = max(1, int(threads))
        self.model_id = model_id or self._resolve_model_id(self.source_lang, self.dest_lang)
        self.cache_root = Path(cache_dir) if cache_dir else (get_default_models_dir() / "ct2")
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
                legacy_dir = (
                    Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache"))
                    / "ingame-translator"
                    / "ct2"
                    / slug
                )
                if (legacy_dir / "model.bin").is_file() and legacy_dir.resolve() != out_dir.resolve():
                    print(
                        f"[Translator] Copying cached CTranslate2 INT8 model -> {out_dir}...",
                        flush=True,
                    )
                    shutil.copytree(legacy_dir, out_dir, dirs_exist_ok=True)
                else:
                    print(
                        f"[Translator] Converting {self.model_id} -> CTranslate2 INT8 ({out_dir})...",
                        flush=True,
                    )
                    TransformersConverter(self.model_id).convert(
                        str(out_dir), quantization="int8", force=True
                    )

            if (out_dir / "tokenizer_config.json").exists():
                self._tokenizer = AutoTokenizer.from_pretrained(str(out_dir))
            else:
                self._tokenizer = AutoTokenizer.from_pretrained(self.model_id)
                try:
                    self._tokenizer.save_pretrained(str(out_dir))
                except Exception:
                    pass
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

    def translate_batch_uncached(self, texts: list[str]) -> list[str]:
        self.ensure_loaded()
        with self._lock:
            batch_tokens = [self._tokenizer.convert_ids_to_tokens(self._tokenizer.encode(t)) for t in texts]
            results = self._translator.translate_batch(
                batch_tokens,
                beam_size=1,
                max_decoding_length=192,
                repetition_penalty=1.15,
            )
            outputs: list[str] = []
            for r in results:
                ids = self._tokenizer.convert_tokens_to_ids(r.hypotheses[0])
                outputs.append(self._tokenizer.decode(ids, skip_special_tokens=True).strip())
            return outputs


class LlamaCppTranslator(BaseTranslator):
    """
    Runs llama.cpp directly from Python via `llama-cpp-python` (in-process libllama) OR
    by spawning a managed `llama-server` subprocess when `server_bin` is provided.

    Default model: `tencent/HY-MT1.5-1.8B-GGUF` (`HY-MT1.5-1.8B-Q4_K_M.gguf`, ~1.1 GB),
    a purpose-built 33-language machine translation model that fits easily inside a 6 GB
    VRAM budget (or runs at 0 MiB VRAM on CPU with `n_gpu_layers=0`).
    """

    def __init__(
        self,
        source_lang: str = "es",
        dest_lang: str = "en",
        model_path: str | None = None,
        repo_id: str = DEFAULT_LLAMA_REPO,
        filename: str = DEFAULT_LLAMA_FILE,
        n_gpu_layers: int = -1,
        n_ctx: int = 1024,
        n_threads: int = 4,
        server_bin: str | None = None,
        models_dir: str | Path | None = None,
    ):
        super().__init__()
        self.source_lang = source_lang
        self.dest_lang = dest_lang
        self.target_lang_name = language_full_name(dest_lang)
        self.source_lang_name = language_full_name(source_lang)
        self.model_path = model_path
        self.repo_id = repo_id
        self.filename = filename
        self.n_gpu_layers = int(n_gpu_layers)
        self.n_ctx = max(256, int(n_ctx))
        self.n_threads = max(1, int(n_threads))
        self.models_dir = Path(models_dir) if models_dir else get_default_models_dir()
        self.server_bin = server_bin or self._discover_bundled_llama_server()

        self.active_gpu_layers = self.n_gpu_layers
        self._llm = None
        self._proc: subprocess.Popen | None = None
        self._server_url: str | None = None
        self._lock = threading.Lock()

    @staticmethod
    def _discover_bundled_llama_server() -> str | None:
        """Auto-discover bundled NVIDIA llama-server binary in <root>/runtime/llama-cpp/."""
        if os.environ.get("IGT_LLAMA_INPROCESS", "").strip() == "1":
            return None
        exe_name = "llama-server.exe" if sys.platform == "win32" else "llama-server"
        here = Path(__file__).resolve()
        for root in (here.parents[1], here.parents[2]):
            for candidate in (
                root / "runtime" / "llama-cpp" / exe_name,
                root / "runtime" / "llama-cpp" / "build" / "bin" / exe_name,
            ):
                if candidate.is_file():
                    return str(candidate)
        return None

    @property
    def name(self) -> str:
        dev = "gpu" if self.active_gpu_layers != 0 else "cpu"
        short = Path(self.model_path).stem if self.model_path else Path(self.filename).stem
        if len(short) > 18:
            short = short[:18]
        return f"llama.cpp({dev}:{short})"

    def _is_hymt_model(self) -> bool:
        ref = (self.model_path or f"{self.repo_id}/{self.filename}").lower()
        return "hy-mt" in ref or "hunyuan-mt" in ref

    def _resolve_gguf_path(self) -> str:
        if self.model_path:
            p = Path(self.model_path).expanduser()
            if not p.exists():
                raise FileNotFoundError(f"GGUF model file not found: {p}")
            return str(p)

        gguf_dir = self.models_dir / "gguf"
        local_file = gguf_dir / self.filename
        if local_file.is_file() and local_file.stat().st_size > 1_000_000:
            return str(local_file)

        gguf_dir.mkdir(parents=True, exist_ok=True)
        from huggingface_hub import hf_hub_download, try_to_load_from_cache

        cached = try_to_load_from_cache(repo_id=self.repo_id, filename=self.filename)
        if isinstance(cached, str) and Path(cached).is_file():
            print(f"[Translator] Copying cached GGUF model into {local_file}...", flush=True)
            shutil.copy2(cached, local_file)
            return str(local_file)

        print(
            f"[Translator] Downloading GGUF model {self.repo_id}/{self.filename} -> {local_file}...",
            flush=True,
        )
        downloaded = hf_hub_download(
            repo_id=self.repo_id,
            filename=self.filename,
            local_dir=str(gguf_dir),
        )
        return str(downloaded)

    def _build_messages(self, text: str) -> list[dict[str, str]]:
        if self._is_hymt_model():
            # Official Tencent HY-MT1.5 prompt template (no system prompt)
            prompt = (
                f"Translate the following segment into {self.target_lang_name}, "
                f"without additional explanation.\n\n{text}"
            )
            return [{"role": "user", "content": prompt}]

        return [
            {
                "role": "system",
                "content": (
                    f"You are a fast video game translator. Translate from {self.source_lang_name} "
                    f"to natural {self.target_lang_name}. Output ONLY the translated text with no quotes or explanation."
                ),
            },
            {"role": "user", "content": text},
        ]

    @staticmethod
    def _clean_output(raw: str) -> str:
        text = raw.strip()
        if text.startswith("```"):
            text = text.split("\n", 1)[-1].rsplit("```", 1)[0].strip()
        # Normalize typographic quotes/dashes to ASCII so in-game ImGui/bitmap fonts never show '?'
        for src_ch, dst_ch in (
            ("\u2019", "'"),
            ("\u2018", "'"),
            ("\u201c", '"'),
            ("\u201d", '"'),
            ("\u2014", "-"),
            ("\u2013", "-"),
            ("\u2026", "..."),
        ):
            text = text.replace(src_ch, dst_ch)
        # Strip surrounding matching quotes if a general LLM added them
        if len(text) >= 2 and text[0] == text[-1] and text[0] in ('"', "'"):
            text = text[1:-1].strip()
        return text

    def _launch_server_once(self, gguf_path: str, gpu_layers: int) -> None:
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
        sock.close()

        ngl = max(0, gpu_layers) if gpu_layers >= 0 else 99
        cmd = [
            str(self.server_bin),
            "--model",
            gguf_path,
            "--host",
            "127.0.0.1",
            "--port",
            str(port),
            "--ctx-size",
            str(self.n_ctx),
            "--threads",
            str(self.n_threads),
            "--n-gpu-layers",
            str(ngl),
            "--flash-attn",
            "auto",
        ]
        env = os.environ.copy()
        bin_dir = str(Path(str(self.server_bin)).resolve().parent)
        if sys.platform == "win32":
            env["PATH"] = f"{bin_dir}{os.pathsep}{env.get('PATH', '')}"
        else:
            cur_ld = env.get("LD_LIBRARY_PATH", "")
            env["LD_LIBRARY_PATH"] = f"{bin_dir}{os.pathsep}{cur_ld}" if cur_ld else bin_dir

        print(
            f"[Translator] Starting managed llama-server ({Path(str(self.server_bin)).name}, "
            f"ngl={ngl}) on 127.0.0.1:{port}...",
            flush=True,
        )
        self._proc = subprocess.Popen(
            cmd,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        atexit.register(self.close)

        base_url = f"http://127.0.0.1:{port}"
        deadline = time.monotonic() + 45.0
        while time.monotonic() < deadline:
            if self._proc.poll() is not None:
                rc = self._proc.returncode
                self._proc = None
                raise RuntimeError(f"llama-server exited prematurely with code {rc}")
            try:
                with urllib.request.urlopen(f"{base_url}/health", timeout=1.0) as resp:
                    if resp.status == 200:
                        self._server_url = f"{base_url}/v1"
                        self.active_gpu_layers = gpu_layers
                        print(
                            f"[Translator] Managed llama-server ready at {self._server_url} "
                            f"(ngl={ngl}, model={Path(gguf_path).name})",
                            flush=True,
                        )
                        return
            except Exception:
                time.sleep(0.15)
        self.close()
        raise RuntimeError("Timed out waiting for managed llama-server /health")

    def _start_managed_server(self, gguf_path: str) -> None:
        try:
            self._launch_server_once(gguf_path, self.n_gpu_layers)
        except Exception as exc:
            if self.n_gpu_layers != 0:
                print(
                    f"[Translator] Managed llama-server GPU start failed ({exc}); "
                    "retrying with 0-VRAM CPU mode",
                    flush=True,
                )
                self._launch_server_once(gguf_path, 0)
            else:
                raise

    def ensure_loaded(self) -> None:
        if self._llm is not None or self._server_url is not None:
            return
        with self._lock:
            if self._llm is not None or self._server_url is not None:
                return
            ensure_cuda_runtime_loaded()
            gguf_path = self._resolve_gguf_path()

            if self.server_bin:
                self._start_managed_server(gguf_path)
                return

            from llama_cpp import Llama, llama_supports_gpu_offload

            effective_gpu_layers = self.n_gpu_layers
            if effective_gpu_layers != 0 and not llama_supports_gpu_offload():
                print(
                    "[Translator] llama-cpp-python was built without GPU offload (CPU-only); "
                    "running with 0 VRAM on CPU. For CUDA offload rebuild with: "
                    "CMAKE_ARGS='-DGGML_CUDA=on -DGGML_NATIVE=OFF -DGGML_AVX2=ON -DGGML_AVX512=OFF' "
                    "uv sync --reinstall-package llama-cpp-python",
                    flush=True,
                )
                effective_gpu_layers = 0

            # Try requested GPU layers first; automatically fall back to 0-VRAM CPU if GPU fails/OOMs
            try:
                self._llm = Llama(
                    model_path=gguf_path,
                    n_gpu_layers=effective_gpu_layers,
                    n_ctx=self.n_ctx,
                    n_threads=self.n_threads,
                    verbose=False,
                )
                self.active_gpu_layers = effective_gpu_layers
            except Exception as exc:
                if effective_gpu_layers != 0:
                    print(
                        f"[Translator] llama.cpp GPU load failed ({exc}); falling back to 0-VRAM CPU mode",
                        flush=True,
                    )
                    self._llm = Llama(
                        model_path=gguf_path,
                        n_gpu_layers=0,
                        n_ctx=self.n_ctx,
                        n_threads=self.n_threads,
                        verbose=False,
                    )
                    self.active_gpu_layers = 0
                else:
                    raise

            print(
                f"[Translator] Loaded in-process llama.cpp ({Path(gguf_path).name}, "
                f"ngl={self.active_gpu_layers}, ctx={self.n_ctx}, threads={self.n_threads})",
                flush=True,
            )

    def close(self) -> None:
        if self._proc is not None:
            try:
                self._proc.terminate()
                self._proc.wait(timeout=3.0)
            except Exception:
                try:
                    self._proc.kill()
                except Exception:
                    pass
            self._proc = None
            self._server_url = None

    def _translate_one_inprocess(self, text: str) -> str:
        messages = self._build_messages(text)
        resp = self._llm.create_chat_completion(
            messages=messages,
            max_tokens=160,
            temperature=0.2,
            top_k=20,
            top_p=0.6,
            repeat_penalty=1.05,
        )
        content = resp["choices"][0]["message"]["content"]
        return self._clean_output(str(content))

    def _translate_one_server(self, text: str) -> str:
        payload = {
            "model": "local",
            "messages": self._build_messages(text),
            "max_tokens": 160,
            "temperature": 0.2,
            "top_k": 20,
            "top_p": 0.6,
            "repeat_penalty": 1.05,
        }
        req = urllib.request.Request(
            f"{self._server_url}/chat/completions",
            data=json.dumps(payload).encode("utf-8"),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=30.0) as resp:
            body = json.loads(resp.read().decode("utf-8"))
        return self._clean_output(str(body["choices"][0]["message"]["content"]))

    def translate_batch_uncached(self, texts: list[str]) -> list[str]:
        self.ensure_loaded()
        outputs: list[str] = []
        with self._lock:
            for t in texts:
                try:
                    if self._server_url:
                        out = self._translate_one_server(t)
                    else:
                        out = self._translate_one_inprocess(t)
                    outputs.append(out if out else t)
                except Exception as exc:
                    print(f"[Translator] llama.cpp translation failed for '{t}': {exc}", flush=True)
                    outputs.append(t)
        return outputs


class OnlineGoogleTranslator(BaseTranslator):
    """Online GoogleTranslator via deep-translator with LRU caching."""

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

    def translate_batch_uncached(self, texts: list[str]) -> list[str]:
        with self._lock:
            tr = self._ensure()
            outputs: list[str] = []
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
    External OpenAI-compatible LLM translator (e.g., already-running llama-server or Ollama
    serving HY-MT1.5-1.8B or Qwen2.5-3B).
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

    def translate_batch_uncached(self, texts: list[str]) -> list[str]:
        prompt = (
            f"Translate each video game text line from {language_full_name(self.source_lang)} "
            f"to natural {language_full_name(self.dest_lang)}. "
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
    """Uses primary local translator, gracefully falling back to online if unavailable."""

    def __init__(self, primary: BaseTranslator, fallback: BaseTranslator):
        super().__init__()
        self.primary = primary
        self.fallback = fallback
        self._using_fallback = False

    @property
    def name(self) -> str:
        return self.fallback.name if self._using_fallback else self.primary.name

    def translate_batch_uncached(self, texts: list[str]) -> list[str]:
        if not self._using_fallback:
            try:
                return self.primary.translate_batch_uncached(texts)
            except Exception as exc:
                print(
                    f"[Translator] Primary {self.primary.name} failed ({exc}); "
                    f"falling back to {self.fallback.name}",
                    flush=True,
                )
                self._using_fallback = True
        return self.fallback.translate_batch_uncached(texts)
