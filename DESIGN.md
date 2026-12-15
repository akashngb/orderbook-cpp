# orderbook-cpp: design

Status: Phase 0 design, written before any engine code. It is kept as written,
except for the notes marked **Implemented:**, which record where the build
differs from the plan. The results are in `README.md` and `docs/`.

## 1. Scope

A single-instrument limit order book and matching engine in C++17. It is
correct first and fast second: every optimisation is measured in nanoseconds
against the previous version.

In scope:

| Feature | Rule |
|---|---|
| Limit order | Matches against the opposite side while it crosses, then the remainder rests. |
| Market order | Matches at any price. Any unfilled remainder is cancelled, never rested. |
| IOC limit | Matches up to its limit price. The remainder is cancelled. |
| Price-time priority | Better price first. Within a price, earlier arrival first (FIFO). |
| Partial fills | Both aggressor and resting order can be partially filled. Trades print at the resting order's price. |
| Cancel | Removes the remaining quantity of a resting order. |
| Modify | Sets a new price and/or remaining quantity. A quantity *decrease* at the same price keeps queue position. A price change or a quantity increase loses priority and is treated as cancel + new order (which may match). New quantity 0 = cancel. |
| Self-trade prevention (STP) | Orders carry an `owner` id. If an aggressor would trade with a resting order of the same owner, the aggressor's STP mode decides: `CancelResting`, `CancelAggressor`, `CancelBoth`, or `None` (allow). |
| Iceberg | A limit order with `display_qty < qty`. Only the displayed peak is matchable at a time. When the peak is fully consumed it is refilled from the hidden reserve and the order moves to the back of its price level (new time priority). |

Out of scope: multiple instruments in one book object (use one book per
instrument), stop orders, auctions/crosses, persistence, networking and
risk checks beyond input validation.

## 2. Architecture

```
            ┌───────────────────────────────┐
 commands → │ OrderBook<Listener>           │ → events (Listener callbacks)
 add/cancel │  ├─ bids: price → Level (FIFO)│   on_accept / on_reject
 modify     │  ├─ asks: price → Level (FIFO)│   on_trade / on_cancel
            │  └─ index: OrderId → Order*   │   on_modify
            └───────────────────────────────┘
                     ▲                 ▲
     tests/ (gtest)  │                 │ replay/ (ITCH 5.0 → commands)
     ReferenceBook ──┘ differential    │ FeedBook (applies feed literally)
                       testing         │ cross-check every N messages
                                       │
                              bench/ (Google Benchmark + per-message timer)
```

* `include/lob/` is the header-only engine. `OrderBook` is a template on a
  `Listener` type, so event dispatch is a static, inlinable call with no
  virtual dispatch or heap-allocated event queue.
* `include/lob/reference_book.hpp` is a deliberately naive oracle. It keeps a
  flat vector of resting orders and finds the best match with a linear scan
  over (price, arrival sequence). It is O(n) per operation, shares no code
  with the engine, and is used only by tests and replay checks.
* `replay/` holds an ITCH 5.0 parser, a filter that extracts selected
  symbols into a compact binary event file, and the replay driver.
* `bench/` holds the latency harness. `scripts/` holds every command that
  produced a published number.

### 2.1 Interfaces (stable across all optimisation steps)

```cpp
namespace lob {
using OrderId = std::uint64_t;  using Price = std::int64_t;   // integer ticks
using Qty = std::uint32_t;      using OwnerId = std::uint32_t;
enum class Side : uint8_t { Buy, Sell };
enum class OrderType : uint8_t { Limit, Market, IOC };
enum class StpMode : uint8_t { None, CancelResting, CancelAggressor, CancelBoth };

struct NewOrder { OrderId id; Side side; OrderType type; Price price; Qty qty;
                  Qty display_qty /*0 = fully displayed*/; OwnerId owner; StpMode stp; };

template <class Listener> class OrderBook {
 public:
  explicit OrderBook(Listener&, BookConfig = {});
  void add(const NewOrder&);
  void cancel(OrderId);
  void modify(OrderId, Price new_price, Qty new_qty);
  // queries (used by tests, replay checks)
  std::optional<Price> best_bid() const, best_ask() const;
  Qty volume_at(Side, Price) const;      // displayed qty
  std::vector<LevelView> depth(Side, size_t levels) const;
  std::vector<OrderView> orders_at(Side, Price) const;  // FIFO order
  size_t order_count() const;
};
}
```

Listener callbacks: `on_accept(id)`, `on_reject(id, RejectReason)`,
`on_trade(aggressor_id, resting_id, price, qty)`,
`on_cancel(id, remaining_qty, CancelReason)`, `on_modify(id, price, qty)`.

Reject reasons: duplicate id, unknown id (cancel/modify), zero quantity,
invalid price (non-positive or not a multiple of the tick), display qty larger
than qty, iceberg on a market or IOC order.

## 3. Real-data replay

LOBSTER's free samples are no longer downloadable without a request/account,
so replay uses Nasdaq's public **TotalView-ITCH 5.0** sample day
(`emi.nasdaq.com/ITCH/`), which is free and needs no account. ITCH is L3: every
add (`A`/`F`), execution (`E`/`C`), partial cancel (`X`), delete (`D`) and
replace (`U`) message carries an order reference number.

