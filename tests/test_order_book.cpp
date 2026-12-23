
#include "order_book.hpp"
#include <gtest/gtest.h>

// helper — build an order quickly
Order make_order(uint64_t id, Side side, int64_t price,
                 uint32_t qty, uint64_t ts = 0) {
    Order o{};
    o.id            = id;
    o.side          = side;
    o.type          = OrderType::LIMIT;
    o.price         = price;
    o.quantity      = qty;
    o.remaining_qty = qty;
    o.timestamp     = ts;
    return o;
}

// ---- Test 1: no match when spread exists ----
TEST(OrderBook, NoMatchWhenSpreadExists) {
    OrderBook book;
    Order b = make_order(1, Side::BUY,  180000, 100);
    Order a = make_order(2, Side::SELL, 180100, 100);

    auto t1 = book.add_order(&b);
    auto t2 = book.add_order(&a);

    // bid=₹1800.00, ask=₹1801.00 — no cross, no trade
    EXPECT_EQ(t1.size(), 0);
    EXPECT_EQ(t2.size(), 0);
}

// ---- Test 2: exact price match — full fill ----
TEST(OrderBook, ExactPriceFullFill) {
    OrderBook book;
    Order b = make_order(1, Side::BUY,  180050, 100);
    Order a = make_order(2, Side::SELL, 180050, 100);

    book.add_order(&b);
    auto trades = book.add_order(&a);

    ASSERT_EQ(trades.size(), 1);
    EXPECT_EQ(trades[0].quantity, 100);
    EXPECT_EQ(trades[0].price,    180050);
    EXPECT_EQ(trades[0].buy_order_id,  1);
    EXPECT_EQ(trades[0].sell_order_id, 2);
}

// ---- Test 3: partial fill — buyer has more qty ----
TEST(OrderBook, PartialFillBuyerRemains) {
    OrderBook book;
    Order b = make_order(1, Side::BUY,  180050, 200);  // wants 200
    Order a = make_order(2, Side::SELL, 180050, 60);   // only 60 available

    book.add_order(&b);
    auto trades = book.add_order(&a);

    // 60 matched, buyer still has 140 remaining
    ASSERT_EQ(trades.size(), 1);
    EXPECT_EQ(trades[0].quantity, 60);
    EXPECT_EQ(b.remaining_qty,    140);   // buyer partially filled
    EXPECT_EQ(a.remaining_qty,    0);     // seller fully filled
}

// ---- Test 4: partial fill — seller has more qty ----
TEST(OrderBook, PartialFillSellerRemains) {
    OrderBook book;
    Order b = make_order(1, Side::BUY,  180050, 60);
    Order a = make_order(2, Side::SELL, 180050, 200);

    book.add_order(&b);
    auto trades = book.add_order(&a);

    ASSERT_EQ(trades.size(), 1);
    EXPECT_EQ(trades[0].quantity, 60);
    EXPECT_EQ(b.remaining_qty,    0);
    EXPECT_EQ(a.remaining_qty,    140);
}

// ---- Test 5: price-time priority — earlier order fills first ----
TEST(OrderBook, TimePriority) {
    OrderBook book;
    // two buyers at same price — b1 arrives first
    Order b1 = make_order(1, Side::BUY, 180050, 100, /*ts=*/1000);
    Order b2 = make_order(2, Side::BUY, 180050, 100, /*ts=*/2000);
    Order a  = make_order(3, Side::SELL,180050, 100, /*ts=*/3000);

    book.add_order(&b1);
    book.add_order(&b2);
    auto trades = book.add_order(&a);

    // b1 should fill (arrived earlier), not b2
    ASSERT_EQ(trades.size(), 1);
    EXPECT_EQ(trades[0].buy_order_id, 1);   // b1 filled
    EXPECT_EQ(b1.remaining_qty, 0);
    EXPECT_EQ(b2.remaining_qty, 100);        // b2 untouched
}

// ---- Test 6: cancel order ----
TEST(OrderBook, CancelOrder) {
    OrderBook book;
    Order b = make_order(1, Side::BUY, 180050, 100);
    Order a = make_order(2, Side::SELL,180050, 100);

    book.add_order(&b);
    book.cancel_order(1);   // cancel the buy order

    // now add matching sell — should NOT trade (buy was cancelled)
    auto trades = book.add_order(&a);
    EXPECT_EQ(trades.size(), 0);
}

// ---- Test 7: market crosses multiple price levels ----
TEST(OrderBook, MultiLevelMatch) {
    OrderBook book;
    // two sellers at different prices
    Order a1 = make_order(1, Side::SELL, 180050, 50);
    Order a2 = make_order(2, Side::SELL, 180100, 50);
    // buyer willing to pay ₹1801.00 — should match both
    Order b  = make_order(3, Side::BUY,  180100, 100);

    book.add_order(&a1);
    book.add_order(&a2);
    auto trades = book.add_order(&b);

    // should get 2 trades — one at each price level
    EXPECT_EQ(trades.size(), 2);
    EXPECT_EQ(b.remaining_qty, 0);   // buyer fully filled
}

