// FlatIndex against std::unordered_map under random insert/erase/find,
// including clustered keys that force long, wrapping probe runs.
#include <gtest/gtest.h>

#include <random>
#include <unordered_map>

#include "lob/detail/flat_index.hpp"

namespace {

using lob::OrderId;
using lob::detail::FlatIndex;

TEST(FlatIndex, BasicOperations) {
  FlatIndex<int> m(4);
  EXPECT_TRUE(m.insert(1, 10));
  EXPECT_FALSE(m.insert(1, 11));
  EXPECT_EQ(*m.find(1), 10);
  EXPECT_EQ(m.find(2), nullptr);
  EXPECT_TRUE(m.erase(1));
  EXPECT_FALSE(m.erase(1));
  EXPECT_EQ(m.size(), 0u);
}

TEST(FlatIndex, MaxKeyIsAValidKey) {
  FlatIndex<int> m;
  const OrderId k = ~OrderId(0);
  EXPECT_EQ(m.find(k), nullptr);
  EXPECT_TRUE(m.insert(k, 7));
  EXPECT_FALSE(m.insert(k, 8));
  EXPECT_EQ(*m.find(k), 7);
  EXPECT_EQ(m.size(), 1u);
  EXPECT_TRUE(m.erase(k));
  EXPECT_EQ(m.find(k), nullptr);
}

void random_test(std::uint32_t seed, OrderId key_space, int ops) {
  std::mt19937_64 rng(seed);
  FlatIndex<std::uint64_t> m(16);
  std::unordered_map<OrderId, std::uint64_t> ref;
  for (int i = 0; i < ops; ++i) {
    OrderId k = rng() % key_space;
    if (rng() % 50 == 0) k = ~OrderId(0) - (rng() % 2);
    const int op = int(rng() % 3);
    if (op == 0) {
      const bool a = m.insert(k, k * 3);
      const bool b = ref.emplace(k, k * 3).second;
      ASSERT_EQ(a, b) << "insert " << k;
    } else if (op == 1) {
      ASSERT_EQ(m.erase(k), ref.erase(k) == 1) << "erase " << k;
    } else {
      auto* v = m.find(k);
      auto it = ref.find(k);
      ASSERT_EQ(v != nullptr, it != ref.end()) << "find " << k;
      if (v) {
        ASSERT_EQ(*v, it->second);
      }
    }
    ASSERT_EQ(m.size(), ref.size());
  }
  for (auto& [k, v] : ref) ASSERT_EQ(*m.find(k), v);
}

TEST(FlatIndex, RandomSmallKeySpace) {
  for (std::uint32_t s = 0; s < 20; ++s) random_test(s, 64, 20000);
}
TEST(FlatIndex, RandomLargeKeySpace) {
  for (std::uint32_t s = 0; s < 5; ++s) random_test(s, 1u << 20, 200000);
}
TEST(FlatIndex, SequentialKeysLikeExchangeIds) {
  FlatIndex<OrderId> m;
  for (OrderId k = 1; k <= 100000; ++k) ASSERT_TRUE(m.insert(k, k));
  for (OrderId k = 1; k <= 100000; k += 2) ASSERT_TRUE(m.erase(k));
  for (OrderId k = 1; k <= 100000; ++k) ASSERT_EQ(m.find(k) != nullptr, k % 2 == 0);
}

}  // namespace
