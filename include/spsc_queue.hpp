
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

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

    bool push(const T& item) {

        const uint64_t t = tail_.load(std::memory_order_relaxed);

        const uint64_t h = head_.load(std::memory_order_acquire);

        if(t-h >= N) return false;

        slots_[t & (N-1)] = item;

        tail_.store(t+1, std::memory_order_release);

        return true;
    }

    std::optional<T> pop() {

        const uint64_t h = head_.load(std::memory_order_relaxed);

        const uint64_t t = tail_.load(std::memory_order_acquire);

        if(h == t) return std::nullopt;

        T item = slots_[h & (N-1)];

        head_.store(h+1, std::memory_order_release);

        return item;
    }

    uint64_t size_approx() const {
        
        const uint64_t h = head_.load(std::memory_order_relaxed);
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        return t-h;
    }

    bool empty() const {
        return size_approx() == 0;
    }

    static constexpr size_t capacity() { return N;}

};