// ---- Test 8: Order struct fits in one cache line ----
TEST(OrderBook, OrderFitsInCacheLine) {
    EXPECT_LE(sizeof(Order), 64u);
}

TEST(OrderBook, IncomingSellCrossesRestingBid) {
    OrderBook book;

    Order buy = make_order(1, Side::BUY, 50500, 100, 1000);
    Order sell = make_order(2, Side::SELL, 50000, 100, 2000);

    book.add_order(&buy);
    auto trades = book.add_order(&sell);

    ASSERT_EQ(trades.size(), 1);
    EXPECT_EQ(trades[0].price, 50500);
    EXPECT_EQ(trades[0].quantity, 100);
    EXPECT_EQ(trades[0].timestamp, 2000);
}

TEST(OrderBook, RejectDuplicateActiveID) {
    OrderBook book;

    Order a = make_order(1, Side::BUY, 500, 100);
    Order b = make_order(1, Side::BUY, 500, 200);
    Order c = make_order(2, Side::SELL, 500, 300);

    book.add_order(&a);
    book.add_order(&b);

    auto trades = book.add_order(&c);

    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 100u);

    EXPECT_EQ(a.remaining_qty, 0u);
    EXPECT_EQ(b.remaining_qty, 200u);
    EXPECT_EQ(c.remaining_qty, 200u);
}

TEST(OrderBook, RejectZeroQuantity) {
    OrderBook book;

    Order b = make_order(1, Side::BUY, 500, 0);
    Order a = make_order(2, Side::SELL, 500, 100);

    book.add_order(&b);
    auto trades = book.add_order(&a);

    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(a.remaining_qty, 100u);
}

TEST(OrderBook, RejectInvalidLimitPrice) {
    OrderBook book;

    Order a = make_order(1, Side::SELL, 0, 100);
    Order b = make_order(2, Side::BUY, 500, 100);

    book.add_order(&a);
    auto trades = book.add_order(&b);

    EXPECT_TRUE(trades.empty());
    EXPECT_EQ(b.remaining_qty, 100u);
}

TEST(OrderBook, BuySweepsAndRests) {
    OrderBook book;

    Order a = make_order(1, Side::SELL, 500, 40);
    Order b = make_order(2, Side::SELL, 500, 60);
    Order c = make_order(3, Side::SELL, 501, 50);
    Order d = make_order(4, Side::SELL, 502, 100);
    Order e = make_order(5, Side::BUY, 501, 200);

    book.add_order(&d);
    book.add_order(&c);
    book.add_order(&a);
    book.add_order(&b);

    auto trades = book.add_order(&e);

    ASSERT_EQ(trades.size(), 3u);

    EXPECT_EQ(trades[0].sell_order_id, 1u);
    EXPECT_EQ(trades[0].quantity, 40u);
    EXPECT_EQ(trades[0].price, 500);

    EXPECT_EQ(trades[1].sell_order_id, 2u);
    EXPECT_EQ(trades[1].quantity, 60u);

    EXPECT_EQ(trades[2].sell_order_id, 3u);
    EXPECT_EQ(trades[2].quantity, 50u);
    EXPECT_EQ(trades[2].price, 501);

    EXPECT_EQ(e.remaining_qty, 50u);
    EXPECT_EQ(d.remaining_qty, 100u);

    Order f = make_order(6, Side::SELL, 500, 50);
    auto next = book.add_order(&f);

    ASSERT_EQ(next.size(), 1u);
    EXPECT_EQ(next[0].buy_order_id, 5u);
    EXPECT_EQ(next[0].price, 501);
    EXPECT_EQ(next[0].quantity, 50u);
    EXPECT_TRUE(e.is_filled());
}

TEST(OrderBook, SellSweepsAndCancels) {
    OrderBook book;

    Order a = make_order(1, Side::BUY, 500, 50);
    Order b = make_order(2, Side::BUY, 501, 60);
    Order c = make_order(3, Side::BUY, 502, 100);
    Order d = make_order(4, Side::SELL, 501, 200);

    book.add_order(&a);
    book.add_order(&b);
    book.add_order(&c);

    auto trades = book.add_order(&d);

    ASSERT_EQ(trades.size(), 2u);

    EXPECT_EQ(trades[0].buy_order_id, 3u);
    EXPECT_EQ(trades[0].price, 502);
    EXPECT_EQ(trades[0].quantity, 100u);

    EXPECT_EQ(trades[1].buy_order_id, 2u);
    EXPECT_EQ(trades[1].price, 501);
    EXPECT_EQ(trades[1].quantity, 60u);

    EXPECT_EQ(d.remaining_qty, 40u);
    EXPECT_EQ(a.remaining_qty, 50u);

    book.cancel_order(4);

    Order e = make_order(5, Side::BUY, 501, 40);
    EXPECT_TRUE(book.add_order(&e).empty());
}

