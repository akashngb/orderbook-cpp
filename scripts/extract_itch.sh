#!/usr/bin/env bash
# Extracts the replay symbols from the ITCH sample into data/*.bin.
# Usage: scripts/extract_itch.sh [build_dir]
set -euo pipefail
BUILD=${1:-build}
DATE=${DATE:-01302019}
SYMBOLS=${SYMBOLS:-SPY,QQQ,AAPL,MSFT,AMD,NVDA}
DIR=${DATA_DIR:-data}
OUT="$DIR/itch_${DATE}_6sym.bin"
gzip -dc "$DIR/$DATE.NASDAQ_ITCH50.gz" | "$BUILD/replay/itch_extract" --symbols "$SYMBOLS" "$OUT"
