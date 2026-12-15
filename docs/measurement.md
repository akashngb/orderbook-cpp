# How latency is measured

Every latency number in this repository comes from `bench/latency.cpp`
(`replay_latency`), run by `scripts/bench.sh` (one step) or
`scripts/bench_history.sh` (all steps, side by side). The harness prints the
machine, compiler, flags, CPU pinning, calibrated TSC frequency and timer
overhead at the top of every result file, so a result file always says how it
was made.

## What is timed

One engine call per replayed ITCH message: `add`, `cancel`, `modify` (for
partial cancels), the synthetic IOC that stands in for an execution, or
cancel+add for a replace. The timed region covers the engine and its listener
(`CountingListener`, which only increments counters, so that the work cannot
be optimised away). It does not include parsing:
the ITCH records are converted into engine commands before timing starts,
because the question is how fast the book is, not how fast the file reader is.

## Protocol

1. **Convert first.** All 12,977,146 commands are built in memory before the
   first timed call.
2. **Pin.** `sched_setaffinity` to one CPU (CPU 2 by default, `--cpu N`).
   The harness reports whether pinning succeeded.
3. **Calibrate the TSC.** Three windows of 200 ms against
   `std::chrono::steady_clock`, keeping the maximum. This VM reports 2.10 GHz.
4. **Measure the timer.** One million empty timed regions. In the committed
   results p50 is 18-24 ns and p99 20-30 ns. This overhead is **included**
   in every number, not subtracted, so the true engine p50 is lower than
   reported.
5. **Warm up.** One full untimed pass over the stream, on its own books.
6. **Time.** N passes (5 by default), each on **fresh books** built from
   scratch, so every pass replays the whole day from an empty book.
7. **Report.** For each pass and each message type: p50, p99, p99.9, max and
   mean, plus wall-clock ns per message for the whole pass. The headline is the
   median of each statistic across the passes. Every pass is also printed, so
   run-to-run noise is visible.

The timer brackets each call with fenced TSC reads:

```
lfence; rdtsc; lfence      ... engine call ...      rdtscp; lfence
```

The fences keep the call's instructions from being reordered across the
timestamps.

## Throughput

`M msg/s` is 1000 / (wall-clock ns per message) for a full timed pass. It
includes the timer's own cost of about 20 ns per message, so the engine's
untimed throughput is higher. `BM_ReplayStream` in `bench/micro.cpp` replays
the same stream without per-message timers, through Google Benchmark.

## Noise on this machine

The machine is a 4-vCPU KVM guest on a shared host. Run-to-run spread is
roughly ±5-10% on p50 and p99, and more on p99.9 and max. The max is
dominated by interrupts and host scheduling, which pinning cannot remove.
Because of that:

* `scripts/bench_history.sh` builds every optimisation step first, then times
  all steps round-robin in several rounds, and reports the median across
  rounds. Steps are compared within one session, never against numbers from
  another day.
* Each step also gets a **deterministic** measurement: instructions and
  simulated cache misses per command from `valgrind --tool=callgrind
  --cache-sim=yes` over the first 2M commands. It does not move with machine
  load, so a change that does not move it, while the wall-clock time moves a
  few percent, is treated as noise (see the rejected experiment in
  `docs/optimisations.md`).

## What this machine cannot measure

* **No hardware performance counters.** The VM exposes none, so `perf` samples
  on the software `cpu-clock` event: there are no real cycle, cache-miss or
  branch-miss counts. Cache behaviour comes from callgrind's simulator, which
  models the cache, not the real chip. See "perf and callgrind disagree" in
  `docs/optimisations.md`.
* **No isolated cores, no control of frequency scaling or SMT.** On bare metal
  with `isolcpus`, `nohz_full` and a fixed frequency, the tails would be
  tighter. That was not available here.

## Profiling

`scripts/profile.sh <label>` builds with `-g -fno-omit-frame-pointer
-DLOB_PROFILE`. `LOB_PROFILE` marks the engine's internal functions
`noinline` so samples land on a named function. It then writes:

* `docs/profiles/<label>.svg`: a flame graph of `perf record -F 4999 -g` over
  10 untimed passes;
* `<label>_perf.txt`: self time by symbol, and by source line inside the
  engine;
* `<label>_cachesim.txt`: callgrind with cache simulation over the first 2M
  commands, collected only inside `replay::apply` (the engine call), with
  per-command totals.

The profiles include `replay::convert_all`, which is the one-off conversion
before timing. It is not engine time, and it shows up as 7-14% of samples.