TEST(OrderBook, CancelWithinLevel) {
    OrderBook book;

    Order a = make_order(1, Side::BUY, 500, 10);
    Order b = make_order(2, Side::BUY, 500, 20);
    Order c = make_order(3, Side::BUY, 500, 30);
    Order d = make_order(4, Side::BUY, 500, 40);
    Order e = make_order(5, Side::BUY, 500, 50);

    book.add_order(&a);
    book.add_order(&b);
    book.add_order(&c);
    book.add_order(&d);
    book.add_order(&e);

    book.cancel_order(3);
    book.cancel_order(1);
    book.cancel_order(5);

    Order f = make_order(6, Side::SELL, 500, 100);
    auto trades = book.add_order(&f);

    ASSERT_EQ(trades.size(), 2u);

    EXPECT_EQ(trades[0].buy_order_id, 2u);
    EXPECT_EQ(trades[0].quantity, 20u);

    EXPECT_EQ(trades[1].buy_order_id, 4u);
    EXPECT_EQ(trades[1].quantity, 40u);

    EXPECT_EQ(f.remaining_qty, 40u);
}

TEST(OrderBook, RecreatePriceLevel) {
    OrderBook book;

    Order a = make_order(1, Side::SELL, 500, 100);

    book.add_order(&a);
    book.cancel_order(1);
    book.cancel_order(1);

    Order b = make_order(1, Side::SELL, 500, 200);
    book.add_order(&b);

    Order c = make_order(2, Side::BUY, 500, 200);
    auto trades = book.add_order(&c);

    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].sell_order_id, 1u);
    EXPECT_EQ(trades[0].quantity, 200u);

    book.cancel_order(1);

    Order d = make_order(3, Side::BUY, 500, 100);
    EXPECT_TRUE(book.add_order(&d).empty());
}

TEST(OrderBook, CancelAfterBookGrowth) {
    std::vector<Order> orders(4096);
    OrderBook book;

    Order a = make_order(1, Side::BUY, 500, 100);
    book.add_order(&a);

    for (size_t i = 0; i < orders.size(); ++i) {
        orders[i] = make_order(i + 2, Side::BUY, 1000 + i, 10);
        book.add_order(&orders[i]);
    }

    book.cancel_order(1);

    for (const auto& o : orders)
        book.cancel_order(o.id);

    Order b = make_order(5000, Side::SELL, 500, 100);

    EXPECT_TRUE(book.add_order(&b).empty());
    EXPECT_EQ(b.remaining_qty, 100u);
}

TEST(OrderBook, MarketBuySweepsInPriceTimeOrder) {
    OrderBook book;
    Order high = make_order(1, Side::SELL, 501, 50);
    Order first = make_order(2, Side::SELL, 500, 10);
    Order second = make_order(3, Side::SELL, 500, 20);
    Order buy = make_order(4, Side::BUY, 0, 40, 1000);
    buy.type = OrderType::MARKET;

    book.add_order(&high);
    book.add_order(&first);
    book.add_order(&second);
    auto trades = book.add_order(&buy);

    ASSERT_EQ(trades.size(), 3u);
    EXPECT_EQ(trades[0].sell_order_id, 2u);
    EXPECT_EQ(trades[0].price, 500);
    EXPECT_EQ(trades[0].quantity, 10u);
    EXPECT_EQ(trades[1].sell_order_id, 3u);
    EXPECT_EQ(trades[1].quantity, 20u);
    EXPECT_EQ(trades[2].sell_order_id, 1u);
    EXPECT_EQ(trades[2].price, 501);
    EXPECT_EQ(trades[2].quantity, 10u);
    EXPECT_EQ(trades[2].timestamp, 1000u);
    EXPECT_EQ(high.remaining_qty, 40u);
    EXPECT_TRUE(buy.is_filled());
}

TEST(OrderBook, MarketSellExpiresAfterExhaustingBids) {
    OrderBook book;
    Order low = make_order(1, Side::BUY, 500, 10);
    Order high = make_order(2, Side::BUY, 501, 20);
    Order sell = make_order(3, Side::SELL, 600, 50);
    sell.type = OrderType::MARKET;

    book.add_order(&low);
    book.add_order(&high);
    auto trades = book.add_order(&sell);

    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].buy_order_id, 2u);
    EXPECT_EQ(trades[0].price, 501);
    EXPECT_EQ(trades[0].quantity, 20u);
    EXPECT_EQ(trades[1].buy_order_id, 1u);
    EXPECT_EQ(trades[1].price, 500);
    EXPECT_EQ(trades[1].quantity, 10u);
    EXPECT_EQ(sell.remaining_qty, 20u);

    Order bid = make_order(4, Side::BUY, 600, 20);
    EXPECT_TRUE(book.add_order(&bid).empty());
    Order replacement = make_order(3, Side::SELL, 600, 20);
    auto next = book.add_order(&replacement);
    ASSERT_EQ(next.size(), 1u);
    EXPECT_EQ(next[0].quantity, 20u);
}

