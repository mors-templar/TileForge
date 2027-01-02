#!/usr/bin/env bash
# Builds and runs the TileForge presentation on Ubuntu. Arguments are passed on.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build --target tileforge_present -j"$(nproc)" > /dev/null
exec build/tileforge_present "$@"
