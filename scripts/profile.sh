#!/usr/bin/env bash
# Profiles the engine on the replayed stream.
#  1. perf (software cpu-clock event; this VM exposes no hardware counters):
#     flame graph + hottest symbols + hottest source lines inside the engine.
#  2. valgrind callgrind with cache simulation, collecting only inside the
#     engine: deterministic instructions and simulated cache misses per command.
# The profiling build adds -g -fno-omit-frame-pointer and LOB_PROFILE, which
# keeps add/cancel/modify/match/rest/erase as separate (non-inlined) symbols.
# Usage: scripts/profile.sh <label>
# Writes docs/profiles/<label>.svg, <label>_perf.txt, <label>_cachesim.txt
set -euo pipefail
LABEL=${1:?label}
DATE=${DATE:-01302019}
DIR=${DATA_DIR:-data}
BUILD=build-prof
PERF=${PERF:-$(ls /usr/lib/linux-tools/*/perf 2>/dev/null | head -1 || command -v perf)}
FG=${FLAMEGRAPH_DIR:-third_party/FlameGraph}
CG_LIMIT=${CG_LIMIT:-2000000}
if [ ! -d "$FG" ]; then
  git clone -q --depth 1 https://github.com/brendangregg/FlameGraph.git "$FG"
fi
CC=${CC:-gcc} CXX=${CXX:-g++} cmake -S . -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS="-g -fno-omit-frame-pointer -DLOB_PROFILE" -DLOB_BUILD_TESTS=OFF >/dev/null
cmake --build "$BUILD" --target replay_latency
BIN="$BUILD/bench/replay_latency"
REC="$DIR/itch_${DATE}_6sym.bin"
mkdir -p docs/profiles
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

# --- perf -----------------------------------------------------------------
taskset -c "${CPU:-2}" "$PERF" record -q -F 4999 -g -o "$OUT/perf.data" "$BIN" "$REC" --profile 10
"$PERF" script -i "$OUT/perf.data" 2>/dev/null | "$FG/stackcollapse-perf.pl" > "$OUT/folded"
"$FG/flamegraph.pl" --title "orderbook-cpp $LABEL: replay, 10 passes" --width 1400 "$OUT/folded" \
  > "docs/profiles/$LABEL.svg"
{
  echo "# perf, $LABEL: self time by symbol (>=1%), then by source line inside the engine"
  echo "# replay of $REC, 10 passes; includes one-off conversion (replay::convert_all)"
  "$PERF" report -i "$OUT/perf.data" --no-children --sort symbol --percent-limit 1 --stdio -g none \
    2>/dev/null | grep -v '^#' | grep -v '^$' | python3 "$(dirname "$0")/perf_clean.py"
  echo
  echo "# source lines, samples whose symbol is lob::OrderBook::* (>=0.5% of all samples)"
  "$PERF" report -i "$OUT/perf.data" --no-children --sort symbol,srcline --percent-limit 0.5 \
    --stdio -g none 2>/dev/null | grep 'OrderBook' | python3 "$(dirname "$0")/perf_clean.py"
} > "docs/profiles/${LABEL}_perf.txt"
cat "docs/profiles/${LABEL}_perf.txt"

# --- callgrind cache simulation -------------------------------------------
if command -v valgrind >/dev/null; then
  valgrind --tool=callgrind --cache-sim=yes --collect-atstart=no \
    --toggle-collect='void replay::apply*' --callgrind-out-file="$OUT/cg.out" \
    "$BIN" "$REC" --profile 1 --limit "$CG_LIMIT" > /dev/null 2> "$OUT/cg.log"
  {
    echo "# callgrind --cache-sim=yes, $LABEL, first $CG_LIMIT replayed commands,"
    echo "# collected only inside replay::apply, i.e. the engine calls (simulated caches; deterministic)"
    echo "# exclusive cost by function (top 15)"
    callgrind_annotate "$OUT/cg.out" 2>/dev/null | python3 "$(dirname "$0")/perf_clean.py" \
      | sed -n '/file:function/,$p' | sed -n '3,17p' | sed -E 's# \[/[^]]*\]##; s#/home/[^ ]*/include/#include/#'
  } > "docs/profiles/${LABEL}_cachesim.txt"
  python3 "$(dirname "$0")/cachesim_summary.py" "$OUT/cg.out" "$CG_LIMIT" \
    | tee -a "docs/profiles/${LABEL}_cachesim.txt"
fi
