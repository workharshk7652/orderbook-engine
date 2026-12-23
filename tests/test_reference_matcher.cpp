#include "reference_matcher.hpp"

#include <gtest/gtest.h>

namespace {

OrderEvent limit(uint64_t id, Side side, int64_t price, uint32_t quantity, uint64_t time = 1) {
    return {id, price, time, quantity, 1, side, OrderType::LIMIT};
}

void expect_trade(const Trade& actual, const Trade& expected) {
    EXPECT_EQ(actual.buy_order_id, expected.buy_order_id);
    EXPECT_EQ(actual.sell_order_id, expected.sell_order_id);
    EXPECT_EQ(actual.price, expected.price);
    EXPECT_EQ(actual.quantity, expected.quantity);
    EXPECT_EQ(actual.timestamp, expected.timestamp);
}

void expect_rejection(const ExecutionReport& report, RejectReason reason) {
    EXPECT_EQ(report.outcome.status, OrderStatus::REJECTED);
    EXPECT_EQ(report.outcome.reason, reason);
    EXPECT_EQ(report.outcome.remaining_qty, 0u);
    EXPECT_TRUE(report.trades.empty());
}

TEST(ReferenceMatcher, LimitSweepFollowsPriceThenArrivalAndStopsAtLimit) {
    ReferenceMatcher book;
    book.process_event(limit(1, Side::SELL, 105, 7));
    book.process_event(limit(9, Side::SELL, 101, 3, 50));
    book.process_event(limit(2, Side::SELL, 101, 4, 10));
    book.process_event(limit(3, Side::SELL, 103, 6));
    auto report = book.process_event(limit(4, Side::BUY, 104, 15, 60));
    ASSERT_EQ(report.trades.size(), 3u);
    expect_trade(report.trades[0], {4, 9, 101, 3, 60});
    expect_trade(report.trades[1], {4, 2, 101, 4, 60});
    expect_trade(report.trades[2], {4, 3, 103, 6, 60});
    EXPECT_EQ(report.outcome.status, OrderStatus::PARTIALLY_FILLED);
    EXPECT_EQ(report.outcome.remaining_qty, 2u);
    EXPECT_EQ(book.levels(Side::BUY).at(104), 2u);
    EXPECT_EQ(book.levels(Side::SELL).at(105), 7u);
    ASSERT_EQ(book.orders().size(), 2u);
    EXPECT_EQ(book.orders()[1].terms.quantity, 15u);
}

TEST(ReferenceMatcher, MarketSellConsumesHighestBidsAndExpires) {
    ReferenceMatcher book;
    book.process_event(limit(1, Side::BUY, 99, 5));
    book.process_event(limit(2, Side::BUY, 100, 2));
    auto report = book.process_event({3, 999, 42, 10, 1, Side::SELL, OrderType::MARKET});
    ASSERT_EQ(report.trades.size(), 2u);
    expect_trade(report.trades[0], {2, 3, 100, 2, 42});
    expect_trade(report.trades[1], {1, 3, 99, 5, 42});
    EXPECT_EQ(report.outcome.status, OrderStatus::EXPIRED);
    EXPECT_EQ(report.outcome.remaining_qty, 3u);
    EXPECT_TRUE(book.orders().empty());
    EXPECT_EQ(book.process_event(limit(3, Side::SELL, 101, 1)).outcome.status,
              OrderStatus::RESTING);
}

TEST(ReferenceMatcher, CancelReductionPreservesPriorityAndExactRemovalFreesId) {
    ReferenceMatcher book;
    book.process_event(limit(1, Side::SELL, 100, 10));
    book.process_event(limit(2, Side::SELL, 100, 4));
    ASSERT_TRUE(book.cancel_order(1, 6));
    EXPECT_FALSE(book.cancel_order(1, 5));
    EXPECT_FALSE(book.cancel_order(1, 0));
    EXPECT_FALSE(book.cancel_order(99));
    EXPECT_EQ(book.levels(Side::SELL).at(100), 8u);
    auto report = book.process_event({3, 0, 9, 5, 1, Side::BUY, OrderType::MARKET});
    ASSERT_EQ(report.trades.size(), 2u);
    expect_trade(report.trades[0], {3, 1, 100, 4, 9});
    expect_trade(report.trades[1], {3, 2, 100, 1, 9});
    EXPECT_EQ(report.outcome.status, OrderStatus::FILLED);
    EXPECT_TRUE(book.cancel_order(2, 3));
    EXPECT_TRUE(book.levels(Side::SELL).empty());
    EXPECT_EQ(book.process_event(limit(2, Side::BUY, 101, 1)).outcome.status,
              OrderStatus::RESTING);
}

TEST(ReferenceMatcher, InvalidEventsAndCrossSymbolCancelDoNotMutateState) {
    ReferenceMatcher book;
    auto event = limit(1, Side::BUY, 100, 5);
    auto invalid = limit(9, Side::BUY, -1, 5);
    invalid.symbol_id = 2;
    expect_rejection(book.process_event(invalid), RejectReason::INVALID_PRICE);
    ASSERT_EQ(book.process_event(event).outcome.status, OrderStatus::RESTING);
    expect_rejection(book.process_event(limit(1, Side::SELL, 99, 2)), RejectReason::DUPLICATE_ID);
    expect_rejection(book.process_event(limit(2, Side::SELL, 99, 0)), RejectReason::INVALID_QUANTITY);
    invalid = event;
    invalid.side = static_cast<Side>(9);
    expect_rejection(book.process_event(invalid), RejectReason::INVALID_SIDE);
    invalid.type = static_cast<OrderType>(9);
    expect_rejection(book.process_event(invalid), RejectReason::INVALID_TYPE);
    auto cancel = limit(1, Side::SELL, 0, 1);
    cancel.type = OrderType::CANCEL;
    cancel.symbol_id = 2;
    expect_rejection(book.process_event(cancel), RejectReason::SYMBOL_MISMATCH);
    EXPECT_EQ(book.levels(Side::BUY).at(100), 5u);
    cancel.symbol_id = 1;
    EXPECT_EQ(book.process_event(cancel).outcome.status, OrderStatus::CANCELLED);
    EXPECT_TRUE(book.orders().empty());
    expect_rejection(book.process_event(cancel), RejectReason::UNKNOWN_ID);
}

TEST(ReferenceMatcher, EmptyMarketExpiryStillBindsSymbol) {
    ReferenceMatcher book;
    auto report = book.process_event({1, 0, 0, 5, 2, Side::BUY, OrderType::MARKET});
    EXPECT_EQ(report.outcome.status, OrderStatus::EXPIRED);
    EXPECT_EQ(report.outcome.remaining_qty, 5u);
    EXPECT_TRUE(report.trades.empty());
    expect_rejection(book.process_event(limit(1, Side::BUY, 100, 1)), RejectReason::SYMBOL_MISMATCH);
}

TEST(ReferenceMatcher, NoOpAndReductionAfterFillPreserveTimestampAndPosition) {
    ReferenceMatcher book;
    book.process_event(limit(1, Side::BUY, 100, 10, 5));
    book.process_event(limit(2, Side::BUY, 100, 5, 6));
    book.process_event(limit(3, Side::SELL, 99, 4));
    ASSERT_TRUE(book.modify_order(1, 100, 6, 7));
    ASSERT_EQ(book.orders().size(), 2u);
    EXPECT_EQ(book.orders()[0].terms.quantity, 10u);
    ASSERT_TRUE(book.modify_order(1, 100, 3, 8));
    EXPECT_EQ(book.orders()[0].terms.timestamp, 5u);
    EXPECT_EQ(book.orders()[0].terms.quantity, 3u);
    auto report = book.process_event(limit(4, Side::SELL, 99, 4, 9));
    ASSERT_EQ(report.trades.size(), 2u);
    expect_trade(report.trades[0], {1, 4, 100, 3, 9});
    expect_trade(report.trades[1], {2, 4, 100, 1, 9});
}

TEST(ReferenceMatcher, IncreaseAndRepricingJoinDestinationTail) {
    ReferenceMatcher book;
    book.process_event(limit(1, Side::BUY, 100, 2));
    book.process_event(limit(2, Side::BUY, 100, 3));
    book.process_event(limit(3, Side::BUY, 99, 4));
    ASSERT_TRUE(book.cancel_order(1, 1));
    ASSERT_TRUE(book.modify_order(1, 100, 2, 20));
    ASSERT_TRUE(book.modify_order(3, 100, 4, 21));
    ASSERT_EQ(book.orders().size(), 3u);
    EXPECT_EQ(book.orders()[1].terms.timestamp, 20u);
    EXPECT_EQ(book.orders()[2].terms.timestamp, 21u);
    auto report = book.process_event(limit(4, Side::SELL, 100, 9, 22));
    ASSERT_EQ(report.trades.size(), 3u);
    expect_trade(report.trades[0], {2, 4, 100, 3, 22});
    expect_trade(report.trades[1], {1, 4, 100, 2, 22});
    expect_trade(report.trades[2], {3, 4, 100, 4, 22});
}

TEST(ReferenceMatcher, InvalidAmendmentsPreserveOrderAndRepricingCanCross) {
    ReferenceMatcher book(2);
    book.process_event(limit(1, Side::BUY, 95, 2));
    book.process_event(limit(2, Side::SELL, 100, 3));
    EXPECT_FALSE(book.modify_order(99, 101, 5, 10));
    EXPECT_FALSE(book.modify_order(1, 0, 5, 10));
    EXPECT_FALSE(book.modify_order(1, 101, 0, 10));
    EXPECT_EQ(book.levels(Side::BUY).at(95), 2u);
    auto trades = book.modify_order(1, 101, 5, 11);
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 1u);
    expect_trade(trades->front(), {1, 2, 100, 3, 11});
    EXPECT_TRUE(book.levels(Side::SELL).empty());
    EXPECT_EQ(book.levels(Side::BUY).at(101), 2u);
}

