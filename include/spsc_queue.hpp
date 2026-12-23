
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

// One producer owns tail and one consumer owns head. Serialize any role handoff.
template<typename T, size_t N>
class SPSCQueue {

    static_assert((N & (N-1)) == 0,
        "SPSCQueue capacity N must be a power of 2");

    static_assert(N >= 2 && N <= (1 << 24),
        "SPSCQueue capacity out of reasonable range");

    T slots_[N];

    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};

public:

    SPSCQueue() = default;
    explicit SPSCQueue(uint64_t initial_position)
        : head_(initial_position), tail_(initial_position) {}

    bool push(T item) {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        const uint64_t h = head_.load(std::memory_order_acquire);

        // Unsigned distance stays valid across rollover while at most N slots are live.
        if (t - h >= N) return false;

        slots_[t & (N - 1)] = std::move(item);
        tail_.store(t + 1, std::memory_order_release); // Publish the completed write.
        return true;
    }

    std::optional<T> pop() {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        const uint64_t t = tail_.load(std::memory_order_acquire);
        if (h == t) return std::nullopt;

        T item = std::move(slots_[h & (N - 1)]);
        head_.store(h + 1, std::memory_order_release); // Allow reuse only after the read.
        return item;
    }

    uint64_t size_approx() const {
        // The producer can publish more than N items between an observer's two loads.
        const uint64_t h = head_.load(std::memory_order_acquire);
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        return std::min<uint64_t>(t - h, N);
    }

    bool empty() const {
        return size_approx() == 0;
    }

    bool counters_lock_free() const {
        return head_.is_lock_free() && tail_.is_lock_free();
    }

    static constexpr size_t capacity() { return N; }
};
