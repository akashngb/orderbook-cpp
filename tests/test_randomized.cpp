// Randomized differential testing against ReferenceBook, plus invariants that
// are checked independently of the reference after every command:
//   * the book is never crossed;
//   * quantity is conserved per order (accepted = filled + cancelled + resting);
//   * levels are consistent (no empty levels, level qty = sum of displayed);
//   * FIFO within each level matches the reference's arrival sequence.
#include <gtest/gtest.h>

#include <random>
#include <sstream>
#include <unordered_map>

#include "lob/listener.hpp"
#include "lob/order_book.hpp"
#include "lob/reference_book.hpp"

namespace lob {
namespace {

struct Params {
  std::uint32_t seed;
  int steps;
  Price tick;
  int price_span;  // prices are mid ± span ticks
  int owners;
};

class Harness {
 public:
  explicit Harness(const Params& p)
      : p_(p), rng_(p.seed), book_(rec_, BookConfig{p.tick}), ref_(ref_rec_, BookConfig{p.tick}) {}

  void run() {
    for (int step = 0; step < p_.steps; ++step) {
      step_ = step;
      one_command();
      check();
      if (::testing::Test::HasFatalFailure()) return;
    }
  }

  std::uint64_t trades_seen = 0;

 private:
  int uniform(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng_); }
  bool chance(int pct) { return uniform(1, 100) <= pct; }

  Price random_price() {
    const Price mid = 1000 * p_.tick;
    return mid + uniform(-p_.price_span, p_.price_span) * p_.tick;
  }

  OrderId random_live_id() {
    if (live_.empty() || chance(5)) return next_id_ + 1000;  // unknown id
    auto it = live_.begin();
    std::advance(it, uniform(0, int(live_.size()) - 1));
    return it->first;
  }

  void one_command() {
    rec_.clear();
    ref_rec_.clear();
    const int r = uniform(1, 100);
    std::ostringstream what;
    if (r <= 55) {
      NewOrder o;
      o.id = chance(2) && next_id_ > 1 ? OrderId(uniform(1, int(next_id_ - 1))) : next_id_++;
      o.side = chance(50) ? Side::Buy : Side::Sell;
      const int t = uniform(1, 100);
      o.type = t <= 75 ? OrderType::Limit : t <= 87 ? OrderType::Market : OrderType::IOC;
      o.price = o.type == OrderType::Market ? 0 : random_price();
      if (chance(2)) o.price += 1;  // occasionally off-tick (when tick > 1) or shifted
      o.qty = Qty(chance(2) ? 0 : uniform(1, 50));
      if (o.type == OrderType::Limit && chance(15)) o.display_qty = Qty(uniform(1, 20));
      if (chance(1)) o.display_qty = Qty(uniform(1, 60));  // may be invalid
      o.owner = OwnerId(uniform(1, p_.owners));
      o.stp = static_cast<StpMode>(uniform(0, 3));
      what << "add id=" << o.id << " side=" << int(o.side) << " type=" << int(o.type)
           << " px=" << o.price << " qty=" << o.qty << " disp=" << o.display_qty
           << " owner=" << o.owner << " stp=" << int(o.stp);
      pending_qty_ = o.qty;
      book_.add(o);
      ref_.add(o);
    } else if (r <= 78) {
      const OrderId id = random_live_id();
      what << "cancel id=" << id;
      book_.cancel(id);
      ref_.cancel(id);
    } else {
      const OrderId id = random_live_id();
      Price px = random_price();
      Qty qty = Qty(uniform(0, 50));
      if (auto info = book_.find(id); info && chance(50)) {
        px = info->price;  // same-price modifies exercise the keep-priority path
        if (chance(60)) qty = Qty(uniform(0, int(info->displayed + info->hidden)));
      }
      if (chance(2)) px = 0;
      what << "modify id=" << id << " px=" << px << " qty=" << qty;
      book_.modify(id, px, qty);
      ref_.modify(id, px, qty);
    }
    last_cmd_ = what.str();
    apply_events();
  }

  // Track remaining quantity per order using only the engine's events.
  void apply_events() {
    for (const Event& e : rec_.events) {
      switch (e.type) {
        case Event::Type::Accept:
          live_[e.id] = pending_qty_;
          break;
        case Event::Type::Reject:
          break;
        case Event::Type::Trade: {
          ++trades_seen;
          for (OrderId id : {e.id, e.other}) {
            auto it = live_.find(id);
            ASSERT_NE(it, live_.end()) << ctx() << " trade on unknown order " << id;
            ASSERT_GE(it->second, e.qty) << ctx() << " overfill of " << id;
            it->second -= e.qty;
          }
          break;
        }
        case Event::Type::Cancel: {
          auto it = live_.find(e.id);
          ASSERT_NE(it, live_.end()) << ctx();
          ASSERT_EQ(it->second, e.qty) << ctx() << " cancel qty != remaining for " << e.id;
          it->second = 0;
          break;
        }
        case Event::Type::Modify:
          ASSERT_TRUE(live_.count(e.id)) << ctx();
          live_[e.id] = e.qty;
          break;
      }
    }
    for (auto it = live_.begin(); it != live_.end();)
      it = it->second == 0 ? live_.erase(it) : std::next(it);
  }

