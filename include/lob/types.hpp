// Core value types shared by the engine, the reference book and the tools.
#pragma once

#include <cstdint>

// Profiling builds (scripts/profile.sh) keep the top-level engine operations
// as separate symbols so samples can be attributed; release builds inline.
#if defined(LOB_PROFILE)
#define LOB_PROFILE_NOINLINE __attribute__((noinline))
#else
#define LOB_PROFILE_NOINLINE
#endif

namespace lob {

using OrderId = std::uint64_t;
using Price = std::int64_t;  // integer price in the instrument's smallest unit
using Qty = std::uint32_t;
using OwnerId = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side s) noexcept { return s == Side::Buy ? Side::Sell : Side::Buy; }

enum class OrderType : std::uint8_t {
  Limit,   // match while crossing, rest the remainder
  Market,  // match at any price, cancel the remainder
  IOC,     // match up to the limit price, cancel the remainder
};

// Self-trade prevention mode, taken from the aggressing order.
enum class StpMode : std::uint8_t {
  None,             // self-trades are allowed
  CancelResting,    // cancel the resting order, keep matching
  CancelAggressor,  // cancel the aggressor's remainder, stop matching
  CancelBoth,       // cancel both, stop matching
};

enum class RejectReason : std::uint8_t {
  ZeroQty,
  DuplicateId,
  UnknownId,
  InvalidPrice,       // non-positive or not a multiple of the tick
  IcebergNotLimit,    // display_qty set on a Market or IOC order
  InvalidDisplayQty,  // display_qty > qty
};

enum class CancelReason : std::uint8_t {
  User,       // explicit cancel, or modify to zero quantity
  Unfilled,   // remainder of a Market/IOC order
  SelfTrade,  // removed by self-trade prevention
};

struct NewOrder {
  OrderId id = 0;
  Side side = Side::Buy;
  OrderType type = OrderType::Limit;
  Price price = 0;  // ignored for Market orders
  Qty qty = 0;
  Qty display_qty = 0;  // 0 = fully displayed; otherwise iceberg peak size
  OwnerId owner = 0;
  StpMode stp = StpMode::None;
};

struct BookConfig {
  Price tick = 1;  // every limit price must be a positive multiple of this
};

// Read-only views returned by queries.
struct LevelView {
  Price price;
  Qty qty;  // displayed quantity at the level
  std::uint32_t count;
};

struct OrderView {
  OrderId id;
  Qty displayed;
  Qty hidden;
  OwnerId owner;
};

struct OrderInfo {
  OrderId id;
  Side side;
  Price price;
  Qty displayed;
  Qty hidden;
};

}  // namespace lob
