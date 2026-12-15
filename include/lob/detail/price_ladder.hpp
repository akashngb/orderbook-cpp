// Array-indexed price levels.
//
// HierBitset   3-level bitmap (64-way fan-out) with next/prev set-bit search.
// PriceLadder  dense window of Level* indexed by price offset, a HierBitset of
//              non-empty slots, a cached best level, and a sorted overflow map
//              for prices outside the window.
//
// The slot array is allocated and zero-filled (so every page is touched) when
// the ladder is constructed: page faults happen at start-up, not on the first
// order at a new price. With lazily-faulted calloc memory the first add into
// each new 4 KiB page took a ~1-2 us minor fault, which showed up as a 4x
// worse add p99.9 in the replay benchmark.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "lob/detail/pool.hpp"
#include "lob/types.hpp"

namespace lob::detail {

class HierBitset {
 public:
  static constexpr std::size_t npos = ~std::size_t(0);

  void reset(std::size_t nbits) {
    n_ = nbits;
    l0_.assign((nbits + 63) / 64, 0);
    l1_.assign((l0_.size() + 63) / 64, 0);
    l2_.assign((l1_.size() + 63) / 64, 0);
  }
  std::size_t size() const { return n_; }

  bool test(std::size_t i) const { return (l0_[i >> 6] >> (i & 63)) & 1u; }
  void set(std::size_t i) {
    l0_[i >> 6] |= bit(i);
    l1_[i >> 12] |= bit(i >> 6);
    l2_[i >> 18] |= bit(i >> 12);
  }
  void clear(std::size_t i) {
    l0_[i >> 6] &= ~bit(i);
    if (l0_[i >> 6] != 0) return;
    l1_[i >> 12] &= ~bit(i >> 6);
    if (l1_[i >> 12] != 0) return;
    l2_[i >> 18] &= ~bit(i >> 12);
  }

  // Smallest set index >= i, or npos.
  std::size_t next(std::size_t i) const {
    if (i >= n_) return npos;
    const std::size_t w0 = i >> 6;
    if (const std::uint64_t m = l0_[w0] & (~0ull << (i & 63))) return (w0 << 6) + ctz(m);
    const std::size_t j = w0 + 1;  // first l0 word still to search
    const std::size_t w1 = j >> 6;
    if (w1 >= l1_.size()) return npos;
    if (const std::uint64_t m = l1_[w1] & (~0ull << (j & 63))) return down0((w1 << 6) + ctz(m));
    const std::size_t k = w1 + 1;  // first l1 word still to search
    std::size_t w2 = k >> 6;
    if (w2 >= l2_.size()) return npos;
    for (std::uint64_t m = l2_[w2] & (~0ull << (k & 63));; m = l2_[w2]) {
      if (m) return down0(down1((w2 << 6) + ctz(m)));
      if (++w2 >= l2_.size()) return npos;
    }
  }

  // Largest set index <= i, or npos.
  std::size_t prev(std::size_t i) const {
    if (n_ == 0) return npos;
    if (i >= n_) i = n_ - 1;
    const std::size_t w0 = i >> 6;
    if (const std::uint64_t m = l0_[w0] & upto(i & 63)) return (w0 << 6) + msb(m);
    if (w0 == 0) return npos;
    const std::size_t j = w0 - 1;
    const std::size_t w1 = j >> 6;
    if (const std::uint64_t m = l1_[w1] & upto(j & 63)) return up0((w1 << 6) + msb(m));
    if (w1 == 0) return npos;
    const std::size_t k = w1 - 1;
    std::size_t w2 = k >> 6;
    for (std::uint64_t m = l2_[w2] & upto(k & 63);; m = l2_[w2]) {
      if (m) return up0(up1((w2 << 6) + msb(m)));
      if (w2-- == 0) return npos;
    }
  }

 private:
  static std::uint64_t bit(std::size_t i) { return 1ull << (i & 63); }
  static std::uint64_t upto(std::size_t b) { return ~0ull >> (63 - b); }  // bits 0..b
  static std::size_t ctz(std::uint64_t m) { return static_cast<std::size_t>(__builtin_ctzll(m)); }
  static std::size_t msb(std::uint64_t m) {
    return 63 - static_cast<std::size_t>(__builtin_clzll(m));
  }
  // Given a non-empty l1 word index / l0 word index, descend to the lowest bit.
  std::size_t down1(std::size_t w1) const { return (w1 << 6) + ctz(l1_[w1]); }
  std::size_t down0(std::size_t w0) const { return (w0 << 6) + ctz(l0_[w0]); }
  std::size_t up1(std::size_t w1) const { return (w1 << 6) + msb(l1_[w1]); }
  std::size_t up0(std::size_t w0) const { return (w0 << 6) + msb(l0_[w0]); }

