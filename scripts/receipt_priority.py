#!/usr/bin/env python3
"""Which queue order does Nasdaq actually execute in?

Rebuilds every price level of the extracted ITCH records twice: once in
order of arrival of the add messages, once sorted by order reference number.
For every E (executed) message, counts whether the executed order is at the
head of each queue. Also counts adds whose reference number is lower than an
add already seen for the same symbol (an order that arrives "late").

Usage: scripts/receipt_priority.py data/itch_01302019_6sym.bin
Writes its report to stdout (scripts/replay_check.sh does not need it; the
result is committed as results/receipt_priority.txt).
"""
import bisect
import collections
import struct
import sys

path = sys.argv[1]
with open(path, "rb") as f:
    if f.read(8) != b"LOBREC1\0":
        sys.exit("not a record file: " + path)
    nsym = struct.unpack("<I", f.read(4))[0]
    symbols = [f.read(8).decode().strip() for _ in range(nsym)]
    count = struct.unpack("<Q", f.read(8))[0]
    data = f.read()
rec = struct.Struct("<QQQIIHccc3x")
assert rec.size == 40 and len(data) == 40 * count

by_arrival = collections.defaultdict(list)  # (book, side, price) -> refs
by_ref = collections.defaultdict(list)
live = {}  # ref -> (level key, remaining shares)
heads = collections.Counter()
late_adds = 0
adds = 0
max_ref = collections.defaultdict(int)


def unlink(ref):
    key, _ = live.pop(ref)
    by_arrival[key].remove(ref)
    by_ref[key].remove(ref)
    return key


for i in range(count):
    ts, ref, new_ref, shares, price, book, typ, side, _ = rec.unpack_from(data, 40 * i)
    typ = typ.decode()
    if typ in "AFU":
        if typ == "U":  # replace: old order leaves, new ref joins at the new price
            if ref not in live:
                continue
            key = unlink(ref)
            key, ref = (book, key[1], price), new_ref
        else:
            key = (book, side.decode(), price)
        adds += 1
        if ref < max_ref[book]:
            late_adds += 1
        max_ref[book] = max(max_ref[book], ref)
        live[ref] = (key, shares)
        by_arrival[key].append(ref)
        bisect.insort(by_ref[key], ref)
    elif typ in "ECXD":
        if ref not in live:
            continue
        key, remaining = live[ref]
        if typ == "E":
            heads["executions"] += 1
            heads["executed order at head, arrival order"] += by_arrival[key][0] == ref
            heads["executed order at head, reference order"] += by_ref[key][0] == ref
        remaining = 0 if typ == "D" else remaining - shares
        if remaining <= 0:
            unlink(ref)
        else:
            live[ref] = (key, remaining)

print(f"input: {path} ({count:,} records; symbols: {' '.join(symbols)})")
for k in ["executions", "executed order at head, arrival order",
          "executed order at head, reference order"]:
    print(f"{k}: {heads[k]:,}")
print(f"adds and replaces: {adds:,}")
print(f"adds whose reference number is below one already seen for the symbol: {late_adds:,}")
