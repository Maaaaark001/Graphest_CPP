#!/usr/bin/env python3
"""Minimal mock backend for local smoke tests of the Graphest web frontend.

Serves web/ statically and implements the four API endpoints with stub
data, including a real transparent RGBA PNG so the tint pipeline runs end
to end. Run:  python web/tests/mock_server.py [port]
"""
import json
import math
import struct
import zlib
import os
import sys
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8123


def make_curve_png(width=800, height=600):
    # transparent RGBA, white sine curve (the frontend only uses alpha)
    rows = []
    for _ in range(height):
        rows.append(bytearray(b"\x00" + b"\xff\xff\xff\x00" * width))
    for x in range(width):
        yf = height / 2 - height * 0.35 * math.sin(x / width * 4 * math.pi)
        for dy in (-1, 0, 1):
            y = int(round(yf)) + dy
            if 0 <= y < height:
                off = y * (width * 4 + 1) + 1 + x * 4
                rows[y][off:off + 4] = bytes((255, 255, 255, 255))
    raw = b"".join(bytes(r) for r in rows)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=ROOT, **kw)

    def _json(self, obj, status=200):
        body = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/api/health":
            self._json({"ok": True, "core": "graphest-cpp", "version": "0.2.0",
                        "upstream": "2.3.1", "upstream_commit": "stub",
                        "capabilities": ["implicit", "explicit", "parametric", "polar"]})
        elif self.path == "/api/examples":
            self._json({"examples": [
                {"name": "Mock sine", "relation": "y = sin(x)"},
                {"name": "Mock circle", "relation": "x^2 + y^2 = 1"},
            ]})
        else:
            super().do_GET()

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        try:
            payload = json.loads(self.rfile.read(length) or b"{}")
        except Exception:
            payload = {}
        if self.path == "/api/parse":
            rel = str(payload.get("relation") or "")
            if "=" not in rel and "<" not in rel and ">" not in rel:
                self._json({"ok": False, "error": {"message": "relation needs = or an inequality", "start": 0, "end": len(rel)}}, 200)
            else:
                self._json({"ok": True, "type": "explicit_y", "ast": "sin(x)",
                            "vars": ["x", "y"], "normalized": rel})
        elif self.path == "/api/render":
            png = make_curve_png(int(payload.get("width") or 800), int(payload.get("height") or 600))
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(png)))
            self.end_headers()
            self.wfile.write(png)
        else:
            self._json({"ok": False, "error": {"message": "not found", "start": 0, "end": 0}}, 404)


if __name__ == "__main__":
    print("mock backend on http://127.0.0.1:%d (serving %s)" % (PORT, ROOT))
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()

