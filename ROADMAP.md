# C++ limit order book roadmap

Improve the existing engine into a correct, efficient system with reproducible evidence for engineering interviews. Follow [AGENTS.md](AGENTS.md) for the one-submodule workflow. Append verified results and engineering decisions to [DEVELOPMENT.md](DEVELOPMENT.md) after each completed submodule.

**Next up is 2.1, allocation and object lifetime audit.** Await the next command. Module 1 is complete. All entries from 2.1 onward are pending unless explicitly marked complete. Each entry defines its acceptance criteria in addition to the shared build, test, review and reporting requirements.

## 0. Reproducible baseline — complete

Verified before the documentation commit on a clean correctness-and-performance branch at 9d48271. Linux under WSL2, CMake Debug, /usr/bin/c++, C++20. GoogleTest, Google Benchmark, gRPC and Python are part of the project.

```sh
cmake --build build-debug -j$(nproc)
ctest --test-dir build-debug --output-on-failure
./build-debug/test_order_book
```

The engine, benchmark and three test executables built. All 3 CTest targets passed with 30 GoogleTest cases (17 OrderBook, 6 SPSC, 7 SlabAllocator). The direct order book run passed the same 17 cases. Check test_spsc and test_allocator in build-debug or the CTest log for exact counts. Keep Debug, optimized Release and sanitizer builds separate. This baseline establishes no performance or sanitizer results.

### Architecture

- src/main.cpp runs the matching thread and requests CPU affinity. Synthetic or historical input and the alternative gRPC path feed order pointers through include/spsc_queue.hpp, a ring with acquire/release publication and separate aligned counters.
- include/order.hpp defines a 64-byte aligned Order. include/order_book.hpp holds ordered bid and ask maps with intrusive doubly linked FIFO lists. A hash index maps active IDs to order pointers and price-level iterators. Matching has a single owner. Queue progress guarantees require separate verification.
- include/slab_allocator.hpp provides an mmap-backed pool with an intrusive free list. src/grpc_gateway.cpp implements the RPCs in proto/order.proto.
- include/fix_parser.hpp contains LobsterParser for LOBSTER CSV. It currently admits event types 1–3 and provides no FIX protocol support. simulator/market_sim.py generates synthetic data and simulator/feed_engine.py feeds the engine.
- tests/ covers the book, ring and pool. bench/bench_engine.cpp registers BM_ParseOrder and BM_FullEngine. Their methodology remains unverified.

## 1. Matching correctness

- **1.1 complete (5ec9c09).** Validate new orders before mutation and reject duplicate active IDs. Tests cover duplicates, zero quantity and invalid price.
- **1.2 complete (0d63a68).** Match directly at resting prices in price-time order. Only residual limit quantity enters the book, avoiding insertion and removal for fully executable orders. Tests cover both sweep directions, timestamps and residual handling.
- **1.3 complete (9d48271).** Retain stable map iterators in the ID index while preserving Order layout. Hash lookup, FIFO unlink and iterator erasure give expected amortized O(1) cancellation. Tests cover head, middle and tail removal, level recreation and growth by 4,096 orders.

### 1.4A. Market orders and aggregate overflow — complete

The shared matching loop ignores market prices and preserves best-price FIFO execution at resting prices. Only limits can rest. Unfilled market quantity stays in remaining_qty for reporting and the ID is immediately reusable. PriceLevel::total_qty is now uint64_t while individual quantities remain uint32_t. Allocator and gateway behavior is unchanged. Explicit expiry responses remain in 3.4.

All four new cases failed before implementation and passed afterward with `./build-debug/test_order_book --gtest_filter='OrderBook.Market*:OrderBook.LevelQuantity*'`. They cover a multi-level buy with FIFO, a sell exhausting bids, empty-book expiry, ID reuse and level totals above UINT32_MAX through removal. The three baseline commands above passed with 3/3 CTest targets and 34/34 cases (21 OrderBook, 6 SPSC, 7 SlabAllocator). No sanitizer or benchmark run.

### 1.4B. Partial cancellation — complete

`cancel_order(id, quantity)` returns false without mutation for unknown IDs, zero or excessive reductions. A smaller reduction updates remaining and aggregate quantities in place, preserving FIFO. An exact reduction removes the order and sets its remainder to zero. ID-only calls and CANCEL events retain full removal with the unexecuted quantity preserved. Empty levels are erased through stored iterators. Cancellation remains expected amortized O(1).

