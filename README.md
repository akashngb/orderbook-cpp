# orderbook-cpp

A limit order book and matching engine in C++17. It is checked against a full
day of real Nasdaq order-by-order data, and every optimisation step is
measured in nanoseconds against the one before.

**In one paragraph.** An exchange keeps, for each stock, a book of resting buy
and sell orders and matches incoming orders against it: best price first and,
at the same price, first come first served. This project implements that
engine with limit, market and IOC orders, cancel and modify, partial fills,
self-trade prevention and iceberg orders. It replays 13 million real Nasdaq
messages through it. On the replay, the engine's book is identical to
Nasdaq's own book at every one of 12,976 full-book comparisons, with 0
unexplained mismatches. The engine was then made about 2x faster in four
profiled steps: median per-message latency from 151 to 78 ns, p99 from 817 to
312 ns, and throughput from 4.0 to 7.7 million messages per second.

## Why it is harder than it looks

* **Correctness has many corner cases.** A size-down modify keeps its place in
  the queue, but a size-up loses it. An iceberg's refilled peak goes to the
  back of the queue. Self-trade prevention can cancel the resting order, the
  incoming one or both, in the middle of sweeping several price levels.
  Market and IOC orders must never rest. Each rule has unit tests. Randomized
  tests also run 57 seeded streams of up to 20,000 random commands through the
  engine and through a deliberately naive reference implementation, and compare every
  event and the whole book after every command.
* **"Correct" needs an outside referee.** Tests written by the same person who
  wrote the engine share that person's misunderstandings. So the engine
  replays a real trading day of Nasdaq TotalView-ITCH and is compared, level
  by level and order by order, with the book the feed itself describes. This
  found one real difference between the textbook rule and Nasdaq's: Nasdaq
  orders a queue by order reference number (receipt), not by the order in which
  the add messages appear. All 2,505 affected executions out of 507,633 are
  explained by that rule; see `docs/replay-validation.md`.
* **Fast has to be measured, not assumed.** At about 100 ns per message, the
  timer, the CPU's caches, page faults and the noise of a shared VM are all
  the same size as the effects being measured. Each step was chosen from a
  profile, kept only if the numbers improved, and re-measured side by side
  with every other step. One plausible optimisation was measured, found to do
  nothing, and dropped.

## Results

Replay of 12,977,146 Nasdaq ITCH messages (SPY, QQQ, AAPL, MSFT, AMD, NVDA on
2019-01-30). Each message is timed individually.

| step | change | p50 ns | p99 ns | p99.9 ns | M msg/s | instructions / msg |
|---|---|---:|---:|---:|---:|---:|
| opt-0 | baseline: `std::map` levels, `std::list` FIFO, `std::unordered_map` index | 151 | 817 | 1469 | 3.99 | 620 |
| opt-1 | flat open-addressing id index | 117 | 434 | 1122 | 5.72 | 483 |
| opt-2 | intrusive doubly-linked FIFO per level | 108 | 446 | 1068 | 5.90 | 444 |
| opt-3 | pool allocation for orders and level nodes | 88 | 330 | 675 | 7.19 | 334 |
| opt-4 | array-indexed price levels (window + bitmap) | 78 | 312 | 582 | 7.67 | 284 |

All five steps were rebuilt and timed in the same session, round-robin over 3
rounds; each value is the median across rounds. p50 varied by at most 5 ns
between rounds for any step. Instructions per message are counted by
callgrind over the first 2 million messages, and are deterministic.

Reproduce with `scripts/bench_history.sh` (raw output in `results/history/`,
table in `results/history.md`). What each step changed and why is in
[`docs/optimisations.md`](docs/optimisations.md), and how the numbers are
taken is in [`docs/measurement.md`](docs/measurement.md).

**Machine:** Intel Xeon @ 2.10 GHz (KVM guest, 4 vCPU), Linux 6.18, GCC
13.3, `-O3 -DNDEBUG`, C++17. The harness is pinned to one CPU, does one
warm-up pass and then 5 timed passes on fresh books. The ~20 ns timer overhead
is included in every number above, not subtracted.

**Correctness on the same data** (`scripts/replay_check.sh` →
`results/replay_check.txt`):

| | |
|---|---:|
| full-book comparisons with Nasdaq's book | 12,976, all identical |
| crossed books | 0 |
| executions that filled a different order than Nasdaq did | 2,505 of 507,633, all explained by receipt-order priority |
| unexplained mismatches | 0 |

## Architecture

```
                  ┌──────────────────────────────────────────────┐
 add / cancel  →  │ OrderBook<Listener>              (header-only) │ → Listener callbacks
 modify           │                                                │   (static dispatch):
                  │  index: FlatIndex  OrderId → Order*            │   on_accept, on_reject,
                  │         open addressing, Fibonacci hash        │   on_trade, on_cancel,
                  │                                                │   on_modify
                  │  bids / asks: PriceLadder                      │
                  │    dense window of Level* by price tick        │
                  │    + 3-level bitmap for next-best search       │
                  │    + sorted overflow map for outlier prices    │
                  │                                                │
                  │  Level: intrusive FIFO  head ⇄ order ⇄ … ⇄ tail│
                  │  Orders and Levels come from fixed-size pools   │
                  └──────────────────────────────────────────────┘
                        ▲                         ▲
   tests/               │ differential            │  replay/
   ReferenceBook ───────┘ (events + whole book    │  ITCH 5.0 parser → engine commands
   (naive, O(n))           after every command)   │  FeedBook applies the feed literally;
                                                  │  compared with the engine every 1,000 msgs
                                                  │
                                       bench/  per-message TSC timer, Google Benchmark
```

