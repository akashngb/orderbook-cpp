// Unit tests: one or more per matching rule in DESIGN.md §1.
#include <gtest/gtest.h>

#include "lob/listener.hpp"
#include "lob/order_book.hpp"

namespace lob {
namespace {

using E = Event;
using T = Event::Type;

E accept(OrderId id) { return {T::Accept, id, 0, 0, 0, 0}; }
E reject(OrderId id, RejectReason r) { return {T::Reject, id, 0, 0, 0, std::uint8_t(r)}; }
E trade(OrderId a, OrderId r, Price p, Qty q) { return {T::Trade, a, r, p, q, 0}; }
E cancelled(OrderId id, Qty q, CancelReason r) { return {T::Cancel, id, 0, 0, q, std::uint8_t(r)}; }
E modified(OrderId id, Price p, Qty q) { return {T::Modify, id, 0, p, q, 0}; }

NewOrder limit(OrderId id, Side s, Price p, Qty q, OwnerId owner = 0) {
  return {id, s, OrderType::Limit, p, q, 0, owner, StpMode::None};
}
NewOrder market(OrderId id, Side s, Qty q) {
  return {id, s, OrderType::Market, 0, q, 0, 0, StpMode::None};
}
NewOrder ioc(OrderId id, Side s, Price p, Qty q) {
  return {id, s, OrderType::IOC, p, q, 0, 0, StpMode::None};
}
NewOrder iceberg(OrderId id, Side s, Price p, Qty q, Qty peak) {
  return {id, s, OrderType::Limit, p, q, peak, 0, StpMode::None};
}
NewOrder stp(OrderId id, Side s, Price p, Qty q, OwnerId owner, StpMode m) {
  return {id, s, OrderType::Limit, p, q, 0, owner, m};
}

class BookTest : public ::testing::Test {
 protected:
  RecordingListener rec;
  OrderBook<RecordingListener> book{rec};

  // Returns events produced since the last call.
  std::vector<E> take() {
    auto out = rec.events;
    rec.clear();
    return out;
  }
  std::vector<OrderId> ids_at(Side s, Price p) {
    std::vector<OrderId> ids;
    for (auto& o : book.orders_at(s, p)) ids.push_back(o.id);
    return ids;
  }
};

// ---- price priority -------------------------------------------------------
TEST_F(BookTest, BuyAggressorHitsLowestAskFirst) {
  book.add(limit(1, Side::Sell, 102, 10));
  book.add(limit(2, Side::Sell, 101, 10));
  book.add(limit(3, Side::Sell, 103, 10));
  take();
  book.add(limit(4, Side::Buy, 103, 15));
  EXPECT_EQ(take(), (std::vector<E>{accept(4), trade(4, 2, 101, 10), trade(4, 1, 102, 5)}));
  EXPECT_EQ(book.best_ask(), 102);
  EXPECT_EQ(book.volume_at(Side::Sell, 102), 5u);
}

TEST_F(BookTest, SellAggressorHitsHighestBidFirst) {
  book.add(limit(1, Side::Buy, 99, 10));
  book.add(limit(2, Side::Buy, 100, 10));
  take();
  book.add(limit(3, Side::Sell, 99, 20));
  EXPECT_EQ(take(), (std::vector<E>{accept(3), trade(3, 2, 100, 10), trade(3, 1, 99, 10)}));
  EXPECT_FALSE(book.best_bid());
  EXPECT_FALSE(book.best_ask());
}

TEST_F(BookTest, NonCrossingOrdersRest) {
  book.add(limit(1, Side::Buy, 99, 10));
  book.add(limit(2, Side::Sell, 101, 10));
  EXPECT_EQ(take(), (std::vector<E>{accept(1), accept(2)}));
  EXPECT_EQ(book.best_bid(), 99);
  EXPECT_EQ(book.best_ask(), 101);
  EXPECT_EQ(book.order_count(), 2u);
}

// ---- time priority (FIFO) -------------------------------------------------
TEST_F(BookTest, SamePriceFillsInArrivalOrder) {
  book.add(limit(1, Side::Sell, 100, 5));
  book.add(limit(2, Side::Sell, 100, 5));
  book.add(limit(3, Side::Sell, 100, 5));
  EXPECT_EQ(ids_at(Side::Sell, 100), (std::vector<OrderId>{1, 2, 3}));
  take();
  book.add(limit(4, Side::Buy, 100, 12));
  EXPECT_EQ(take(), (std::vector<E>{accept(4), trade(4, 1, 100, 5), trade(4, 2, 100, 5),
                                    trade(4, 3, 100, 2)}));
  EXPECT_EQ(ids_at(Side::Sell, 100), (std::vector<OrderId>{3}));
}

// ---- partial fills --------------------------------------------------------
TEST_F(BookTest, AggressorRemainderRests) {
  book.add(limit(1, Side::Sell, 100, 5));
  take();
  book.add(limit(2, Side::Buy, 101, 8));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), trade(2, 1, 100, 5)}));
  EXPECT_EQ(book.best_bid(), 101);
  EXPECT_EQ(book.volume_at(Side::Buy, 101), 3u);
  EXPECT_FALSE(book.best_ask());
}

