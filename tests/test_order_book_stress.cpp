#include "order_book.hpp"
#include "order_queue.hpp"

#include <gtest/gtest.h>

namespace {

TEST(OrderBookStress, FullProductionPoolRefillsBehindSurvivingOrders) {
    SlabAllocator<Order, ORDER_CAPACITY> pool;
    PooledOrderBook<ORDER_CAPACITY> book(pool);
    std::vector<Trade> fills;
    OrderEvent ask{0, 100, 0, 1, 1, Side::SELL, OrderType::LIMIT};

    for (ask.id = 1; ask.id <= ORDER_CAPACITY; ++ask.id)
        ASSERT_EQ(book.process_event(ask, fills).status, OrderStatus::RESTING);
    ASSERT_TRUE(pool.full());
    ASSERT_EQ(book.process_event(ask, fills).reason, RejectReason::POOL_EXHAUSTED);
    ASSERT_TRUE(book.check_invariants());

    for (uint64_t id = 1; id <= ORDER_CAPACITY; id += 2)
        ASSERT_TRUE(book.cancel_order(id));
    ASSERT_EQ(pool.allocated(), ORDER_CAPACITY / 2);
    ASSERT_TRUE(book.check_invariants());

    for (ask.id = 1; ask.id <= ORDER_CAPACITY; ask.id += 2)
        ASSERT_EQ(book.process_event(ask, fills).status, OrderStatus::RESTING);
    ASSERT_TRUE(pool.full());
    ASSERT_TRUE(book.check_invariants());

    auto result = book.process_event({ORDER_CAPACITY + 1, 0, 1, ORDER_CAPACITY, 1,
                                      Side::BUY, OrderType::MARKET}, fills);
    ASSERT_EQ(result.status, OrderStatus::FILLED);
    ASSERT_EQ(fills.size(), ORDER_CAPACITY);
    size_t index = 0;
    for (uint64_t first : {2u, 1u}) {
        for (uint64_t id = first; id <= ORDER_CAPACITY; id += 2) {
            ASSERT_EQ(fills[index].sell_order_id, id);
            ASSERT_EQ(fills[index].quantity, 1u);
            ++index;
        }
    }
    EXPECT_TRUE(pool.empty());
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBookStress, MillionOperationsReuseTwoSlotsAndIds) {
    SlabAllocator<Order, 2> pool;
    PooledOrderBook<2> book(pool);
    std::vector<Trade> fills;

    for (uint64_t round = 1; round <= 100'000; ++round) {
        SCOPED_TRACE(round);
        ASSERT_EQ(book.process_event({1, 100, round, 10, 1, Side::BUY, OrderType::LIMIT}, fills).status,
                  OrderStatus::RESTING);
        ASSERT_EQ(book.process_event({2, 101, round, 12, 1, Side::SELL, OrderType::LIMIT}, fills).status,
                  OrderStatus::RESTING);
        ASSERT_TRUE(pool.full());

        auto duplicate = book.process_event({1, 0, round, 10, 1, Side::SELL, OrderType::MARKET}, fills);
        ASSERT_EQ(duplicate.reason, RejectReason::DUPLICATE_ID);
        ASSERT_TRUE(fills.empty());
        auto rejected = book.process_event({3, 99, round, 1, 1, Side::BUY, OrderType::LIMIT}, fills);
        ASSERT_EQ(rejected.reason, RejectReason::POOL_EXHAUSTED);
        ASSERT_TRUE(fills.empty());

        auto partial = book.process_event({3, 0, round, 4, 1, Side::SELL, OrderType::MARKET}, fills);
        ASSERT_EQ(partial.status, OrderStatus::FILLED);
        ASSERT_EQ(fills.size(), 1u);
        ASSERT_EQ(fills[0].buy_order_id, 1u);
        ASSERT_EQ(fills[0].quantity, 4u);
        ASSERT_TRUE(book.cancel_order(1, 2));
        auto increase = book.modify_order(1, 100, 6, round);
        ASSERT_TRUE(increase && increase->empty());
        ASSERT_TRUE(pool.full());
        ASSERT_TRUE(book.check_invariants());

        auto crossing = book.modify_order(1, 101, 15, round);
        ASSERT_TRUE(crossing);
        ASSERT_EQ(crossing->size(), 1u);
        ASSERT_EQ(crossing->front().sell_order_id, 2u);
        ASSERT_EQ(crossing->front().quantity, 12u);
        ASSERT_EQ(pool.allocated(), 1u);
        auto reused = book.process_event({2, 101, round, 2, 1, Side::SELL, OrderType::LIMIT}, fills);
        ASSERT_EQ(reused.status, OrderStatus::FILLED);
        ASSERT_EQ(fills.size(), 1u);
        ASSERT_EQ(fills.front().quantity, 2u);
        ASSERT_TRUE(book.cancel_order(1, 1));
        ASSERT_TRUE(pool.empty());
        ASSERT_TRUE(book.check_invariants());
    }
}

TEST(OrderBookStress, RepeatedAmendmentsPreserveReductionsAndRequeueIncreases) {
    constexpr uint32_t count = 4096;
    SlabAllocator<Order, count> pool;
    PooledOrderBook<count> book(pool);
    std::vector<Trade> fills;
    for (uint32_t id = 1; id <= count; ++id)
        ASSERT_TRUE(book.add_event({id, 100, id, 32, 1, Side::SELL, OrderType::LIMIT}, fills));

    // Reverse amendment order exposes accidental priority loss on reductions.
    for (uint32_t round = 1; round <= 16; ++round) {
        for (uint32_t id = count; id > 0; --id) {
            const uint32_t quantity = id % 2 ? 32 + round : 32 - round;
            auto changed = book.modify_order(id, 100, quantity, count + round);
            ASSERT_TRUE(changed && changed->empty());
        }
        ASSERT_TRUE(pool.full());
        ASSERT_TRUE(book.check_invariants());
    }

    auto result = book.process_event({count + 1, 100, count + 17, 32 * count, 1,
                                      Side::BUY, OrderType::LIMIT}, fills);
    ASSERT_EQ(result.status, OrderStatus::FILLED);
    ASSERT_EQ(fills.size(), count);
    for (uint32_t i = 0; i < count / 2; ++i) {
        ASSERT_EQ(fills[i].sell_order_id, 2 * i + 2);
        ASSERT_EQ(fills[i].quantity, 16u);
        ASSERT_EQ(fills[count / 2 + i].sell_order_id, count - 1 - 2 * i);
        ASSERT_EQ(fills[count / 2 + i].quantity, 48u);
    }
    EXPECT_TRUE(pool.empty());
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBookStress, MaximumQuantitiesSurviveReductionIncreaseAndSweep) {
    SlabAllocator<Order, 2> pool;
    PooledOrderBook<2> book(pool);
    std::vector<Trade> fills;
    for (uint64_t id : {1u, 2u})
        ASSERT_TRUE(book.add_event({id, INT64_MAX, 1, UINT32_MAX, 1, Side::BUY, OrderType::LIMIT}, fills));
    ASSERT_TRUE(book.check_invariants());
    ASSERT_TRUE(book.cancel_order(1, UINT32_MAX - 1));
    ASSERT_FALSE(book.cancel_order(1, UINT32_MAX));
    ASSERT_TRUE(book.modify_order(1, INT64_MAX, UINT32_MAX, 2));
    ASSERT_TRUE(book.check_invariants());

    OrderEvent sell{UINT64_MAX, 1, UINT64_MAX, UINT32_MAX, 1, Side::SELL, OrderType::LIMIT};
    auto result = book.process_event(sell, fills);
    ASSERT_EQ(result.status, OrderStatus::FILLED);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].sell_order_id, UINT64_MAX);
    EXPECT_EQ(fills[0].buy_order_id, 2u);
    EXPECT_EQ(fills[0].timestamp, UINT64_MAX);
    EXPECT_EQ(fills[0].price, INT64_MAX);
    EXPECT_EQ(fills[0].quantity, UINT32_MAX);
    ASSERT_TRUE(book.check_invariants());

    ASSERT_TRUE(book.cancel_order(1, 1));
    sell.type = OrderType::MARKET;
    result = book.process_event(sell, fills);
    ASSERT_EQ(result.status, OrderStatus::EXPIRED);
    EXPECT_EQ(result.remaining_qty, 1u);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].buy_order_id, 1u);
    EXPECT_EQ(fills[0].quantity, UINT32_MAX - 1);
    EXPECT_TRUE(pool.empty());
    EXPECT_TRUE(book.check_invariants());
}

