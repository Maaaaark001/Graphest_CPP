#!/usr/bin/env bash
# Build the C++ core with the MSYS2 UCRT64 toolchain.
set -euo pipefail
cd "$(dirname "$0")/.."

GENERATOR="${CMAKE_GENERATOR:-Ninja}"
BUILD_DIR="${BUILD_DIR:-build/core}"

cmake -S core -B "$BUILD_DIR" -G "$GENERATOR" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER_LAUNCHER="${CXX_LAUNCHER:-ccache}"
cmake --build "$BUILD_DIR"
echo "Built: $BUILD_DIR/graphest_core.dll"