TEST_F(BookTest, PartiallyFilledRestingOrderKeepsPriority) {
  book.add(limit(1, Side::Sell, 100, 10));
  book.add(limit(2, Side::Sell, 100, 10));
  book.add(limit(3, Side::Buy, 100, 4));
  EXPECT_EQ(ids_at(Side::Sell, 100), (std::vector<OrderId>{1, 2}));
  EXPECT_EQ(book.orders_at(Side::Sell, 100)[0].displayed, 6u);
  take();
  book.add(limit(4, Side::Buy, 100, 7));
  EXPECT_EQ(take(), (std::vector<E>{accept(4), trade(4, 1, 100, 6), trade(4, 2, 100, 1)}));
}

TEST_F(BookTest, TradesPrintAtRestingPrice) {
  book.add(limit(1, Side::Sell, 100, 5));
  take();
  book.add(limit(2, Side::Buy, 105, 5));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), trade(2, 1, 100, 5)}));
}

// ---- market and IOC -------------------------------------------------------
TEST_F(BookTest, MarketOrderSweepsLevelsAndCancelsRemainder) {
  book.add(limit(1, Side::Sell, 100, 5));
  book.add(limit(2, Side::Sell, 150, 5));
  take();
  book.add(market(3, Side::Buy, 12));
  EXPECT_EQ(take(), (std::vector<E>{accept(3), trade(3, 1, 100, 5), trade(3, 2, 150, 5),
                                    cancelled(3, 2, CancelReason::Unfilled)}));
  EXPECT_EQ(book.order_count(), 0u);
  EXPECT_FALSE(book.best_bid());
}

TEST_F(BookTest, MarketOrderOnEmptyBookIsCancelled) {
  book.add(market(1, Side::Sell, 10));
  EXPECT_EQ(take(), (std::vector<E>{accept(1), cancelled(1, 10, CancelReason::Unfilled)}));
  EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, IocFillsUpToLimitThenCancels) {
  book.add(limit(1, Side::Sell, 100, 5));
  book.add(limit(2, Side::Sell, 101, 5));
  take();
  book.add(ioc(3, Side::Buy, 100, 8));
  EXPECT_EQ(take(), (std::vector<E>{accept(3), trade(3, 1, 100, 5),
                                    cancelled(3, 3, CancelReason::Unfilled)}));
  EXPECT_EQ(book.best_ask(), 101);
  EXPECT_FALSE(book.best_bid());
}

TEST_F(BookTest, IocThatDoesNotCrossIsCancelledWithoutResting) {
  book.add(limit(1, Side::Sell, 100, 5));
  take();
  book.add(ioc(2, Side::Buy, 99, 5));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), cancelled(2, 5, CancelReason::Unfilled)}));
  EXPECT_FALSE(book.best_bid());
}

