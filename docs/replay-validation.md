# Replay validation against real Nasdaq data

The engine is checked against a full trading day of Nasdaq TotalView-ITCH 5.0
data, not only against tests that I wrote. This page says what is checked, how,
and what came out, including the one place where the engine and the exchange
disagree on purpose.

## Data

* Nasdaq's public ITCH sample for **2019-01-30** (`01302019.NASDAQ_ITCH50.gz`,
  4.76 GB, 368 million messages), downloaded by `scripts/fetch_itch.sh`, which
  pins the SHA-256. No account is needed. LOBSTER's free samples, the first
  choice in the brief, now sit behind a request form, so they were not used.
* `scripts/extract_itch.sh` keeps six liquid symbols: SPY, QQQ, AAPL, MSFT, AMD
  and NVDA. That leaves 12,977,158 messages, of which 12,977,146 become engine
  commands (the other 12 are cross-trade markers).

## How feed messages become engine commands

ITCH is a level-3 feed: it reports every order the exchange accepted and what
happened to it. It does not report incoming aggressive orders, only the
executions they caused. The converter (`replay/replay.hpp`) therefore turns
each message into the engine command that should reproduce the same book:

| ITCH message | Engine command | What it checks |
|---|---|---|
| `A`/`F` add | `add(Limit)` | The exchange never rests a crossing order, so an add that trades in our engine is a mismatch. |
| `E` executed | Aggressive IOC on the other side, at the resting order's price, for the executed size | The engine must fill **exactly the order the exchange filled**, which tests queue priority. |
| `C` executed with price | Size reduction | Auction or cross fills, which do not follow the continuous-book queue. |
| `X` partial cancel | `modify(id, same price, smaller qty)` | Keeps priority. |
| `D` delete | `cancel(id)` | |
| `U` replace | `cancel(old)` + `add(new id, new price, new qty)` | |

## Checks (`replay/check.hpp`, run by `scripts/replay_check.sh`)

1. **Event check, every command.** The engine's events (accept, trades,
   cancels) must be exactly what the message implies. An `E` must produce one
   trade against the named order for the named size, and an add must not trade.
2. **Full-book comparison.** A second, trivial book (`FeedBook`) applies the
   feed literally, with no matching logic. Every 1,000 commands, and at the
   end, every level of every touched book is compared with the engine's: the
   price, the displayed quantity, and the order ids in FIFO order.
3. **No-cross check.** After every command, best bid < best ask.
4. **Recovery.** After a mismatch the engine book is rebuilt from the feed book,
   so one disagreement cannot cascade into thousands.

## Result (`results/replay_check.txt`)

| | |
|---|---:|
| commands replayed | 12,977,146 |
| full-book comparisons | 12,976, **0 mismatches** |
| crossed books | 0 |
| unknown order references | 0 |
| add / cancel / reduce / replace event mismatches | 0 / 0 / 0 / 0 |
| executions | 507,633 |
| executions where the engine filled a different order than Nasdaq | 2,505 (0.49%) |
| of those, explained by receipt-order priority (below) | 2,505 |
| **unexplained mismatches** | **0** |

`replay_check` exits non-zero if any mismatch is unexplained. A test
(`tests/test_replay.cpp`) feeds it a fixture with a deliberately wrong queue
order and checks that it reports one unexplained mismatch, so the
classification cannot silently pass everything.

## The finding: Nasdaq's queue follows order reference numbers, not message order

The 2,505 execution mismatches all have the same shape. Two orders rest at the
same price. The one whose add message arrived **later** in the feed is executed
first, and that order always has the **lower order reference number**.

Nasdaq assigns reference numbers when it receives an order. The add messages
for different orders can then be published in a slightly different order from
the one in which the orders were received, and the matching queue follows
receipt. `scripts/receipt_priority.py` checks this directly. It rebuilds every
level twice, once by message order and once sorted by reference number, and
asks for each `E` whether the executed order was at the head of the queue
(`results/receipt_priority.txt`):

```
input: data/itch_01302019_6sym.bin (12,977,158 records; symbols: SPY QQQ AAPL MSFT AMD NVDA)
executions: 507,633
executed order at head, arrival order: 505,128
executed order at head, reference order: 507,633
adds and replaces: 6,865,890
adds whose reference number is below one already seen for the symbol: 91,081
```

So, with queues ordered by reference number, the executed order is at the head
for every execution of the day. With queues in message order it is at the head
for all but 2,505 executions, the same 2,505 that `replay_check` reports. And
91,081 adds and replaces arrive with a reference number lower than one already published
for the same symbol, which is how the two orders come to differ.

The engine keeps **arrival order** as its time priority. That is the rule for
an engine that receives orders itself, which is what this project builds. The
checker classifies an execution mismatch as explained only if both hold:

* the order Nasdaq executed had the lowest reference number at its level;
* that level was the best price at the moment of the execution.

Anything else counts as a real bug.

## Limits of this validation

* It validates the continuous-trading rules the feed exercises: price-time
  priority, partial fills, cancels, size-down modifies and replaces. The feed
  has no market orders, self-trade prevention or icebergs from the engine's
  point of view (Nasdaq reserve orders show only their displayed part). Those
  rules are covered by unit tests and by randomized differential tests against
  `ReferenceBook` (see `DESIGN.md` §4).
* Auction (`C`) fills are applied as size reductions, not re-matched.
* It is one day and six symbols. The data and the scripts are parameterised by
  date (`DATE=...`), but no other day was run.
