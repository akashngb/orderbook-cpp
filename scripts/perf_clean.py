#!/usr/bin/env python3
"""Shortens C++ symbol names in perf/callgrind text output (stdin -> stdout)."""
import re
import signal
import sys

signal.signal(signal.SIGPIPE, signal.SIG_DFL)


def strip_templates(s: str) -> str:
    out, depth = [], 0
    for ch in s:
        if ch == "<":
            depth += 1
            if depth == 1:
                out.append("<…>")
            continue
        if ch == ">" and depth:
            depth -= 1
            continue
        if depth == 0:
            out.append(ch)
    return "".join(out)


for line in sys.stdin:
    line = line.rstrip()
    side = " [bids]" if "std::greater<long>" in line else " [asks]" if "std::less<long>, std::allocator" in line else ""
    line = line.replace("lob::OrderBook<lob::CountingListener>::", "OrderBook::")
    line = strip_templates(line)
    # drop argument lists (parentheses directly after a name)
    line = re.sub(r"(?<=[\w>…])\((?:[^()]|\([^()]*\))*\)", "()", line)
    line = re.sub(r"\[clone [^\]]*\]", "", line)
    line = re.sub(r"\s+-\s+-\s*$", "", line)
    line = re.sub(r"  +", "  ", line)
    print(line + side)
