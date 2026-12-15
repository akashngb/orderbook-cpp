#!/usr/bin/env bash
# Replays the extracted ITCH events through the engine and cross-checks them
# against the feed. Writes results/replay_check.txt.
# Usage: scripts/replay_check.sh [build_dir]
set -euo pipefail
BUILD=${1:-build}
DATE=${DATE:-01302019}
DIR=${DATA_DIR:-data}
mkdir -p results
{
  echo "# produced by scripts/replay_check.sh on $(date -u +%Y-%m-%dT%H:%MZ), commit $(git rev-parse --short HEAD)"
  "$BUILD/replay/replay_check" "$DIR/itch_${DATE}_6sym.bin" 1000
} | tee results/replay_check.txt
