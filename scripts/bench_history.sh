#!/usr/bin/env bash
# Re-measures every optimisation step in one session, with today's harness.
# A step is a commit whose subject starts with "opt-N:". For each step, the
# engine headers (include/) are taken from that commit and everything else
# (replay, bench, build flags) from HEAD, so only the engine differs.
#
# Wall-clock latency on a shared VM drifts by several percent between runs,
# so all steps are built first and then timed round-robin for ROUNDS rounds
# (each round: 1 warm-up + PASSES timed passes); the table reports the median
# of each statistic across rounds. Because even that is noisy, each step is
# also run once under callgrind's cache simulator (deterministic: instructions
# and simulated cache misses per replayed command, first CG_LIMIT commands).
#
# Raw outputs: results/history/<label>_r<N>.{json,txt}, <label>_cachesim.txt.
# Table: results/history.md (scripts/history_table.py).
set -euo pipefail
export CC=${CC:-gcc} CXX=${CXX:-g++}
DATE=${DATE:-01302019}
DIR=$(realpath "${DATA_DIR:-data}")
REC="$DIR/itch_${DATE}_6sym.bin"
ROUNDS=${ROUNDS:-3}
PASSES=${PASSES:-5}
CG_LIMIT=${CG_LIMIT:-2000000}
CG_LL=${CG_LL:-2097152,16,64}  # 2 MiB last-level cache, standing in for a per-core L2
ROOT=$(git rev-parse --show-toplevel)
WORK=$(mktemp -d)
OUT=results/history
rm -rf "$OUT"
mkdir -p "$OUT"
STEPS=$(git log --reverse --format='%h %s' | grep -E '^[0-9a-f]+ opt-[0-9]+:' || true)
[ -n "$STEPS" ] || { echo "no opt-N: commits found"; exit 1; }
git worktree add -q --detach "$WORK/tree" HEAD
trap 'git worktree remove --force "$WORK/tree"; rm -rf "$WORK"' EXIT

LABELS=()
while read -r sha subject; do
  label=$(echo "$subject" | sed -E 's/^(opt-[0-9]+):.*/\1/')
  LABELS+=("$label")
  echo "== build $label ($sha): $subject"
  (cd "$WORK/tree" && rm -rf include && git checkout -q "$sha" -- include)
  # Only the harness: today's unit tests need headers that older steps lack.
  cmake -S "$WORK/tree" -B "$WORK/build-$label" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DLOB_BUILD_TESTS=OFF >/dev/null
  cmake --build "$WORK/build-$label" --target replay_latency >/dev/null
  # Profile build: replay::apply kept out of line so callgrind can toggle on it.
  cmake -S "$WORK/tree" -B "$WORK/prof-$label" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="-g -fno-omit-frame-pointer -DLOB_PROFILE" -DLOB_BUILD_TESTS=OFF >/dev/null
  cmake --build "$WORK/prof-$label" --target replay_latency >/dev/null
  echo "$label $sha $subject" >> "$OUT/steps.txt"
done <<< "$STEPS"

for r in $(seq 1 "$ROUNDS"); do
  for label in "${LABELS[@]}"; do
    "$WORK/build-$label/bench/replay_latency" "$REC" --cpu "${CPU:-2}" --passes "$PASSES" \
      --label "$label" --json "$OUT/${label}_r$r.json" > "$OUT/${label}_r$r.txt"
    echo "round $r $label: $(grep -E '^all ' "$OUT/${label}_r$r.txt")"
  done
done

if command -v valgrind >/dev/null; then
  for label in "${LABELS[@]}"; do
    (valgrind --tool=callgrind --cache-sim=yes --LL="$CG_LL" --collect-atstart=no \
       --toggle-collect='void replay::apply*' --callgrind-out-file="$WORK/cg.$label" \
       "$WORK/prof-$label/bench/replay_latency" "$REC" --profile 1 --limit "$CG_LIMIT" \
       > /dev/null 2> "$WORK/cg.$label.log"
     python3 "$ROOT/scripts/cachesim_summary.py" "$WORK/cg.$label" "$CG_LIMIT" \
       > "$OUT/${label}_cachesim.txt") &
    # At most 3 at a time on a 4-vCPU machine.
    while [ "$(jobs -rp | wc -l)" -ge 3 ]; do sleep 5; done
  done
  wait
fi
{
  echo "rounds=$ROUNDS passes=$PASSES cg_limit=$CG_LIMIT cg_ll=$CG_LL"
  echo "input=$REC"
} > "$OUT/config.txt"
python3 "$ROOT/scripts/history_table.py" "$OUT" > results/history.md
cat results/history.md
