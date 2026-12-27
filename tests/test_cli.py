"""Smoke tests for the native CLI (skipped if the core is not built)."""

from __future__ import annotations

import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# GRAPEST_CORE_CLI points the CLI tests at another build tree, for example while a
# running server still holds build/core/graphest_core.dll.
CLI = Path(os.environ.get("GRAPEST_CORE_CLI") or ROOT / "build" / "core" / "graphest-core.exe")


@unittest.skipUnless(CLI.is_file(), "native core CLI is not built")
class CliTests(unittest.TestCase):
    def run_cli(self, *args, timeout=30):
        return subprocess.run([str(CLI), *args], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)

    def test_version(self):
        proc = self.run_cli("version")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        data = json.loads(proc.stdout)
        self.assertTrue(data["version"])
        self.assertEqual(len(data["upstream_commit"]), 40)

    def test_parse_ok(self):
        proc = self.run_cli("parse", "x^2 + y^2 = 25")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        data = json.loads(proc.stdout)
        self.assertTrue(data["ok"])
        self.assertEqual(data["type"], "implicit")
        self.assertIn("y", data["vars"])

    def test_parse_error(self):
        proc = self.run_cli("parse", "y = sin(")
        self.assertEqual(proc.returncode, 1)
        data = json.loads(proc.stdout)
        self.assertFalse(data["ok"])
        self.assertTrue(data["error"]["message"])

    def test_render(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "graph.png"
            proc = self.run_cli("render", "y = sin(x)", str(out), "-10", "10", "-10", "10", "96", "64", "1500")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            stats = json.loads(proc.stdout)
            self.assertTrue(stats["ok"])
            self.assertEqual(stats["width"], 96)
            self.assertGreater(stats["pixels_true"], 0)
            data = out.read_bytes()
            self.assertTrue(data.startswith(b"\x89PNG\r\n\x1a\n"))

    def test_root_cubic_discriminant(self):
        # p(y) = x - 3y + y^3 has discriminant 108 - 27x^2, so for x > 2 every
        # member of the coefficient family has a single real root: the second root
        # does not exist anywhere in this window and the whole image is white.
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "root.png"
            proc = self.run_cli("render", "y = root([x, -3, 0, 1], 2)", str(out),
                                "3", "4", "-1", "1", "48", "48", "4000")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            stats = json.loads(proc.stdout)
            self.assertEqual(stats["pixels_true"], 0, stats)
            self.assertEqual(stats["pixels_uncertain"], 0, stats)


if __name__ == "__main__":
    unittest.main()
