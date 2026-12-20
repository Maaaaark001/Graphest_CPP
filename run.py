#!/usr/bin/env python3
"""Convenience launcher: python run.py [--port 8000] [--open]."""

from backend.server import main

if __name__ == "__main__":
    raise SystemExit(main())