  std::size_t n_ = 0;
  std::vector<std::uint64_t> l0_, l1_, l2_;
};

// Levels of one side of the book. Level must be default-constructible and
// have a `price` member. kBid: best = highest price, otherwise lowest.
//
// Prices inside a fixed window of `window` ticks live in a dense array of
// Level* (O(1) lookup, bitset scan for the next level). The window is centred
// on the first price seen, and re-centred whenever the side becomes empty.
// Prices outside it (fat-finger and placeholder prices: the ITCH sample has
// bids at $0.0001 and asks at $199,999.99) go to a sorted overflow map, so
// memory stays bounded whatever arrives. Level objects come from a pool and
// never move, so pointers to them stay valid until remove().
template <class Level, bool kBid>
class PriceLadder {
 public:
  static constexpr std::size_t kDefaultWindow = std::size_t(1) << 20;

  explicit PriceLadder(Price tick, std::size_t window = kDefaultWindow)
      : tick_(tick), slots_(window, nullptr), size_(window) {
    bits_.reset(size_);
  }
  PriceLadder(const PriceLadder&) = delete;
  PriceLadder& operator=(const PriceLadder&) = delete;

  bool empty() const { return best_ == nullptr; }
  Level* best() const { return best_; }

  Level* find(Price p) const {
    const std::int64_t t = ticks(p) - lo_;
    if (t >= 0 && std::size_t(t) < size_) return slots_[t];
    auto it = overflow_.find(p);
    return it == overflow_.end() ? nullptr : it->second;
  }

  Level* get_or_create(Price p) {
    if (empty()) recentre(p);
    const std::int64_t t = ticks(p) - lo_;
    Level* l;
    if (t >= 0 && std::size_t(t) < size_) {
      const std::size_t i = std::size_t(t);
      if (slots_[i]) return slots_[i];
      l = pool_.create();
      slots_[i] = l;
      bits_.set(i);
    } else {
      auto res = overflow_.emplace(p, nullptr);
      if (!res.second) return res.first->second;
      l = pool_.create();
      res.first->second = l;
    }
    l->price = p;
    if (!best_ || better(p, best_->price)) best_ = l;
    return l;
  }

  void remove(Level* l) {
    const Price p = l->price;
    const std::int64_t t = ticks(p) - lo_;
    const bool in_window = t >= 0 && std::size_t(t) < size_;
    if (in_window) {
      slots_[t] = nullptr;
      bits_.clear(std::size_t(t));
    } else {
      overflow_.erase(p);
    }
    const bool was_best = l == best_;
    pool_.destroy(l);
    if (!was_best) return;
    if (in_window) {
      // Nothing outside the window is better than a window best, so the next
      // best is the next window level, or else the best overflow level.
      const std::size_t j = step(std::size_t(t));
      best_ = j != HierBitset::npos ? slots_[j] : overflow_best();
    } else {
      best_ = recompute_best();
    }
  }

  // Calls f(level) from the best price outward, for at most n levels.
  template <class F>
  void for_each(std::size_t n, F&& f) const {
    if (empty()) return;
    auto visit_overflow = [&](bool better_side) {
      if (kBid) {
        for (auto it = overflow_.rbegin(); it != overflow_.rend() && n > 0; ++it)
          if (is_better_side(it->first) == better_side) f(*it->second), --n;
      } else {
        for (auto it = overflow_.begin(); it != overflow_.end() && n > 0; ++it)
          if (is_better_side(it->first) == better_side) f(*it->second), --n;
      }
    };
    visit_overflow(true);
    for (std::size_t i = window_best(); i != HierBitset::npos && n > 0; i = step(i), --n)
      f(*slots_[i]);
    visit_overflow(false);
  }

  std::size_t overflow_levels() const { return overflow_.size(); }

 private:
  std::int64_t ticks(Price p) const { return tick_ == 1 ? p : p / tick_; }
  static bool better(Price a, Price b) { return kBid ? a > b : a < b; }

  // Is an overflow price beyond the better edge of the window?
  bool is_better_side(Price p) const { return kBid ? ticks(p) - lo_ >= 0 : ticks(p) - lo_ < 0; }

  // Next index away from the best (lower for bids, higher for asks).
  std::size_t step(std::size_t i) const {
    if (kBid) return i == 0 ? HierBitset::npos : bits_.prev(i - 1);
    return bits_.next(i + 1);
  }
  std::size_t window_best() const { return kBid ? bits_.prev(size_ - 1) : bits_.next(0); }

  // Best overflow level (only called when it is the best of the whole side).
  Level* overflow_best() const {
    if (overflow_.empty()) return nullptr;
    return kBid ? overflow_.rbegin()->second : overflow_.begin()->second;
  }

  Level* recompute_best() const {
    if (Level* o = overflow_best(); o && is_better_side(o->price)) return o;
    const std::size_t i = window_best();
    if (i != HierBitset::npos) return slots_[i];
    return overflow_best();
  }

  // Called only when the side is empty: every slot is null, every bit clear.
  void recentre(Price p) { lo_ = ticks(p) - std::int64_t(size_ / 2); }

  Price tick_;
  std::vector<Level*> slots_;
  std::size_t size_;
  std::int64_t lo_ = 0;  // tick index of slot 0
  Level* best_ = nullptr;
  HierBitset bits_;
  std::map<Price, Level*> overflow_;
  ObjectPool<Level> pool_;
};

}  // namespace lob::detail
