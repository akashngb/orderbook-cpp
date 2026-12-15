// Open-addressing hash map from OrderId to a small value.
//
// Linear probing over a power-of-two table of {key, value} slots (one
// contiguous array, no per-entry allocation), Fibonacci hashing, maximum load
// factor 1/2, and backward-shift deletion so no tombstones accumulate.
// The key kEmpty marks free slots; an entry whose key equals kEmpty is stored
// out of line so every OrderId remains valid.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "lob/types.hpp"

namespace lob::detail {

template <class V>
class FlatIndex {
 public:
  explicit FlatIndex(std::size_t initial_capacity = 1024) {
    allocate(pow2_at_least(initial_capacity));
  }

  V* find(OrderId key) {
    if (key == kEmpty) return has_empty_key_ ? &empty_key_value_ : nullptr;
    for (std::size_t i = home(key);; i = (i + 1) & mask_) {
      Slot& s = slots_[i];
      if (s.key == key) return &s.value;
      if (s.key == kEmpty) return nullptr;
    }
  }
  const V* find(OrderId key) const { return const_cast<FlatIndex*>(this)->find(key); }
  bool contains(OrderId key) const { return find(key) != nullptr; }

  // Inserts key -> value. Returns false (and changes nothing) if key exists.
  bool insert(OrderId key, V value) {
    if (key == kEmpty) {
      if (has_empty_key_) return false;
      has_empty_key_ = true;
      empty_key_value_ = std::move(value);
      ++size_;
      return true;
    }
    if (2 * (size_ + 1) > capacity_) grow();
    for (std::size_t i = home(key);; i = (i + 1) & mask_) {
      Slot& s = slots_[i];
      if (s.key == key) return false;
      if (s.key == kEmpty) {
        s.key = key;
        s.value = std::move(value);
        ++size_;
        return true;
      }
    }
  }

  bool erase(OrderId key) {
    if (key == kEmpty) {
      if (!has_empty_key_) return false;
      has_empty_key_ = false;
      --size_;
      return true;
    }
    std::size_t i = home(key);
    for (;; i = (i + 1) & mask_) {
      if (slots_[i].key == key) break;
      if (slots_[i].key == kEmpty) return false;
    }
    // Backward-shift: pull later entries of the probe run into the hole.
    std::size_t hole = i;
    for (std::size_t j = (hole + 1) & mask_; slots_[j].key != kEmpty; j = (j + 1) & mask_) {
      const std::size_t h = home(slots_[j].key);
      // Move j into the hole unless its home lies cyclically in (hole, j].
      const bool home_after_hole = hole <= j ? (hole < h && h <= j) : (hole < h || h <= j);
      if (!home_after_hole) {
        slots_[hole] = std::move(slots_[j]);
        hole = j;
      }
    }
    slots_[hole].key = kEmpty;
    --size_;
    return true;
  }

  std::size_t size() const { return size_; }

 private:
  static constexpr OrderId kEmpty = ~OrderId(0);
  struct Slot {
    OrderId key;
    V value;
  };

  static std::size_t pow2_at_least(std::size_t n) {
    std::size_t c = 16;
    while (c < n) c <<= 1;
    return c;
  }
  std::size_t home(OrderId key) const {
    return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift_);
  }
  void allocate(std::size_t cap) {
    capacity_ = cap;
    mask_ = cap - 1;
    shift_ = 64;
    for (std::size_t c = cap; c > 1; c >>= 1) --shift_;
    slots_ = std::make_unique<Slot[]>(cap);
    for (std::size_t i = 0; i < cap; ++i) slots_[i].key = kEmpty;
  }
  void grow() {
    std::unique_ptr<Slot[]> old = std::move(slots_);
    const std::size_t old_cap = capacity_;
    allocate(old_cap * 2);
    for (std::size_t i = 0; i < old_cap; ++i) {
      if (old[i].key == kEmpty) continue;
      std::size_t j = home(old[i].key);
      while (slots_[j].key != kEmpty) j = (j + 1) & mask_;
      slots_[j] = std::move(old[i]);
    }
  }

  std::unique_ptr<Slot[]> slots_;
  std::size_t capacity_ = 0, mask_ = 0, size_ = 0;
  unsigned shift_ = 64;
  bool has_empty_key_ = false;
  V empty_key_value_{};
};

}  // namespace lob::detail
