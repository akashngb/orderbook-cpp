// Single-instrument limit order book and matching engine.
//
// Rules (see DESIGN.md §1): price-time priority, limit / market / IOC orders,
// partial fills at the resting price, cancel, modify (size-down keeps
// priority, anything else re-queues), self-trade prevention and icebergs.
#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "lob/detail/flat_index.hpp"
#include "lob/detail/pool.hpp"
#include "lob/types.hpp"

namespace lob {

template <class Listener>
class OrderBook {
 public:
  explicit OrderBook(Listener& listener, BookConfig cfg = {})
      : l_(listener),
        cfg_(cfg),
        bids_(std::greater<Price>{}, LevelAlloc(&level_nodes_)),
        asks_(std::less<Price>{}, LevelAlloc(&level_nodes_)) {}
  // Orders and level nodes are owned by the pools; nothing to free one by one.
  ~OrderBook() = default;
  OrderBook(const OrderBook&) = delete;
  OrderBook& operator=(const OrderBook&) = delete;

  LOB_PROFILE_NOINLINE void add(const NewOrder& o) {
    if (auto r = validate(o)) {
      l_.on_reject(o.id, *r);
      return;
    }
    l_.on_accept(o.id);
    execute(o.id, o.side, o.type, o.price, o.qty, o.display_qty, o.owner, o.stp);
  }

  LOB_PROFILE_NOINLINE void cancel(OrderId id) {
    Order* const* slot = index_.find(id);
    if (!slot) {
      l_.on_reject(id, RejectReason::UnknownId);
      return;
    }
    Order* o = *slot;
    l_.on_cancel(id, o->displayed + o->hidden, CancelReason::User);
    erase(o);
  }

  LOB_PROFILE_NOINLINE void modify(OrderId id, Price new_price, Qty new_qty) {
    Order* const* slot = index_.find(id);
    if (!slot) {
      l_.on_reject(id, RejectReason::UnknownId);
      return;
    }
    if (new_qty == 0) {
      cancel(id);
      return;
    }
    if (!valid_price(new_price)) {
      l_.on_reject(id, RejectReason::InvalidPrice);
      return;
    }
    Order& o = **slot;
    const Qty total = o.displayed + o.hidden;
    if (new_price == o.price && new_qty <= total) {
      // Size-down (or unchanged) at the same price keeps queue position.
      const Qty new_displayed = std::min(o.displayed, new_qty);
      o.level->total -= o.displayed - new_displayed;
      o.displayed = new_displayed;
      o.hidden = new_qty - new_displayed;
      l_.on_modify(id, new_price, new_qty);
      return;
    }
    // Price change or size-up: lose priority. Remove, then re-enter as a new
    // limit order with the same id (it may match).
    const Order copy = o;
    erase(&o);
    l_.on_modify(id, new_price, new_qty);
    execute(id, copy.side, OrderType::Limit, new_price, new_qty, copy.peak, copy.owner, copy.stp);
  }

