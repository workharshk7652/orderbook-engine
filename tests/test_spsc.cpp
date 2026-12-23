
#include "spsc_queue.hpp"
#include "order_queue.hpp"
#include "lobster_parser.hpp"
#include <algorithm>
#include <limits>
#include <memory>
#include <type_traits>
#include "order.hpp"
#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include <atomic>

// ---- Test 1: basic push and pop ----
TEST(SPSC, BasicPushPop) {
    SPSCQueue<int, 8> q;

    EXPECT_TRUE(q.push(42));
    EXPECT_TRUE(q.push(99));

    auto v1 = q.pop();
    auto v2 = q.pop();
    auto v3 = q.pop();  // empty

    ASSERT_TRUE(v1.has_value());
    ASSERT_TRUE(v2.has_value());
    EXPECT_FALSE(v3.has_value());

    EXPECT_EQ(*v1, 42);
    EXPECT_EQ(*v2, 99);
}

// ---- Test 2: full queue returns false ----
TEST(SPSC, FullQueueReturnsFalse) {
    SPSCQueue<int, 4> q;

    EXPECT_TRUE(q.push(1));
    EXPECT_TRUE(q.push(2));
    EXPECT_TRUE(q.push(3));
    EXPECT_TRUE(q.push(4));
    EXPECT_FALSE(q.push(5));  // full — must return false
}

// ---- Test 3: FIFO ordering preserved ----
TEST(SPSC, FIFOOrder) {
    SPSCQueue<int, 16> q;

    for (int i = 0; i < 10; i++) q.push(i);
    for (int i = 0; i < 10; i++) {
        auto v = q.pop();
        ASSERT_TRUE(v.has_value());
        EXPECT_EQ(*v, i);  // must come out in same order
    }
}

// ---- Test 4: wrap-around works correctly ----
TEST(SPSC, WrapAround) {
    SPSCQueue<int, 4> q;

    // fill and drain multiple times to force wraparound
    for (int round = 0; round < 10; round++) {
        for (int i = 0; i < 4; i++) {
            EXPECT_TRUE(q.push(i * 10));
        }
        for (int i = 0; i < 4; i++) {
            auto v = q.pop();
            ASSERT_TRUE(v.has_value());
            EXPECT_EQ(*v, i * 10);
        }
    }
}

// ---- Test 5: two threads, producer/consumer ----
// This is the real test — concurrent correctness
TEST(SPSC, ConcurrentProducerConsumer) {
    static constexpr size_t N = 100000;
    SPSCQueue<uint64_t, 4096> q;

    uint64_t sum_produced = 0;
    uint64_t sum_consumed = 0;

    // producer: push 0..N-1
    std::thread producer([&]() {
        for (uint64_t i = 0; i < N; i++) {
            while (!q.push(i)) {
                std::this_thread::yield();
            }
            sum_produced += i;
        }
    });

    // consumer: check every position and the sum
    std::thread consumer([&]() {
        uint64_t count = 0;
        while (count < N) {
            auto v = q.pop();
            if (v.has_value()) {
                EXPECT_EQ(*v, count);
                sum_consumed += *v;
                count++;
            }
        }
    });

    producer.join();
    consumer.join();

    EXPECT_EQ(sum_produced, sum_consumed);
}

// ---- Test 6: capacity is correct ----
TEST(SPSC, CapacityCorrect) {
    SPSCQueue<int, 1024> q;
    EXPECT_EQ(q.capacity(), 1024u);
}

TEST(SPSC, OrderEventSurvivesProducerAndRingReuse) {
    static_assert(std::is_trivially_copyable_v<OrderEvent>);
    EXPECT_LT(sizeof(OrderEvent), sizeof(Order));

    SPSCQueue<OrderEvent, 2> queue;
    auto message = LobsterParser::parse_row("1.5,1,42,100,500,-1");
    ASSERT_TRUE(message);
    auto event = message->matching_event().value();
    ASSERT_TRUE(queue.push(event));
    event = {};
    auto first = queue.pop();
    ASSERT_TRUE(first);
    Order order = first->to_order();

    event.id = 99;
    event.type = OrderType::MARKET;
    ASSERT_TRUE(queue.push(event));
    event.type = OrderType::CANCEL;
    ASSERT_TRUE(queue.push(event));
    auto market = queue.pop();
    auto cancel = queue.pop();
    ASSERT_TRUE(market && cancel);
    EXPECT_EQ(market->type, OrderType::MARKET);
    EXPECT_EQ(cancel->type, OrderType::CANCEL);
    EXPECT_EQ(order.id, 42u);
    EXPECT_EQ(order.price, 500);
    EXPECT_EQ(order.quantity, 100u);
    EXPECT_EQ(order.remaining_qty, 100u);
    EXPECT_EQ(order.timestamp, 1500000000u);
    EXPECT_EQ(order.symbol_id, 1u);
    EXPECT_EQ(order.type, OrderType::LIMIT);
    EXPECT_EQ(order.side, Side::SELL);
    EXPECT_EQ(order.prev, nullptr);
    EXPECT_EQ(order.next, nullptr);
}

