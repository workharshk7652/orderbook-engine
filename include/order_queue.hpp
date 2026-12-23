#pragma once

#include "order.hpp"
#include "order_result.hpp"
#include "spsc_queue.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

constexpr size_t ORDER_CAPACITY = 500'000;

struct QueuedOrder {
    OrderEvent event;
    std::unique_ptr<std::promise<ExecutionReport>> reply;
    std::chrono::steady_clock::time_point submitted_at;
};

class OrderQueue {
    using Ring = SPSCQueue<QueuedOrder, 65536>;
    Ring events_;
    std::atomic<bool> closed_{false};

public:
    static constexpr size_t capacity() { return Ring::capacity(); }

    // Both submission paths require a single producer or external serialization.
    bool try_submit(const OrderEvent& event,
                    std::unique_ptr<std::promise<ExecutionReport>> reply = nullptr,
                    std::chrono::steady_clock::time_point submitted_at = {}) {
        if (closed()) return false;
        return events_.push({event, std::move(reply), submitted_at});
    }

    bool submit(const OrderEvent& event, std::chrono::steady_clock::time_point submitted_at = {}) {
        while (!try_submit(event, nullptr, submitted_at)) {
            if (closed()) return false;
            std::this_thread::yield();
        }
        return true;
    }

    // Only the producer may close, serialized with its final publication.
    void close() { closed_.store(true, std::memory_order_release); }
    bool closed() const { return closed_.load(std::memory_order_acquire); }

    bool drained() const {
        return closed() && events_.empty();
    }

    std::optional<QueuedOrder> pop() { return events_.pop(); }
    size_t size_approx() const { return events_.size_approx(); }
    bool empty() const { return events_.empty(); }
};
