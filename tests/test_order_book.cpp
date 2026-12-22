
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