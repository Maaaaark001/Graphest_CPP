"""Smoke tests for the native CLI (skipped if the core is not built)."""

from __future__ import annotations

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLI = ROOT / "build" / "core" / "graphest-core.exe"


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


if __name__ == "__main__":
    unittest.main()
