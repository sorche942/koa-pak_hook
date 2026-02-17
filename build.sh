#!/usr/bin/env bash
set -euo pipefail

BUILD_DIR="${1:-build-koahook}"

cmake -S . -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=i686-w64-mingw32-gcc \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++

cmake --build "$BUILD_DIR"

echo "Built: $BUILD_DIR/dinput8.dll"
