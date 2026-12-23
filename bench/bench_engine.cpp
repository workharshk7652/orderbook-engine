
#include "order.hpp"
#include "order_book.hpp"
#include "slab_allocator.hpp"
#include "lobster_parser.hpp"

#include <benchmark/benchmark.h>
#include <cstdlib>
#include <iostream>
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

static std::vector<std::string> parser_rows;
static size_t parser_valid_rows = 0;

static void BM_ParseOrder(benchmark::State& state) {
    if (parser_rows.empty()) {
        state.SkipWithError("Set LOBSTER_MESSAGE_FILE to a nonempty message CSV");
        return;
    }

    // Each iteration scans the same preloaded rows in file order.
    for (auto _ : state) {
        for (const auto& row : parser_rows) {
            auto message = LobsterParser::parse_row(row);
            benchmark::DoNotOptimize(message);
        }
    }
    state.SetItemsProcessed(state.iterations() * parser_rows.size());
    state.counters["input_rows"] = parser_rows.size();
    state.counters["valid_rows"] = parser_valid_rows;
}
BENCHMARK(BM_ParseOrder)->UseRealTime();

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

int main(int argc, char** argv) {
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;

    if (const char* path = std::getenv("LOBSTER_MESSAGE_FILE")) {
        std::ifstream input(path);
        if (!input) {
            std::cerr << "Cannot open LOBSTER_MESSAGE_FILE at " << path << '\n';
            return 1;
        }
        std::string row;
        while (std::getline(input, row)) {
            if (LobsterParser::parse_row(row)) ++parser_valid_rows;
            parser_rows.push_back(row);
        }
        if (input.bad() || !input.eof() || parser_rows.empty()) {
            std::cerr << "Cannot read a nonempty LOBSTER_MESSAGE_FILE at " << path << '\n';
            return 1;
        }
        benchmark::AddCustomContext("parser_input", path);
    }

    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
}