TEST(OrderBookStress, EmptyBookRejectsStaleRequestsAndExpiresBothSides) {
    SlabAllocator<Order, 1> pool;
    PooledOrderBook<1> book(pool);
    std::vector<Trade> fills;
    for (Side side : {Side::SELL, Side::BUY}) {
        ASSERT_TRUE(book.add_event({1, 1, 1, 1, 1, side, OrderType::LIMIT}, fills));
        auto opposite = side == Side::BUY ? Side::SELL : Side::BUY;
        OrderEvent market{2, 0, 2, 1, 1, opposite, OrderType::MARKET};
        ASSERT_EQ(book.process_event(market, fills).status, OrderStatus::FILLED);
        ASSERT_EQ(fills.size(), 1u);

        market.quantity = UINT32_MAX;
        auto empty = book.process_event(market, fills);
        EXPECT_EQ(empty.status, OrderStatus::EXPIRED);
        EXPECT_EQ(empty.remaining_qty, UINT32_MAX);
        EXPECT_TRUE(fills.empty());
        EXPECT_FALSE(book.modify_order(1, 1, 1, 3));
        EXPECT_FALSE(book.cancel_order(1, 1));
        auto cancel = book.process_event({1, 0, 4, 0, 1, side, OrderType::CANCEL}, fills);
        EXPECT_EQ(cancel.reason, RejectReason::UNKNOWN_ID);
        EXPECT_TRUE(pool.empty());
        EXPECT_TRUE(book.check_invariants());
    }
}