TEST(OrderBook, MarketOrderExpiresOnEmptyBook) {
    OrderBook book;
    Order buy = make_order(1, Side::BUY, 500, 10);
    buy.type = OrderType::MARKET;
    EXPECT_TRUE(book.add_order(&buy).empty());
    EXPECT_EQ(buy.remaining_qty, 10u);

    Order sell = make_order(2, Side::SELL, 500, 10);
    EXPECT_TRUE(book.add_order(&sell).empty());
    auto trades = book.add_order(&buy);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_TRUE(buy.is_filled());
}

TEST(OrderBook, LevelQuantityExceedsUint32Max) {
    PriceLevel level;
    Order first = make_order(1, Side::BUY, 500, UINT32_MAX);
    Order second = make_order(2, Side::BUY, 500, 10);

    level.push_back(&first);
    level.push_back(&second);
    EXPECT_EQ(level.total_qty, uint64_t{UINT32_MAX} + 10);
    level.remove(&second);
    EXPECT_EQ(level.total_qty, UINT32_MAX);
    level.remove(&first);
    EXPECT_EQ(level.total_qty, 0u);
}

TEST(OrderBook, PartialCancelPreservesPriorityAndLevelTotal) {
    OrderBook book;
    Order first = make_order(1, Side::BUY, 500, 100);
    Order second = make_order(2, Side::BUY, 500, 50);
    book.add_order(&first);
    book.add_order(&second);

    ASSERT_TRUE(book.cancel_order(1, 40));
    EXPECT_EQ(first.quantity, 100u);
    EXPECT_EQ(first.remaining_qty, 60u);

    testing::internal::CaptureStdout();
    book.print_book();
    EXPECT_NE(testing::internal::GetCapturedStdout().find("qty=110\n"), std::string::npos);

    Order sell = make_order(3, Side::SELL, 500, 70);
    auto trades = book.add_order(&sell);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].buy_order_id, 1u);
    EXPECT_EQ(trades[0].quantity, 60u);
    EXPECT_EQ(trades[1].buy_order_id, 2u);
    EXPECT_EQ(second.remaining_qty, 40u);
}

TEST(OrderBook, RejectInvalidCancellationAfterFill) {
    OrderBook book;
    Order ask = make_order(1, Side::SELL, 500, 100);
    Order buy = make_order(2, Side::BUY, 500, 60);
    book.add_order(&ask);
    book.add_order(&buy);

    EXPECT_FALSE(book.cancel_order(99, 10));
    EXPECT_FALSE(book.cancel_order(1, 0));
    EXPECT_FALSE(book.cancel_order(1, 41));
    EXPECT_EQ(ask.remaining_qty, 40u);

    ASSERT_TRUE(book.cancel_order(1, 15));
    Order next = make_order(3, Side::BUY, 500, 50);
    auto trades = book.add_order(&next);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 25u);
}

TEST(OrderBook, ExactCancellationRemovesLevelAndReleasesID) {
    OrderBook book;
    Order ask = make_order(1, Side::SELL, 500, 100);
    book.add_order(&ask);
    ASSERT_TRUE(book.cancel_order(1, 30));
    ASSERT_TRUE(book.cancel_order(1, 70));
    EXPECT_EQ(ask.remaining_qty, 0u);
    EXPECT_FALSE(book.cancel_order(1));

    Order buy = make_order(2, Side::BUY, 500, 50);
    EXPECT_TRUE(book.add_order(&buy).empty());
    Order replacement = make_order(1, Side::SELL, 500, 50);
    auto trades = book.add_order(&replacement);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 50u);
}

TEST(OrderBook, CancelEventRemovesRemainingOrderAfterReduction) {
    OrderBook book;
    Order bid = make_order(1, Side::BUY, 500, 100);
    book.add_order(&bid);
    ASSERT_TRUE(book.cancel_order(1, 30));

    Order cancel{};
    cancel.type = OrderType::CANCEL;
    cancel.id = bid.id;
    EXPECT_TRUE(book.add_order(&cancel).empty());
    EXPECT_EQ(bid.remaining_qty, 70u);
    EXPECT_FALSE(book.cancel_order(bid.id));
}

