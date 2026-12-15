// Google Benchmark micro-benchmarks on a pre-populated book (steady state).
// The replayed-data benchmark runs when LOB_REPLAY_FILE points at a record file.
#include <benchmark/benchmark.h>

#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

#include "lob/listener.hpp"
#include "lob/order_book.hpp"
#include "replay.hpp"

namespace {

using Book = lob::OrderBook<lob::CountingListener>;
constexpr lob::Price kMid = 100000;
constexpr int kLevels = 50, kPerLevel = 20;

lob::NewOrder limit(lob::OrderId id, lob::Side s, lob::Price p, lob::Qty q) {
  return {id, s, lob::OrderType::Limit, p, q, 0, 0, lob::StpMode::None};
}

// 50 levels per side, 20 orders per level.
void populate(Book& b, lob::OrderId& next_id, lob::Qty qty = 100) {
  for (int l = 1; l <= kLevels; ++l)
    for (int k = 0; k < kPerLevel; ++k) {
      b.add(limit(next_id++, lob::Side::Buy, kMid - l, qty));
      b.add(limit(next_id++, lob::Side::Sell, kMid + l, qty));
    }
}

std::vector<int> random_levels(std::size_t n) {
  std::mt19937 rng(42);
  std::uniform_int_distribution<int> d(1, kLevels);
  std::vector<int> v(n);
  for (auto& x : v) x = d(rng);
  return v;
}

void BM_AddThenCancel(benchmark::State& state) {
  lob::CountingListener l;
  Book book(l);
  lob::OrderId id = 1;
  populate(book, id);
  const auto lv = random_levels(4096);
  std::size_t i = 0;
  for (auto _ : state) {
    const lob::OrderId oid = id++;
    book.add(limit(oid, lob::Side::Buy, kMid - lv[i++ & 4095], 100));
    book.cancel(oid);
  }
  state.SetItemsProcessed(2 * state.iterations());
  benchmark::DoNotOptimize(l.accepts);
}
BENCHMARK(BM_AddThenCancel);

// Rest an ask at the best price, then an IOC buy that fills the head order.
void BM_AddThenMatch(benchmark::State& state) {
  lob::CountingListener l;
  Book book(l);
  lob::OrderId id = 1;
  populate(book, id);
  for (auto _ : state) {
    book.add(limit(id++, lob::Side::Sell, kMid + 1, 100));
    book.add({id++, lob::Side::Buy, lob::OrderType::IOC, kMid + 1, 100, 0, 0, lob::StpMode::None});
  }
  state.SetItemsProcessed(2 * state.iterations());
  benchmark::DoNotOptimize(l.trades);
}
BENCHMARK(BM_AddThenMatch);

// Size-down modify (keeps priority) cycling over resting orders.
void BM_ModifyDown(benchmark::State& state) {
  lob::CountingListener l;
  Book book(l);
  lob::OrderId id = 1;
  populate(book, id, 1'000'000'000);
  const lob::OrderId n = id - 1;
  std::vector<lob::Qty> qty(n + 1, 1'000'000'000);
  lob::OrderId k = 1;
  for (auto _ : state) {
    const lob::Price px = (k & 1) ? kMid - lob::Price((k - 1) / 2 / kPerLevel + 1)
                                  : kMid + lob::Price((k - 2) / 2 / kPerLevel + 1);
    book.modify(k, px, --qty[k]);
    k = k == n ? 1 : k + 1;
  }
  state.SetItemsProcessed(state.iterations());
  benchmark::DoNotOptimize(l.modifies);
}
BENCHMARK(BM_ModifyDown);

// Whole replayed ITCH command stream through fresh books.
void BM_ReplayStream(benchmark::State& state) {
  const char* path = std::getenv("LOB_REPLAY_FILE");
  if (!path) {
    state.SkipWithError("set LOB_REPLAY_FILE to a record file");
    return;
  }
  static const auto file = replay::read_records(path);
  static const auto cmds = replay::convert_all(file);
  for (auto _ : state) {
    lob::CountingListener l;
    std::vector<std::unique_ptr<Book>> books;
    for (std::size_t b = 0; b < file.symbols.size(); ++b)
      books.push_back(std::make_unique<Book>(l));
    for (const auto& c : cmds) replay::apply(*books[c.book], c);
    benchmark::DoNotOptimize(l.trades);
  }
  state.SetItemsProcessed(std::int64_t(state.iterations()) * std::int64_t(cmds.size()));
}
BENCHMARK(BM_ReplayStream)->Unit(benchmark::kMillisecond)->Iterations(3);

}  // namespace

BENCHMARK_MAIN();
