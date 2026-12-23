#pragma once

#include "order.hpp"
#include "spsc_queue.hpp"

#include <thread>

constexpr size_t ORDER_CAPACITY = 500'000;

class OrderQueue {
    SPSCQueue<OrderEvent, 65536> events_;
    // Until slots are recycled, each accepted limit needs one consumer slot.
    size_t available_ = ORDER_CAPACITY;

public:
    bool submit(const OrderEvent& event) {
        if (event.type == OrderType::LIMIT) {
            if (available_ == 0) return false;
            --available_;
        }
        while (!events_.push(event))
            std::this_thread::yield();
        return true;
    }

    std::optional<OrderEvent> pop() { return events_.pop(); }
    bool empty() const { return events_.empty(); }
};