| Path | What it is |
|---|---|
| `include/lob/order_book.hpp` | The engine: matching, STP, icebergs, modify rules |
| `include/lob/detail/` | `FlatIndex`, `BlockPool`/`ObjectPool`, `PriceLadder`/`HierBitset` |
| `include/lob/reference_book.hpp` | Naive oracle used only by tests |
| `replay/` | ITCH 5.0 parser, symbol extractor, converter, cross-checker |
| `bench/` | `replay_latency` (per-message percentiles) and `lob_micro` (Google Benchmark) |
| `scripts/` | Every command that produced a number in this repository |
| `docs/` | Design notes, optimisation writeup, replay findings, measurement method, profiles |

The design and rules are specified in [`DESIGN.md`](DESIGN.md).

## How to run

You need CMake ≥ 3.16, Ninja and a C++17 compiler (GCC 13 and Clang 18 are
tested in CI). GoogleTest and Google Benchmark are fetched by CMake.

```bash
# build and run the tests (unit, randomized differential, replay fixture)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build

# the same under AddressSanitizer + UndefinedBehaviorSanitizer
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DLOB_SANITIZE=ON -DLOB_BUILD_BENCH=OFF
cmake --build build-asan && ctest --test-dir build-asan
```

Real-data replay and benchmarks (a 4.8 GB public download, no account needed):

```bash
scripts/fetch_itch.sh            # Nasdaq ITCH sample day, SHA-256 checked, resumable
scripts/extract_itch.sh          # 6 symbols → data/itch_01302019_6sym.bin
scripts/replay_check.sh          # correctness vs the feed → results/replay_check.txt
scripts/bench.sh mylabel         # latency + micro benchmarks of the current tree
scripts/bench_history.sh         # re-measure every opt-N step side by side (~30 min)
scripts/profile.sh mylabel       # perf flame graph + callgrind (needs perf, valgrind)
```

Use as a library: it is header-only. Add `include/` to the include path.

```cpp
#include "lob/listener.hpp"     // CountingListener, RecordingListener, NullListener
#include "lob/order_book.hpp"

lob::CountingListener events;   // or your own type with the five callbacks
lob::OrderBook<lob::CountingListener> book(events, lob::BookConfig{/*tick=*/1});
book.add({/*id*/1, lob::Side::Buy, lob::OrderType::Limit, /*price*/100, /*qty*/10,
          /*display_qty*/0, /*owner*/7, lob::StpMode::CancelResting});
```

## Testing

* **Unit tests** cover every rule and every reject reason
  (`tests/test_order_book.cpp`).
* **Randomized differential tests** (`tests/test_randomized.cpp`) run 57
  seeded runs of 3,000 to 20,000 random commands each, mixing every order type,
  icebergs, STP modes and several owners. Engine and `ReferenceBook` must emit
  identical events, and after every command these invariants are checked:
  * the book is never crossed;
  * quantity is conserved;
  * FIFO holds within each level;
  * index and levels agree.
* **Mutation check.** Breaking the iceberg re-queue, or the `CancelBoth` STP
  mode, makes these tests fail.
* **Data-structure tests** compare `FlatIndex`, `PriceLadder` and
  `HierBitset` with `std::unordered_map`, `std::map` and `std::set` over random
  operations, including edge cases (the reserved key, level boundaries of the
  bitmap, outlier prices).
* **Replay fixture.** A small synthetic ITCH file runs the parser and
  cross-checker in CI, including one deliberately mis-ordered queue that must
  be reported.
* **CI** (`.github/workflows/ci.yml`):
  * GCC and Clang Release builds with tests;
  * a Debug ASan+UBSan job;
  * `clang-format` and `clang-tidy` (warnings are errors).

## Limitations

* **Measured on a shared VM.** There are no hardware performance counters (so
  `perf` samples on the software clock, and cache figures come from
  callgrind's simulator) and no isolated cores. Run-to-run noise is about
  ±5-10% on p50/p99, and more on p99.9. Max latencies (hundreds of µs to ms)
  are interrupts and host scheduling, not the engine. On tuned bare metal the
  tail would be tighter.
* **Timer overhead (~20 ns) is included** in every per-message number.
* **One day, six symbols.** Other days were not replayed.
* **Time priority is arrival order.** Nasdaq's is receipt order (order
  reference number). The 2,505 executions where they differ are reported
  separately, not hidden.
* **Not validated against the feed: market orders, STP and icebergs.** The
  ITCH replay cannot exercise these, because the feed only shows resting
  orders and their executions. They are covered by unit and randomized tests
  only.
* **The price window covers 2^20 ticks around the first price** (about ±$52 at
  a $0.0001 tick). Prices outside it work correctly through a slower sorted
  map. A side re-centres only when it becomes empty.
* **The window is pre-faulted:** 8 MiB per side per book, to keep page faults
  off the hot path. Thousands of instruments would need a smaller window or a
  shared pool.
* **Out of scope:** auctions, stop orders, multiple instruments per book
  object, persistence, networking and risk checks.