TEST(OrderBook, ModifyReductionKeepsPriorityAfterFill) {
    OrderBook book;
    Order a = make_order(1, Side::BUY, 500, 100, 10);
    Order b = make_order(2, Side::BUY, 500, 40, 20);
    Order sell = make_order(3, Side::SELL, 500, 60);
    book.add_order(&a);
    book.add_order(&b);
    book.add_order(&sell);

    auto result = book.modify_order(1, 500, 30, 30);
    ASSERT_TRUE(result);
    EXPECT_TRUE(result->empty());
    EXPECT_EQ(a.timestamp, 10u);
    EXPECT_EQ(a.remaining_qty, 30u);

    Order next = make_order(4, Side::SELL, 500, 35);
    auto trades = book.add_order(&next);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].buy_order_id, 1u);
    EXPECT_EQ(trades[0].quantity, 30u);
    EXPECT_EQ(b.remaining_qty, 35u);
    EXPECT_FALSE(book.cancel_order(1));
}

TEST(OrderBook, ModifyIncreaseMovesBehindExistingOrders) {
    OrderBook book;
    Order a = make_order(1, Side::SELL, 500, 100, 10);
    Order b = make_order(2, Side::SELL, 500, 20, 20);
    book.add_order(&a);
    book.add_order(&b);
    ASSERT_TRUE(book.cancel_order(1, 70));

    ASSERT_TRUE(book.modify_order(1, 500, 40, 30));
    EXPECT_EQ(a.timestamp, 30u);
    EXPECT_EQ(a.quantity, 40u);
    testing::internal::CaptureStdout();
    book.print_book();
    EXPECT_NE(testing::internal::GetCapturedStdout().find("qty=60\n"), std::string::npos);

    Order buy = make_order(3, Side::BUY, 500, 25);
    auto trades = book.add_order(&buy);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].sell_order_id, 2u);
    EXPECT_EQ(trades[1].sell_order_id, 1u);
    EXPECT_EQ(a.remaining_qty, 35u);
    EXPECT_TRUE(book.cancel_order(1));
}

TEST(OrderBook, ModifyPriceJoinsTailOfDestinationLevel) {
    OrderBook book;
    Order a = make_order(1, Side::BUY, 501, 50, 10);
    Order b = make_order(2, Side::BUY, 500, 20, 20);
    book.add_order(&a);
    book.add_order(&b);
    auto result = book.modify_order(1, 500, 30, 30);
    ASSERT_TRUE(result);
    EXPECT_TRUE(result->empty());
    EXPECT_EQ(a.price, 500);
    EXPECT_EQ(a.timestamp, 30u);

    Order sell = make_order(3, Side::SELL, 500, 25);
    auto trades = book.add_order(&sell);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].buy_order_id, 2u);
    EXPECT_EQ(trades[1].buy_order_id, 1u);
    EXPECT_EQ(a.remaining_qty, 25u);
    EXPECT_TRUE(book.cancel_order(1));
}

TEST(OrderBook, ModifyPriceCrossesAndRestsResidual) {
    OrderBook book;
    Order ask = make_order(1, Side::SELL, 510, 50);
    Order bid = make_order(2, Side::BUY, 505, 30);
    book.add_order(&ask);
    book.add_order(&bid);

    auto trades = book.modify_order(1, 500, 40, 100);
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 1u);
    EXPECT_EQ(trades->front().price, 505);
    EXPECT_EQ(trades->front().timestamp, 100u);
    EXPECT_EQ(trades->front().quantity, 30u);
    EXPECT_EQ(ask.remaining_qty, 10u);
    EXPECT_FALSE(book.cancel_order(2));

    Order next = make_order(3, Side::BUY, 500, 10);
    auto fills = book.add_order(&next);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].sell_order_id, 1u);
    EXPECT_EQ(fills[0].price, 500);
    EXPECT_FALSE(book.cancel_order(1));
}

TEST(OrderBook, ModifyPriceFullFillReleasesID) {
    OrderBook book;
    Order bid = make_order(1, Side::BUY, 490, 10);
    Order ask = make_order(2, Side::SELL, 500, 20);
    book.add_order(&bid);
    book.add_order(&ask);
    auto trades = book.modify_order(1, 501, 10, 100);
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 1u);
    EXPECT_TRUE(bid.is_filled());
    EXPECT_FALSE(book.cancel_order(1));
    Order replacement = make_order(1, Side::BUY, 500, 10);
    EXPECT_EQ(book.add_order(&replacement).size(), 1u);
}

