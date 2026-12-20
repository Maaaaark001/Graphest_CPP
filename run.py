#!/usr/bin/env python3
"""Convenience launcher: python run.py [--port 8000] [--open].

On Windows this prefers the user-installed system Python 3.x (for example
C:/Users/<user>/AppData/Local/Programs/Python/Python313/python.exe) over a
vendor/toolchain Python that happens to be first on PATH. Set GRAPHEST_PYTHON
to override the interpreter, or GRAPHEST_NO_REEXEC=1 to disable re-exec.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path


def _system_python_candidates():
    override = os.environ.get("GRAPHEST_PYTHON")
    if override:
        yield Path(override)
    local = os.environ.get("LOCALAPPDATA")
    if local:
        root = Path(local) / "Programs" / "Python"
        try:
            found = sorted(
                (p / "python.exe" for p in root.iterdir() if p.is_dir() and p.name.lower().startswith("python3")),
                key=lambda p: p.parent.name,
                reverse=True,
            )
            yield from found
        except OSError:
            pass
    if sys.platform == "win32":
        for base in (os.environ.get("ProgramFiles", r"C:\Program Files"), os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
            if base:
                yield Path(base) / "Python" / "python.exe"


def _maybe_reexec() -> None:
    if os.environ.get("GRAPHEST_NO_REEXEC"):
        return
    current = Path(sys.executable).resolve() if sys.executable else None
    for candidate in _system_python_candidates():
        try:
            resolved = candidate.resolve()
        except OSError:
            continue
        if not resolved.is_file():
            continue
        if current is not None and resolved == current:
            return
        os.environ["GRAPHEST_NO_REEXEC"] = "1"
        try:
            os.execv(str(resolved), [str(resolved), str(Path(__file__).resolve()), *sys.argv[1:]])
        except OSError:
            os.environ.pop("GRAPHEST_NO_REEXEC", None)
            return


def main() -> int:
    _maybe_reexec()
    from backend.server import main as server_main
    return server_main()


if __name__ == "__main__":
    raise SystemExit(main())