Four new tests cover priority, totals, validation after a fill, exact removal, ID reuse and legacy event handling. `./build-debug/test_order_book --gtest_filter='OrderBook.*Cancel*'` passed 8/8. All three baseline commands passed with 3/3 CTest targets and 38/38 cases (25 OrderBook, 6 SPSC, 7 SlabAllocator). No sanitizer or benchmark run.

### 1.4C. Amendments — complete

Our simplified exchange policy uses `modify_order(id, price, quantity, timestamp)` with an absolute target for outstanding quantity. Unknown IDs, nonpositive prices and zero quantities return nullopt without mutation. Accepted requests return a trade vector, possibly empty. Identical terms are a no-op. A changed order starts with quantity and remaining_qty set to the target before any new fills. Prior executions remain in trade records.

Same-price reductions retain FIFO position and timestamp. Increases move to the tail with the amendment timestamp. Both take expected O(1). Repricing removes the old entry and submits the same ID and side at the new price and timestamp. Matching uses resting prices and only the residual joins the destination tail. For K fills and P levels, expected amortized work is O(1 + K) plus O(log(P + 1)) if a residual rests.

`./build-debug/test_order_book --gtest_filter='OrderBook.Modify*'` passed 6/6 covering reductions after fills, increases after cancellation, destination priority, crossing with partial and full fills, ID reuse and invalid or unchanged requests. All three baseline commands passed with 3/3 CTest targets and 44/44 cases (31 OrderBook, 6 SPSC, 7 SlabAllocator). No sanitizer or benchmark run.

### 1.5. Invariants — complete

Call check_invariants() on the owning thread between events while all indexed objects and iterators are live. It checks the uncrossed spread, nonempty levels, side, symbol, price, positive remaining quantities, FIFO endpoints and links, aggregate sums and exact index membership. Expected O(orders + levels) time and constant auxiliary space. Tests call it explicitly to avoid scanning during ordinary matching. Trade ordering and positive fills are checked from event results.

The first valid new order binds the book to its numeric symbol for life, including after it empties. CANCEL events must match. Direct ID operations are scoped to that book. The gateway binds both RPCs to the first requested string (including empty) before order validation and rejects mismatches before allocation. This prevents aliasing under ID 1 but leaves concurrent queue access for 3.3. Ask display now starts at the lowest price.

The baseline commands passed with 3/3 CTest targets and 49/49 cases (36 OrderBook, 6 SPSC, 7 SlabAllocator). `./build-debug/test_order_book --gtest_filter='OrderBook.Invariants*:OrderBook.InvalidEvents*:OrderBook.Symbol*:OrderBook.Display*'` passed 5/5 including deliberate corruption, invalid inputs, symbol isolation and six ask levels. A temporary in-process gRPC smoke test passed same-symbol acceptance and cross-symbol rejection for unary and streaming calls. No sanitizer or benchmark run.

## 2. Memory management

- **2.1** Trace every allocation and owner through exhaustion and teardown. Audit alignment, placement new, object lifetime and free-list representation.
- **2.2** Separate incoming events from internal resting objects. Evaluate compact value events for thread handoff and document ownership.
- **2.3** Give the engine thread exclusive responsibility for allocating and freeing resting orders. Verify the producer needs no shared pool synchronization.
- **2.4** Recycle filled and cancelled slots once all references are gone. Test rejection, market expiry, exhaustion, sustained reuse and shutdown for leaks and stale references.
- **2.5** Account for allocations in maps, the hash index, trade vectors and other containers. Measure a defined operation boundary before optimizing or claiming allocation freedom.

## 3. Concurrency and networking

- **3.1** Explain acquire/release happens-before relationships and producer/consumer ownership. Test usable capacity and wraparound. Verify target atomic lock-free guarantees.
- **3.2** Review alignment, false sharing and spin waits. Check affinity return values and actual CPU placement.
- **3.3** Choose the simplest safe sequencing path for concurrent gRPC calls. Enforce queue ownership and define bounded backpressure. Test concurrent producers and saturation.
- **3.4** Return actual engine outcomes for accepted, rejected, resting, partially filled, fully filled, cancelled and expired orders. Test RPC results through processing beyond enqueue.
- **3.5** Drain queues, stop threads and release shared resources in order. Verify exact concurrent sequences and shutdown under load, and run TSan.

## 4. Historical data and simulation