TEST(SPSC, OrderQueueAcceptsBeyondPoolCapacity) {
    auto queue = std::make_unique<OrderQueue>();
    OrderEvent event{};
    event.type = OrderType::LIMIT;
    for (size_t i = 0; i < ORDER_CAPACITY; ++i) {
        event.id = i + 1;
        queue->submit(event);
        auto item = queue->pop();
        ASSERT_TRUE(item);
        ASSERT_EQ(item->event.id, event.id);
    }
    event.id = ORDER_CAPACITY + 1;
    queue->submit(event);
    auto next = queue->pop();
    ASSERT_TRUE(next);
    EXPECT_EQ(next->event.id, event.id);
    EXPECT_TRUE(queue->empty());
    for (auto type : {OrderType::CANCEL, OrderType::MARKET}) {
        event.type = type;
        queue->submit(event);
        auto item = queue->pop();
        ASSERT_TRUE(item);
        EXPECT_EQ(item->event.type, type);
    }
}

TEST(SPSC, ConcurrentEventsPreserveSequenceAndBoundOccupancy) {
    constexpr uint64_t count = 100'000;
    SPSCQueue<OrderEvent, 4> queue(std::numeric_limits<uint64_t>::max() - count / 2);
    std::atomic<bool> done{false};
    std::vector<OrderEvent> received(count);

    std::thread producer([&] {
        for (uint64_t i = 0; i < count; ++i) {
            OrderEvent event{i, static_cast<int64_t>(500 + i), i * 10,
                             static_cast<uint32_t>(i + 1), 1,
                             i % 2 ? Side::SELL : Side::BUY, OrderType::LIMIT};
            while (!queue.push(event))
                std::this_thread::yield();
        }
    });
    std::thread consumer([&] {
        for (auto& event : received) {
            auto item = queue.pop();
            while (!item) {
                std::this_thread::yield();
                item = queue.pop();
            }
            event = *item;
        }
        done.store(true, std::memory_order_release);
    });

    uint64_t peak = 0;
    while (!done.load(std::memory_order_acquire))
        peak = std::max(peak, queue.size_approx());

    producer.join();
    consumer.join();
    EXPECT_LE(peak, queue.capacity());
    EXPECT_TRUE(queue.empty());
    for (uint64_t i = 0; i < count; ++i) {
        const auto& event = received[i];
        ASSERT_EQ(event.id, i);
        ASSERT_EQ(event.price, static_cast<int64_t>(500 + i));
        ASSERT_EQ(event.timestamp, i * 10);
        ASSERT_EQ(event.quantity, i + 1);
        ASSERT_EQ(event.symbol_id, 1u);
        ASSERT_EQ(event.side, i % 2 ? Side::SELL : Side::BUY);
        ASSERT_EQ(event.type, OrderType::LIMIT);
    }
}

TEST(SPSC, FullCapacityAcrossCounterRollover) {
    SPSCQueue<int, 4> queue(std::numeric_limits<uint64_t>::max() - 1);
    EXPECT_TRUE(queue.empty());
    for (int i = 1; i <= 4; ++i) {
        ASSERT_TRUE(queue.push(i));
        EXPECT_EQ(queue.size_approx(), static_cast<uint64_t>(i));
    }
    EXPECT_FALSE(queue.push(99));
    ASSERT_EQ(queue.pop(), 1);
    EXPECT_EQ(queue.size_approx(), 3u);
    ASSERT_TRUE(queue.push(5));
    EXPECT_FALSE(queue.push(99));
    for (int i = 2; i <= 5; ++i) {
        ASSERT_EQ(queue.pop(), i);
        EXPECT_EQ(queue.size_approx(), static_cast<uint64_t>(5 - i));
    }
    EXPECT_FALSE(queue.pop());
    EXPECT_TRUE(queue.empty());
}

TEST(SPSC, CountersAreLockFreeOnTarget) {
    SPSCQueue<OrderEvent, 2> queue;
    EXPECT_TRUE(queue.counters_lock_free());
}

TEST(SPSC, CloseDrainsEveryPublishedOrderInSequence) {
    auto queue = std::make_unique<OrderQueue>();
    constexpr uint64_t count = 3 * OrderQueue::capacity() + 17;
    EXPECT_FALSE(queue->drained());
    std::thread producer([&] {
        for (uint64_t id = 1; id <= count; ++id)
            queue->submit(OrderEvent{.id = id});
        queue->close();
        EXPECT_FALSE(queue->submit(OrderEvent{.id = count + 1}));
    });

    uint64_t received = 0;
    while (!queue->drained()) {
        if (auto item = queue->pop()) {
            ++received;
            EXPECT_EQ(item->event.id, received);
        }
    }
    producer.join();
    EXPECT_EQ(received, count);
    EXPECT_TRUE(queue->empty());
}
