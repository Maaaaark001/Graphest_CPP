#!/usr/bin/env bash
# Run the project test suite (Python 3.9+ required; no third-party packages).
set -euo pipefail
cd "$(dirname "$0")/.."
node --check web/app.js
PYTHONIOENCODING=utf-8 python -m unittest discover -s tests -v
