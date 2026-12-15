// Deliberately naive reference implementation of the same rules as OrderBook.
//
// All resting orders live in one flat vector. Every operation is a linear
// scan, and priority is an explicit (price, sequence) comparison. It shares no
// code with OrderBook and is only used as a test oracle.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "lob/types.hpp"

namespace lob {

template <class Listener>
class ReferenceBook {
 public:
  struct Resting {
    OrderId id;
    Side side;
    Price price;
    Qty displayed;
    Qty hidden;
    Qty peak;
    OwnerId owner;
    StpMode stp;
    std::uint64_t seq;  // time priority; larger = later
  };

  explicit ReferenceBook(Listener& l, BookConfig cfg = {}) : l_(l), cfg_(cfg) {}

  void add(const NewOrder& o) {
    if (o.qty == 0) return l_.on_reject(o.id, RejectReason::ZeroQty);
    if (find_idx(o.id) >= 0) return l_.on_reject(o.id, RejectReason::DuplicateId);
    if (o.type != OrderType::Market && !price_ok(o.price))
      return l_.on_reject(o.id, RejectReason::InvalidPrice);
    if (o.display_qty != 0 && o.type != OrderType::Limit)
      return l_.on_reject(o.id, RejectReason::IcebergNotLimit);
    if (o.display_qty > o.qty) return l_.on_reject(o.id, RejectReason::InvalidDisplayQty);
    l_.on_accept(o.id);
    run(o.id, o.side, o.type, o.price, o.qty, o.display_qty, o.owner, o.stp);
  }

  void cancel(OrderId id) {
    const long i = find_idx(id);
    if (i < 0) return l_.on_reject(id, RejectReason::UnknownId);
    l_.on_cancel(id, orders_[i].displayed + orders_[i].hidden, CancelReason::User);
    orders_.erase(orders_.begin() + i);
  }

  void modify(OrderId id, Price px, Qty qty) {
    const long i = find_idx(id);
    if (i < 0) return l_.on_reject(id, RejectReason::UnknownId);
    if (qty == 0) return cancel(id);
    if (!price_ok(px)) return l_.on_reject(id, RejectReason::InvalidPrice);
    Resting& r = orders_[i];
    if (px == r.price && qty <= r.displayed + r.hidden) {
      r.displayed = std::min(r.displayed, qty);
      r.hidden = qty - r.displayed;
      l_.on_modify(id, px, qty);
      return;
    }
    const Resting old = r;
    orders_.erase(orders_.begin() + i);
    l_.on_modify(id, px, qty);
    run(id, old.side, OrderType::Limit, px, qty, old.peak, old.owner, old.stp);
  }

  std::optional<Price> best(Side s) const {
    std::optional<Price> b;
    for (const auto& r : orders_)
      if (r.side == s && (!b || (s == Side::Buy ? r.price > *b : r.price < *b))) b = r.price;
    return b;
  }

  // Orders on a side at a price, sorted by time priority.
  std::vector<Resting> level(Side s, Price p) const {
    std::vector<Resting> out;
    for (const auto& r : orders_)
      if (r.side == s && r.price == p) out.push_back(r);
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.seq < b.seq; });
    return out;
  }

  // All distinct prices on a side, best first.
  std::vector<Price> prices(Side s) const {
    std::vector<Price> ps;
    for (const auto& r : orders_)
      if (r.side == s) ps.push_back(r.price);
    std::sort(ps.begin(), ps.end());
    ps.erase(std::unique(ps.begin(), ps.end()), ps.end());
    if (s == Side::Buy) std::reverse(ps.begin(), ps.end());
    return ps;
  }

  std::optional<Resting> get(OrderId id) const {
    const long i = find_idx(id);
    if (i < 0) return std::nullopt;
    return orders_[i];
  }

  std::size_t order_count() const { return orders_.size(); }

 private:
  bool price_ok(Price p) const { return p > 0 && p % cfg_.tick == 0; }

  long find_idx(OrderId id) const {
    for (std::size_t i = 0; i < orders_.size(); ++i)
      if (orders_[i].id == id) return static_cast<long>(i);
    return -1;
  }

  // Index of the highest-priority resting order the aggressor may hit, or -1.
  long best_counterparty(Side aggr_side, OrderType type, Price limit) const {
    long best = -1;
    for (std::size_t i = 0; i < orders_.size(); ++i) {
      const Resting& r = orders_[i];
      if (r.side == aggr_side) continue;
      if (type != OrderType::Market) {
        if (aggr_side == Side::Buy && r.price > limit) continue;
        if (aggr_side == Side::Sell && r.price < limit) continue;
      }
      if (best < 0) {
        best = static_cast<long>(i);
        continue;
      }
      const Resting& b = orders_[best];
      const bool better_price = aggr_side == Side::Buy ? r.price < b.price : r.price > b.price;
      if (better_price || (r.price == b.price && r.seq < b.seq)) best = static_cast<long>(i);
    }
    return best;
  }

  void run(OrderId id, Side side, OrderType type, Price px, Qty qty, Qty peak, OwnerId owner,
           StpMode stp) {
    Qty left = qty;
    while (left > 0) {
      const long i = best_counterparty(side, type, px);
      if (i < 0) break;
      Resting& r = orders_[i];
      if (stp != StpMode::None && r.owner == owner) {
        const bool kill_resting = stp == StpMode::CancelResting || stp == StpMode::CancelBoth;
        const bool kill_aggr = stp == StpMode::CancelAggressor || stp == StpMode::CancelBoth;
        if (kill_resting) {
          l_.on_cancel(r.id, r.displayed + r.hidden, CancelReason::SelfTrade);
          orders_.erase(orders_.begin() + i);
        }
        if (kill_aggr) {
          l_.on_cancel(id, left, CancelReason::SelfTrade);
          return;
        }
        continue;
      }
      const Qty fill = std::min(left, r.displayed);
      l_.on_trade(id, r.id, r.price, fill);
      left -= fill;
      r.displayed -= fill;
      if (r.displayed == 0) {
        if (r.hidden == 0) {
          orders_.erase(orders_.begin() + i);
        } else {
          r.displayed = std::min(r.peak, r.hidden);
          r.hidden -= r.displayed;
          r.seq = next_seq_++;  // refilled peak loses time priority
        }
      }
    }
    if (left == 0) return;
    if (type != OrderType::Limit) {
      l_.on_cancel(id, left, CancelReason::Unfilled);
      return;
    }
    const Qty shown = peak ? std::min(peak, left) : left;
    orders_.push_back(
        Resting{id, side, px, shown, Qty(left - shown), peak, owner, stp, next_seq_++});
  }

  Listener& l_;
  BookConfig cfg_;
  std::vector<Resting> orders_;
  std::uint64_t next_seq_ = 0;
};

}  // namespace lob
