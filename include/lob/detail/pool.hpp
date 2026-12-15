// Fixed-size block pools: allocation pops a free list, release pushes onto it.
//
// Memory comes from chunks that double in size and are only returned when the
// pool is destroyed. The free list is LIFO, so the most recently released
// (still cache-hot) block is reused first.
#pragma once

#include <cassert>
#include <cstddef>
#include <memory>
#include <new>
#include <utility>
#include <vector>

namespace lob::detail {

class BlockPool {
 public:
  explicit BlockPool(std::size_t first_chunk_blocks = 1024) : next_chunk_(first_chunk_blocks) {}
  BlockPool(const BlockPool&) = delete;
  BlockPool& operator=(const BlockPool&) = delete;

  // The first allocation fixes the block size; every later one must match.
  void* allocate(std::size_t bytes) {
    if (block_size_ == 0) block_size_ = round_up(bytes);
    assert(round_up(bytes) == block_size_);
    if (!free_) grow();
    Node* n = free_;
    free_ = n->next;
    return n;
  }
  void release(void* p) noexcept {
    Node* n = static_cast<Node*>(p);
    n->next = free_;
    free_ = n;
  }

 private:
  struct Node {
    Node* next;
  };
  static constexpr std::size_t kAlign = alignof(std::max_align_t);
  static std::size_t round_up(std::size_t b) {
    b = b < sizeof(Node) ? sizeof(Node) : b;
    return (b + kAlign - 1) / kAlign * kAlign;
  }
  void grow() {
    const std::size_t n = next_chunk_;
    next_chunk_ *= 2;
    chunks_.emplace_back(new (std::align_val_t(kAlign)) unsigned char[n * block_size_]);
    unsigned char* base = chunks_.back().get();
    // Link in address order so the first allocations are contiguous.
    for (std::size_t i = n; i-- > 0;) release(base + i * block_size_);
  }
  struct AlignedDelete {
    void operator()(unsigned char* p) const noexcept {
      ::operator delete[](p, std::align_val_t(kAlign));
    }
  };

  Node* free_ = nullptr;
  std::size_t block_size_ = 0;
  std::size_t next_chunk_;
  std::vector<std::unique_ptr<unsigned char[], AlignedDelete>> chunks_;
};

// Typed wrapper for objects allocated one at a time.
template <class T>
class ObjectPool {
 public:
  template <class... Args>
  T* create(Args&&... args) {
    return new (pool_.allocate(sizeof(T))) T{std::forward<Args>(args)...};
  }
  void destroy(T* p) noexcept {
    p->~T();
    pool_.release(p);
  }

 private:
  BlockPool pool_;
};

// Stateful allocator for node-based containers (std::map): single-object
// allocations come from a BlockPool, anything else from the global heap.
template <class T>
struct PoolAllocator {
  using value_type = T;
  BlockPool* pool;

  explicit PoolAllocator(BlockPool* p) noexcept : pool(p) {}
  template <class U>
  PoolAllocator(const PoolAllocator<U>& o) noexcept : pool(o.pool) {}  // NOLINT: rebind

  T* allocate(std::size_t n) {
    if (n == 1) return static_cast<T*>(pool->allocate(sizeof(T)));
    return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p, std::size_t n) noexcept {
    if (n == 1)
      pool->release(p);
    else
      std::allocator<T>{}.deallocate(p, n);
  }
  template <class U>
  bool operator==(const PoolAllocator<U>& o) const noexcept {
    return pool == o.pool;
  }
  template <class U>
  bool operator!=(const PoolAllocator<U>& o) const noexcept {
    return pool != o.pool;
  }
};

}  // namespace lob::detail
