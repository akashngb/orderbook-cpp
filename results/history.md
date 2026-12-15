Machine: Intel(R) Xeon(R) Processor @ 2.10GHz, TSC 2.10 GHz, GCC 13.3.0, flags `-O3 -DNDEBUG`, pinned to one CPU. Input: 12,977,146 replayed ITCH commands (6 symbols, 2019-01-30). Latency: each step run in 3 interleaved rounds of 1 warm-up + 5 timed passes; the value is the median across rounds of the per-round median. Per-message timer overhead (~23 ns) is included, not subtracted. Instructions and misses: callgrind cache simulation over the first 2,000,000 commands (last-level cache simulated as 2048 KiB), per command.

| step | change | p50 ns | p99 ns | p99.9 ns | mean ns | M msg/s | instr/cmd | L1d miss/cmd | LL miss/cmd |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| opt-0 | baseline engine (std::map levels, std::list FIFO, std::unordered_map index), latency harness and profile | 151 | 817 | 1469 | 217.4 | 3.99 | 620 | 5.14 | 1.43 |
| opt-1 | flat open-addressing order-id index instead of std::unordered_map | 117 | 434 | 1122 | 144.7 | 5.72 | 483 | 3.69 | 1.03 |
| opt-2 | intrusive doubly-linked FIFO per level; index maps id -> Order* | 108 | 446 | 1068 | 137.3 | 5.90 | 444 | 3.63 | 1.06 |
| opt-3 | pool allocation for orders and price-level map nodes | 88 | 330 | 675 | 108.4 | 7.19 | 334 | 3.68 | 1.12 |
| opt-4 | array-indexed price levels (dense window + bitset, overflow map) | 78 | 312 | 582 | 99.2 | 7.67 | 284 | 3.24 | 1.12 |

p50 / p99 ns by message type (same method):

| step | add | cancel | reduce | execute | replace |
|---|---:|---:|---:|---:|---:|
| opt-0 | 174 / 851 | 130 / 589 | 115 / 620 | 160 / 846 | 289 / 1000 |
| opt-1 | 117 / 399 | 110 / 418 | 105 / 514 | 115 / 386 | 224 / 550 |
| opt-2 | 125 / 450 | 83 / 387 | 63 / 280 | 121 / 417 | 197 / 576 |
| opt-3 | 103 / 329 | 68 / 300 | 59 / 291 | 96 / 291 | 151 / 406 |
| opt-4 | 86 / 302 | 69 / 294 | 60 / 286 | 99 / 338 | 125 / 389 |

Spread across rounds, all messages, p50 ns (min-max): opt-0 150-151, opt-1 115-120, opt-2 103-109, opt-3 87-91, opt-4 75-80
