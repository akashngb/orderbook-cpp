#!/usr/bin/env bash
# Release build used for every published number (GCC, -O3 -DNDEBUG).
set -euo pipefail
SRC=${1:-.}
BUILD=${2:-build}
CC=${CC:-gcc} CXX=${CXX:-g++} cmake -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" --target replay_latency lob_micro replay_check lob_tests
