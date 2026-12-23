
#include "order.hpp"
#include "order_book.hpp"
#include "order_queue.hpp"
#include "slab_allocator.hpp"
#include "fix_parser.hpp" 
#include "grpc_gateway.hpp" 

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <fstream>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <csignal>
#include <vector>

#ifdef __linux__
#include <sched.h>
#endif

struct WorkerCpus {
    int producer = -1;
    int engine = -1;
};

static WorkerCpus select_worker_cpus() {
    WorkerCpus cpus;
#ifdef __linux__
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        std::perror("sched_getaffinity");
        return cpus;
    }

    // Siblings have identical lists even when the launch mask excludes some CPUs.
    std::string first_core;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed)) continue;

        std::ifstream topology("/sys/devices/system/cpu/cpu" + std::to_string(cpu)
                               + "/topology/thread_siblings_list");
        std::string siblings;
        topology >> siblings;
        if (cpus.producer == -1) {
            cpus.producer = cpus.engine = cpu;
            first_core = siblings;
            continue;
        }

        if (cpus.engine == cpus.producer) cpus.engine = cpu;
        if (first_core.empty()) break;
        if (!siblings.empty() && siblings != first_core) {
            cpus.engine = cpu;
            break;
        }
    }
#endif
    return cpus;
}

static void pin_worker(const char* role, int cpu) {
#ifdef __linux__
    if (cpu < 0) return;
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(cpu, &mask);
    if (sched_setaffinity(0, sizeof(mask), &mask) != 0) {
        std::fprintf(stderr, "[%s] cannot pin to CPU %d (%s)\n", role, cpu, std::strerror(errno));
        return;
    }

    if (sched_getaffinity(0, sizeof(mask), &mask) != 0) {
        std::fprintf(stderr, "[%s] cannot read affinity (%s)\n", role, std::strerror(errno));
        return;
    }
    const int actual = sched_getcpu();
    if (actual < 0) {
        std::perror("sched_getcpu");
        return;
    }
    if (CPU_COUNT(&mask) != 1 || !CPU_ISSET(cpu, &mask) || actual != cpu) {
        std::fprintf(stderr, "[%s] affinity mismatch, requested CPU %d, observed %d\n",
                     role, cpu, actual);
        return;
    }
    std::fprintf(stderr, "[%s] verified CPU %d\n", role, actual);
#endif
}

// -------------------------------------------------------
// Shared state between producer and engine thread
// -------------------------------------------------------
OrderQueue order_queue;

// Signal: producer sets this when done sending
std::atomic<bool> producer_done{false};

// Stats
std::atomic<uint64_t> total_trades{0};

std::atomic<bool> shutdown_requested{false};

// path to Lobster CSV — set in main()
static std::string g_data_path;


void producer_fn(int cpu) {
    pin_worker("producer", cpu);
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
            OrderEvent event{
                .id = i + 1,
                .price = 180050,
                .timestamp = i,
                .quantity = 100,
                .symbol_id = 1,
                .side = (i % 2 == 0) ? Side::BUY : Side::SELL,
                .type = OrderType::LIMIT
            };
            order_queue.submit(event);
            sent++;
        }
    } else {
        std::string line;
        while (std::getline(file, line)) {
            // trim Windows \r if present
            if (!line.empty() && line.back() == '\r')
                line.pop_back();

            OrderEvent event{};
            if (!LobsterParser::parse_row(line, &event)) {
                skipped++;
                continue;
            }

            order_queue.submit(event);
            sent++;
        }
    }

    producer_done.store(true, std::memory_order_release);
    std::cout << "[producer] sent="    << sent
              << "  skipped=" << skipped << "\n";
}



void engine_fn(int cpu) {
    pin_worker("engine", cpu);
    // The book borrows order addresses and must be destroyed before the slab.
    SlabAllocator<Order, ORDER_CAPACITY> order_pool;
    PooledOrderBook<ORDER_CAPACITY> book(order_pool);
    std::vector<Trade> fills;
    uint64_t exhausted = 0;
    uint64_t  processed = 0;
    uint64_t  trades    = 0;

    while (true) {
        auto item = order_queue.pop();

        if (item.has_value()) {
            auto outcome = book.process_event(item->event, fills);
            trades += fills.size();
            if (outcome.reason == RejectReason::POOL_EXHAUSTED) ++exhausted;
            if (item->reply)
                item->reply->set_value({outcome, std::move(fills)});
            processed++;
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

    if (exhausted)
        std::cerr << "[engine] pool exhausted, rejected=" << exhausted << "\n";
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

    const auto cpus = select_worker_cpus();
    if (grpc_mode) {
        std::cout << "Order book engine — M6 (gRPC gateway)\n";
        std::cout << "sizeof(Order) = " << sizeof(Order) << " bytes\n\n";

        std::thread engine(engine_fn, cpus.engine);

        // run gRPC server in separate thread
        std::thread grpc_thread([&](){
            run_grpc_server(order_queue);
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

        std::thread producer(producer_fn, cpus.producer);
        std::thread engine(engine_fn, cpus.engine);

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

    return 0;
}

