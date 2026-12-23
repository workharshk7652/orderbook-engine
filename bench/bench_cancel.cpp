#include "order_book.hpp"

#include <benchmark/benchmark.h>

#include <chrono>

namespace {

template<size_t Orders>
void BM_Cancel(benchmark::State& state) {
    static_assert((Orders & (Orders - 1)) == 0);
    constexpr size_t orders_per_level = 8;
    SlabAllocator<Order, Orders> pool;
    PooledOrderBook<Orders> book(pool);
    std::vector<Trade> fills;

    for (auto _ : state) {
        for (size_t i = 0; i < Orders; ++i) {
            const OrderEvent event{i + 1, static_cast<int64_t>(100 + i / orders_per_level),
                                   i, 10, 1, Side::BUY, OrderType::LIMIT};
            if (book.process_event(event, fills).status != OrderStatus::RESTING) {
                state.SkipWithError("Failed to fill the benchmark book");
                return;
            }
        }
        if (!pool.full() || !book.check_invariants()) {
            state.SkipWithError("Invalid starting book");
            return;
        }

        const auto start = std::chrono::steady_clock::now();
        size_t cancelled = 0;
        for (size_t i = 0; i < Orders; ++i) {
            // An odd stride permutes IDs in a power-of-two book.
            const auto id = (i * 40503) % Orders + 1;
            cancelled += book.cancel_order(id);
        }
        const auto end = std::chrono::steady_clock::now();

        if (cancelled != Orders || !pool.empty() || !book.check_invariants()) {
            state.SkipWithError("Cancellation count or final book state is incorrect");
            return;
        }
        state.SetIterationTime(std::chrono::duration<double>(end - start).count());
    }
    state.SetItemsProcessed(state.iterations() * Orders);
    state.counters["initial_orders"] = Orders;
    state.counters["initial_levels"] = Orders / orders_per_level;
}

BENCHMARK_TEMPLATE(BM_Cancel, 1024)->UseManualTime();
BENCHMARK_TEMPLATE(BM_Cancel, 8192)->UseManualTime();
BENCHMARK_TEMPLATE(BM_Cancel, 65536)->UseManualTime();

}  // namespace

BENCHMARK_MAIN();
