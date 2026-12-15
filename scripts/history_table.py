#!/usr/bin/env python3
"""Builds the Markdown latency table from results/history_opt-*.json."""
import glob
import json
import os
import re
import subprocess
import sys

d = sys.argv[1] if len(sys.argv) > 1 else "results"
files = sorted(glob.glob(os.path.join(d, "history_opt-*.json")),
               key=lambda p: int(re.search(r"opt-(\d+)", p).group(1)))
steps = [json.load(open(f)) for f in files]
subjects = {}
for line in subprocess.run(["git", "log", "--format=%s"], capture_output=True, text=True).stdout.splitlines():
    m = re.match(r"(opt-\d+): (.*)", line)
    if m:
        subjects.setdefault(m.group(1), m.group(2))
if not steps:
    sys.exit("no history files")
s0 = steps[0]
print(f"Machine: {s0['cpu']}, TSC {s0['tsc_ghz']:.2f} GHz, compiler GCC {s0['compiler']}, "
      f"flags `{s0['flags']}`. Input: {s0['commands']:,} replayed ITCH commands, "
      f"median of {s0['passes']} passes. Timer overhead p50 {s0['timer_overhead_p50_ns']:.0f} ns "
      f"(included, not subtracted).\n")
print("| step | change | p50 ns | p99 ns | p99.9 ns | mean ns | M msg/s |")
print("|---|---|---:|---:|---:|---:|---:|")
for s in steps:
    a = s["kinds"]["all"]
    print(f"| {s['label']} | {subjects.get(s['label'], '')} | {a['p50']:.0f} | {a['p99']:.0f} | "
          f"{a['p999']:.0f} | {a['mean']:.1f} | {1e3 / s['wall_ns_per_msg']:.2f} |")
print()
kinds = ["add", "cancel", "reduce", "execute", "replace"]
print("p50 / p99 ns by message type:\n")
print("| step | " + " | ".join(kinds) + " |")
print("|---|" + "---:|" * len(kinds))
for s in steps:
    cells = [f"{s['kinds'][k]['p50']:.0f} / {s['kinds'][k]['p99']:.0f}" for k in kinds]
    print(f"| {s['label']} | " + " | ".join(cells) + " |")
