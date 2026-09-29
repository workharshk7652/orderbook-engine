
#include "spsc_queue.hpp"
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

    std::atomic<bool> done{false};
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
        done.store(true, std::memory_order_release);
    });

    // consumer: pop all, sum them
    std::thread consumer([&]() {
        uint64_t count = 0;
        while (count < N) {
            auto v = q.pop();
            if (v.has_value()) {
                sum_consumed += *v;
                count++;
            }
        }
    });

    producer.join();
    consumer.join();

    // if any item was lost or duplicated, sums won't match
    EXPECT_EQ(sum_produced, sum_consumed);
}

// ---- Test 6: capacity is correct ----
TEST(SPSC, CapacityCorrect) {
    SPSCQueue<int, 1024> q;
    EXPECT_EQ(q.capacity(), 1024u);
}