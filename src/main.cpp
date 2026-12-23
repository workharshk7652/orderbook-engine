
#include "order.hpp"
#include "order_book.hpp"
#include "order_queue.hpp"
#include "slab_allocator.hpp"
#include "lobster_parser.hpp"
#include "historical_book.hpp"
#include "lobster_snapshot.hpp"
#include "grpc_gateway.hpp" 

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <syncstream>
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

// Stats
std::atomic<uint64_t> total_trades{0};

static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> shutdown_requested{false};

// path to Lobster CSV — set in main()
static std::string g_data_path;


using ReplayClock = std::chrono::steady_clock;
constexpr uint64_t replay_warmup = 1000;
constexpr size_t replay_sample_limit = 100000;

struct ReplayMetrics {
    struct Sample {
        int64_t queue_ns;
        int64_t service_ns;
        int64_t total_ns;
    };

    std::vector<Sample> samples;
    uint64_t completed = 0;
    uint64_t rejected = 0;
    ReplayClock::time_point start;
    ReplayClock::time_point end;
};

static int64_t elapsed_ns(ReplayClock::time_point start, ReplayClock::time_point end) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
}

static void print_latency(const char* name, std::vector<int64_t>& values) {
    std::sort(values.begin(), values.end());
    // Nearest rank, with ranks starting at one.
    const auto n = values.size();
    std::cout << name << " samples=" << n << " p50_ns=" << values[(n + 1) / 2 - 1];
    if (n >= 100) std::cout << " p99_ns=" << values[(99 * n + 99) / 100 - 1];
    std::cout << '\n';
}

static void print_replay_metrics(const ReplayMetrics& metrics) {
    const auto duration = metrics.completed ? elapsed_ns(metrics.start, metrics.end) : 0;
    std::cout << "replay_metrics warmup=" << replay_warmup << " completed=" << metrics.completed
              << " rejected=" << metrics.rejected << " elapsed_ns=" << duration;
    if (duration > 0)
        std::cout << " events_per_sec=" << metrics.completed * 1e9 / duration;
    std::cout << '\n';

    if (!metrics.samples.empty()) {
        std::vector<int64_t> values;
        values.reserve(metrics.samples.size());
        for (auto sample : metrics.samples) values.push_back(sample.queue_ns);
        print_latency("submission_to_dequeue", values);
        values.clear();
        for (auto sample : metrics.samples) values.push_back(sample.service_ns);
        print_latency("matching_service", values);
        values.clear();
        for (auto sample : metrics.samples) values.push_back(sample.total_ns);
        print_latency("submission_to_match", values);
    }

    std::vector<int64_t> clock_pairs;
    clock_pairs.reserve(10000);
    for (int i = 0; i < 10000; ++i) {
        auto first = ReplayClock::now();
        auto second = ReplayClock::now();
        clock_pairs.push_back(elapsed_ns(first, second));
    }
    print_latency("back_to_back_clock", clock_pairs);
}

void producer_fn(int cpu, bool measure) {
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
        for (size_t i = 0; i < 100000 && !shutdown_requested.load(); i++) {
            OrderEvent event{
                .id = i + 1,
                .price = 180050,
                .timestamp = i,
                .quantity = 100,
                .symbol_id = 1,
                .side = (i % 2 == 0) ? Side::BUY : Side::SELL,
                .type = OrderType::LIMIT
            };
            order_queue.submit(event, measure ? ReplayClock::now() : ReplayClock::time_point{});
            sent++;
        }
    } else {
        std::string line;
        while (!shutdown_requested.load() && std::getline(file, line)) {
            auto message = LobsterParser::parse_row(line);
            auto event = message ? message->matching_event() : std::nullopt;
            if (!event) {
                skipped++;
                continue;
            }

            order_queue.submit(*event, measure ? ReplayClock::now() : ReplayClock::time_point{});
            sent++;
        }
    }

    order_queue.close();
    std::osyncstream(std::cout) << "[producer] sent="    << sent
              << "  skipped=" << skipped << "\n";
}



