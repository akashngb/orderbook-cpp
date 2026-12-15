#!/usr/bin/env bash
# Re-measures every optimisation step in one session, with today's harness.
# A step is a commit whose subject starts with "opt-N:". For each step, the
# engine headers (include/) are taken from that commit and everything else
# (replay, bench, build flags) from HEAD, so only the engine differs.
# Writes results/history_<label>.json for each step and results/history.md.
set -euo pipefail
DATE=${DATE:-01302019}
DIR=$(realpath "${DATA_DIR:-data}")
ROOT=$(git rev-parse --show-toplevel)
WORK=$(mktemp -d)
mkdir -p results
STEPS=$(git log --reverse --format='%h %s' | grep -E '^[0-9a-f]+ opt-[0-9]+:' || true)
[ -n "$STEPS" ] || { echo "no opt-N: commits found"; exit 1; }
git worktree add -q --detach "$WORK/tree" HEAD
trap 'git worktree remove --force "$WORK/tree"' EXIT
while read -r sha subject; do
  label=$(echo "$subject" | sed -E 's/^(opt-[0-9]+):.*/\1/')
  echo "== $label ($sha): $subject"
  (cd "$WORK/tree" && git checkout -q HEAD -- include && rm -rf include && git checkout -q "$sha" -- include)
  "$ROOT/scripts/build_release.sh" "$WORK/tree" "$WORK/build" >/dev/null
  "$WORK/build/bench/replay_latency" "$DIR/itch_${DATE}_6sym.bin" --cpu "${CPU:-2}" \
    --passes "${PASSES:-5}" --label "$label" --json "results/history_${label}.json" \
    > "results/history_${label}.txt"
  grep -E '^all ' "results/history_${label}.txt"
done <<< "$STEPS"
python3 "$ROOT/scripts/history_table.py" results > results/history.md
cat results/history.md