TEST(OrderBook, ModifyInvalidAndUnchangedRequestsPreserveBook) {
    OrderBook book;
    Order a = make_order(1, Side::BUY, 500, 20, 10);
    Order b = make_order(2, Side::BUY, 500, 10, 20);
    book.add_order(&a);
    book.add_order(&b);
    EXPECT_FALSE(book.modify_order(99, 500, 10, 30));
    EXPECT_FALSE(book.modify_order(1, 0, 10, 30));
    EXPECT_FALSE(book.modify_order(1, 501, 0, 30));
    EXPECT_EQ(a.price, 500);
    EXPECT_EQ(a.remaining_qty, 20u);
    ASSERT_TRUE(book.modify_order(1, 500, 20, 30));
    EXPECT_EQ(a.timestamp, 10u);
    Order sell = make_order(3, Side::SELL, 500, 20);
    auto trades = book.add_order(&sell);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].buy_order_id, 1u);
}

TEST(OrderBook, InvariantsAcrossMixedEvents) {
    OrderBook book;
    Order a = make_order(1, Side::SELL, 500, 10);
    Order b = make_order(2, Side::SELL, 500, 20);
    Order c = make_order(3, Side::SELL, 501, 40);
    Order bid = make_order(4, Side::BUY, 490, 60);
    ASSERT_TRUE(book.check_invariants());
    for (Order* o : {&c, &a, &b, &bid}) {
        ASSERT_TRUE(book.add_order(o).empty());
        ASSERT_TRUE(book.check_invariants());
    }

    ASSERT_TRUE(book.cancel_order(2, 5));
    ASSERT_TRUE(book.check_invariants());
    ASSERT_TRUE(book.modify_order(1, 500, 15, 10));
    ASSERT_TRUE(book.check_invariants());
    auto trades = book.modify_order(4, 501, 50, 20);
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 3u);
    EXPECT_EQ((*trades)[0].sell_order_id, 2u);
    EXPECT_EQ((*trades)[1].sell_order_id, 1u);
    EXPECT_EQ((*trades)[2].sell_order_id, 3u);
    for (const auto& trade : *trades)
        EXPECT_GT(trade.quantity, 0u);
    EXPECT_EQ(c.remaining_qty, 20u);
    ASSERT_TRUE(book.check_invariants());
    EXPECT_FALSE(book.cancel_order(4));

    Order cancel{};
    cancel.type = OrderType::CANCEL;
    cancel.id = 3;
    EXPECT_TRUE(book.add_order(&cancel).empty());
    ASSERT_TRUE(book.check_invariants());
    EXPECT_FALSE(book.cancel_order(3));
    Order market = make_order(5, Side::BUY, 0, 10);
    market.type = OrderType::MARKET;
    EXPECT_TRUE(book.add_order(&market).empty());
    EXPECT_FALSE(book.cancel_order(5));
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBook, InvariantsDetectBrokenLinksTotalsAndIndex) {
    OrderBook book;
    Order a = make_order(1, Side::BUY, 500, 10);
    Order b = make_order(2, Side::BUY, 500, 20);
    book.add_order(&a);
    book.add_order(&b);
    ASSERT_TRUE(book.check_invariants());

    b.prev = nullptr;
    EXPECT_FALSE(book.check_invariants());
    b.prev = &a;
    b.next = &a;
    EXPECT_FALSE(book.check_invariants());
    b.next = nullptr;
    --a.remaining_qty;
    EXPECT_FALSE(book.check_invariants());
    ++a.remaining_qty;
    b.id = a.id;
    EXPECT_FALSE(book.check_invariants());
    b.id = 2;
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBook, InvalidEventsLeaveRestingOrdersIntact) {
    OrderBook book;
    Order bid = make_order(1, Side::BUY, 500, 10);
    book.add_order(&bid);
    EXPECT_TRUE(book.add_order(nullptr).empty());
    ASSERT_TRUE(book.check_invariants());

    Order invalid = make_order(2, Side::SELL, 500, 10);
    auto reject = [&] {
        EXPECT_TRUE(book.add_order(&invalid).empty());
        EXPECT_EQ(bid.remaining_qty, 10u);
        EXPECT_FALSE(book.cancel_order(2));
        EXPECT_TRUE(book.check_invariants());
    };
    invalid.side = static_cast<Side>(99);
    reject();
    invalid.side = Side::SELL;
    invalid.type = static_cast<OrderType>(99);
    reject();
    invalid.type = OrderType::LIMIT;
    invalid.price = -1;
    reject();
    invalid.price = 500;
    invalid.remaining_qty = 9;
    reject();
    invalid.remaining_qty = 11;
    reject();
    invalid.remaining_qty = 10;
    EXPECT_EQ(book.add_order(&invalid).size(), 1u);
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBook, SymbolBindingSurvivesEmptyBook) {
    OrderBook book;
    Order invalid = make_order(1, Side::BUY, -1, 10);
    book.add_order(&invalid);
    Order bid = make_order(1, Side::BUY, 500, 10);
    bid.symbol_id = 7;
    book.add_order(&bid);
    Order other = make_order(2, Side::SELL, 500, 10);
    EXPECT_TRUE(book.add_order(&other).empty());
    other.type = OrderType::MARKET;
    EXPECT_TRUE(book.add_order(&other).empty());
    other.id = 1;
    other.type = OrderType::CANCEL;
    book.add_order(&other);
    EXPECT_EQ(bid.remaining_qty, 10u);
    ASSERT_TRUE(book.check_invariants());
    ASSERT_TRUE(book.cancel_order(1));

    other.type = OrderType::LIMIT;
    book.add_order(&other);
    EXPECT_FALSE(book.cancel_order(1));
    other.symbol_id = 7;
    book.add_order(&other);
    EXPECT_TRUE(book.cancel_order(1));
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBook, DisplayPreservesFourDecimalPrices) {
    auto bid = make_order(1, Side::BUY, 5850001, 10);
    OrderBook book;
    book.add_order(&bid);
    testing::internal::CaptureStdout();
    book.print_book();
    auto output = testing::internal::GetCapturedStdout();
    EXPECT_NE(output.find("585.0001  qty=10"), std::string::npos);
}

