#!/usr/bin/env bash
# Run the project test suite (Python 3.9+ required; no third-party packages).
set -euo pipefail
cd "$(dirname "$0")/.."
node --check web/app.js
node --check web/editor.js
node tests/test_editor_js.mjs
PYTHONIOENCODING=utf-8 python -m unittest discover -s tests -v