  // ---- queries --------------------------------------------------------------
  std::optional<Price> best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
  }
  std::optional<Price> best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
  }
  Qty volume_at(Side s, Price p) const {
    return s == Side::Buy ? volume_in(bids_, p) : volume_in(asks_, p);
  }
  std::vector<LevelView> depth(Side s, std::size_t levels) const {
    return s == Side::Buy ? depth_of(bids_, levels) : depth_of(asks_, levels);
  }
  std::vector<OrderView> orders_at(Side s, Price p) const {
    return s == Side::Buy ? orders_in(bids_, p) : orders_in(asks_, p);
  }
  std::optional<OrderInfo> find(OrderId id) const {
    Order* const* slot = index_.find(id);
    if (!slot) return std::nullopt;
    const Order& o = **slot;
    return OrderInfo{o.id, o.side, o.price, o.displayed, o.hidden};
  }
  std::size_t order_count() const { return index_.size(); }

 private:
  struct Level;
  // A resting order is a node of its level's intrusive doubly-linked FIFO.
  struct Order {
    OrderId id;
    Price price;
    Qty displayed;
    Qty hidden;
    Qty peak;  // iceberg refill size, 0 if not an iceberg
    OwnerId owner;
    Side side;
    StpMode stp;
    Order* prev;
    Order* next;
    Level* level;
  };
  struct Level {
    Price price = 0;
    Order* head = nullptr;
    Order* tail = nullptr;
    Qty total = 0;  // displayed quantity
    std::uint32_t count = 0;

    void push_back(Order* o) {
      o->level = this;
      o->next = nullptr;
      o->prev = tail;
      if (tail)
        tail->next = o;
      else
        head = o;
      tail = o;
      ++count;
    }
    void unlink(Order* o) {
      if (o->prev)
        o->prev->next = o->next;
      else
        head = o->next;
      if (o->next)
        o->next->prev = o->prev;
      else
        tail = o->prev;
      --count;
    }
  };
  // std::map nodes are stable, so Order::level stays valid while the level exists.
  using LevelAlloc = detail::PoolAllocator<std::pair<const Price, Level>>;
  using Bids = std::map<Price, Level, std::greater<Price>, LevelAlloc>;
  using Asks = std::map<Price, Level, std::less<Price>, LevelAlloc>;
  using Index = detail::FlatIndex<Order*>;

  bool valid_price(Price p) const { return p > 0 && p % cfg_.tick == 0; }

  LOB_PROFILE_NOINLINE std::optional<RejectReason> validate(const NewOrder& o) const {
    if (o.qty == 0) return RejectReason::ZeroQty;
    if (index_.contains(o.id)) return RejectReason::DuplicateId;
    if (o.type != OrderType::Market && !valid_price(o.price)) return RejectReason::InvalidPrice;
    if (o.display_qty != 0 && o.type != OrderType::Limit) return RejectReason::IcebergNotLimit;
    if (o.display_qty > o.qty) return RejectReason::InvalidDisplayQty;
    return std::nullopt;
  }

  // Match an incoming order, then rest or cancel its remainder.
  LOB_PROFILE_NOINLINE void execute(OrderId id, Side side, OrderType type, Price price, Qty qty,
                                    Qty peak, OwnerId owner, StpMode stp) {
    Aggressor a{id, side, type, price, owner, stp};
    bool stopped = false;
    Qty remaining =
        side == Side::Buy ? match(asks_, a, qty, stopped) : match(bids_, a, qty, stopped);
    if (stopped || remaining == 0) return;
    if (type != OrderType::Limit) {
      l_.on_cancel(id, remaining, CancelReason::Unfilled);
      return;
    }
    const Qty displayed = peak ? std::min(peak, remaining) : remaining;
    Order* o = orders_.create(id, price, displayed, Qty(remaining - displayed), peak, owner, side,
                              stp, nullptr, nullptr, nullptr);
    if (side == Side::Buy)
      rest(bids_, o);
    else
      rest(asks_, o);
  }

  struct Aggressor {
    OrderId id;
    Side side;
    OrderType type;
    Price price;
    OwnerId owner;
    StpMode stp;
  };

  static bool crosses(const Aggressor& a, Price level_price) {
    if (a.type == OrderType::Market) return true;
    return a.side == Side::Buy ? level_price <= a.price : level_price >= a.price;
  }

  template <class Map>
  LOB_PROFILE_NOINLINE Qty match(Map& book, const Aggressor& a, Qty remaining, bool& stopped) {
    while (remaining > 0 && !book.empty()) {
      auto lvl_it = book.begin();
      const Price px = lvl_it->first;
      if (!crosses(a, px)) break;
      Level& lvl = lvl_it->second;
      while (remaining > 0 && lvl.head) {
        Order* r = lvl.head;
        if (a.stp != StpMode::None && r->owner == a.owner) {
          if (a.stp == StpMode::CancelResting || a.stp == StpMode::CancelBoth) {
            l_.on_cancel(r->id, r->displayed + r->hidden, CancelReason::SelfTrade);
            lvl.total -= r->displayed;
            lvl.unlink(r);
            index_.erase(r->id);
            orders_.destroy(r);
          }
          if (a.stp == StpMode::CancelAggressor || a.stp == StpMode::CancelBoth) {
            l_.on_cancel(a.id, remaining, CancelReason::SelfTrade);
            stopped = true;
            break;
          }
          continue;
        }
        const Qty q = std::min(remaining, r->displayed);
        l_.on_trade(a.id, r->id, px, q);
        remaining -= q;
        r->displayed -= q;
        lvl.total -= q;
        if (r->displayed == 0) {
          lvl.unlink(r);
          if (r->hidden > 0) {
            // Iceberg refill: new peak goes to the back of the level.
            r->displayed = std::min(r->peak, r->hidden);
            r->hidden -= r->displayed;
            lvl.total += r->displayed;
            lvl.push_back(r);
          } else {
            index_.erase(r->id);
            orders_.destroy(r);
          }
        }
      }
      if (!lvl.head) book.erase(lvl_it);
      if (stopped) break;
    }
    return remaining;
  }

  template <class Map>
  LOB_PROFILE_NOINLINE void rest(Map& book, Order* o) {
    Level& lvl = book[o->price];
    lvl.price = o->price;
    lvl.push_back(o);
    lvl.total += o->displayed;
    index_.insert(o->id, o);
  }

  void erase(Order* o) {
    if (o->side == Side::Buy)
      erase_from(bids_, o);
    else
      erase_from(asks_, o);
  }

  // O(1) unlink; the tree is only touched when the level becomes empty.
  template <class Map>
  LOB_PROFILE_NOINLINE void erase_from(Map& book, Order* o) {
    Level* lvl = o->level;
    lvl->total -= o->displayed;
    lvl->unlink(o);
    if (!lvl->head) book.erase(lvl->price);
    index_.erase(o->id);
    orders_.destroy(o);
  }

  template <class Map>
  static Qty volume_in(const Map& book, Price p) {
    auto it = book.find(p);
    return it == book.end() ? 0 : it->second.total;
  }
  template <class Map>
  static std::vector<LevelView> depth_of(const Map& book, std::size_t n) {
    std::vector<LevelView> out;
    for (auto it = book.begin(); it != book.end() && out.size() < n; ++it)
      out.push_back({it->first, it->second.total, it->second.count});
    return out;
  }
  template <class Map>
  static std::vector<OrderView> orders_in(const Map& book, Price p) {
    std::vector<OrderView> out;
    auto it = book.find(p);
    if (it == book.end()) return out;
    for (const Order* o = it->second.head; o; o = o->next)
      out.push_back({o->id, o->displayed, o->hidden, o->owner});
    return out;
  }

  Listener& l_;
  BookConfig cfg_;
  // Declared before the maps so they outlive them.
  detail::BlockPool level_nodes_;
  detail::ObjectPool<Order> orders_;
  Bids bids_;
  Asks asks_;
  Index index_;
};

}  // namespace lob
