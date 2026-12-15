#!/usr/bin/env python3
"""Builds results/history.md from the raw files that bench_history.sh writes.

Wall-clock statistics: median across rounds of each per-round value (each
round's value is itself the median of its timed passes). Instructions and
cache misses: callgrind, one deterministic run per step.
"""
import glob
import json
import os
import re
import statistics
import sys

d = sys.argv[1] if len(sys.argv) > 1 else "results/history"
steps = []
for line in open(os.path.join(d, "steps.txt")):
    label, sha, subject = line.rstrip("\n").split(" ", 2)
    steps.append((label, sha, re.sub(r"^opt-\d+: ", "", subject)))
config = dict(kv.split("=", 1) for kv in open(os.path.join(d, "config.txt")).read().split())


def rounds(label):
    files = sorted(glob.glob(os.path.join(d, f"{label}_r*.json")))
    return [json.load(open(f)) for f in files]


def med(values):
    return statistics.median(values)


def cachesim(label):
    path = os.path.join(d, f"{label}_cachesim.txt")
    if not os.path.exists(path):
        return {}
    out = {}
    for line in open(path):
        m = re.match(r"\s*([A-Za-z0-9 ]+):\s+([\d.]+)", line)
        if m:
            out[m.group(1).strip()] = float(m.group(2))
    return out


first = rounds(steps[0][0])[0]
print(f"Machine: {first['cpu']}, TSC {first['tsc_ghz']:.2f} GHz, GCC {first['compiler']}, "
      f"flags `{first['flags']}`, pinned to one CPU. Input: {first['commands']:,} replayed ITCH "
      f"commands (6 symbols, 2019-01-30). Latency: each step run in {len(rounds(steps[0][0]))} "
      f"interleaved rounds of 1 warm-up + {first['passes']} timed passes; the value is the median "
      f"across rounds of the per-round median. Per-message timer overhead (~"
      f"{first['timer_overhead_p50_ns']:.0f} ns) is included, not subtracted. Instructions and "
      f"misses: callgrind cache simulation over the first {int(config['cg_limit']):,} commands "
      f"(last-level cache simulated as {int(config['cg_ll'].split(',')[0]) // 1024} KiB), "
      f"per command.\n")
print("| step | change | p50 ns | p99 ns | p99.9 ns | mean ns | M msg/s | instr/cmd "
      "| L1d miss/cmd | LL miss/cmd |")
print("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|")
for label, sha, subject in steps:
    rs = rounds(label)
    a = {k: med([r["kinds"]["all"][k] for r in rs]) for k in ["p50", "p99", "p999", "mean"]}
    wall = med([r["wall_ns_per_msg"] for r in rs])
    cg = cachesim(label)
    l1 = cg.get("L1d read misses", 0) + cg.get("L1d write misses", 0)
    ll = cg.get("LL read misses", 0) + cg.get("LL write misses", 0)
    instr = f"{cg['instructions']:.0f}" if cg else "n/a"
    print(f"| {label} | {subject} | {a['p50']:.0f} | {a['p99']:.0f} | {a['p999']:.0f} | "
          f"{a['mean']:.1f} | {1e3 / wall:.2f} | {instr} | {l1:.2f} | {ll:.2f} |")
print()
kinds = ["add", "cancel", "reduce", "execute", "replace"]
print("p50 / p99 ns by message type (same method):\n")
print("| step | " + " | ".join(kinds) + " |")
print("|---|" + "---:|" * len(kinds))
for label, _, _ in steps:
    rs = rounds(label)
    cells = []
    for k in kinds:
        p50 = med([r["kinds"][k]["p50"] for r in rs])
        p99 = med([r["kinds"][k]["p99"] for r in rs])
        cells.append(f"{p50:.0f} / {p99:.0f}")
    print(f"| {label} | " + " | ".join(cells) + " |")
print()
print("Spread across rounds, all messages, p50 ns (min-max): "
      + ", ".join(f"{label} {min(r['kinds']['all']['p50'] for r in rounds(label)):.0f}-"
                  f"{max(r['kinds']['all']['p50'] for r in rounds(label)):.0f}"
                  for label, _, _ in steps))
