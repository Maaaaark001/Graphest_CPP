"""Local HTTP server for the Graphest web UI and native core API."""

from __future__ import annotations

import argparse
import json
import mimetypes
import os
import socket
import sys
import threading
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple
from urllib.parse import unquote, urlsplit

from . import __version__
from . import core_bridge

MAX_BODY_BYTES = 128 * 1024
API_VERSION = 1
STATIC_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".mjs": "text/javascript; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".png": "image/png",
    ".svg": "image/svg+xml",
    ".ico": "image/x-icon",
    ".webp": "image/webp",
    ".woff2": "font/woff2",
    ".txt": "text/plain; charset=utf-8",
    ".md": "text/plain; charset=utf-8",
}

FALLBACK_EXAMPLES: List[Dict[str, str]] = [
    {"name": "正弦曲线", "relation": "y = sin(x)"},
    {"name": "圆", "relation": "x^2 + y^2 = 25"},
]


class GraphestHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, server_address: Tuple[str, int], web_dir: Path, examples: List[Dict[str, str]]) -> None:
        super().__init__(server_address, GraphestHandler)
        self.web_dir = web_dir.resolve()
        self.examples = examples
        self.verbose = False

    def handle_error(self, request: Any, client_address: Any) -> None:
        """Suppress noisy tracebacks for clients that close/abort connections.

        Browsers routinely abort in-flight render fetches when a relation is
        deleted, a newer view supersedes it, or the tab closes. That is normal
        and must not spam the console with socketserver tracebacks.
        """
        exc = sys.exc_info()[1]
        if isinstance(exc, (ConnectionError, TimeoutError, socket.timeout)):
            if self.verbose:
                sys.stderr.write("[http] client disconnected (%s)\n" % (exc,))
            return
        super().handle_error(request, client_address)


