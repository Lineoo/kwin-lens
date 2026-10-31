#!/usr/bin/env bash
# Build the plugin. No root required.
set -euo pipefail

cd "$(dirname "$0")/.."

cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

echo
echo "Built: $(pwd)/build/kwin_lens.so"
