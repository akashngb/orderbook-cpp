# Optimisations: what the profile showed, what changed, what it bought

The engine started as the obvious textbook design. It was then changed one
step at a time, each step chosen by profiling the previous one. Every step is
its own commit whose subject starts with `opt-N:`, and the commit message holds
the before and after numbers measured at the time. Each step kept all of these
green:

* the unit and randomized differential tests, in Release and under
  ASan+UBSan;
* the full-day replay check (0 unexplained mismatches, every full-book
  comparison identical to Nasdaq's book; see `docs/replay-validation.md`).

The table below is the fair comparison. `scripts/bench_history.sh` rebuilds
every step's engine (`include/` from that commit, harness from today), times
them all in the same session round-robin, and also counts instructions and
simulated cache misses with callgrind. How the numbers are taken, and how
noisy this machine is, is in `docs/measurement.md`.

`results/history.md`:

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

Per-step artefacts:

* flame graphs: `docs/profiles/opt-N-*.svg`;
* perf self-time tables: `docs/profiles/opt-N-*_perf.txt`;
* callgrind tables: `docs/profiles/opt-N-*_cachesim.txt`;
* the numbers measured at commit time: `results/latency_opt-N.txt` and
  `results/micro_opt-N.json`.

## opt-0: baseline

```
std::map<Price, Level, greater/less>          one tree per side
  Level = { std::list<Order> fifo; Qty total } one heap node per resting order
std::unordered_map<OrderId, list::iterator>   id -> order
```

Correct and simple: the version the tests and the replay check were first
written against.

**Profile** (`opt-0-baseline_perf.txt`):

| Share of samples | Where |
|---:|---|
| 40.6% | `validate()`, nearly all of it the duplicate-id lookup in `std::unordered_map` |
| about 12% | `erase_from` (bids and asks) |
| about 10% | `std::map` walks |
| about 7% | `malloc` / `free` |

callgrind put malloc/free at the top by instruction count, which perf did not.
See "perf and callgrind disagree" below.

## opt-1: flat open-addressing id index (instead of `std::unordered_map`)

**Why first.** The planned order was intrusive lists, then pools, then price
arrays. The profile said otherwise: the id lookup was 41% of the time, more
than everything else in the engine put together. `std::unordered_map` (libstdc++):

* hashes with a 64-bit modulo by a prime, a slow `div`;
* chains entries through separately allocated nodes, so a lookup is at least
  two dependent cache misses;
* hashes the same id twice on every add: once to check for a duplicate, once
  to insert.

**Change.** `lob::detail::FlatIndex`:

* one contiguous array of `{key, value}` slots and linear probing;
* power-of-two capacity, Fibonacci hashing (one multiply and one shift, no
  `div`), load factor at most 1/2;
* backward-shift deletion, so no tombstones build up under the add/cancel
  churn of a real feed;
* the one key equal to the empty marker is stored out of line, so every
  64-bit id stays valid.

Randomized tests compare it with `std::unordered_map`.

**Result** (history table). The largest single gain: p50 151 → 117 ns
(−23%), p99 817 → 434 ns (−47%), instructions per command 620 → 483 (−22%),
and L1d misses per command 5.14 → 3.69.

**Trade-off.** One micro benchmark got worse: `AddThenCancel` went from 61.6 to
77.5 ns. It adds and cancels a new id every iteration, so every lookup lands
on a fresh slot of a large table, which is this design's worst case. Real
traffic does not look like that, and the replay numbers improved.

## opt-2: intrusive FIFO per level

**Profile after opt-1.** `erase_from()` and `rest()` were about 35% of
samples. Every cancel went `index → list iterator`, then looked the level up
again in the `std::map` by price (`stl_tree.h:790` was the top source line) to
fix the level's total and maybe erase it. Every order was a separate
`std::list` node.

**Change.**

* An order carries `prev`/`next` and a pointer to its `Level`. The tree nodes
  of `std::map` do not move, so the pointer stays valid.
* A `Level` keeps `head`, `tail`, `count` and the displayed total.
* The index maps id → `Order*`.
* Cancel and size-down modify reach the level in O(1). The tree is touched
  only when a level becomes empty.

**Result** (history table). cancel p50 110 → 83 ns, reduce (partial cancel)
p50 105 → 63 ns, replace p50 224 → 197 ns. The `ModifyDown` micro benchmark
went from 10.2 to 5.3 ns. Overall p50 117 → 108 ns. Add p50 rose (117 → 125
ns), and p99 overall was flat (434 → 446 ns, within noise). Orders were still allocated with `new`/`delete` per order, which became
the next item in the profile.

## opt-3: pool allocation

**Profile after opt-2.** `malloc`, `_int_free` and `cfree` together were about
8% of samples: one allocation per resting order, plus a `std::map` node for
every new price level.

**Change.** `lob::detail::BlockPool`:

* fixed-size blocks carved from chunks that double in size;
* an intrusive LIFO free list, so a just-freed block is reused while it is
  still in cache.

On top of it:

* `ObjectPool<Order>` replaces `new`/`delete` for orders;
* the two `std::map`s get a stateful `PoolAllocator` backed by the book's node
  pool.

There is no `malloc` on the hot path once the pools are warm.

**Result** (history table). p50 108 → 88 ns (−19%), p99 446 → 330 ns (−26%),
p99.9 1,068 → 675 ns (−37%), instructions per command 444 → 334. Simulated
cache misses per command did not fall, so the gain is the allocator's
instructions and its less predictable work. The tail gained the most. That fits glibc's allocator sometimes doing much
more work on one call than on average, but no allocator-level measurement was
taken to confirm it.

## opt-4: array-indexed price levels

**Profile after opt-3.** The two `std::map`s were the largest remaining engine
cost: `stl_tree.h` was about 19% of samples, from finding or creating the level
on every add and rebalancing whenever a level appears or disappears.

**Change.** `lob::detail::PriceLadder`, one per side:

* A dense window of `Level*` indexed by `price / tick − lo`, so finding a
  level is one array read.
* A three-level hierarchical bitmap of non-empty slots, each level a 64-way
  fan-out, so finding the next level after the best one empties takes a few
  `tzcnt`/`lzcnt` instructions.
* A cached pointer to the best level.
* Levels come from an `ObjectPool` and never move, so `Order::level` stays
  valid.

Two problems came up on real data:

1. **Outlier prices.** The ITCH day has bids at $0.0001 and asks at
   $199,999.99, placeholder prices some participants use. A fully dense array
   covering both would need about 16 GB of address space. The window is
   therefore 2^20 ticks (8 MiB of pointers per side, $104.86 at Nasdaq's
   $0.0001 tick):
   * it is centred on the first price, and re-centred whenever the side
     becomes empty;
   * prices outside it go to a sorted overflow map;
   * the best-level logic handles overflow levels that are better or worse
     than the window.
2. **Page faults in the tail.** The first version `calloc`ed the window and
   let the OS fault pages in lazily. p50 improved, but **add p99.9 went from
   660 to 2,590 ns**. `perf stat` showed about 13,500 extra minor page faults
   per pass: each first add into a new 4 KiB page of the window took a fault of
   1-2 µs. The window is now zero-filled when the book is built, so those
   faults happen at start-up, as a production engine would arrange
   (pre-faulting, or `mlock`). With that, add p99.9 dropped to about 500-570 ns.

Randomized tests compare the ladder and the bitmap with `std::map` and
`std::set`. They use small windows so that the overflow and re-centring paths
run constantly. A deliberately broken best-level recompute fails six of them.

**Result** (history table). p50 88 → 78 ns (−11%), p99 330 → 312 ns (−5%),
p99.9 675 → 582 ns (−14%), instructions per command 334 → 284, L1d misses per
command 3.68 → 3.24. `std::map` is gone from the profile. Add p50 103 → 86 ns
and replace p50 151 → 125 ns gained most. **Execute p99 got worse**, 291 →
338 ns. An execution that empties the best level now scans the bitmap for the
next one. That cost was not investigated further. The micro benchmarks moved more than the replay:
`AddThenCancel` 50.7 → 17.5 ns, because an add at an existing price is now an
array read.

**Why the replay gain is smaller than the micro gain.** Once orders and tree
nodes came from a pool (opt-3), the `std::map` near the top of the book was
already mostly in cache. What remains is dominated by the id index (below).

## Rejected: locality-preserving id hashing

**Profile after opt-4** (`opt-4-price-ladder_perf.txt`): the top cost is
`validate()` at 22% of samples, almost all on one source line,
`flat_index.hpp:30`, which loads the slot. That is the cache miss of looking
up a scattered id in a table that holds every live order of the book.

**Idea.** Exchange ids increase over time, and most orders die young. Taking
the home slot from the id's low bits, instead of Fibonacci-scattering it,
might keep recent ids in a hot part of the table.

**What happened** (`results/experiments/hash_locality.txt`):

* A first wall-clock A/B looked like p50 −10%. A repeat with the builds
  interleaved showed that the machine's drift between runs was as large as the
  effect.
* Callgrind, which is deterministic, settled it. Simulated L1 and last-level
  misses did not go down at all, and instructions went **up** 5-7% from longer
  probe runs.
* Testing it also turned up a real hazard. With `id & mask`, dense sequential
  ids form one long probe run, so every erase scans to the end of it: a
  100,000-id test went from 3 ms to 3.1 s.

The change was dropped, and the engine keeps Fibonacci hashing. The
measurement, not the first A/B, decided it.

## perf and callgrind disagree, and why both are kept

At opt-0, perf (wall-clock samples) put the hash lookup at 41%. Callgrind
(instruction counts) put malloc/free first. Both are right about different
things:

* callgrind counts instructions and simulates caches. Its simulated
  last-level cache defaults to the host's (very large) L3, and it does not
  model the latency of a 64-bit `div` or of a dependent miss chain.
* `std::unordered_map`'s cost is a `div` plus two dependent misses: few
  instructions, a lot of time.
* malloc/free is many cheap instructions.

Hence perf for "where does the time go", and callgrind for a repeatable count
of what changed. In `bench_history.sh` the simulated last-level cache is set
to 2 MiB to stand in for a per-core L2.

## What is left (profile at opt-4)

* `validate()`'s id-index miss, about 22% of samples. The remaining fix is
  structural:
  * an engine that assigns its own ids can use them as direct array indexes,
    with no hashing at all;
  * a feed handler can prefetch the slot for the next message while
    processing the current one.

  Neither was done here. The first changes the interface; the second would
  measure the harness as much as the engine.
* `rest()` and `erase_from()`: list and level bookkeeping, already small.
* `replay::convert_all` (7-14% of samples) is the one-off conversion before
  timing, not engine time.
