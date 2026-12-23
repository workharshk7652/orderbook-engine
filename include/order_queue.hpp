#pragma once

#include "order.hpp"
#include "spsc_queue.hpp"

#include <thread>

constexpr size_t ORDER_CAPACITY = 500'000;

class OrderQueue {
    SPSCQueue<OrderEvent, 65536> events_;

public:
    void submit(const OrderEvent& event) {
        while (!events_.push(event))
            std::this_thread::yield();
    }

    std::optional<OrderEvent> pop() { return events_.pop(); }
    bool empty() const { return events_.empty(); }
};
