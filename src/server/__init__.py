"""InGameTranslator OCR + local/online translation server package."""

import sys
from pathlib import Path

# Allow sibling imports (`from ocr_engines import ...`) to work identically whether
# invoked via `uv run igt-server` (package entrypoint) or `python src/server/server.py`.
_SERVER_DIR = str(Path(__file__).resolve().parent)
if _SERVER_DIR not in sys.path:
    sys.path.insert(0, _SERVER_DIR)