- **4.1** Rename the LOBSTER reader and test event mapping, precise timestamps, integer price scaling and malformed rows. Document parsing and copying boundaries.
- **4.2** Separate historical reconstruction from simulated matching. Apply submissions, partial cancellations, deletions and recorded executions directly. Never regenerate historical trades through matching. Document missing initial state and depth limits.
- **4.3** Compare reconstructable levels against corresponding LOBSTER snapshots. Explain discrepancies and count processed, skipped, rejected and unsupported events separately.
- **4.4** Retain and validate geometric Brownian motion for mid-price, Ornstein–Uhlenbeck spreads and intraday arrival intensity. Distinguish fixed-count conditional sampling from unconditional Poisson arrivals. Track active orders for realistic cancellations. Reproduce configurable workload mixes with fixed seeds.

## 5. Correctness validation

- **5.1** Build an independent, simple reference matcher using the documented policies.
- **5.2** Compare trades, remaining orders, levels and quantities after seeded randomized events. Preserve reproducible failing sequences.
- **5.3** Stress cancellation, amendments, duplicates, extreme quantities, empty books, partial fills, exhaustion and sustained reuse.
- **5.4** Run ASan, UBSan and TSan in appropriate separate builds. Record commands, test counts, seeds, findings and limitations. Clean runs cannot prove correctness.

## 6. Benchmark fundamentals and instrumentation

Explain each major measurement concept before implementing it. Keep correctness checks separate and use optimized Release builds for measurements.

- Define timing boundaries for queue wait, service and end-to-end latency. Explain wall time versus CPU cycles, choose a clock and quantify instrumentation overhead.
- Explain open-loop and closed-loop generation, coordinated omission, offered load, achieved throughput and saturation. Record arrivals and completions consistently.
- Control warm-up, compiler optimization, dead-code elimination, affinity, cache locality, frequency scaling and scheduling. Document remaining variation.
- Report sample count, mean, median, p90, p95, p99, p99.9 and maximum latency. Explain whether the sample supports each tail estimate.

## 7. Controlled experiments and profiling

- **7.1** Compare parsers on identical rows with equivalent validation and output.
- **7.2** Compare standard and slab allocation with equivalent workloads and object lifetimes.
- **7.3** Compare bounded mutex and SPSC queues, then aligned and unaligned counters under matched conditions.
- **7.4** Measure insertion, cancellation, matching, partial fills and sweeps. Isolate insertion order relative to matching and tree lookup versus stored iterators for cancellation.
- **7.5** Vary offered rates, book sizes and workload mixes. Record achieved throughput, all three latency boundaries, occupancy, rejections, drops and fills. Distinguish events, orders, trades and executed units.
- **7.6** Use Google Benchmark, latency histograms and Linux perf where available. Investigate cycles, cache misses, branch mispredictions, allocation costs and context switches. Report unavailable counters explicitly.
- **7.7** Repeat independent or blocked runs. Randomize or interleave variants where appropriate. Analyze variation and confidence intervals in Python without assuming independent consecutive latencies. Plot results and record hardware, OS, compiler, flags, CPU configuration, commands, workloads and seeds. Disclose WSL virtualization limits and seek native Linux replication for low-latency claims.
- **7.8 optional** Include Java only with equivalent functionality, workloads, timing boundaries and experimental conditions. Otherwise omit the comparison.

## 8. Documentation and CV validation

Deliver the validated engine, reproducible scripts, raw outputs, Python latency and throughput plots, methodology, hardware details, GitHub README and concise performance report. Prepare interview explanations of architecture, data structures, concurrency, ownership and measurement limits.

Write three defensible, quantified CV bullets covering architecture and resource management, measured performance and optimization effects, and market data, stochastic modelling and validation.

### Claims awaiting evidence or correction

Do not publish the legacy figures of 417K NASDAQ orders, about 400K trades/s, 87 ns/order, 10.5M parses/s or roughly 1,000× lower p99 than Java without reproducible supporting experiments. Verify dataset provenance and counting units. Drop the zero-copy FIX description. Qualify cancellation as expected amortized O(1). Establish allocation boundaries before any zero-allocation claim. Describe single-thread matching separately from lock-free communication. The former 21-test count is superseded by the baseline above.

## Open issues

Update this register with evidence as work progresses.

| Current issue | Target |
|---|---|
| Processed pool slots lack safe reclamation | 2.1–2.4 |
| Concurrent RPC handlers can violate single-producer ownership | 3.3 |
| Empty trade vector conflates rejection and acceptance without fills. is_filled() cannot distinguish exact reductions from executions | 3.4 |
| Misleading parser name and incomplete historical event semantics | 4.1–4.3 |
| Differential and stress coverage incomplete | 5 |
| Existing benchmark methodology unverified | 6–7 |