// ---- cancel ---------------------------------------------------------------
TEST_F(BookTest, CancelRemovesOrderAndEmptyLevel) {
  book.add(limit(1, Side::Buy, 100, 5));
  book.add(limit(2, Side::Buy, 99, 5));
  take();
  book.cancel(1);
  EXPECT_EQ(take(), (std::vector<E>{cancelled(1, 5, CancelReason::User)}));
  EXPECT_EQ(book.best_bid(), 99);
  EXPECT_EQ(book.depth(Side::Buy, 10).size(), 1u);
}

TEST_F(BookTest, CancelMiddleOfQueuePreservesOthersOrder) {
  for (OrderId i = 1; i <= 3; ++i) book.add(limit(i, Side::Buy, 100, 5));
  book.cancel(2);
  EXPECT_EQ(ids_at(Side::Buy, 100), (std::vector<OrderId>{1, 3}));
  EXPECT_EQ(book.volume_at(Side::Buy, 100), 10u);
}

TEST_F(BookTest, CancelUnknownOrFilledIsRejected) {
  book.cancel(42);
  book.add(limit(1, Side::Sell, 100, 5));
  book.add(limit(2, Side::Buy, 100, 5));
  take();
  book.cancel(1);
  EXPECT_EQ(take(), (std::vector<E>{reject(1, RejectReason::UnknownId)}));
}

// ---- modify ---------------------------------------------------------------
TEST_F(BookTest, ModifySizeDownKeepsPriority) {
  book.add(limit(1, Side::Buy, 100, 10));
  book.add(limit(2, Side::Buy, 100, 10));
  take();
  book.modify(1, 100, 4);
  EXPECT_EQ(take(), (std::vector<E>{modified(1, 100, 4)}));
  EXPECT_EQ(ids_at(Side::Buy, 100), (std::vector<OrderId>{1, 2}));
  EXPECT_EQ(book.volume_at(Side::Buy, 100), 14u);
}

TEST_F(BookTest, ModifySizeUpLosesPriority) {
  book.add(limit(1, Side::Buy, 100, 10));
  book.add(limit(2, Side::Buy, 100, 10));
  book.modify(1, 100, 11);
  EXPECT_EQ(ids_at(Side::Buy, 100), (std::vector<OrderId>{2, 1}));
  EXPECT_EQ(book.volume_at(Side::Buy, 100), 21u);
}

TEST_F(BookTest, ModifyPriceLosesPriority) {
  book.add(limit(1, Side::Buy, 100, 10));
  book.add(limit(2, Side::Buy, 99, 10));
  book.modify(1, 99, 10);
  EXPECT_EQ(ids_at(Side::Buy, 99), (std::vector<OrderId>{2, 1}));
  EXPECT_EQ(book.best_bid(), 99);
}

TEST_F(BookTest, ModifyPriceThroughSpreadMatches) {
  book.add(limit(1, Side::Sell, 101, 5));
  book.add(limit(2, Side::Buy, 99, 8));
  take();
  book.modify(2, 101, 8);
  EXPECT_EQ(take(), (std::vector<E>{modified(2, 101, 8), trade(2, 1, 101, 5)}));
  EXPECT_EQ(book.best_bid(), 101);
  EXPECT_EQ(book.volume_at(Side::Buy, 101), 3u);
}

TEST_F(BookTest, ModifyToZeroCancels) {
  book.add(limit(1, Side::Buy, 100, 10));
  take();
  book.modify(1, 100, 0);
  EXPECT_EQ(take(), (std::vector<E>{cancelled(1, 10, CancelReason::User)}));
  EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, ModifyRejectsUnknownAndInvalidPrice) {
  book.modify(9, 100, 1);
  book.add(limit(1, Side::Buy, 100, 10));
  take();
  book.modify(1, 0, 5);
  EXPECT_EQ(take(), (std::vector<E>{reject(1, RejectReason::InvalidPrice)}));
  EXPECT_EQ(book.volume_at(Side::Buy, 100), 10u);
}

