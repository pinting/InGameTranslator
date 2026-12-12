"""Shared helpers for the client end-to-end tests: a mock translation server and a BMP reader."""

import json
import struct
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

# Test apps draw bright "text" at x 120..500, y 155..220 of an 800x400 frame.
APP_W, APP_H = 800, 400
TEXT_BOX = (120, 155, 500, 220)


class MockServer(BaseHTTPRequestHandler):
    frames: list = []
    resets = 0

    def log_message(self, *args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if self.path == "/reset":
            MockServer.resets += 1
            return self.reply(b'{"ok":true}')
        w, h = int(self.headers["X-Image-Width"]), int(self.headers["X-Image-Height"])
        assert self.headers["X-Image-Format"] == "bgr24" and len(body) == w * h * 3
        # Count bright pixels where the test apps draw their text.
        x0, y0, x1, y1 = TEXT_BOX
        white = 0
        for y in range(y0 * h // APP_H, y1 * h // APP_H):
            row = body[(y * w) * 3 : (y * w + w) * 3]
            for x in range(x0 * w // APP_W, x1 * w // APP_W):
                b, g, r = row[x * 3 : x * 3 + 3]
                white += b > 200 and g > 200 and r > 200
        MockServer.frames.append({"w": w, "h": h, "white": white})
        self.reply(json.dumps([
            {"x": 120, "y": 80, "w": 400, "h": 45, "message": "HOLA MUNDO", "translation": "HELLO WORLD"},
            {"x": 120, "y": 290, "w": 440, "h": 40, "message": "Personal de Vault-Tec",
             "translation": "Vault-Tec staff"},
        ]).encode())

    def reply(self, data: bytes):
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def read_bmp(path: Path):
    data = path.read_bytes()
    assert data[:2] == b"BM", "not a BMP"
    offset = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    stride = (w * 3 + 3) & ~3

    def pixel(x, y):  # -> (r, g, b), top-down coordinates
        i = offset + (h - 1 - y) * stride + x * 3
        return data[i + 2], data[i + 1], data[i]

    return w, h, pixel


def start_mock_server(port: int = 0) -> ThreadingHTTPServer:
    MockServer.frames, MockServer.resets = [], 0
    httpd = ThreadingHTTPServer(("127.0.0.1", port), MockServer)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd


def count_pixels(path: Path, box, predicate) -> int:
    _, _, pixel = read_bmp(path)
    x0, y0, x1, y1 = box
    return sum(1 for y in range(y0, y1) for x in range(x0, x1) if predicate(*pixel(x, y)))


def is_translation_blue(r, g, b) -> bool:
    """Colour of translated text in the ImGui feed window."""
    return b > 190 and g > 150 and r < 180 and b - r > 40