Mapping feed messages to engine commands:

| ITCH | Engine command |
|---|---|
| `A`/`F` add | `add(Limit)`. The exchange never rests a crossing order, so an add that matches in our engine is a mismatch. |
| `E` executed | Synthetic **aggressive IOC** on the opposite side at the resting order's price for the executed size. The engine must fill exactly the order named in the message. This checks our FIFO against the exchange's. |
| `C` executed with price | Cross/auction fills, not FIFO. Applied as a quantity reduction (`modify` down), counted separately. |
| `X` partial cancel | `modify(id, same price, qty - cancelled)` (keeps priority). |
| `D` delete | `cancel(id)` |
| `U` replace | `cancel(old)` + `add(new id, new price, new qty)` |

**Implemented:** an execution check that fails is classified as explained
only when Nasdaq's receipt-order priority accounts for it
(`docs/replay-validation.md`).

Cross-checks, all reported as counts by the replay tool:

1. **FeedBook comparison:** a second, trivial book applies the feed
   literally (no matching). Every N messages and at the end, compare it with
   the engine per level (price, total qty, order ids in FIFO order) and report
   mismatches.
2. **Execution check:** for every `E`, the engine's fills must be exactly one
   trade against the named order for the named quantity.
3. **No-cross check:** best bid < best ask whenever both exist.

## 4. Test plan

* Unit tests (GoogleTest), at least one per rule in §1: price priority, FIFO,
  partial fills (aggressor and resting), market order sweep and remainder
  cancel, IOC, cancel, modify (all four priority cases), each STP mode,
  iceberg peak, refill and priority loss, and every reject reason.
* Randomized differential test: random command streams (adds of all types,
  cancels, modifies, icebergs, STP, several owners, prices clustered around a
  mid so crossing is common) run through engine and `ReferenceBook`. Event
  streams must be identical, and after every command these invariants are
  checked:
  * book never crossed;
  * quantity conservation, per order: original qty = filled + cancelled +
    resting, and total bought = total sold across all trades;
  * FIFO within a level (arrival sequence strictly increasing);
  * the order index and the levels agree; empty levels do not exist.
* Replay test on a small committed synthetic ITCH fixture (generated by a
  script), so CI exercises the parser without the 4.7 GB file.
* Sanitizers: a Debug + ASan + UBSan CI job runs the whole test suite.

## 5. Measurement plan

* **Workload:** the replayed ITCH event stream for a fixed set of liquid
  symbols from the 2019-01-30 sample day, one book per symbol, in feed order.
* **Per-message timer:** `rdtscp`-fenced TSC reads around each engine call,
  converted to ns with a TSC frequency calibrated against
  `std::chrono::steady_clock`. Timer overhead (an empty timed region) is
  measured and reported next to the results. It is not subtracted.
* **Reported:** p50, p99, p99.9 and max per message type (add, cancel,
  modify-down, replace, execute) plus all messages, and total throughput.
* **Protocol:** pin to one CPU (`sched_setaffinity`), one warm-up pass over
  the whole stream, then N measured passes (fresh book each pass), each
  reported separately so run-to-run noise is visible.
* **Google Benchmark:** micro-benchmarks (add-rest, add-match, cancel,
  modify) for steady-state throughput.
* **Profiling:** `perf record -g` (the VM exposes no hardware counters, so it
  samples on the software clock) and flame graphs. `valgrind --tool=cachegrind`
  gives deterministic instruction and cache-miss counts.
  **Implemented:** callgrind with `--cache-sim=yes` instead of cachegrind, so
  collection can be limited to the engine call (`replay::apply`).
* **Optimisation protocol:** one change per commit, each tagged
  `opt-N-<name>`. `scripts/bench_history.sh` rebuilds every tagged commit and
  reruns the same harness in one session, so before and after numbers come
  from the same machine state.
  **Implemented:** steps are marked by the commit subject prefix `opt-N:`,
  not by tags. Because of VM noise, `bench_history.sh` times all steps
  round-robin over several rounds and adds callgrind counts per step (see
  `docs/measurement.md`).
* The machine, compiler and flags are printed by the harness itself and
  copied into results.

## 6. Planned optimisations (each gated on a profile)

1. Baseline: `std::map<Price, std::list<Order>>` plus an
   `std::unordered_map<OrderId, iterator>` index.
2. Intrusive doubly-linked FIFO (orders carry prev/next and a level pointer).
3. Pool/arena allocation for orders (and levels): free list, no malloc in
   the hot path.
4. Array-indexed price levels with a bitmap for best-price search.
5. Anything else the profile shows (for example the order-id hash map).

**Implemented:** the opt-0 profile put the `std::unordered_map` id lookup at
41% of the time, so the flat id index became step 1, ahead of the intrusive
list (step 2), the pools (step 3) and the price array (step 4). The price array
became a fixed window with an overflow map, because the real feed contains
outlier prices. A locality-preserving id hash was tried after step 4 and
rejected (`docs/optimisations.md`).