void engine_fn(int cpu, ReplayMetrics* metrics) {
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
            const bool sample = metrics && processed >= replay_warmup &&
                                metrics->samples.size() < replay_sample_limit;
            const auto match_start = sample ? ReplayClock::now() : ReplayClock::time_point{};
            auto outcome = book.process_event(item->event, fills);
            if (metrics && processed + 1 >= replay_warmup) {
                auto match_end = ReplayClock::now();
                if (processed + 1 == replay_warmup) {
                    metrics->start = match_end;
                } else {
                    ++metrics->completed;
                    if (outcome.status == OrderStatus::REJECTED) ++metrics->rejected;
                    metrics->end = match_end;
                    if (sample)
                        metrics->samples.push_back({
                            elapsed_ns(item->submitted_at, match_start),
                            elapsed_ns(match_start, match_end),
                            elapsed_ns(item->submitted_at, match_end)});
                }
            }
            trades += fills.size();
            if (outcome.reason == RejectReason::POOL_EXHAUSTED) ++exhausted;
            if (item->reply)
                item->reply->set_value({outcome, std::move(fills)});
            processed++;
        } else if (order_queue.drained()) {
            break;
        }
    }

    if (exhausted)
        std::cerr << "[engine] pool exhausted, rejected=" << exhausted << "\n";
    total_trades.store(trades, std::memory_order_relaxed);
    std::osyncstream(std::cout) << "[engine]   processed=" << processed
              << "  trades=" << trades << "\n";
}


void signal_handler(int) {
    shutdown_requested.store(true, std::memory_order_release);
}


static int replay_historical(const std::string& path, const char* snapshot_path) {
    std::ifstream input(path);
    if (!input) {
        std::cerr << "Cannot open historical message file: " << path << '\n';
        return 1;
    }

    std::ifstream snapshots;
    if (snapshot_path) {
        snapshots.open(snapshot_path);
        if (!snapshots) {
            std::cerr << "Cannot open historical snapshot file: " << snapshot_path << '\n';
            return 1;
        }
    }
    std::string snapshot_line;
    std::vector<SnapshotRank> levels;
    SnapshotComparison comparison;
    uint64_t rows = 0;
    HistoricalBook book;
    uint64_t applied = 0, missing = 0, invalid = 0, malformed = 0, unsupported = 0;
    uint64_t executions = 0, executed_shares = 0, hidden = 0, crosses = 0, mismatches = 0;
    std::string line;
    while (!shutdown_requested.load() && std::getline(input, line)) {
        // Consume one post-event snapshot per physical message, even for skipped rows.
        ++rows;
        if (snapshot_path && (!std::getline(snapshots, snapshot_line) ||
                              !parse_snapshot(snapshot_line, levels))) {
            std::cerr << "Missing or invalid snapshot at row " << rows << '\n';
            return 1;
        }
        auto msg = LobsterParser::parse_row(line);
        if (!msg) {
            ++malformed;
            continue;
        }
        // Tape totals include executions whose original submission is unavailable.
        if (msg->type == LobsterType::VISIBLE_EXECUTION) {
            ++executions;
            executed_shares += msg->quantity;
        }
        switch (book.apply(*msg)) {
            case ReplayResult::APPLIED: ++applied; break;
            case ReplayResult::DELETED_WITH_MISMATCH:
                ++mismatches;
                ++applied;
                break;
            case ReplayResult::MISSING_ORDER: ++missing; break;
            case ReplayResult::INVALID_UPDATE: ++invalid; break;
            case ReplayResult::NON_DISPLAYED:
                if (msg->type == LobsterType::HIDDEN_EXECUTION) ++hidden;
                else ++crosses;
                break;
            case ReplayResult::UNSUPPORTED: ++unsupported; break;
        }
        if (snapshot_path) comparison.compare(book, levels);
    }
    if (input.bad() || (input.fail() && !input.eof())) {
        std::cerr << "Error reading historical message file\n";
        return 1;
    }

    if (snapshot_path && !shutdown_requested.load()) {
        if (!rows || std::getline(snapshots, snapshot_line) || snapshots.bad() || !snapshots.eof()) {
            std::cerr << "Expected one snapshot per message for " << rows << " rows\n";
            return 1;
        }
    }

    std::cout << "Historical reconstruction (observed orders only)\n"
              << "rows=" << rows << " processed=" << applied
              << " skipped=" << malformed + hidden + crosses << " rejected=" << missing + invalid
              << " unsupported=" << unsupported << '\n'
              << "applied=" << applied << " missing=" << missing << " invalid=" << invalid
              << " malformed=" << malformed << " unsupported=" << unsupported << '\n'
              << "deletion_mismatches=" << mismatches << " visible_executions=" << executions
              << " visible_shares=" << executed_shares << " hidden_executions=" << hidden
              << " crosses=" << crosses << '\n'
              << "orders=" << book.order_count() << " bid_levels=" << book.bids().size()
              << " ask_levels=" << book.asks().size() << '\n';
    if (snapshot_path) {
        std::cout << "snapshot_rows=" << comparison.rows << " depth=" << levels.size()
                  << " exact_rows=" << comparison.exact_rows << '\n'
                  << "exact_levels=" << comparison.exact << " missing_prices=" << comparison.missing
                  << " below_quantity=" << comparison.below << " above_quantity=" << comparison.above
                  << " rank_mismatches=" << comparison.rank_mismatches
                  << " unexpected_levels=" << comparison.unexpected_levels << '\n';
    }
    if (shutdown_requested.load()) std::cout << "Replay interrupted\n";
    return 0;
}

