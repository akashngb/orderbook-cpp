// Event sinks for OrderBook. A Listener is any type with these five methods;
// OrderBook calls them directly (static dispatch, no virtual calls).
#pragma once

#include <cstdint>
#include <ostream>
#include <vector>

#include "lob/types.hpp"

namespace lob {

// Discards every event. Used where only the book state matters.
struct NullListener {
  void on_accept(OrderId) noexcept {}
  void on_reject(OrderId, RejectReason) noexcept {}
  void on_trade(OrderId, OrderId, Price, Qty) noexcept {}
  void on_cancel(OrderId, Qty, CancelReason) noexcept {}
  void on_modify(OrderId, Price, Qty) noexcept {}
};

// Counts events; cheap enough for benchmarks and keeps results observable.
struct CountingListener {
  std::uint64_t accepts = 0, rejects = 0, trades = 0, cancels = 0, modifies = 0;
  std::uint64_t traded_qty = 0;
  void on_accept(OrderId) noexcept { ++accepts; }
  void on_reject(OrderId, RejectReason) noexcept { ++rejects; }
  void on_trade(OrderId, OrderId, Price, Qty q) noexcept {
    ++trades;
    traded_qty += q;
  }
  void on_cancel(OrderId, Qty, CancelReason) noexcept { ++cancels; }
  void on_modify(OrderId, Price, Qty) noexcept { ++modifies; }
};

struct Event {
  enum class Type : std::uint8_t { Accept, Reject, Trade, Cancel, Modify };
  Type type;
  OrderId id;           // the order the event is about (aggressor for trades)
  OrderId other;        // resting order id for trades, else 0
  Price price;          // trade or modify price, else 0
  Qty qty;              // trade qty, cancelled qty, or new modify qty
  std::uint8_t reason;  // RejectReason / CancelReason, else 0

  friend bool operator==(const Event& a, const Event& b) {
    return a.type == b.type && a.id == b.id && a.other == b.other && a.price == b.price &&
           a.qty == b.qty && a.reason == b.reason;
  }
  friend bool operator!=(const Event& a, const Event& b) { return !(a == b); }
  friend std::ostream& operator<<(std::ostream& os, const Event& e) {
    static const char* names[] = {"Accept", "Reject", "Trade", "Cancel", "Modify"};
    return os << names[static_cast<int>(e.type)] << "{id=" << e.id << " other=" << e.other
              << " px=" << e.price << " qty=" << e.qty << " reason=" << int(e.reason) << "}";
  }
};

// Records every event in order. Used by tests.
struct RecordingListener {
  std::vector<Event> events;
  void on_accept(OrderId id) { events.push_back({Event::Type::Accept, id, 0, 0, 0, 0}); }
  void on_reject(OrderId id, RejectReason r) {
    events.push_back({Event::Type::Reject, id, 0, 0, 0, static_cast<std::uint8_t>(r)});
  }
  void on_trade(OrderId aggressor, OrderId resting, Price px, Qty q) {
    events.push_back({Event::Type::Trade, aggressor, resting, px, q, 0});
  }
  void on_cancel(OrderId id, Qty q, CancelReason r) {
    events.push_back({Event::Type::Cancel, id, 0, 0, q, static_cast<std::uint8_t>(r)});
  }
  void on_modify(OrderId id, Price px, Qty q) {
    events.push_back({Event::Type::Modify, id, 0, px, q, 0});
  }
  void clear() { events.clear(); }
};

}  // namespace lob