class GraphestHandler(BaseHTTPRequestHandler):
    server_version = "Graphest/0.3"
    protocol_version = "HTTP/1.1"
    timeout = 30  # close idle keep-alive sockets instead of pinning threads forever
    server: GraphestHTTPServer

    def log_message(self, fmt: str, *args: Any) -> None:
        if getattr(self.server, "verbose", False):
            sys.stderr.write("[http] " + (fmt % args) + "\n")

    def log_error(self, fmt: str, *args: Any) -> None:
        message = fmt % args
        # Browsers keep idle keep-alive sockets open and then drop them without
        # notice; http.server reports that as "Request timed out". It is normal
        # client behaviour, not a server error, so never print it unless the
        # operator explicitly asked for verbose logging.
        noisy = ("Request timed out" in message or "timed out" in message
                 or "Connection" in message or "Broken pipe" in message
                 or "reset by peer" in message)
        if noisy and not getattr(self.server, "verbose", False):
            return
        sys.stderr.write("[http] " + message + "\n")

    # -- response helpers -------------------------------------------------
    def _send_bytes(self, status: int, body: bytes, content_type: str, extra: Optional[Dict[str, str]] = None) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        if extra:
            for key, value in extra.items():
                self.send_header(key, value)
        self.end_headers()
        if self.command != "HEAD":
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass

    def _send_json(self, status: int, payload: Dict[str, Any]) -> None:
        body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        self._send_bytes(status, body, "application/json; charset=utf-8")

    def _send_api_error(self, status: int, message: str, **extra: Any) -> None:
        err: Dict[str, Any] = {"message": message}
        err.update(extra)
        self._send_json(status, {"ok": False, "error": err})

    def _read_json_body(self) -> Dict[str, Any]:
        raw_len = self.headers.get("Content-Length")
        if raw_len is None:
            raise ValueError("missing Content-Length")
        try:
            length = int(raw_len)
        except ValueError as exc:
            raise ValueError("invalid Content-Length") from exc
        if length < 0 or length > MAX_BODY_BYTES:
            raise ValueError("request body too large")
        raw = self.rfile.read(length) if length else b""
        if not raw:
            raise ValueError("empty request body")
        try:
            data = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise ValueError("invalid JSON body: " + str(exc)) from exc
        if not isinstance(data, dict):
            raise ValueError("JSON body must be an object")
        return data

    def _drain_body(self) -> None:
        """Consume an unread request body so keep-alive stays in sync."""
        raw_len = self.headers.get("Content-Length")
        if raw_len is None:
            return
        try:
            length = int(raw_len)
        except ValueError:
            self.close_connection = True
            return
        if length <= 0:
            return
        if length > MAX_BODY_BYTES:
            self.close_connection = True
            return
        try:
            self.rfile.read(length)
        except OSError:
            self.close_connection = True

    # -- routing -----------------------------------------------------------
    def do_GET(self) -> None:
        path = urlsplit(self.path).path
        if path == "/api/health":
            self._handle_health()
        elif path == "/api/examples":
            self._send_json(200, {"ok": True, "examples": self.server.examples})
        elif path.startswith("/api/"):
            self._send_api_error(404, "unknown API endpoint")
        else:
            self._serve_static(path)

    def do_HEAD(self) -> None:
        self.do_GET()

    def do_POST(self) -> None:
        path = urlsplit(self.path).path
        if path == "/api/parse":
            self._handle_parse()
        elif path == "/api/render":
            self._handle_render()
        elif path.startswith("/api/"):
            self._drain_body()
            self._send_api_error(404, "unknown API endpoint")
        else:
            self._drain_body()
            self._send_api_error(405, "method not allowed")

    # -- static files ------------------------------------------------------
    def _serve_static(self, raw_path: str) -> None:
        if self.command not in ("GET", "HEAD"):
            self._send_api_error(405, "method not allowed")
            return
        try:
            path = unquote(raw_path)
        except Exception:
            self._send_api_error(400, "invalid path")
            return
        if path in ("", "/"):
            rel = "index.html"
        else:
            rel = path.lstrip("/")
        if "\x00" in rel:
            self._send_api_error(404, "not found")
            return
        web_dir = self.server.web_dir
        candidate = (web_dir / rel).resolve()
        try:
            candidate.relative_to(web_dir)
        except ValueError:
            self._send_api_error(404, "not found")
            return
        parts = candidate.relative_to(web_dir).parts
        if not parts or any(p.startswith(".") or p == "tests" for p in parts):
            self._send_api_error(404, "not found")
            return
        if candidate.is_dir():
            candidate = (candidate / "index.html").resolve()
            try:
                candidate.relative_to(web_dir)
            except ValueError:
                self._send_api_error(404, "not found")
                return
        if not candidate.is_file():
            self._send_api_error(404, "not found")
            return
        suffix = candidate.suffix.lower()
        content_type = STATIC_TYPES.get(suffix) or mimetypes.guess_type(str(candidate))[0] or "application/octet-stream"
        if suffix not in STATIC_TYPES:
            # Only serve known static asset types from the web directory.
            self._send_api_error(404, "not found")
            return
        try:
            body = candidate.read_bytes()
        except OSError:
            self._send_api_error(404, "not found")
            return
        self._send_bytes(200, body, content_type)

    # -- API handlers ------------------------------------------------------
    def _handle_health(self) -> None:
        try:
            info = core_bridge.version_info()
        except core_bridge.CoreBridgeError as exc:
            self._send_json(503, {
                "ok": False,
                "error": {"message": str(exc)},
            })
            return
        commit = info.get("upstream_commit", "")
        self._send_json(200, {
            "ok": True,
            "api": API_VERSION,
            "core": "graphest_core",
            "version": info.get("version", __version__),
            "upstream": commit[:8] if commit else "",
            "upstream_commit": commit,
            "upstream_version": info.get("upstream_version", ""),
            "library": Path(info.get("library", "")).name,
            "python": sys.version.split()[0],
            "cpu_count": os.cpu_count() or 1,
            "max_threads": 32,
        })

    def _handle_parse(self) -> None:
        try:
            body = self._read_json_body()
        except ValueError as exc:
            self._send_api_error(400, str(exc))
            return
        relation = body.get("relation")
        if not isinstance(relation, str) or not relation.strip():
            self._send_json(200, {
                "ok": False,
                "error": {"message": "relation must be a non-empty string", "start": 0, "end": 0},
            })
            return
        try:
            parsed = core_bridge.parse(relation)
        except core_bridge.CoreParseError as exc:
            self._send_json(200, {
                "ok": False,
                "error": {"message": exc.message, "start": exc.start, "end": exc.end},
            })
            return
        except core_bridge.CoreBridgeError as exc:
            self._send_api_error(500, str(exc))
            return
        self._send_json(200, parsed)

    def _handle_render(self) -> None:
        try:
            body = self._read_json_body()
        except ValueError as exc:
            self._send_api_error(400, str(exc))
            return
        relation = body.get("relation")
        if not isinstance(relation, str) or not relation.strip():
            self._send_api_error(400, "relation must be a non-empty string")
            return
        bounds = body.get("bounds")
        width = body.get("width", 512)
        height = body.get("height", 512)
        ssaa = body.get("ssaa", 1)
        if not isinstance(ssaa, int) or isinstance(ssaa, bool) or not (1 <= ssaa <= 4):
            self._send_api_error(400, "ssaa must be an integer between 1 and 4")
            return
        timeout_ms = body.get("timeout_ms", 2000)
        threads = body.get("threads", 1)
        # Upstream graph-pipeline options (all optional; defaults reproduce the
        # plain ternary render used by the canvas).
        pen_size = body.get("pen_size", 1.0)
        dilate = body.get("dilate", "1")
        pad_bottom = body.get("pad_bottom", 0)
        pad_left = body.get("pad_left", 0)
        pad_right = body.get("pad_right", 0)
        pad_top = body.get("pad_top", 0)
        gray_alpha = body.get("gray_alpha", False)
        mem_limit_mb = body.get("mem_limit_mb", 1024)
        background = body.get("background", "transparent")
        foreground = body.get("foreground", None)
        if background is not None and not isinstance(background, str):
            self._send_api_error(400, "background must be a string or null")
            return
        if foreground is not None and not isinstance(foreground, str):
            self._send_api_error(400, "foreground must be a string or null")
            return
        try:
            png, stats = core_bridge.render_png(
                relation, bounds, width, height, ssaa, timeout_ms, threads,
                pen_size=pen_size, dilate=dilate,
                pad_bottom=pad_bottom, pad_left=pad_left,
                pad_right=pad_right, pad_top=pad_top,
                gray_alpha=bool(gray_alpha), mem_limit_mb=mem_limit_mb,
                background=background, foreground=foreground,
            )
        except core_bridge.CoreParseError as exc:
            self._send_api_error(400, exc.message, start=exc.start, end=exc.end)
            return
        except core_bridge.CoreBridgeError as exc:
            self._send_api_error(400, str(exc))
            return
        except Exception as exc:  # pragma: no cover - defensive last resort
            self._send_api_error(500, "render failed: " + str(exc))
            return
        extra = {
            "X-Graphest-Type": str(stats.get("type", "")),
            "X-Graphest-Complete": "1" if stats.get("complete") else "0",
            "X-Graphest-Timed-Out": "1" if stats.get("timed_out") else "0",
            "X-Graphest-Time-Ms": str(stats.get("time_ms", "")),
            "X-Graphest-Pixels-True": str(stats.get("pixels_true", 0)),
            "X-Graphest-Pixels-Uncertain": str(stats.get("pixels_uncertain", 0)),
            "X-Graphest-Threads": str(stats.get("threads", 1)),
            "X-Graphest-Encoder": str(stats.get("encoder", "")),
            "X-Graphest-Width": str(stats.get("width", width)),
            "X-Graphest-Height": str(stats.get("height", height)),
        }
        self._send_bytes(200, png, "image/png", extra)


