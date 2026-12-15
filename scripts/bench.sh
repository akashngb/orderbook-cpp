#!/usr/bin/env bash
# Runs the per-message latency harness and the Google Benchmark suite.
# Writes results/latency_<label>.{txt,json} and results/micro_<label>.json.
# Usage: scripts/bench.sh <label> [build_dir]
set -euo pipefail
LABEL=${1:?label}
BUILD=${2:-build}
DATE=${DATE:-01302019}
DIR=${DATA_DIR:-data}
CPU=${CPU:-2}
PASSES=${PASSES:-5}
REC="$DIR/itch_${DATE}_6sym.bin"
mkdir -p results
"$BUILD/bench/replay_latency" "$REC" --cpu "$CPU" --passes "$PASSES" --label "$LABEL" \
  --json "results/latency_${LABEL}.json" | tee "results/latency_${LABEL}.txt"
LOB_REPLAY_FILE="$REC" taskset -c "$CPU" "$BUILD/bench/lob_micro" \
  --benchmark_repetitions=3 --benchmark_report_aggregates_only=true \
  --benchmark_out="results/micro_${LABEL}.json" --benchmark_out_format=json