TEST(OrderBookStress, DeepSweepStopsAtLimitThenExpiresAcrossRemainingLevels) {
    constexpr uint32_t depth = 8192;
    SlabAllocator<Order, depth> pool;
    PooledOrderBook<depth> book(pool);
    std::vector<Trade> fills;
    for (uint32_t price = 1; price <= depth; ++price)
        ASSERT_TRUE(book.add_event({price, price, 1, 2, 1, Side::BUY, OrderType::LIMIT}, fills));
    ASSERT_TRUE(pool.full());

    auto result = book.process_event({depth + 1, depth / 2 + 1, 2, depth + 1, 1,
                                      Side::SELL, OrderType::LIMIT}, fills);
    ASSERT_EQ(result.status, OrderStatus::PARTIALLY_FILLED);
    EXPECT_EQ(result.remaining_qty, 1u);
    ASSERT_EQ(fills.size(), depth / 2);
    for (size_t i = 0; i < fills.size(); ++i) {
        ASSERT_EQ(fills[i].price, static_cast<int64_t>(depth - i));
        ASSERT_EQ(fills[i].quantity, 2u);
    }
    ASSERT_EQ(pool.allocated(), depth / 2 + 1);
    ASSERT_TRUE(book.check_invariants());

    result = book.process_event({depth + 2, 0, 3, depth + 1, 1, Side::SELL, OrderType::MARKET}, fills);
    ASSERT_EQ(result.status, OrderStatus::EXPIRED);
    EXPECT_EQ(result.remaining_qty, 1u);
    ASSERT_EQ(fills.size(), depth / 2);
    for (size_t i = 0; i < fills.size(); ++i) {
        ASSERT_EQ(fills[i].buy_order_id, depth / 2 - i);
        ASSERT_EQ(fills[i].quantity, 2u);
    }
    ASSERT_TRUE(book.cancel_order(depth + 1, 1));
    EXPECT_TRUE(pool.empty());
    EXPECT_TRUE(book.check_invariants());
}

}  // namespace
