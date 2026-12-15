#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <set>

#include "lob/detail/pool.hpp"

namespace {

using lob::detail::BlockPool;
using lob::detail::ObjectPool;
using lob::detail::PoolAllocator;

TEST(Pool, ReusesMostRecentlyReleasedBlockFirst) {
  BlockPool p(4);
  void* a = p.allocate(24);
  void* b = p.allocate(24);
  EXPECT_NE(a, b);
  p.release(a);
  EXPECT_EQ(p.allocate(24), a);
}

TEST(Pool, GrowsAcrossChunksWithDistinctAlignedBlocks) {
  BlockPool p(2);
  std::set<void*> seen;
  for (int i = 0; i < 1000; ++i) {
    void* q = p.allocate(40);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(q) % alignof(std::max_align_t), 0u);
    EXPECT_TRUE(seen.insert(q).second);
  }
}

TEST(Pool, ObjectPoolConstructsAndDestroys) {
  struct P {
    int a;
    long b;
  };
  ObjectPool<P> pool;
  P* x = pool.create(1, 2L);
  EXPECT_EQ(x->a, 1);
  EXPECT_EQ(x->b, 2);
  pool.destroy(x);
  EXPECT_EQ(pool.create(3, 4L), x);
}

TEST(Pool, StdMapWithPoolAllocator) {
  BlockPool nodes;
  using Alloc = PoolAllocator<std::pair<const int, int>>;
  std::map<int, int, std::less<int>, Alloc> m(std::less<int>{}, Alloc(&nodes));
  for (int i = 0; i < 5000; ++i) m[i * 7 % 5003] = i;
  for (int i = 0; i < 5000; i += 2) m.erase(i * 7 % 5003);
  EXPECT_EQ(m.size(), 2500u);
  for (int i = 1; i < 5000; i += 2) EXPECT_EQ(m.at(i * 7 % 5003), i);
}

}  // namespace