// ---- self-trade prevention -------------------------------------------------
TEST_F(BookTest, StpCancelRestingContinuesMatching) {
  book.add(limit(1, Side::Sell, 100, 5, /*owner*/ 7));
  book.add(limit(2, Side::Sell, 100, 5, /*owner*/ 8));
  take();
  book.add(stp(3, Side::Buy, 100, 5, 7, StpMode::CancelResting));
  EXPECT_EQ(take(), (std::vector<E>{accept(3), cancelled(1, 5, CancelReason::SelfTrade),
                                    trade(3, 2, 100, 5)}));
  EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(BookTest, StpCancelAggressorStopsAndLeavesResting) {
  book.add(limit(1, Side::Sell, 100, 5, 8));
  book.add(limit(2, Side::Sell, 100, 5, 7));
  book.add(limit(3, Side::Sell, 100, 5, 8));
  take();
  book.add(stp(4, Side::Buy, 100, 12, 7, StpMode::CancelAggressor));
  EXPECT_EQ(take(), (std::vector<E>{accept(4), trade(4, 1, 100, 5),
                                    cancelled(4, 7, CancelReason::SelfTrade)}));
  EXPECT_EQ(ids_at(Side::Sell, 100), (std::vector<OrderId>{2, 3}));
  EXPECT_FALSE(book.best_bid());
}

TEST_F(BookTest, StpCancelBoth) {
  book.add(limit(1, Side::Sell, 100, 5, 7));
  book.add(limit(2, Side::Sell, 100, 5, 8));
  take();
  book.add(stp(3, Side::Buy, 100, 5, 7, StpMode::CancelBoth));
  EXPECT_EQ(take(), (std::vector<E>{accept(3), cancelled(1, 5, CancelReason::SelfTrade),
                                    cancelled(3, 5, CancelReason::SelfTrade)}));
  EXPECT_EQ(ids_at(Side::Sell, 100), (std::vector<OrderId>{2}));
}

TEST_F(BookTest, StpNoneAllowsSelfTrade) {
  book.add(limit(1, Side::Sell, 100, 5, 7));
  take();
  book.add(stp(2, Side::Buy, 100, 5, 7, StpMode::None));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), trade(2, 1, 100, 5)}));
}

TEST_F(BookTest, StpIgnoresOtherOwners) {
  book.add(limit(1, Side::Sell, 100, 5, 8));
  take();
  book.add(stp(2, Side::Buy, 100, 5, 7, StpMode::CancelBoth));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), trade(2, 1, 100, 5)}));
}

// ---- iceberg --------------------------------------------------------------
TEST_F(BookTest, IcebergShowsOnlyPeak) {
  book.add(iceberg(1, Side::Sell, 100, 100, 10));
  EXPECT_EQ(book.volume_at(Side::Sell, 100), 10u);
  auto o = book.orders_at(Side::Sell, 100).at(0);
  EXPECT_EQ(o.displayed, 10u);
  EXPECT_EQ(o.hidden, 90u);
}

TEST_F(BookTest, IcebergRefillGoesToBackOfQueue) {
  book.add(iceberg(1, Side::Sell, 100, 25, 10));
  book.add(limit(2, Side::Sell, 100, 5));
  take();
  book.add(limit(3, Side::Buy, 100, 12));
  // 10 from the iceberg's peak, then it refills behind order 2.
  EXPECT_EQ(take(), (std::vector<E>{accept(3), trade(3, 1, 100, 10), trade(3, 2, 100, 2)}));
  EXPECT_EQ(ids_at(Side::Sell, 100), (std::vector<OrderId>{2, 1}));
  auto o = book.orders_at(Side::Sell, 100).at(1);
  EXPECT_EQ(o.displayed, 10u);
  EXPECT_EQ(o.hidden, 5u);
  EXPECT_EQ(book.volume_at(Side::Sell, 100), 13u);
}

TEST_F(BookTest, LargeAggressorDrainsLoneIcebergPeakByPeak) {
  book.add(iceberg(1, Side::Sell, 100, 25, 10));
  take();
  book.add(limit(2, Side::Buy, 100, 30));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), trade(2, 1, 100, 10), trade(2, 1, 100, 10),
                                    trade(2, 1, 100, 5)}));
  EXPECT_EQ(book.best_bid(), 100);
  EXPECT_EQ(book.volume_at(Side::Buy, 100), 5u);
  EXPECT_FALSE(book.best_ask());
}

