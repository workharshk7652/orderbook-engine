#pragma once

#include "order.hpp"
#include "order_result.hpp"
#include "spsc_queue.hpp"

#include <future>
#include <memory>
#include <thread>

constexpr size_t ORDER_CAPACITY = 500'000;

struct QueuedOrder {
    OrderEvent event;
    std::unique_ptr<std::promise<ExecutionReport>> reply;
};

class OrderQueue {
    using Ring = SPSCQueue<QueuedOrder, 65536>;
    Ring events_;

public:
    static constexpr size_t capacity() { return Ring::capacity(); }

    // Both submission paths require a single producer or external serialization.
    bool try_submit(const OrderEvent& event,
                    std::unique_ptr<std::promise<ExecutionReport>> reply = nullptr) {
        return events_.push({event, std::move(reply)});
    }

    void submit(const OrderEvent& event) {
        while (!try_submit(event))
            std::this_thread::yield();
    }

    std::optional<QueuedOrder> pop() { return events_.pop(); }
    bool empty() const { return events_.empty(); }
};