  std::string ctx() const {
    std::ostringstream os;
    os << "[seed=" << p_.seed << " step=" << step_ << " cmd: " << last_cmd_ << "]";
    return os.str();
  }

  void check() {
    // 1. identical event streams
    ASSERT_EQ(rec_.events, ref_rec_.events) << ctx();

    // 2. never crossed
    const auto bb = book_.best_bid();
    const auto ba = book_.best_ask();
    if (bb && ba) {
      ASSERT_LT(*bb, *ba) << ctx() << " crossed book";
    }
    ASSERT_EQ(bb, ref_.best(Side::Buy)) << ctx();
    ASSERT_EQ(ba, ref_.best(Side::Sell)) << ctx();

    // 3. level structure, FIFO and equality with the reference
    std::size_t resting = 0;
    for (Side s : {Side::Buy, Side::Sell}) {
      const auto levels = book_.depth(s, SIZE_MAX);
      const auto ref_prices = ref_.prices(s);
      ASSERT_EQ(levels.size(), ref_prices.size()) << ctx();
      for (std::size_t i = 0; i < levels.size(); ++i) {
        const LevelView& lv = levels[i];
        ASSERT_EQ(lv.price, ref_prices[i]) << ctx();
        if (i > 0) {
          if (s == Side::Buy)
            ASSERT_LT(lv.price, levels[i - 1].price) << ctx();
          else
            ASSERT_GT(lv.price, levels[i - 1].price) << ctx();
        }
        const auto orders = book_.orders_at(s, lv.price);
        ASSERT_FALSE(orders.empty()) << ctx() << " empty level";
        ASSERT_EQ(orders.size(), lv.count) << ctx();
        Qty sum = 0;
        for (auto& o : orders) {
          ASSERT_GT(o.displayed, 0u) << ctx();
          sum += o.displayed;
        }
        ASSERT_EQ(sum, lv.qty) << ctx();
        ASSERT_EQ(book_.volume_at(s, lv.price), lv.qty) << ctx();
        const auto ref_level = ref_.level(s, lv.price);  // sorted by arrival seq
        ASSERT_EQ(orders.size(), ref_level.size()) << ctx();
        for (std::size_t k = 0; k < orders.size(); ++k) {
          ASSERT_EQ(orders[k].id, ref_level[k].id) << ctx() << " FIFO order differs";
          ASSERT_EQ(orders[k].displayed, ref_level[k].displayed) << ctx();
          ASSERT_EQ(orders[k].hidden, ref_level[k].hidden) << ctx();
          // 4. conservation: resting qty equals what the event stream says
          auto it = live_.find(orders[k].id);
          ASSERT_NE(it, live_.end()) << ctx() << " resting order not live";
          ASSERT_EQ(it->second, orders[k].displayed + orders[k].hidden) << ctx();
        }
        resting += orders.size();
      }
    }
    ASSERT_EQ(resting, book_.order_count()) << ctx();
    ASSERT_EQ(resting, live_.size()) << ctx() << " live order missing from book";
    ASSERT_EQ(resting, ref_.order_count()) << ctx();
  }

  Params p_;
  std::mt19937 rng_;
  RecordingListener rec_, ref_rec_;
  OrderBook<RecordingListener> book_;
  ReferenceBook<RecordingListener> ref_;
  std::unordered_map<OrderId, Qty> live_;
  OrderId next_id_ = 1;
  Qty pending_qty_ = 0;
  int step_ = 0;
  std::string last_cmd_;
};

void PrintTo(const Params& p, std::ostream* os) {
  *os << "seed=" << p.seed << " steps=" << p.steps << " tick=" << p.tick;
}

class Randomized : public ::testing::TestWithParam<Params> {};

TEST_P(Randomized, MatchesReferenceAndHoldsInvariants) {
  Harness h(GetParam());
  h.run();
  EXPECT_GT(h.trades_seen, 0u);
}

std::vector<Params> make_params() {
  std::vector<Params> ps;
  for (std::uint32_t seed = 1; seed <= 40; ++seed) ps.push_back({seed, 3000, 1, 6, 3});
  for (std::uint32_t seed = 100; seed <= 110; ++seed) ps.push_back({seed, 3000, 5, 20, 2});
  for (std::uint32_t seed = 200; seed <= 205; ++seed) ps.push_back({seed, 20000, 1, 3, 4});
  return ps;
}

INSTANTIATE_TEST_SUITE_P(Seeds, Randomized, ::testing::ValuesIn(make_params()),
                         [](const auto& param_info) {
                           return "seed" + std::to_string(param_info.param.seed);
                         });

}  // namespace
}  // namespace lob