TEST(OrderBook, DisplayShowsFiveLowestAsks) {
    OrderBook book;
    Order asks[6]{};
    for (size_t i = 0; i < 6; ++i) {
        asks[i] = make_order(i + 1, Side::SELL, 600 - 100 * i, 6 - i);
        book.add_order(&asks[i]);
        ASSERT_TRUE(book.check_invariants());
    }
    testing::internal::CaptureStdout();
    book.print_book();
    auto output = testing::internal::GetCapturedStdout();
    size_t pos = 0;
    for (int i = 1; i <= 5; ++i) {
        pos = output.find("qty=" + std::to_string(i) + "\n", pos);
        ASSERT_NE(pos, std::string::npos);
    }
    EXPECT_EQ(output.find("qty=6\n"), std::string::npos);
}

TEST(PooledOrderBook, RejectsAndExpiriesDoNotConsumeSlots) {
    SlabAllocator<Order, 1> pool;
    PooledOrderBook<1> book(pool);
    OrderEvent bid{1, 500, 1, 10, 1, Side::BUY, OrderType::LIMIT};
    OrderEvent market{2, 0, 2, 20, 1, Side::SELL, OrderType::MARKET};

    EXPECT_TRUE(book.add_event(market));
    auto invalid = bid;
    invalid.quantity = 0;
    EXPECT_TRUE(book.add_event(invalid));
    EXPECT_TRUE(pool.empty());
    ASSERT_TRUE(book.add_event(bid));
    ASSERT_TRUE(pool.full());
    auto duplicate = bid;
    duplicate.side = Side::SELL;
    auto rejected = book.add_event(duplicate);
    ASSERT_TRUE(rejected);
    EXPECT_TRUE(rejected->empty());
    EXPECT_TRUE(pool.full());
    auto trades = book.add_event(market);
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 1u);
    EXPECT_EQ(trades->front().quantity, 10u);
    EXPECT_TRUE(pool.empty());
    EXPECT_TRUE(book.check_invariants());
}

TEST(PooledOrderBook, FullPoolCanMatchAndRestTheResidual) {
    SlabAllocator<Order, 1> pool;
    PooledOrderBook<1> book(pool);
    OrderEvent bid{1, 500, 1, 20, 1, Side::BUY, OrderType::LIMIT};
    OrderEvent ask{2, 501, 2, 30, 1, Side::SELL, OrderType::LIMIT};
    ASSERT_TRUE(book.add_event(bid));
    EXPECT_FALSE(book.add_event(ask));
    EXPECT_TRUE(book.check_invariants());
    EXPECT_FALSE(book.cancel_order(2));

    ask.price = 500;
    auto trades = book.add_event(ask);
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 1u);
    EXPECT_EQ(trades->front().quantity, 20u);
    EXPECT_EQ(trades->front().buy_order_id, 1u);
    EXPECT_TRUE(pool.full());
    EXPECT_FALSE(book.cancel_order(1));
    EXPECT_TRUE(book.check_invariants());
    EXPECT_TRUE(book.cancel_order(2, 10));
    EXPECT_TRUE(pool.empty());
    EXPECT_TRUE(book.add_event(bid));
}

