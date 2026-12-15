#!/usr/bin/env python3
"""Per-command totals from a callgrind output file (the 'summary:' line)."""
import sys

path, commands = sys.argv[1], int(sys.argv[2])
events = summary = None
for line in open(path):
    if line.startswith("events:"):
        events = line.split()[1:]
    elif line.startswith("summary:") or line.startswith("totals:"):
        summary = [int(x) for x in line.split()[1:]]
if not events or not summary:
    sys.exit("no summary in " + path)
vals = dict(zip(events, summary))
names = {"Ir": "instructions", "Dr": "data reads", "Dw": "data writes",
         "D1mr": "L1d read misses", "D1mw": "L1d write misses",
         "DLmr": "LL read misses", "DLmw": "LL write misses"}
print(f"\nper replayed command ({commands} commands):")
for k in ["Ir", "Dr", "Dw", "D1mr", "D1mw", "DLmr", "DLmw"]:
    if k in vals:
        print(f"  {names[k]:>18}: {vals[k] / commands:8.2f}")
