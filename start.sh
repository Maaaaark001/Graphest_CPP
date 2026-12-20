#!/usr/bin/env bash
# One-click launcher for MSYS2 / Git Bash / POSIX shells.
set -euo pipefail
cd "$(dirname "$0")"

if [ ! -f build/core/graphest_core.dll ] && [ ! -f build/core/libgraphest_core.so ] && [ ! -f build/core/graphest_core.so ]; then
  echo "[graphest] Native core not found. Building with scripts/build_core.sh..."
  bash scripts/build_core.sh
fi

if [ -n "${GRAPHEST_NO_OPEN:-}" ]; then
  exec python run.py "$@"
fi
exec python run.py --open "$@"
