"""End-to-end tests for the Python bridge and local HTTP server."""

from __future__ import annotations

import base64
import http.client
import io
import json
import re
import struct
import sys
import threading
import types
import unittest
import urllib.error
import urllib.request
import zlib
from contextlib import redirect_stderr
from pathlib import Path

from backend import core_bridge
from backend import server as graphest_server

ROOT = Path(__file__).resolve().parent.parent


def decode_png(data: bytes):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise AssertionError("not a PNG")
    pos = 8
    idat = bytearray()
    width = height = 0
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        ctype = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height = struct.unpack(">II", chunk[:8])
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    raw = zlib.decompress(bytes(idat))
    if len(raw) != height * (1 + width * 4):
        raise AssertionError("unexpected decoded PNG size")
    alpha = []
    for y in range(height):
        row = raw[y * (1 + width * 4):(y + 1) * (1 + width * 4)]
        if row[0] != 0:
            raise AssertionError("unexpected PNG filter")
        for x in range(width):
            alpha.append(row[1 + x * 4 + 3])
    return width, height, alpha


class BackendTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = graphest_server.create_server("127.0.0.1", 0)
        cls.port = cls.server.server_address[1]
        cls.base = "http://127.0.0.1:%d" % cls.port
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join(timeout=5)

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=15) as resp:
            return resp.status, dict(resp.headers), resp.read()

    def post_json(self, path, payload, raw_body=None):
        body = raw_body if raw_body is not None else json.dumps(payload).encode("utf-8")
        req = urllib.request.Request(self.base + path, data=body, headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=20) as resp:
                return resp.status, dict(resp.headers), resp.read()
        except urllib.error.HTTPError as exc:
            return exc.code, dict(exc.headers), exc.read()

    def test_health(self):
        status, headers, body = self.get("/api/health")
        self.assertEqual(status, 200)
        self.assertIn("application/json", headers.get("Content-Type", ""))
        data = json.loads(body)
        self.assertTrue(data["ok"])
        self.assertEqual(data["core"], "graphest_core")
        self.assertTrue(data["version"])
        self.assertEqual(len(data["upstream"]), 8)
        self.assertEqual(len(data["upstream_commit"]), 40)
        self.assertGreaterEqual(data["cpu_count"], 1)
        self.assertEqual(data["max_threads"], 32)

    def test_examples(self):
        status, headers, body = self.get("/api/examples")
        self.assertEqual(status, 200)
        data = json.loads(body)
        self.assertTrue(data["ok"])
        self.assertGreaterEqual(len(data["examples"]), 10)
        for ex in data["examples"]:
            self.assertIsInstance(ex["name"], str)
            self.assertIsInstance(ex["relation"], str)
            self.assertTrue(ex["relation"].strip())

    def test_parse_success(self):
        status, _, body = self.post_json("/api/parse", {"relation": "y = sin(x)"})
        self.assertEqual(status, 200)
        data = json.loads(body)
        self.assertTrue(data["ok"])
        self.assertEqual(data["type"], "explicit_x")
        self.assertIn("x", data["vars"])
        self.assertIn("y", data["vars"])
        self.assertIn("sin", data["normalized"])

    def test_parse_unicode(self):
        status, _, body = self.post_json("/api/parse", {"relation": "y = √(x) + π"})
        self.assertEqual(status, 200)
        data = json.loads(body)
        self.assertTrue(data["ok"], data)
        status, _, body = self.post_json("/api/parse", {"relation": "y = √x + π"})
        self.assertEqual(status, 200)
        data = json.loads(body)
        self.assertFalse(data["ok"], "√ requires parentheses upstream")
        status, _, body = self.post_json("/api/parse", {"relation": "r = 1 + cos(θ)"})
        data = json.loads(body)
        self.assertTrue(data["ok"], data)

    def test_parse_error_has_range(self):
        status, _, body = self.post_json("/api/parse", {"relation": "y = sin("})
        self.assertEqual(status, 200)
        data = json.loads(body)
        self.assertFalse(data["ok"])
        self.assertTrue(data["error"]["message"])
        self.assertIsInstance(data["error"]["start"], int)
        self.assertIsInstance(data["error"]["end"], int)
        self.assertGreaterEqual(data["error"]["start"], 0)

    def test_parse_missing_relation(self):
        status, _, body = self.post_json("/api/parse", {})
        self.assertEqual(status, 200)
        data = json.loads(body)
        self.assertFalse(data["ok"])

    def test_parse_invalid_json(self):
        status, _, body = self.post_json("/api/parse", None, raw_body=b"{not json")
        self.assertEqual(status, 400)
        data = json.loads(body)
        self.assertFalse(data["ok"])
        self.assertTrue(data["error"]["message"])

    def test_all_examples_parse(self):
        examples = json.loads((ROOT / "backend" / "examples.json").read_text(encoding="utf-8"))
        for ex in examples:
            with self.subTest(relation=ex["relation"]):
                parsed = core_bridge.parse(ex["relation"])
                self.assertTrue(parsed["ok"])
                self.assertIn(parsed["type"], ("implicit", "explicit_x", "explicit_y", "parametric"))

    def test_render_png(self):
        status, headers, body = self.post_json("/api/render", {
            "relation": "y = sin(x)",
            "bounds": [-10, 10, -10, 10],
            "width": 160, "height": 120, "ssaa": 1, "timeout_ms": 1500,
        })
        self.assertEqual(status, 200)
        self.assertEqual(headers.get("Content-Type"), "image/png")
        self.assertIn(headers.get("X-Graphest-Complete"), ("0", "1"))
        self.assertEqual(headers.get("X-Graphest-Timed-Out"), "0")
        width, height, alpha = decode_png(body)
        self.assertEqual((width, height), (160, 120))
        self.assertTrue(all(a in (0, 105, 255) for a in alpha))
        self.assertGreater(sum(1 for a in alpha if a == 255), 20)
        self.assertGreater(sum(1 for a in alpha if a == 0), 1000)

    def test_render_implicit_and_parametric(self):
        cases = [
            ("x^2 + y^2 = 25", "implicit"),
            ("x = cos(t) && y = sin(t)", "parametric"),
            ("r = 1 + cos(theta)", "implicit"),
        ]
        for relation, expected_type in cases:
            with self.subTest(relation=relation):
                status, headers, body = self.post_json("/api/render", {
                    "relation": relation,
                    "bounds": [-10, 10, -10, 10],
                    "width": 128, "height": 128, "ssaa": 1, "timeout_ms": 1500,
                })
                self.assertEqual(status, 200)
                self.assertEqual(headers.get("X-Graphest-Type"), expected_type)
                width, height, alpha = decode_png(body)
                self.assertEqual((width, height), (128, 128))
                self.assertGreater(sum(1 for a in alpha if a == 255), 5)

    def test_render_parse_error(self):
        status, headers, body = self.post_json("/api/render", {
            "relation": "y = sin(",
            "bounds": [-10, 10, -10, 10], "width": 64, "height": 64,
        })
        self.assertEqual(status, 400)
        self.assertIn("application/json", headers.get("Content-Type", ""))
        data = json.loads(body)
        self.assertFalse(data["ok"])
        self.assertTrue(data["error"]["message"])

    def test_render_invalid_bounds(self):
        status, _, body = self.post_json("/api/render", {
            "relation": "y = x", "bounds": [10, -10, -10, 10],
            "width": 64, "height": 64,
        })
        self.assertEqual(status, 400)
        self.assertFalse(json.loads(body)["ok"])

    def test_render_validation(self):
        bad_payloads = [
            {"relation": "y = x", "bounds": [-1, 1, -1, 1], "width": 0, "height": 64},
            {"relation": "y = x", "bounds": [-1, 1, -1, 1], "width": 64, "height": 64, "ssaa": 9},
            {"relation": "y = x", "bounds": [-1, 1, -1, 1], "width": 64, "height": 64, "timeout_ms": 0},
        ]
        for payload in bad_payloads:
            with self.subTest(payload=payload):
                status, _, body = self.post_json("/api/render", payload)
                self.assertEqual(status, 400)
                self.assertFalse(json.loads(body)["ok"])

    def stream_render(self, payload):
        """POST /api/render-stream and return (status, headers, frames, final)."""
        status, headers, body = self.post_json("/api/render-stream", payload)
        frames = []
        final = None
        for line in body.decode("utf-8").splitlines():
            if not line.strip():
                continue
            msg = json.loads(line)
            if msg.get("type") == "frame":
                frames.append(msg)
            elif msg.get("type") == "done":
                final = msg
        return status, headers, frames, final

    def test_render_stream_bands(self):
        payload = {
            "relation": "y = sin(x)",
            "bounds": [-10, 10, -10, 10],
            "width": 320, "height": 240, "ssaa": 1, "timeout_ms": 4000, "threads": 2,
        }
        status, headers, frames, final = self.stream_render(payload)
        self.assertEqual(status, 200)
        self.assertIn("ndjson", headers.get("Content-Type", ""))
        self.assertIsNotNone(final, "missing done line")
        self.assertEqual(frames[0]["kind"], "preview")
        bands = [f for f in frames if f["kind"] == "band"]
        self.assertGreaterEqual(len(bands), 2)
        covered = []
        for band in bands:
            self.assertEqual(band["w"], 320)
            self.assertEqual(band["W"], 320)
            covered.extend(range(band["y"], band["y"] + band["h"]))
        self.assertEqual(covered, list(range(240)))
        # Row bands must reproduce the plain /api/render image exactly.
        status2, _, full_body = self.post_json("/api/render", payload)
        self.assertEqual(status2, 200)
        fw, fh, full_alpha = decode_png(full_body)
        self.assertEqual((fw, fh), (320, 240))
        rows = [full_alpha[y * fw:(y + 1) * fw] for y in range(fh)]
        for band in bands:
            bw, bh, balpha = decode_png(base64.b64decode(band["png"]))
            self.assertEqual((bw, bh), (band["w"], band["h"]))
            for r in range(bh):
                self.assertEqual(balpha[r * bw:(r + 1) * bw], rows[band["y"] + r])
        self.assertTrue(final["complete"])
        self.assertFalse(final["timed_out"])
        self.assertEqual(final["stats"]["pixels"], 320 * 240)

    def test_render_stream_parametric_full_frame(self):
        status, headers, frames, final = self.stream_render({
            "relation": "x = cos(t) && y = sin(t)",
            "bounds": [-10, 10, -10, 10],
            "width": 160, "height": 160, "ssaa": 1, "timeout_ms": 4000, "threads": 2,
        })
        self.assertEqual(status, 200)
        self.assertIn("ndjson", headers.get("Content-Type", ""))
        kinds = [f["kind"] for f in frames]
        self.assertIn("full", kinds)
        self.assertNotIn("band", kinds)
        self.assertEqual(final["relation_type"], "parametric")
        full = [f for f in frames if f["kind"] == "full"][0]
        w, h, alpha = decode_png(base64.b64decode(full["png"]))
        self.assertEqual((w, h), (160, 160))
        self.assertGreater(sum(1 for a in alpha if a == 255), 5)

    def test_render_stream_errors(self):
        status, headers, body = self.post_json("/api/render-stream", {
            "relation": "y = sin(", "bounds": [-10, 10, -10, 10], "width": 64, "height": 64,
        })
        self.assertEqual(status, 400)
        self.assertIn("application/json", headers.get("Content-Type", ""))
        self.assertFalse(json.loads(body)["ok"])
        for payload in (
            {"relation": "y = x", "bounds": [10, -10, -10, 10], "width": 64, "height": 64},
            {"relation": "y = x", "bounds": [-1, 1, -1, 1], "width": 64, "height": 64, "ssaa": 9},
            {"relation": "y = x", "bounds": [-1, 1, -1, 1], "width": 64, "height": 64, "timeout_ms": 0},
        ):
            with self.subTest(payload=payload):
                status, _, body = self.post_json("/api/render-stream", payload)
                self.assertEqual(status, 400)
                self.assertFalse(json.loads(body)["ok"])

    def test_static_files(self):
        status, headers, body = self.get("/")
        self.assertEqual(status, 200)
        self.assertIn("text/html", headers.get("Content-Type", ""))
        self.assertIn(b"<html", body.lower())
        status, headers, body = self.get("/app.js")
        self.assertEqual(status, 200)
        self.assertIn("javascript", headers.get("Content-Type", ""))
        self.assertGreater(len(body), 1000)
        status, headers, body = self.get("/styles.css")
        self.assertEqual(status, 200)
        self.assertIn("text/css", headers.get("Content-Type", ""))

    def test_static_traversal_blocked(self):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        try:
            conn.request("GET", "/../core/src/main.cpp")
            resp = conn.getresponse()
            resp.read()
            self.assertEqual(resp.status, 404)
        finally:
            conn.close()

    def test_unknown_api(self):
        status, _, body = self.post_json("/api/nope", {})
        self.assertEqual(status, 404)
        self.assertFalse(json.loads(body)["ok"])

    def test_bridge_parse_error_fields(self):
        with self.assertRaises(core_bridge.CoreParseError) as ctx:
            core_bridge.parse("x = = 1")
        self.assertGreaterEqual(ctx.exception.start, 0)
        self.assertGreaterEqual(ctx.exception.end, ctx.exception.start)

    def test_bridge_render_direct(self):
        png, stats = core_bridge.render_png("y = x^2", (-10, 10, -10, 10), 96, 96, 1, 1500)
        self.assertTrue(png.startswith(b"\x89PNG"))
        self.assertTrue(stats["ok"])
        self.assertEqual(stats["width"], 96)
        self.assertEqual(stats["type"], "explicit_x")

    def test_render_threads(self):
        png1, stats1 = core_bridge.render_png("sin(x) = cos(y)", (-10, 10, -10, 10), 192, 192, 1, 4000, 1)
        png4, stats4 = core_bridge.render_png("sin(x) = cos(y)", (-10, 10, -10, 10), 192, 192, 1, 4000, 4)
        self.assertEqual(stats1["threads"], 1)
        self.assertEqual(stats4["threads"], 4)
        self.assertEqual(png1, png4)
        status, headers, body = self.post_json("/api/render", {
            "relation": "x^2 + y^2 = 9", "bounds": [-5, 5, -5, 5],
            "width": 200, "height": 200, "ssaa": 2, "threads": 4, "timeout_ms": 4000,
        })
        self.assertEqual(status, 200)
        self.assertEqual(headers.get("X-Graphest-Threads"), "4")
        width, height, alpha = decode_png(body)
        self.assertEqual((width, height), (200, 200))
        # With SSAA=2 the edge pixels are coverage-averaged, so count any coverage.
        self.assertGreater(sum(1 for a in alpha if a > 0), 50)
        self.assertTrue(any(0 < a < 255 for a in alpha), "SSAA should produce partial coverage")
        for bad in (0, 33, -1, "4", True):
            status, _, body = self.post_json("/api/render", {
                "relation": "y = x", "bounds": [-1, 1, -1, 1], "width": 64, "height": 64, "threads": bad,
            })
            self.assertEqual(status, 400, bad)
            self.assertFalse(json.loads(body)["ok"])

    def test_client_abort_is_quiet(self):
        import sys
        old_stderr = sys.stderr
        buf = io.StringIO()
        sys.stderr = buf
        try:
            try:
                raise ConnectionAbortedError(10053, "host software aborted")
            except ConnectionAbortedError:
                self.server.handle_error(None, ("127.0.0.1", 0))
        finally:
            sys.stderr = old_stderr
        self.assertEqual(buf.getvalue(), "")

    def test_render_quality_improvements(self):
        cases = [
            ("y = log(x)", True),
            ("y = sqrt(1 - x^2)", None),
            ("theta = pi/2", True),
            ("theta = pi/4", None),
            ("r = 1 + cos(theta)", None),
        ]
        for relation, expect_complete in cases:
            with self.subTest(relation=relation):
                png, stats = core_bridge.render_png(relation, (-3, 3, -3, 3), 256, 256, 1, 4000, 4)
                self.assertTrue(png.startswith(b"\x89PNG"))
                self.assertGreater(stats["pixels_true"], 100)
                self.assertLess(stats["pixels_uncertain"], 10)
                if expect_complete is not None:
                    self.assertEqual(stats["complete"], expect_complete)

    def test_server_timeout_log_is_quiet(self):
        handler = graphest_server.GraphestHandler
        dummy = types.SimpleNamespace(server=types.SimpleNamespace(verbose=False))
        buf = io.StringIO()
        with redirect_stderr(buf):
            handler.log_error(dummy, "Request timed out: %r", TimeoutError("timed out"))
            handler.log_error(dummy, "Connection reset by peer")
        self.assertEqual(buf.getvalue(), "")
        dummy.server.verbose = True
        with redirect_stderr(buf):
            handler.log_error(dummy, "Request timed out: %r", TimeoutError("timed out"))
        self.assertIn("[http]", buf.getvalue())

    def test_render_timeout_returns_partial_png(self):
        status, headers, body = self.post_json("/api/render", {
            "relation": "sin(x) = cos(y) ∨ x^2 + y^2 = 1",
            "bounds": [-10, 10, -10, 10], "width": 256, "height": 256,
            "timeout_ms": 1,
        })
        self.assertEqual(status, 200)
        self.assertEqual(headers.get("Content-Type"), "image/png")
        self.assertEqual(headers.get("X-Graphest-Timed-Out"), "1")
        width, height, _ = decode_png(body)
        self.assertEqual((width, height), (256, 256))

    def test_examples_markdown_regression(self):
        fixture = json.loads((ROOT / "tests" / "data" / "examples_md.json").read_text(encoding="utf-8"))
        items = fixture["items"]
        self.assertEqual(len(items), 48)
        # Two upstream examples intentionally describe the empty set.
        known_empty = {"y = √(x-3) √(1-x)"}
        for index, item in enumerate(items, 1):
            relation = item["relation"]
            with self.subTest(index=index, name=item["name"]):
                parsed = core_bridge.parse(relation)
                self.assertTrue(parsed.get("ok"), relation)
                png, stats = core_bridge.render_png(relation, (-10, 10, -10, 10), 96, 96, 1, 5000, 4)
                self.assertTrue(png.startswith(b"\x89PNG"))
                self.assertFalse(stats["timed_out"], "%s timed out" % relation)
                visible = stats["pixels_true"] + stats["pixels_uncertain"]
                if relation in known_empty or index == 24:
                    self.assertEqual(stats["pixels_true"], 0, relation)
                else:
                    self.assertGreater(visible, 0, relation)

    def test_free_parameters_and_complex_expressions(self):
        # Guide example: complex parameterization x + i y = exp(i t).
        parsed = core_bridge.parse("x + i y = exp(i t)")
        self.assertTrue(parsed["ok"])
        self.assertEqual(parsed["type"], "parametric")
        _, stats = core_bridge.render_png("x + i y = exp(i t)", (-2, 2, -2, 2), 128, 128, 1, 4000, 4)
        self.assertGreater(stats["pixels_true"], 100)
        self.assertEqual(stats["pixels_uncertain"], 0)
        self.assertTrue(stats["complete"])

        # Guide example: integer lattice of discs with modular selection.
        relation = "(x - 0.3m)^2 + (y - 0.3n)^2 < 0.1^2 ∧ |n| ≤ 5 ∧ mod(m + n, 3) = 0"
        parsed = core_bridge.parse(relation)
        self.assertTrue(parsed["ok"])
        _, stats = core_bridge.render_png(relation, (-3, 3, -2, 2), 96, 96, 1, 4000, 4)
        self.assertGreater(stats["pixels_true"], 200)
        self.assertFalse(stats["timed_out"])

        # Existential elimination: y = t with free real t covers the whole plane.
        _, stats = core_bridge.render_png("y = t", (-2, 2, -2, 2), 64, 64, 1, 4000, 4)
        self.assertEqual(stats["pixels_true"], 64 * 64)
        self.assertTrue(stats["complete"])

        # Complex projections and special functions parse and render.
        for relation in (
            "y = Re(exp(i x))",
            "y = Im(exp(i x))",
            "y = Re(x + i y)",
            "y = Im(x + i y)",
            "arg(x + i y) = pi/4",
            "x + i y = 1 + 2i",
        ):
            with self.subTest(relation=relation):
                parsed = core_bridge.parse(relation)
                self.assertTrue(parsed["ok"], parsed)
        for relation in (
            "y = Re(exp(i x))",
            "y = Re(x + i y)",
            "y = Im(~(x + i y))",
            "y = Gamma(x/4)",
            "y = BesselJ(0, x)",
            "y = W(x)",
            "y = Si(x)",
        ):
            with self.subTest(render=relation):
                png, stats = core_bridge.render_png(relation, (-4, 4, -4, 4), 64, 64, 1, 4000, 2)
                self.assertTrue(png.startswith(b"\x89PNG"))
                self.assertFalse(stats["timed_out"])
                self.assertGreater(stats["pixels_true"], 0, relation)

    def test_upstream_function_coverage_parses(self):
        relations = [
            "y = Re(x + i y)", "y = Im(x + i y)", "y = arg(x + i y)", "y = ~(x + i y)",
            "y = Gamma(x)", "y = logGamma(x)", "y = digamma(x)", "y = psi(x)",
            "y = psi(1, x)", "y = polygamma(1, x)", "y = zeta(x)", "y = Zeta(x)",
            "y = Beta(x, 2)", "y = BetaInc(1, 2, x/10)", "y = BetaIncReg(1, 2, x/10)",
            "y = BesselJ(0, x)", "y = BesselY(0, x)", "y = BesselI(0, x)", "y = BesselK(0, x)",
            "y = J(0, x)", "y = Y(0, x)", "y = I(0, x)", "y = K(0, x)", "y = K(x/10)",
            "y = Ai(x)", "y = Bi(x)", "y = Ai'(x)", "y = Bi'(x)",
            "y = Si(x)", "y = Ci(x)", "y = Shi(x)", "y = Chi(x)", "y = Ei(x)", "y = li(x)",
            "y = Li(2, x)", "y = W(x)", "y = W(-1, x)", "y = LambertW(x)",
            "y = erf(x)", "y = erfc(x)", "y = erfi(x)", "y = erfInv(x/3)", "y = erfcInv(x/3)",
            "y = EllipticK(x/10)", "y = EllipticE(x/10)", "y = EllipticF(x/10, 1/2)",
            "y = EllipticPi(1/4, x/10)", "y = EllipticPi(1/4, x/10, 1/2)",
            "y = FresnelS(x)", "y = FresnelC(x)", "y = S(x)", "y = C(x)",
            "y = En(2, x)", "y = ExpIntegralE(2, x)", "y = sinc(x)",
            "y = rankedMin([x, 1, 2], 1)", "y = rankedMax([x, 1], 1)",
            "y = if(x > 0, x, -x)", "y = if(x > 0, x)", "y = if(x < 0, -1, x = 0, 0, 1)",
            "y = zeta(x, 1/2)", "y = ζ(x, 1/2)", "y = √(abs(x))",
            "y = EllipticFInc(x/10, 1/2)", "y = sn(x + i y, 1/2)",
            "y = mod(x, 2)", "y = gcd(floor(x), 6)", "y = lcm(floor(x), 2)",
            "y = max(x, 0)", "y = min(x, 0)", "y = hypot(x, 2)", "y = atan2(x, 2)",
            "y = floor(x)", "y = ceil(x)", "y = round(x)", "y = sgn(x)",
            "y = sqrt(x)", "abs(x) + abs(y) = 1", "y = sin⁻¹(x)", "y = cos⁻¹(x)",
            "y = tan⁻¹(x)", "y = sec⁻¹(abs(x) + 1)", "y = csc⁻¹(abs(x) + 1)",
            "y = log(2, abs(x) + 1)", "y = ln(abs(x) + 1)", "y = logΓ(abs(x) + 1)",
        ]
        for relation in relations:
            with self.subTest(relation=relation):
                parsed = core_bridge.parse(relation)
                self.assertTrue(parsed.get("ok"), "%s: %s" % (relation, parsed))


if __name__ == "__main__":
    unittest.main()