int main(int argc, char* argv[]) {

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // ---- mode detection ----
    bool grpc_mode = false;
    bool measure = false;
    std::string data_path = "../data/lobster_data.csv";

    for (int i = 1; i < argc; i++) {
        std::string arg(argv[i]);
        if (arg == "--historical") {
            const bool validate = argc == 5 && std::string_view(argv[3]) == "--snapshots" &&
                                  !std::string_view(argv[4]).starts_with("--");
            if (i != 1 || (argc != 3 && !validate) || std::string_view(argv[2]).starts_with("--")) {
                std::cerr << "Usage: engine --historical messages.csv [--snapshots orderbook.csv]\n";
                return 1;
            }
            return replay_historical(argv[2], validate ? argv[4] : nullptr);
        }
        if (arg == "--snapshots") {
            std::cerr << "--snapshots requires --historical messages.csv\n";
            return 1;
        }
        if (arg == "--grpc") {
            grpc_mode = true;
        } else if (arg == "--metrics") {
            measure = true;
        } else {
            data_path = arg;   // treat as file path
        }
    }

    if (grpc_mode && measure) {
        std::cerr << "--metrics is available for simulated replay only\n";
        return 1;
    }
    const auto cpus = select_worker_cpus();
    if (grpc_mode) {
        std::cout << "Order book engine — M6 (gRPC gateway)\n";
        std::cout << "sizeof(Order) = " << sizeof(Order) << " bytes\n\n";

        OrderBookServiceImpl service(order_queue);
        auto server = start_grpc_server(service);
        if (!server) {
            std::cerr << "[grpc] server startup failed\n";
            return 1;
        }
        std::thread engine(engine_fn, cpus.engine, nullptr);

        while (!shutdown_requested.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        std::cout << "\n[main] shutdown signal received\n";
        service.stop_admission();
        // Let active calls finish while the engine drains, then cancel idle streams.
        server->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(2));
        server->Wait();
        engine.join();

        std::cout << "[engine] total trades: "
                  << total_trades.load() << "\n";
    } else {
        // ---- file replay mode (M4/M5 — unchanged) ----
        g_data_path = data_path;

        std::cout << "Simulated matching (LOBSTER CSV)\n";
        std::cout << "sizeof(Order)  = " << sizeof(Order) << " bytes\n";
        std::cout << "Data file:     " << g_data_path << "\n\n";

        ReplayMetrics metrics;
        if (measure) metrics.samples.reserve(replay_sample_limit);
        auto t_start = ReplayClock::now();

        std::thread producer(producer_fn, cpus.producer, measure);
        std::thread engine(engine_fn, cpus.engine, measure ? &metrics : nullptr);

        producer.join();
        engine.join();

        auto t_end = ReplayClock::now();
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
        if (measure) print_replay_metrics(metrics);
    }

    return 0;
}

