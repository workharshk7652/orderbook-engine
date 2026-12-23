#pragma once

#include "order.hpp"
#include "spsc_queue.hpp"

#include <thread>

constexpr size_t ORDER_CAPACITY = 500'000;

class OrderQueue {
    using Ring = SPSCQueue<OrderEvent, 65536>;
    Ring events_;

public:
    static constexpr size_t capacity() { return Ring::capacity(); }

    // Both submission paths require a single producer or external serialization.
    bool try_submit(const OrderEvent& event) { return events_.push(event); }

    void submit(const OrderEvent& event) {
        while (!try_submit(event))
            std::this_thread::yield();
    }

    std::optional<OrderEvent> pop() { return events_.pop(); }
    bool empty() const { return events_.empty(); }
};
