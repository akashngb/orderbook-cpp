// HierBitset and PriceLadder against std::set / std::map oracles.
#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <vector>

#include "lob/detail/price_ladder.hpp"

namespace {

using lob::Price;
using lob::detail::HierBitset;
using lob::detail::PriceLadder;

std::size_t oracle_next(const std::set<std::size_t>& s, std::size_t i) {
  auto it = s.lower_bound(i);
  return it == s.end() ? HierBitset::npos : *it;
}
std::size_t oracle_prev(const std::set<std::size_t>& s, std::size_t i) {
  auto it = s.upper_bound(i);
  return it == s.begin() ? HierBitset::npos : *std::prev(it);
}

TEST(HierBitset, EmptyAndEdges) {
  HierBitset b;
  b.reset(1);
  EXPECT_EQ(b.next(0), HierBitset::npos);
  EXPECT_EQ(b.prev(0), HierBitset::npos);
  b.set(0);
  EXPECT_EQ(b.next(0), 0u);
  EXPECT_EQ(b.prev(0), 0u);
  EXPECT_EQ(b.next(1), HierBitset::npos);
}

class HierBitsetRandom : public ::testing::TestWithParam<std::size_t> {};

TEST_P(HierBitsetRandom, MatchesSet) {
  const std::size_t n = GetParam();
  std::mt19937_64 rng(n);
  HierBitset b;
  b.reset(n);
  std::set<std::size_t> s;
  // Sparse and dense phases: few set bits make next/prev cross all levels.
  for (int phase = 0; phase < 4; ++phase) {
    const unsigned set_pct = phase % 2 == 0 ? 2 : 60;
    for (int step = 0; step < 20000; ++step) {
      const std::size_t i = rng() % n;
      if (rng() % 100 < set_pct) {
        b.set(i);
        s.insert(i);
      } else {
        b.clear(i);
        s.erase(i);
      }
      const std::size_t q = rng() % (n + 2);
      ASSERT_EQ(b.next(q), oracle_next(s, q)) << "n=" << n << " q=" << q;
      ASSERT_EQ(b.prev(q), oracle_prev(s, q >= n ? n - 1 : q)) << "n=" << n << " q=" << q;
      ASSERT_EQ(b.test(i), s.count(i) == 1);
    }
  }
}

// Sizes straddle each level boundary (64, 4096, 262144 bits).
INSTANTIATE_TEST_SUITE_P(Sizes, HierBitsetRandom,
                         ::testing::Values(1, 63, 64, 65, 4095, 4096, 4097, 300000));

struct L {
  Price price = 0;
  int tag = 0;
};

template <bool kBid>
void run_ladder(std::uint64_t seed, std::size_t window, Price tick, Price span) {
  std::mt19937_64 rng(seed);
  PriceLadder<L, kBid> ladder(tick, window);
  std::map<Price, L*> oracle;  // price -> level pointer handed out
  auto best_oracle = [&]() -> L* {
    if (oracle.empty()) return nullptr;
    return kBid ? oracle.rbegin()->second : oracle.begin()->second;
  };
  auto random_price = [&]() -> Price {
    // Mostly near a drifting centre, sometimes far outliers on either side.
    const auto r = rng() % 100;
    if (r < 3) return tick * Price(1 + rng() % 5);
    if (r < 6) return tick * Price(1000000 + rng() % 5);
    return tick * Price(5000 + Price(rng() % std::uint64_t(span)));
  };
  for (int step = 0; step < 30000; ++step) {
    if (oracle.empty() || rng() % 100 < 55) {
      const Price p = random_price();
      L* l = ladder.get_or_create(p);
      ASSERT_EQ(l->price, p);
      auto it = oracle.find(p);
      if (it != oracle.end()) {
        ASSERT_EQ(l, it->second) << "existing level must be returned";
      } else {
        oracle.emplace(p, l);
      }
    } else {
      // Remove a random existing level; often the best one.
      auto it = oracle.begin();
      if (rng() % 3 == 0) {
        it = kBid ? std::prev(oracle.end()) : oracle.begin();
      } else {
        std::advance(it, rng() % oracle.size());
      }
      ladder.remove(it->second);
      oracle.erase(it);
    }
    ASSERT_EQ(ladder.empty(), oracle.empty());
    ASSERT_EQ(ladder.best(), best_oracle()) << "step " << step;
    const Price q = random_price();
    auto it = oracle.find(q);
    ASSERT_EQ(ladder.find(q), it == oracle.end() ? nullptr : it->second);
    if (step % 97 == 0) {
      std::vector<Price> got;
      ladder.for_each(oracle.size() + 3, [&](const L& l) { got.push_back(l.price); });
      std::vector<Price> want;
      if (kBid) {
        for (auto r = oracle.rbegin(); r != oracle.rend(); ++r) want.push_back(r->first);
      } else {
        for (auto& kv : oracle) want.push_back(kv.first);
      }
      ASSERT_EQ(got, want) << "step " << step;
      std::vector<Price> top;
      ladder.for_each(3, [&](const L& l) { top.push_back(l.price); });
      want.resize(std::min<std::size_t>(3, want.size()));
      ASSERT_EQ(top, want);
    }
  }
}

class LadderRandom : public ::testing::TestWithParam<int> {};

TEST_P(LadderRandom, BidsMatchMap) {
  const int s = GetParam();
  run_ladder<true>(std::uint64_t(s), 64u << (s % 4), 1, 50 + 100 * (s % 5));
}
TEST_P(LadderRandom, AsksMatchMap) {
  const int s = GetParam();
  run_ladder<false>(std::uint64_t(s) + 1000, 64u << (s % 4), 1, 50 + 100 * (s % 5));
}
TEST_P(LadderRandom, TickFive) {
  const int s = GetParam();
  run_ladder<true>(std::uint64_t(s) + 2000, 128, 5, 300);
  run_ladder<false>(std::uint64_t(s) + 3000, 128, 5, 300);
}
INSTANTIATE_TEST_SUITE_P(Seeds, LadderRandom, ::testing::Range(1, 13));

TEST(PriceLadder, OutliersGoToOverflowAndRecentre) {
  PriceLadder<L, true> bids(1, 16);
  L* a = bids.get_or_create(1000);  // centres the window on 1000
  L* far_low = bids.get_or_create(1);
  L* far_high = bids.get_or_create(5000);
  EXPECT_EQ(bids.overflow_levels(), 2u);
  EXPECT_EQ(bids.best(), far_high);
  bids.remove(far_high);
  EXPECT_EQ(bids.best(), a);
  bids.remove(a);
  EXPECT_EQ(bids.best(), far_low);
  bids.remove(far_low);
  EXPECT_TRUE(bids.empty());
  // Empty again: the window re-centres on the next price.
  bids.get_or_create(9000);
  EXPECT_EQ(bids.overflow_levels(), 0u);
}

}  // namespace