def load_examples(path: Optional[Path] = None) -> List[Dict[str, str]]:
    if path is None:
        path = Path(__file__).resolve().parent / "examples.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        return [dict(e) for e in FALLBACK_EXAMPLES]
    examples: List[Dict[str, str]] = []
    if isinstance(data, list):
        for item in data:
            if not isinstance(item, dict):
                continue
            relation = item.get("relation")
            name = item.get("name")
            if isinstance(relation, str) and relation.strip():
                examples.append({"name": str(name or relation), "relation": relation})
    return examples or [dict(e) for e in FALLBACK_EXAMPLES]


def default_web_dir() -> Path:
    return Path(__file__).resolve().parent.parent / "web"


def create_server(
    host: str = "127.0.0.1",
    port: int = 8000,
    web_dir: Optional[Path] = None,
    examples: Optional[List[Dict[str, str]]] = None,
    verbose: bool = False,
) -> GraphestHTTPServer:
    web = Path(web_dir) if web_dir is not None else default_web_dir()
    if not (web / "index.html").is_file():
        raise RuntimeError("web/index.html not found under " + str(web))
    ex = examples if examples is not None else load_examples()
    server = GraphestHTTPServer((host, int(port)), web, ex)
    server.verbose = verbose
    return server


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Graphest local web server (C++ core + Python bridge)")
    parser.add_argument("--host", default="127.0.0.1", help="bind address (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8000, help="port (default: 8000; 0 picks a free port)")
    parser.add_argument("--web-dir", default=None, help="static web directory (default: ../web)")
    parser.add_argument("--open", action="store_true", help="open the default browser after start")
    parser.add_argument("--verbose", action="store_true", help="log HTTP requests")
    args = parser.parse_args(argv)

    try:
        info = core_bridge.version_info()
    except core_bridge.CoreBridgeError as exc:
        sys.stderr.write("graphest backend cannot load the native core:\n" + str(exc) + "\n")
        return 1
    try:
        server = create_server(args.host, args.port, Path(args.web_dir) if args.web_dir else None, verbose=args.verbose)
    except (OSError, RuntimeError) as exc:
        sys.stderr.write("cannot start server: " + str(exc) + "\n")
        return 1
    host, port = server.server_address[0], server.server_address[1]
    url = "http://%s:%d/" % ("127.0.0.1" if host in ("0.0.0.0", "::") else host, port)
    print("Graphest server: " + url)
    print("  core %s, upstream %s" % (info.get("version"), info.get("upstream_commit", "")[:8]))
    print("  library: " + str(info.get("library")))
    print("  press Ctrl+C to stop")
    sys.stdout.flush()
    if args.open:
        threading.Timer(0.3, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nstopping...")
    finally:
        server.shutdown()
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
