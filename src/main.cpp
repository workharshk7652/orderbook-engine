
#include "order.hpp"
#include "order_book.hpp"
#include "spsc_queue.hpp"
#include "slab_allocator.hpp"
#include "fix_parser.hpp" 
#include "grpc_gateway.hpp" 

#include <iostream>
#include <fstream>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>
#include <csignal>

// -------------------------------------------------------
// Thread pinning helper
// Pins a thread to a specific CPU core.
// Prevents OS from migrating thread to another core —
// keeps the engine's working set warm in L1/L2 cache.
// -------------------------------------------------------
#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif


void pin_thread(std::thread& t, int core_id) {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET(core_id, &cpuset);
    int rc = pthread_setaffinity_np(
        t.native_handle(),
        sizeof(cpu_set_t),
        &cpuset
    );
    if (rc != 0) {
        std::cerr << "Warning: could not pin thread to core "
                  << core_id << "\n";
        // non-fatal — continue without pinning
    }
}

// -------------------------------------------------------
// Shared state between producer and engine thread
// -------------------------------------------------------
static constexpr size_t QUEUE_SIZE    = 65536;  // 2^16 slots
// static constexpr size_t NUM_ORDERS    = 100000; // orders to process

// slab allocator — shared between producer (allocates)
// and engine (deallocates after order is processed)
// 1 million Order slots pre-allocated at startup
static SlabAllocator<Order, 500'000>* order_pool = nullptr;

// The SPSC queue — Order* pointers flow through this
// Producer writes, engine reads
SPSCQueue<Order*, QUEUE_SIZE> order_queue;

// Signal: producer sets this when done sending
std::atomic<bool> producer_done{false};

// Stats
std::atomic<uint64_t> total_trades{0};

std::atomic<bool> shutdown_requested{false};

// path to Lobster CSV — set in main()
static std::string g_data_path;


void producer_fn() {
    std::ifstream file(g_data_path);
    bool use_synthetic = false;

    if (!file.is_open()) {
        std::cerr << "[producer] Lobster file not found at: "
                  << g_data_path << "\n";
        std::cerr << "[producer] falling back to synthetic data\n";
        use_synthetic = true;
    }

    uint64_t sent      = 0;
    uint64_t skipped   = 0;

    if (use_synthetic) {
        // synthetic fallback — same as M3
        for (size_t i = 0; i < 100000; i++) {
            Order* o = order_pool->allocate();
            if (!o) break;
            new (o) Order{};
            o->id            = i + 1;
            o->type          = OrderType::LIMIT;
            o->quantity      = 100;
            o->remaining_qty = 100;
            o->timestamp     = i;
            o->symbol_id     = 1;
            o->side  = (i % 2 == 0) ? Side::BUY  : Side::SELL;
            o->price = 180050;
            while (!order_queue.push(o))
                std::this_thread::yield();
            sent++;
        }
    } else {
        std::string line;
        while (std::getline(file, line)) {
            // trim Windows \r if present
            if (!line.empty() && line.back() == '\r')
                line.pop_back();

            Order* o = order_pool->allocate();
            if (!o) {
                std::cerr << "[producer] pool exhausted "
                          << "after " << sent << " orders\n";
                break;
            }

            new (o) Order{};

            if (!LobsterParser::parse_row(
                    std::string_view(line), o)) {
                // skip header / unsupported rows
                order_pool->deallocate(o);
                skipped++;
                continue;
            }

            while (!order_queue.push(o))
                std::this_thread::yield();
            sent++;
        }
    }

    producer_done.store(true, std::memory_order_release);
    std::cout << "[producer] sent="    << sent
              << "  skipped=" << skipped << "\n";
}



void engine_fn() {
    OrderBook book;
    uint64_t  processed = 0;
    uint64_t  trades    = 0;

    while (true) {
        auto item = order_queue.pop();

        if (item.has_value()) {
            Order* o = *item;

            auto result = book.add_order(o);
            trades   += result.size();
            processed++;

            // return slot to pool after processing
            // order is done — memory reusable
            // order_pool->deallocate(o);

        } else {
            if (shutdown_requested.load(std::memory_order_acquire)
                && order_queue.empty()) {
                break;
            }
            if (producer_done.load(std::memory_order_acquire)
                && order_queue.empty()) {
                break;
            }
        }
    }

    total_trades.store(trades, std::memory_order_relaxed);
    std::cout << "[engine]   processed=" << processed
              << "  trades=" << trades << "\n";
}


void signal_handler(int) {
    shutdown_requested.store(true, std::memory_order_release);
}


int main(int argc, char* argv[]) {

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    order_pool = new SlabAllocator<Order, 500'000>();

    // ---- mode detection ----
    bool grpc_mode = false;
    std::string data_path = "../data/lobster_data.csv";

    for (int i = 1; i < argc; i++) {
        std::string arg(argv[i]);
        if (arg == "--grpc") {
            grpc_mode = true;
        } else {
            data_path = arg;   // treat as file path
        }
    }

    if (grpc_mode) {
        std::cout << "Order book engine — M6 (gRPC gateway)\n";
        std::cout << "sizeof(Order) = " << sizeof(Order) << " bytes\n\n";

        std::thread engine(engine_fn);
        pin_thread(engine, 1);

        // run gRPC server in separate thread
        std::thread grpc_thread([&](){
            run_grpc_server(order_pool, order_queue);
        });

        // wait for Ctrl+C
        while (!shutdown_requested.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        std::cout << "\n[main] shutdown signal received\n";
        producer_done.store(true, std::memory_order_release);
        engine.join();

        std::cout << "[engine] total trades: "
                  << total_trades.load() << "\n";

        // grpc_thread runs server->Wait() — detach it
        grpc_thread.detach();
    } else {
        // ---- file replay mode (M4/M5 — unchanged) ----
        g_data_path = data_path;

        std::cout << "Order book engine — M4 (FIX parser + Lobster)\n";
        std::cout << "sizeof(Order)  = " << sizeof(Order) << " bytes\n";
        std::cout << "Data file:     " << g_data_path << "\n\n";

        auto t_start = std::chrono::high_resolution_clock::now();

        std::thread producer(producer_fn);
        std::thread engine(engine_fn);

        pin_thread(producer, 0);
        pin_thread(engine,   1);

        producer.join();
        engine.join();

        auto t_end = std::chrono::high_resolution_clock::now();
        auto us = std::chrono::duration_cast
                      <std::chrono::microseconds>(
                          t_end - t_start).count();

        std::cout << "\nTotal trades:  " << total_trades.load() << "\n";
        std::cout << "Total time:    " << us << " μs\n";
        if (us > 0) {
            std::cout << "Throughput:    "
                      << (total_trades.load() * 1000000ULL / us)
                      << " trades/sec\n";
        }
    }

    delete order_pool;
    return 0;
}