TEST_F(BookTest, AggressiveIcebergTradesFullSizeThenRestsPeak) {
  book.add(limit(1, Side::Sell, 100, 30));
  take();
  book.add(iceberg(2, Side::Buy, 100, 50, 10));
  EXPECT_EQ(take(), (std::vector<E>{accept(2), trade(2, 1, 100, 30)}));
  auto o = book.orders_at(Side::Buy, 100).at(0);
  EXPECT_EQ(o.displayed, 10u);
  EXPECT_EQ(o.hidden, 10u);
}

TEST_F(BookTest, IcebergSizeDownTakesFromHiddenFirst) {
  book.add(iceberg(1, Side::Buy, 100, 50, 10));
  book.modify(1, 100, 15);
  auto o = book.orders_at(Side::Buy, 100).at(0);
  EXPECT_EQ(o.displayed, 10u);
  EXPECT_EQ(o.hidden, 5u);
  book.modify(1, 100, 4);
  o = book.orders_at(Side::Buy, 100).at(0);
  EXPECT_EQ(o.displayed, 4u);
  EXPECT_EQ(o.hidden, 0u);
  EXPECT_EQ(book.volume_at(Side::Buy, 100), 4u);
}

TEST_F(BookTest, IcebergCancelReportsDisplayedPlusHidden) {
  book.add(iceberg(1, Side::Buy, 100, 50, 10));
  take();
  book.cancel(1);
  EXPECT_EQ(take(), (std::vector<E>{cancelled(1, 50, CancelReason::User)}));
}

// ---- validation -----------------------------------------------------------
TEST_F(BookTest, RejectsInvalidOrders) {
  book.add(limit(1, Side::Buy, 100, 0));
  book.add(limit(2, Side::Buy, 0, 5));
  book.add(limit(3, Side::Buy, -5, 5));
  book.add({4, Side::Buy, OrderType::IOC, 100, 10, 5, 0, StpMode::None});
  book.add({5, Side::Buy, OrderType::Market, 0, 10, 5, 0, StpMode::None});
  book.add(iceberg(6, Side::Buy, 100, 10, 11));
  book.add(limit(7, Side::Buy, 100, 5));
  book.add(limit(7, Side::Sell, 200, 5));
  EXPECT_EQ(
      take(),
      (std::vector<E>{
          reject(1, RejectReason::ZeroQty), reject(2, RejectReason::InvalidPrice),
          reject(3, RejectReason::InvalidPrice), reject(4, RejectReason::IcebergNotLimit),
          reject(5, RejectReason::IcebergNotLimit), reject(6, RejectReason::InvalidDisplayQty),
          accept(7), reject(7, RejectReason::DuplicateId)}));
  EXPECT_EQ(book.order_count(), 1u);
}

TEST(BookTick, RejectsOffTickPrices) {
  RecordingListener rec;
  OrderBook<RecordingListener> book{rec, BookConfig{5}};
  book.add(limit(1, Side::Buy, 102, 1));
  book.add(limit(2, Side::Buy, 105, 1));
  ASSERT_EQ(rec.events.size(), 2u);
  EXPECT_EQ(rec.events[0], reject(1, RejectReason::InvalidPrice));
  EXPECT_EQ(rec.events[1], accept(2));
}

TEST_F(BookTest, DepthReportsLevelsBestFirst) {
  book.add(limit(1, Side::Buy, 98, 1));
  book.add(limit(2, Side::Buy, 100, 2));
  book.add(limit(3, Side::Buy, 100, 3));
  book.add(limit(4, Side::Buy, 99, 4));
  auto d = book.depth(Side::Buy, 2);
  ASSERT_EQ(d.size(), 2u);
  EXPECT_EQ(d[0].price, 100);
  EXPECT_EQ(d[0].qty, 5u);
  EXPECT_EQ(d[0].count, 2u);
  EXPECT_EQ(d[1].price, 99);
  auto info = book.find(4);
  ASSERT_TRUE(info);
  EXPECT_EQ(info.value().price, 99);
  EXPECT_EQ(info.value().side, Side::Buy);
  EXPECT_FALSE(book.find(77));
}

}  // namespace
}  // namespace lob