TEST(PooledOrderBook, PartialFillsAndCancelsKeepLiveOrders) {
    SlabAllocator<Order, 2> pool;
    PooledOrderBook<2> book(pool);
    ASSERT_TRUE(book.add_event({1, 500, 1, 10, 1, Side::SELL, OrderType::LIMIT}));
    ASSERT_TRUE(book.add_event({2, 501, 2, 30, 1, Side::SELL, OrderType::LIMIT}));
    auto trades = book.add_event({3, 501, 3, 20, 1, Side::BUY, OrderType::LIMIT});
    ASSERT_TRUE(trades);
    ASSERT_EQ(trades->size(), 2u);
    EXPECT_EQ(pool.allocated(), 1u);
    EXPECT_TRUE(book.cancel_order(2, 5));
    EXPECT_EQ(pool.allocated(), 1u);
    EXPECT_TRUE(book.check_invariants());
    ASSERT_TRUE(book.add_event({2, 0, 4, 0, 1, Side::BUY, OrderType::CANCEL}));
    EXPECT_TRUE(pool.empty());
    EXPECT_FALSE(book.cancel_order(2));
    EXPECT_TRUE(book.check_invariants());
}

TEST(PooledOrderBook, RepricingAndTeardownReleaseEverySlot) {
    SlabAllocator<Order, 2> pool;
    {
        PooledOrderBook<2> book(pool);
        ASSERT_TRUE(book.add_event({1, 500, 1, 20, 1, Side::BUY, OrderType::LIMIT}));
        ASSERT_TRUE(book.add_event({2, 505, 2, 10, 1, Side::SELL, OrderType::LIMIT}));
        ASSERT_TRUE(book.modify_order(1, 501, 20, 3));
        EXPECT_TRUE(pool.full());
        auto trades = book.modify_order(1, 505, 20, 4);
        ASSERT_TRUE(trades);
        ASSERT_EQ(trades->size(), 1u);
        EXPECT_EQ(trades->front().price, 505);
        EXPECT_EQ(trades->front().buy_order_id, 1u);
        EXPECT_EQ(pool.allocated(), 1u);
        EXPECT_TRUE(book.check_invariants());
        ASSERT_TRUE(book.add_event({3, 505, 5, 10, 1, Side::BUY, OrderType::LIMIT}));
        EXPECT_TRUE(pool.full());
    }
    EXPECT_TRUE(pool.empty());
}

TEST(PooledOrderBook, SustainedReuseWithOneSlot) {
    SlabAllocator<Order, 1> pool;
    PooledOrderBook<1> book(pool);
    for (uint64_t i = 1; i <= 10000; ++i) {
        ASSERT_TRUE(book.add_event({i, 500, i, 10, 1, Side::BUY, OrderType::LIMIT}));
        auto trades = book.add_event({i + 1, 500, i, 10, 1, Side::SELL, OrderType::LIMIT});
        ASSERT_TRUE(trades);
        ASSERT_EQ(trades->size(), 1u);
        ASSERT_EQ(trades->front().buy_order_id, i);
        ASSERT_TRUE(pool.empty());
        ASSERT_TRUE(book.check_invariants());
    }
}

TEST(PooledOrderBook, ReusedTradeBufferReplacesPriorFills) {
    SlabAllocator<Order, 2> pool;
    PooledOrderBook<2> book(pool);
    std::vector<Trade> fills;
    OrderEvent bid{1, 500, 1, 10, 1, Side::BUY, OrderType::LIMIT};
    OrderEvent higher_bid{2, 501, 2, 10, 1, Side::BUY, OrderType::LIMIT};
    OrderEvent sell{3, 0, 3, 15, 1, Side::SELL, OrderType::MARKET};
    ASSERT_TRUE(book.add_event(bid, fills));
    ASSERT_TRUE(book.add_event(higher_bid, fills));
    ASSERT_TRUE(book.add_event(sell, fills));
    ASSERT_EQ(fills.size(), 2u);
    EXPECT_EQ(fills[0].buy_order_id, 2u);
    EXPECT_EQ(fills[0].price, 501);
    EXPECT_EQ(fills[1].buy_order_id, 1u);
    EXPECT_EQ(fills[1].quantity, 5u);
    const size_t capacity = fills.capacity();

    sell.quantity = 1;
    ASSERT_TRUE(book.add_event(sell, fills));
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].buy_order_id, 1u);
    EXPECT_EQ(fills[0].quantity, 1u);
    book.add_event(bid, fills); // Duplicate active ID.
    EXPECT_TRUE(fills.empty());
    EXPECT_EQ(fills.capacity(), capacity);
    EXPECT_TRUE(book.check_invariants());
}

TEST(PooledOrderBook, ExhaustionClearsPreviousTrades) {
    SlabAllocator<Order, 1> pool;
    PooledOrderBook<1> book(pool);
    std::vector<Trade> fills;
    ASSERT_TRUE(book.add_event({1, 500, 1, 10, 1, Side::BUY, OrderType::LIMIT}, fills));
    ASSERT_TRUE(book.add_event({2, 500, 2, 5, 1, Side::SELL, OrderType::LIMIT}, fills));
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_FALSE(book.add_event({3, 501, 3, 5, 1, Side::SELL, OrderType::LIMIT}, fills));
    EXPECT_TRUE(fills.empty());
    EXPECT_TRUE(book.check_invariants());
}
