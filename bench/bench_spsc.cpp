#include "order_queue.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <iostream>
#include <memory>
#include <sched.h>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
constexpr uint64_t warmup = 100'000;
constexpr uint64_t measured = 2'000'000;
constexpr uint64_t sample_stride = 32;

void pin(int cpu) {
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu, &mask);
    if (sched_setaffinity(0, sizeof(mask), &mask) != 0) {
        std::perror("sched_setaffinity");
        std::exit(1);
    }
}

template<bool SampleLatency>
bool run(int producer_cpu, int consumer_cpu) {
    auto queue = std::make_unique<OrderQueue>();
    std::vector<int64_t> samples;
    if constexpr (SampleLatency) samples.reserve(measured / sample_stride);

    pin(consumer_cpu);
    std::thread producer([&] {
        pin(producer_cpu);
        OrderEvent event{0, 100, 0, 10, 1, Side::BUY, OrderType::LIMIT};
        for (event.id = 1; event.id <= warmup + measured; ++event.id) {
            Clock::time_point submitted;
            if constexpr (SampleLatency) {
                if (event.id > warmup && (event.id - warmup) % sample_stride == 0)
                    submitted = Clock::now();
            }
            while (!queue->try_submit(event, nullptr, submitted))
                std::this_thread::yield();
        }
    });

    Clock::time_point start;
    bool ordered = true;
    for (uint64_t id = 1; id <= warmup + measured; ++id) {
        auto item = queue->pop();
        while (!item) item = queue->pop();
        if constexpr (SampleLatency) {
            if (item->submitted_at != Clock::time_point{}) {
                auto elapsed = Clock::now() - item->submitted_at;
                samples.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
            }
        }
        ordered &= item->event.id == id;
        if (id == warmup) start = Clock::now();
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    producer.join();

    if (!ordered || !queue->empty()) {
        std::cerr << "Queue sequence or drain check failed\n";
        return false;
    }
    if constexpr (SampleLatency) {
        if (samples.size() != measured / sample_stride ||
            *std::min_element(samples.begin(), samples.end()) < 0) {
            std::cerr << "Unexpected latency samples\n";
            return false;
        }
        std::sort(samples.begin(), samples.end());
        std::cout << "latency samples=" << samples.size()
                  << " p50_ns=" << samples[(samples.size() + 1) / 2 - 1]
                  << " p99_ns=" << samples[(99 * samples.size() + 99) / 100 - 1] << '\n';
    } else {
        std::cout << "throughput completed=" << measured
                  << " events_per_sec=" << measured / seconds << '\n';
    }
    return true;
}

}  // namespace

int main() {
    cpu_set_t mask;
    if (sched_getaffinity(0, sizeof(mask), &mask) != 0) {
        std::perror("sched_getaffinity");
        return 1;
    }
    if (CPU_COUNT(&mask) != 2) {
        std::cerr << "Select two CPUs with taskset -c before running bench_spsc\n";
        return 1;
    }
    int producer_cpu = -1;
    int consumer_cpu = -1;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &mask)) continue;
        if (producer_cpu < 0) producer_cpu = cpu;
        else consumer_cpu = cpu;
    }
    std::cout << "producer_cpu=" << producer_cpu << " consumer_cpu=" << consumer_cpu
              << " capacity=" << OrderQueue::capacity() << " warmup=" << warmup << '\n';
    return (run<false>(producer_cpu, consumer_cpu) && run<true>(producer_cpu, consumer_cpu)) ? 0 : 1;
}