TEST(ReferenceMatcher, CapacityAppliesOnlyToRestingRemainders) {
    ReferenceMatcher book(1);
    book.process_event(limit(1, Side::BUY, 100, 5));
    expect_rejection(book.process_event(limit(2, Side::SELL, 101, 1)), RejectReason::POOL_EXHAUSTED);
    auto fill = book.process_event(limit(2, Side::SELL, 100, 2));
    EXPECT_EQ(fill.outcome.status, OrderStatus::FILLED);
    auto sweep = book.process_event(limit(3, Side::SELL, 99, 6));
    ASSERT_EQ(sweep.trades.size(), 1u);
    expect_trade(sweep.trades.front(), {1, 3, 100, 3, 1});
    EXPECT_EQ(book.levels(Side::SELL).at(99), 3u);
}

TEST(ReferenceMatcher, LevelTotalsUseWideArithmetic) {
    ReferenceMatcher book;
    book.process_event(limit(1, Side::SELL, 100, UINT32_MAX));
    book.process_event(limit(2, Side::SELL, 100, UINT32_MAX));
    EXPECT_EQ(book.levels(Side::SELL).at(100), 8'589'934'590ULL);
    ASSERT_TRUE(book.cancel_order(2));
    EXPECT_EQ(book.levels(Side::SELL).at(100), UINT32_MAX);
}

}  // namespace
