
#include "order.hpp"
#include "order_book.hpp"
#include "slab_allocator.hpp"
#include "lobster_parser.hpp"

#include <benchmark/benchmark.h>
#include <fstream>
#include <string>
#include <vector>

// pre-load all lines from Lobster file into memory
// so benchmark measures engine speed, not disk I/O
static std::vector<std::string> g_lines;
static bool g_loaded = false;

static void load_data() {
    if (g_loaded) return;
    std::ifstream f("../data/AAPL_2012-06-21_34200000_57600000_message_10.csv");
    if (!f.is_open()) {
        // fallback: generate synthetic data
        for (int i = 0; i < 500000; i++) {
            // format: time,type,id,size,price,direction
            std::string line =
                "34200.1,1," + std::to_string(i+1) +
                ",100,1750000," +
                ((i % 2 == 0) ? "1" : "-1");
            g_lines.push_back(line);
        }
    } else {
        std::string line;
        while (std::getline(f, line)) {
            if (!line.empty()) g_lines.push_back(line);
        }
    }
    g_loaded = true;
}

// ---- Benchmark: order parsing only ----
static void BM_ParseOrder(benchmark::State& state) {
    load_data();
    size_t idx = 0;
    for (auto _ : state) {
        std::string_view sv(g_lines[idx % g_lines.size()]);
        auto message = LobsterParser::parse_row(sv);
        benchmark::DoNotOptimize(message);
        idx++;
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_ParseOrder);

// ---- Benchmark: full engine — parse + match ----
static void BM_FullEngine(benchmark::State& state) {
    load_data();

    for (auto _ : state) {
        // fresh book and pool each iteration
        // state.iterations controls how many orders
        SlabAllocator<Order, 100'000> pool;
        PooledOrderBook<100'000> book(pool);
        std::vector<Trade> fills;

        size_t count = std::min(
            g_lines.size(),
            static_cast<size_t>(state.range(0))
        );

        for (size_t i = 0; i < count; i++) {
            auto message = LobsterParser::parse_row(g_lines[i]);
            auto event = message ? message->matching_event() : std::nullopt;
            if (!event) continue;

            if (!book.add_event(*event, fills)) break;
        }
    }

    state.SetItemsProcessed(
        state.iterations() * state.range(0));
}
BENCHMARK(BM_FullEngine)->Arg(1000)->Arg(10000)->Arg(50000);

BENCHMARK_MAIN();