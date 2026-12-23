#include "order.hpp"
#include "slab_allocator.hpp"

#include <benchmark/benchmark.h>

#include <array>

namespace {

struct StandardAllocator {
    Order* make(const Order& order) { return new Order(order); }

    bool destroy(Order* order) {
        delete order;
        return true;
    }
};

template<size_t Batch, class Allocator>
void run_batches(benchmark::State& state, Allocator& allocator) {
    std::array<Order*, Batch> orders{};
    uint64_t checksum = 0;
    constexpr uint64_t expected_per_batch = Batch * (Batch + 1) / 2;
    const OrderEvent event{0, 100, 1, 10, 1, Side::BUY, OrderType::LIMIT};

    for (auto _ : state) {
        for (size_t i = 0; i < Batch; ++i) {
            auto terms = event;
            terms.id = i + 1;
            orders[i] = allocator.make(terms.to_order());
            if (!orders[i]) {
                for (size_t j = 0; j < i; ++j) allocator.destroy(orders[j]);
                state.SkipWithError("Allocation failed before filling the batch");
                return;
            }
            benchmark::DoNotOptimize(orders[i]);
        }
        // The odd stride visits each slot once in our power-of-two batches.
        for (size_t i = 0; i < Batch; ++i) {
            auto* order = orders[(i * 17) % Batch];
            checksum += order->id;
            if (!allocator.destroy(order)) {
                state.SkipWithError("Allocator rejected a live order");
                return;
            }
        }
    }
    if (checksum != state.iterations() * expected_per_batch) {
        state.SkipWithError("Unexpected order ID checksum");
        return;
    }
    state.SetItemsProcessed(state.iterations() * Batch);
    state.counters["pairs_per_batch"] = Batch;
}

template<size_t Batch>
void BM_Standard(benchmark::State& state) {
    StandardAllocator allocator;
    run_batches<Batch>(state, allocator);
}

template<size_t Batch>
void BM_Slab(benchmark::State& state) {
    SlabAllocator<Order, Batch> allocator;
    run_batches<Batch>(state, allocator);
    if (!allocator.empty()) state.SkipWithError("Slab still contains live orders");
}

BENCHMARK_TEMPLATE(BM_Standard, 64)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Slab, 64)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Standard, 4096)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Slab, 4096)->UseRealTime();

}  // namespace

BENCHMARK_MAIN();
