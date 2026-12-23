# C++ limit order book roadmap

Personal portfolio project for HFT, quant developer and C++ systems interviews. Preserve working functionality and prioritize correctness, simplicity, measurable performance and interview relevance. Fix confirmed memory safety, race and matching bugs. Avoid production feature expansion, unnecessary abstractions, exhaustive edge cases and large refactors. Follow [AGENTS.md](AGENTS.md) and update [DEVELOPMENT.md](DEVELOPMENT.md) after each submodule.

**The portfolio roadmap is complete.** The gateway TSan limitation remains documented in Module 5.4.

## 0. Reproducible baseline — complete

Verified before the documentation commit on a clean correctness-and-performance branch at 9d48271. Linux under WSL2, CMake Debug, /usr/bin/c++, C++20. GoogleTest, Google Benchmark, gRPC and Python are part of the project.

```sh
cmake --build build-debug -j$(nproc)
ctest --test-dir build-debug --output-on-failure
./build-debug/test_order_book
```

The engine, benchmark and three test executables built. All 3 CTest targets passed with 30 GoogleTest cases (17 OrderBook, 6 SPSC, 7 SlabAllocator). The direct order book run passed the same 17 cases. Check test_spsc and test_allocator in build-debug or the CTest log for exact counts. Keep Debug, optimized Release and sanitizer builds separate. This baseline establishes no performance or sanitizer results.

### Architecture

- src/main.cpp runs the matching thread and verifies Linux worker affinity at startup. Simulated CSV input and the alternative gRPC path feed OrderEvent values through include/order_queue.hpp and include/spsc_queue.hpp, a ring with acquire/release publication and separate aligned counters.
- include/order.hpp defines a 64-byte aligned Order. include/order_book.hpp holds ordered bid and ask maps with intrusive doubly linked FIFO lists. A hash index maps active IDs to order pointers and price-level iterators. Matching has a single owner. Queue progress guarantees require separate verification.
- include/slab_allocator.hpp provides an mmap-backed pool with an intrusive free list. src/grpc_gateway.cpp implements the RPCs in proto/order.proto.
- include/lobster_parser.hpp reads LOBSTER message types 1–7. Only submissions and full deletions enter simulated matching. The separate --historical path updates include/historical_book.hpp directly in file order. simulator/market_sim.py generates synthetic data and simulator/feed_engine.py feeds the engine.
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

### 2.1. Allocation and lifetime audit — complete

Audited the C++ engine and benchmarks at 714a135. The findings below describe existing behavior. Production code is unchanged.

| Storage or path | Owner and lifetime |
|---|---|
| Pool in src/main.cpp | main heap-allocates the allocator. Its anonymous private mmap requests 500,000 × 64 = 32,000,000 bytes of slot storage, despite the million-slot comment. Linux uses MAP_POPULATE. Mapping failure throws. Deleting the pool unmaps the whole region. |
| Synthetic and CSV producers | allocate pops a slot. Placement new constructs Order{} there. Failed parses immediately return the slot. Valid inputs enter the ring. Synthetic generation breaks silently on exhaustion, CSV logs and stops. File streams and strings own their buffers. The parser borrows a string_view and copies timestamp text into a local array. |
| Unary and streaming RPCs | Both construct in shared slots after symbol validation. Unary exhaustion returns RESOURCE_EXHAUSTED. Streaming breaks and returns OK. Server, symbol string, protobuf messages and RPC buffers have separate lifetimes. Concurrent handlers can race on the plain free list and counters as well as the SPSC queue. |
| include/spsc_queue.hpp | A global inline array holds 65,536 pointers. Popping releases a ring position only. A producer waiting for space still holds its allocated slot. |
| include/order_book.hpp | The engine thread owns the book. Ordered maps own price levels. The hash table owns entries and buckets. FIFO links and index pointers borrow stable Order addresses. Node creation, rehash and trade vector growth can allocate. Trade values copy IDs, quantities, price and timestamp. The engine discards each result after counting. |
| bench/bench_engine.cpp | The global vector owns input strings. BM_ParseOrder uses a live stack Order. BM_FullEngine maps 100,000 slots per iteration and writes through allocate() without explicitly constructing Order. Only failed parses return slots. The local book dies before the pool unmaps. |
| Teardown | Normal replay joins both workers before pool deletion. Early shutdown can leave a producer spinning on a full queue after the consumer exits. In RPC mode the detached server may still access the pool after deletion. Thread and runtime storage is separate from the slab. |

**Slot representation.** Free slots store a next pointer in the same bytes used by an Order. Setup links N slots in O(N). Pop and push are O(1) under exclusive access. A cast alone does not start an object lifetime. Explicitly construct FreeNode on initialization and return, and construct Order before parser writes. Trivial destruction permits skipping destructor work but does not establish the next object's lifetime. make uses placement new and destroy calls the destructor before returning storage. A throwing constructor would strand the popped slot.

**Alignment and bounds.** The observed page size was 4,096 bytes and Order has 64-byte size and alignment. Each stride preserves alignment for Order and FreeNode here. The generic size check alone cannot ensure pointer-aligned strides or support arbitrary over-alignment. N × sizeof(T) lacks an overflow guard. Double returns and foreign pointers are unchecked.

**Reclamation gap.** No successfully queued slot returns to the free list. This includes rejected inputs, expired markets, cancel commands, their removed targets and both sides of completed fills. Partial fills and reductions can leave a live order linked. Repricing temporarily unlinks and resubmits the same object. Unconditional release after add_order would overwrite a live order's ID with free-list metadata. Returning only the incoming pointer would also miss completed resting counterparties. Adding consumer-side returns to this producer-owned free list would introduce unsynchronized mutation.

**Reproduction.** Run the baseline Debug commands and `./build-debug/test_allocator`. All 3 targets passed, 50/50 cases (36 book, 6 SPSC, 8 allocator). The new one-slot test exercises make, exhaustion, destroy and reconstruction. The existing MakeConstructsObject test manually uses placement new.

```sh
python3 - <<'PYTHON' | timeout 30 ./build-debug/engine /dev/stdin
for i in range(1, 500003):
    print(f'34200.1,1,{i},100,1750000,{1 if i%2 else -1}')
PYTHON
```

Observed 500,000 sent and processed, zero skipped, 250,000 trades and pool exhaustion. The equal-size alternating pairs leave no resting orders after each pair. This is an exhaustion reproduction, with no timing claim. No sanitizer or allocation profiler ran.

### 2.2. Separate events from resting orders — complete

Synthetic, LOBSTER and RPC producers submit OrderEvent values. Producers can reuse their input after publication. The engine converts each popped value to an independent Order with fresh links and remaining quantity. Only limits need stable slab storage. Market and cancel requests use local storage because add_order never retains them. The benchmark also parses into live events and constructs pooled limits with make. Direct OrderBook callers still own their Order objects.

The event measured 40 bytes here, versus an 8-byte pointer and a 64-byte Order. At 65,536 entries this changes ring payload from 512 KiB to 2.5 MiB. The extra copying removes pointer lifetime coupling. No performance gain is assumed. Main still constructs and deletes the pool. Until reclamation, OrderQueue reserves one of 500,000 admissions per limit, including rejected or immediately filled limits. The RPC submission mutex serializes access to both the admission count and ring, including while waiting for capacity. Concurrent load, backpressure and shutdown remain open.

All baseline commands passed, 3/3 CTest targets and 52/52 cases (36 book, 8 SPSC, 8 allocator). `./build-debug/test_spsc --gtest_filter='SPSC.Order*'` passed 2/2. Synthetic replay processed 100,000 events with 50,000 trades. A CSV smoke test processed four events including cancellation, skipped one header and produced one trade. The 2.1 exhaustion replay again stopped at 500,000 limits and 250,000 trades. A temporary in-process gRPC test checked unary limit and streaming market delivery and symbol rejection. No sanitizer or benchmark measurements.

### 2.3. Engine-owned slab allocator — complete

engine_fn constructs a local pool before the book. Reverse destruction order keeps all borrowed addresses valid until the book is gone. No production producer or gateway holds a pool reference. Free-list access needs no shared lock. OrderQueue still owns its separate admission count. Replay timing now includes pool initialization and teardown, so earlier console throughput is not directly comparable.

Aligned byte slots provide storage for both T and FreeNode. The mapping reserves up to one alignment unit minus one byte for base adjustment. Compile-time checks reject zero capacity and size overflow. Placement new starts each free-node lifetime on setup and return. If T construction throws, make restores the slot and rethrows. Raw allocate still requires callers to construct T before using it.

All three new tests failed on the prior allocator in the observed run and passed after the change. The baseline commands passed 3/3 CTest targets and 55/55 cases (36 book, 8 SPSC, 11 allocator). Focused command: `./build-debug/test_allocator --gtest_filter='*ConstructorFailure*:*OddSized*:*OverAligned*'`. Separate allocator-only builds used the following command with SAN set to address and undefined in turn.

```sh
g++ -std=c++20 -g -O1 -fsanitize="$SAN" -fno-sanitize-recover=all -fno-omit-frame-pointer -no-pie -Iinclude tests/test_allocator.cpp -lgtest_main -lgtest -pthread -o "/tmp/test_allocator-$SAN"
"/tmp/test_allocator-$SAN"
```

Both passed 11/11 with no findings. LeakSanitizer required a rerun outside sandbox tracing. A temporary linker trace using --wrap=mmap and --wrap=munmap showed the same worker mapping and successfully unmapping 32,000,063 bytes during synthetic replay (100,000 orders, 50,000 trades). The 2.1 replay still exhausted admission after 500,000 limits and 250,000 trades. No TSan or benchmark run.

### 2.4. Safe memory reclamation — complete

The engine and full-engine benchmark use PooledOrderBook with an engine-local slab. OrderBook retains caller-owned semantics. Both use the same matching code. Pooled events match on the stack and allocate only a resting limit remainder. A full pool can still execute crossings. If a trade leaves a remainder it must have exhausted at least one counterparty, freeing a slot. A noncrossing limit at capacity returns nullopt. The engine counts that rejection and continues consuming events.

Full fills and cancellations unlink orders and erase their index entries before reuse. Reductions keep their slot. Repricing copies the order before cancellation. Book teardown cancels all remaining orders before the slab unmaps. A one-bit-per-slot allocation map rejects foreign, misaligned and already-free returns. It cannot identify a stale pointer after address reuse. No pooled order pointer escapes the book API.

Removed the temporary producer-side limit count. The queue test now verifies delivery beyond 500,000 submissions. RPC ACCEPTED still acknowledges enqueue only. Capacity failures are counted at the engine and no longer reported synchronously by the gateway. End-to-end responses and coordinated thread shutdown remain in 3.4–3.5.

Baseline commands passed 3/3 CTest targets with 61/61 cases (41 book including 5 pooled, 8 SPSC, 12 allocator). Focused filters were PooledOrderBook.*, *RejectForeign* and *BeyondPool*. The pooled tests cover 10,000 one-slot reuse cycles, rejection, market expiry, partial and complete removal, repricing, exhaustion recovery and shutdown with live orders. The temporary in-process RPC smoke test passed.

The 2.1 replay now processes all 500,002 rows and generates 250,001 trades. A second replay submitted 500,001 equal bids, cancelled ID 1, added a higher bid and crossed it. All 500,004 events were processed with one capacity rejection and one trade. Separate ASan and UBSan binaries passed all 61 tests without findings. LeakSanitizer required a rerun outside sandbox tracing. Reproduce with SAN set to address and undefined separately.

```sh
g++ -std=c++20 -O0 -g -fsanitize="$SAN" -fno-sanitize-recover=all -fno-omit-frame-pointer -no-pie -Iinclude tests/test_allocator.cpp tests/test_order_book.cpp tests/test_spsc.cpp -lgtest_main -lgtest -pthread -o "/tmp/tests-$SAN"
"/tmp/tests-$SAN"
```

### 2.5. Hot-path allocation analysis — complete

The standalone single-threaded probe in [bench/measure_allocations.cpp](bench/measure_allocations.cpp) replaces ordinary scalar C++ new and delete only in that executable. It counts successful requests, requested bytes and frees during each labeled operation, including result consumption and destruction of a fresh result. Each mode starts with a fresh book and follows the same event sequence. Setup, sweep seeding, invariant checks, printing and final teardown are outside the counters. The 128-limit row is a batch. Array and over-aligned allocation APIs, direct malloc, mmap, allocator overhead, parsing and RPCs are outside the measurement. This is neither a latency test nor a total memory usage estimate.

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --target measure_allocations -j$(nproc)
./build-release/measure_allocations
```

Three identical CSV runs on WSL2, GCC 12.4/libstdc++, -O2, C++20. Cells show calls / requested bytes / frees. The original workload rows in fresh mode also matched the pre-change run.

| Operation | Fresh result | Reused result |
|---|---:|---:|
| Ring round trip, slab make/destroy, duplicate ID, partial cancel or quantity increase (each) | 0 / 0 / 0 | 0 / 0 / 0 |
| First resting limit | 3 / 208 / 0 | 3 / 208 / 0 |
| Existing level | 1 / 32 / 0 | 1 / 32 / 0 |
| New level after first | 2 / 104 / 0 | 2 / 104 / 0 |
| Cancel retaining level | 0 / 0 / 1 | 0 / 0 / 1 |
| Cancel removing level | 0 / 0 / 2 | 0 / 0 / 2 |
| First partial fill | 1 / 40 / 1 | 1 / 40 / 0 |
| Next full fill | 1 / 40 / 3 | 0 / 0 / 2 |
| Eight-level sweep | 4 / 600 / 20 | 3 / 560 / 19 |
| Repeat eight-level sweep | 4 / 600 / 20 | 0 / 0 / 16 |
| 128 limits at one level | 133 / 7944 / 4 | 133 / 7944 / 4 |
| Reprice to empty level | 2 / 104 / 1 | 2 / 104 / 1 |

The insertion deltas are consistent with a 32-byte ID node, a 72-byte price node and initial bucket storage of 104 bytes. The batch includes hash bucket growth. These are implementation-specific inferences from operation totals. FIFO links and slab slots live in existing storage. The engine and full-engine benchmark now clear a caller-owned trade vector before every event. The buffer retains its peak capacity. Larger sweeps can still grow it. The original value-returning API remains available. No ID table preallocation was added without a justified occupancy target.

The baseline Debug commands passed 3/3 CTest targets and 63/63 tests (43 book, 8 queue, 12 allocator). `./build-debug/test_order_book --gtest_filter='PooledOrderBook.*'` passed 7/7, including stale output after duplicate rejection and exhaustion. The 2.1 replay processed 500,002 events with 250,001 trades. No sanitizer or timing run for this submodule.

## 3. Concurrency and networking

### 3.1. SPSC correctness — complete

The file producer or serialized RPC handlers own tail. Only the engine owns head. The RPC mutex orders handoffs between publishing threads. Each role reads its own counter relaxed. The slot write happens before the consumer reads it through the release store and acquire load of tail. The consumer finishes copying before releasing head. The producer acquires head before reusing that slot. These two directions protect the non-atomic payload. The existing push and pop ordering was retained.

For a power-of-two capacity N, masking selects the slot while unsigned tail minus head distinguishes empty (0) and full (N) across counter rollover. All N slots are usable. A third-party observer can read an old head and a newer tail spanning multiple cycles. In five pre-fix Debug trials a four-slot ring reported peaks of 66, 56, 52, 56 and 182. This was an observation error. size_approx now acquires head to order the following tail sample after the publications already consumed, and caps the estimate at N. Neither size_approx nor empty provides a consistent snapshot during concurrent updates. Use push/pop outcomes for flow control and a separate completion signal for shutdown.

On x86-64 WSL2 with GCC 12.4, std::atomic<uint64_t>::is_always_lock_free and both actual counters' is_lock_free() returned true. Ring operations on OrderEvent take O(1) steps. OrderQueue::submit retries on a full queue and RPC publication uses a mutex. No end-to-end lock-free guarantee follows.

The baseline Debug commands and `./build-debug/test_spsc` passed 3/3 targets and 66/66 cases (43 book, 11 SPSC, 12 allocator). The concurrent test compares every field of 100,000 ordered events across uint64_t rollover. Both rollover tests passed 50/50 Release repetitions (5 million events in the concurrent case). Synthetic replay processed 100,000 orders and 50,000 trades. A queue-only TSan run passed 11/11 with no reported race after four startup failures from unexpected memory mappings. Full shutdown and RPC validation remain in 3.3–3.5.

```sh
cmake --build build-release --target test_spsc -j$(nproc)
timeout 60 ./build-release/test_spsc --gtest_filter='SPSC.ConcurrentEvents*:SPSC.FullCapacityAcross*' --gtest_repeat=50
g++ -std=c++20 -O1 -g -fsanitize=thread -fno-omit-frame-pointer -no-pie -Iinclude tests/test_spsc.cpp -lgtest_main -lgtest -pthread -o /tmp/test_spsc_tsan
timeout 45 /tmp/test_spsc_tsan
```

### 3.2. Cache locality and CPU affinity — complete

On this WSL2 guest, `lscpu -e=CPU,CORE,SOCKET,ONLINE` reported 16 logical CPUs across eight cores. CPUs 0 and 1 share a core. The old parent-side pinning also changed worker masks to 0 and 1 when launched under `taskset -c 4,6`. Linux workers now pin themselves before input or slab construction. The producer takes the first allowed CPU. The engine prefers a different sysfs thread sibling group, falling back to another allowed CPU or sharing the only one. RPC mode pins only the engine. Errors are nonfatal. A verified message requires a successful set, singleton mask readback and matching sched_getcpu() sample.

Independent checks of live worker masks and /proc task processor fields gave 0/2 for mask 0–15, 4/6 for 4,6, 4/5 for siblings 4,5 and 7/7 for CPU 7 alone. These are guest CPU observations. Host placement and cache residency remain unverified. The fixed cpu_set_t mask can fail on very large systems.

**Cache and waits.** Linux sysfs reported 64-byte L1 data cache lines. `gdb -q -batch -ex 'ptype /o order_queue.events_' ./build-debug/engine` showed head and tail offsets 2,621,440 and 2,621,504. Separate lines avoid counter-to-counter false sharing here. Both threads still read the other counter. Adjacent 40-byte payloads can share lines. The producer yields on a full ring, holding the submission mutex in RPC mode. The consumer busy-polls when empty, consuming CPU and competing with the producer on shared cores. Keep the existing layout and wait policy pending controlled measurements in Module 7.

All baseline Debug commands passed 4/4 CTest targets (66 GoogleTest cases and 3 Python integration cases). `python3 tests/test_affinity.py ./build-debug/engine -v` verified placement with restricted masks and a matching pair. CTest registers the integration suite on Linux when Python 3 is available. Synthetic replay processed 100,000 events and 50,000 trades on CPUs 0 and 2. No benchmark or sanitizer run.

### 3.3. gRPC ingress and backpressure — complete

The gateway is the only publisher in RPC mode. Its unary and streaming handlers take the same mutex for symbol binding and a single try_submit call. Successful pushes define the total queue order. Concurrent requests have no wall-clock or fairness guarantee. Each stream reads and acknowledges requests in sequence. The consumer never takes the gateway lock. Stream reads and writes stay outside it. File replay retains its single-producer retry loop.

When the 65,536-event ring is full, PlaceOrder returns RESOURCE_EXHAUSTED. StreamOrders replies QUEUE_FULL with the order ID and continues reading. Both outcomes mean the event was not enqueued. Neither path retries automatically. An interrupted response after a successful enqueue can still leave the caller uncertain about admission. ACCEPTED confirms enqueue only. Queue saturation and resting pool exhaustion are distinct.

The engine and in-process tests link the same gateway library. All four cases passed 20/20 Debug repetitions with `timeout 60 ./build-debug/test_grpc_gateway --gtest_repeat=20`. Each run checked 256 submissions across two unary and two streaming clients, per-client ordering, shared symbol enforcement, saturation and recovery, and eight unary calls racing for one slot (one accepted, seven rejected). Baseline commands passed 5/5 CTest targets, 70 GoogleTest and 3 Python cases. Synthetic replay processed 100,000 events and produced 50,000 trades. No network latency, sanitizer or shutdown-under-load run.

### 3.4. Engine outcomes and RPC responses — complete

CMake now requires protoc and grpc_cpp_plugin and generates bindings from proto/order.proto in the build directory. Existing field numbers are unchanged. Regenerate clients for accepted, remaining_quantity and rejection_reason. Clients checking for the old ACCEPTED status must use the acceptance flag and lifecycle status instead.

The engine calls process_event and returns an OrderOutcome and ordered trades for each RPC. The response reflects the requesting event at processing time. RESTING and PARTIALLY_FILLED report outstanding limit quantity. FILLED and CANCELLED report zero. EXPIRED reports an unexecuted market remainder, including any preceding fills in trades. These five outcomes have accepted=true. REJECTED has accepted=false and a reason including DUPLICATE_ID, UNKNOWN_ID or POOL_EXHAUSTED. Invalid side and type strings are rejected before publication. Symbol mismatch and queue overload retain the 3.3 transport behavior.

The queue moves an event and optional promise together. Each handler releases the submission lock before waiting on its own future, even for identical order IDs. A synchronous stream processes one request at a time. Cancellation stops the wait but cannot retract an enqueued order. Callers can miss a result on disconnect. RPCs allocate completion state and take ownership of fill storage. Replay has no promise and reuses its trade buffer. GDB showed 3 MiB of ring payload (65,536 × 48 bytes). The earlier ring and allocation observations apply to their original measurement boundaries.

The baseline Debug commands passed all 5 CTest targets (76 GoogleTest and 3 Python cases). All ten in-process gateway tests passed 20/20 repetitions with `timeout 90 ./build-debug/test_grpc_gateway --gtest_repeat=20`. Coverage includes actual matching through a pooled consumer, duplicate request correlation, saturation, expiry with and without fills, invalid input, full-pool rejection and recovery, cancellation and disconnect after admission. The 2.1 replay processed 500,002 events and produced 250,001 trades. No sanitizer, network latency or shutdown-under-load run.

### 3.5. Shutdown and concurrency validation — complete with open TSan findings

Replay observes signals between rows and closes after its last publication. RPC shutdown closes admission under the submission mutex, gives calls two seconds to finish and waits for the server. The engine exits only after acquiring closure and rechecking the queue. Main joins it before releasing the service. An idle input blocked in getline still needs input or EOF. An RPC exceeding the grace period can lose its response even though the order drains.

Baseline Debug commands passed 5/5 targets and 82 cases (43 book, 12 queue, 12 allocator, 12 gateway and 3 affinity). The gateway passed 20/20 runs with `timeout 90 ./build-debug/test_grpc_gateway --gtest_repeat=20`. Shutdown tests need loopback TCP because in-process shutdown closed the transport before delivery. Tests checked all 196,625 IDs across wraps, all 65,536 slots with a pending RPC, late rejection and idle stream cancellation. Temporary process checks matched sent and processed counts on SIGINT (96,226) and SIGTERM (96,335). Four live streams received all 1,266 processed results during SIGTERM.

```sh
cmake -S . -B /tmp/order-tsan35 -DCMAKE_BUILD_TYPE=TSan -DCMAKE_EXE_LINKER_FLAGS=-no-pie
cmake --build /tmp/order-tsan35 --target test_spsc test_grpc_gateway engine -j3
cd /tmp/order-tsan35
export TSAN_OPTIONS=halt_on_error=1
./test_spsc
./engine /tmp/nonexistent35
./test_grpc_gateway
TSAN_OPTIONS=halt_on_error=1:ignore_noninstrumented_modules=1 ./test_grpc_gateway --gtest_filter='GatewayShutdown.*'
```

After startup mapping retries, TSan passed 12 queue cases and synthetic replay (100,000 events, 50,000 trades). Full gateway TSan stopped at libgrpc.so.29 epoll_create1/epoll_wait. Ignoring uninstrumented modules exposed a protobuf ReadTag/UnsafeVarint report during in-process streaming. Both loopback shutdown cases passed with that option. These diagnostics cannot establish race freedom with system libraries. Investigate with instrumented dependencies in 5.4.

## 4. Historical data and simulation

### 4.1. LOBSTER reader and event mapping — complete

Following the [LOBSTER message format](https://php.lobsterdata.com/info/DataStructure.php), the parser distinguishes submissions, partial cancellations, deletions, visible and hidden executions, crosses and halt indicators. It validates six complete fields, seconds within a day and up to nine fractional digits. Integer prices retain their 10,000 scale through display. Type 7 preserves the signed status code. Simulated full cancellations now use type 3. Older synthetic files using type 2 for deletion need regeneration.

getline owns the row buffer. Six string views borrow its characters during parsing. from_chars converts to independent scalar values, without a timestamp scratch buffer. The optional message owns no references. The simulation adapter copies types 1 and 3 into queue events. Other types and malformed rows still share the skipped count. Producer and engine totals use synchronized output after interleaving was observed.

Baseline Debug commands passed 6/6 targets and 90 cases (7 parser, 44 book, 12 queue, 12 allocator, 12 gateway, 3 affinity). `./build-debug/test_lobster_parser` passed 7/7. A temporary field comparison with Python Decimal and int matched all 400,391 local AAPL rows. `./build-debug/engine data/AAPL*message_10.csv` processed 362,141 submissions and deletions and skipped 38,250 other messages (3,260 partial cancellations, 23,658 visible and 11,332 hidden executions). Trades are simulated. A seed-41 simulator run processed 6,994 submissions and 3,006 deletions, skipping only the header. No sanitizer or performance measurement.

### 4.2. Historical reconstruction — complete

Use `./build-debug/engine --historical messages.csv` for single-symbol reconstruction. A bare CSV path retains simulated matching. Missing historical files fail without synthetic fallback. HistoricalBook stores each observed order and aggregates volume by side and price. File order controls updates, including equal timestamps. Crossed prices never trigger matching. Partial cancellations and visible executions reduce the referenced ID. A full deletion removes the tracked remainder even on a quantity mismatch, reported separately. Side or price mismatches, duplicate IDs and excessive reductions leave state unchanged.

Recorded visible execution totals include missing IDs. Hidden executions and crosses are counted separately without touching displayed volume. Halt state is unsupported. The book starts empty. Depth filtering can omit additions or removals, leaving unknown IDs, stale orders and crossed levels. No liquidity or queue position is inferred. The resulting levels are observations, not validated exchange depth.

Baseline Debug commands passed 8/8 CTest targets and 99 cases. `./build-debug/test_historical_book` passed 7/7 and `python3 tests/test_historical_replay.py ./build-debug/engine -v` passed 2/2. All seven focused cases also passed with `g++ -std=c++20 -fsanitize=undefined -fno-sanitize-recover=undefined -Iinclude tests/test_historical_book.cpp -lgtest_main -lgtest -pthread -o /tmp/ubsan42 && /tmp/ubsan42`.

`./build-debug/engine --historical data/AAPL*message_10.csv` applied 380,678 updates including two deletion mismatches. There were 8,381 missing-ID events and 11,332 hidden executions, accounting for all 400,391 rows. The tape contained 23,658 visible executions for 1,845,964 shares. An independent temporary Python replay aggregated the 10,085 final orders and matched all 940 bid and 1,030 ask levels. No exchange snapshot comparison or benchmark yet.

### 4.3. Validate observed depth — complete

Run `./build-debug/engine --historical data/AAPL*message_10.csv --snapshots data/AAPL*orderbook_10.csv` using the corresponding [LOBSTER ten-level sample](https://php.lobsterdata.com/info/DataSamples.php). All five non-time fields matched the local file in every row. Local timestamps differed from the archive on 400,340 rows by at most 5 microseconds. Both message files produced identical totals because replay uses file order. Use original timestamps for timing research. The CSV files stay outside Git. For other inputs, select the same symbol, session and depth. Row counts alone cannot prove pairing.

Consume one [post-event snapshot](https://php.lobsterdata.com/info/DataStructure.php) per physical message. Reject malformed snapshots, changing depth or unequal file lengths. A malformed message consumes its snapshot but excludes it from comparison. Valid messages are compared even when the book stays unchanged. Processed means applied, skipped includes hidden trades, crosses and malformed input, rejected includes unknown IDs and invalid updates, and unsupported covers halt indicators.

Compare displayed quantities at the same side and price independently of rank. Exclude empty padding from price counts. Report extra levels at padded ranks separately and ignore deeper levels. A fully exact row requires both sides to agree in price, rank and size through the supplied depth. Discrepancies are measurements and never overwrite reconstruction.

The 400,391 rows comprised 380,678 processed, 11,332 skipped, 8,381 rejected and 0 unsupported. Across 8,007,820 populated side-level observations, 1,993,316 matched price and size (24.89%), 342,657 prices were missing, 515,540 reconstructed quantities were lower and 5,156,307 higher. Rank differed 7,332,121 times, overlapping those categories. No complete row matched.

Row 1 had only one known level out of twenty. At row 630 the bid at 5849900 had 102 shares in both books. It left the top ten and reappeared at row 846 with 2 shares. No intervening message at that price was present, so reconstruction retained 102. Unobserved initial liquidity and stale orders limit what can be recovered from these messages alone.

The baseline Debug commands passed 8/8 CTest targets and 104 cases. `python3 tests/test_historical_replay.py ./build-debug/engine -v` passed 7/7. A temporary independent Python replay reproduced the comparison totals. A separate C++ harness built with `-O1 -fsanitize=undefined -fno-sanitize-recover=undefined` processed all rows without diagnostics. No benchmark.

### 4.4. Stochastic simulator — complete

Both simulator scripts accept --seed, --arrivals, --n, --cancel-prob and --buy-prob. A local NumPy generator drives GBM log returns, the exact OU transition before a minimum spread floor, arrivals and order choices. The U-shaped intensity is constant within each five-minute bucket. Fixed mode conditions on exactly n events via a multinomial draw. Poisson mode draws independent bucket counts whose means sum to n. Arrival times are uniform within buckets.

Cancellation probability applies only when resting orders exist. Buy probability applies to submissions. Price-time heaps track fills and an indexed list samples live remainders uniformly. Type-3 rows preserve side, price and remaining size. The simulator assumes an empty book with sufficient capacity. It does not model slab rejection or external flow. Parameters are illustrative and uncalibrated. Generated rows stay in memory.

```sh
python3 -B tests/test_market_sim.py build-debug/engine -v
python3 simulator/market_sim.py --seed 44 --arrivals fixed --n 100000 --out /tmp/44fixed.csv
./build-debug/engine /tmp/44fixed.csv
python3 simulator/feed_engine.py --engine ./build-debug/engine --arrivals poisson --seed 44 --n 100000 --out /tmp/feed44.csv --plot-dir /tmp/plot44dir
```

All baseline Debug commands passed 9/9 targets and 114 cases including 10 simulator tests (NumPy 1.26.4). At expected count 100 over 1,000 Poisson days, the sample mean was 99.935 and population variance 104.099. Fixed replay processed 100,000 events and 40,401 trades. Poisson replay processed 100,120 events and 40,524 trades. Both skipped only the header. A temporary C++ OrderBook check confirmed all 29,717 fixed and 29,715 Poisson deletions against resting IDs, sides, prices and quantities, including 6,707 partially filled orders. Plot generation and byte-identical Poisson CSV regeneration passed. No sanitizer or performance benchmark.

## 5. Correctness validation

### 5.1. Independent reference matcher — complete

tests/reference_matcher.hpp uses only the shared order and result types. A vector owns resting terms and remainders in arrival order. Each fill scans for the best eligible price and retains the first equal candidate. Level queries rebuild 64-bit totals. An optional order count limit models resting capacity without the production slab. Direct cancellations and amendments follow Module 1 policies.

The baseline Debug commands passed 10/10 CTest targets and 124 cases. `./build-debug/test_reference_matcher` passed ten hand-calculated cases covering both sweep directions, out-of-order timestamps, market expiry, validation and symbol binding, reductions, priority loss, crossing amendments, capacity and wide totals. The direct production book suite passed 44/44. Separate focused sanitizer builds used the following commands with SAN set to address and undefined in turn.

```sh
g++ -std=c++20 -Wall -Wextra -Wpedantic -g -O1 -fno-omit-frame-pointer -fsanitize=$SAN -fno-sanitize-recover=all -Iinclude tests/test_reference_matcher.cpp -lgtest_main -lgtest -pthread -o /tmp/reference51_$SAN
/tmp/reference51_$SAN
```

Both passed 10/10 without diagnostics after rerunning ASan outside sandbox tracing for LeakSanitizer. The reference model is single-threaded and intended for small test cases. No benchmark or randomized production comparison in this step.

### 5.2. Randomized differential testing — complete

Run `./build-debug/test_differential` or replay a single case with `./build-debug/test_differential --gtest_filter='*/Seed42'`. Eight mt19937 seeds (1, 17, 42, 101, 2025, 65537, 123456789, 3735928559) generate 10,000 operations each. A 16-slot pool makes capacity rejections observable. New IDs follow step numbers. Known IDs come from the reference book, independent of production state.

After each operation, compare the applicable outcome, rejection reason, remaining quantity and ordered trade fields. A test friend checks both sides, 64-bit level totals, every FIFO entry and its terms against the model. Also verify production invariants and slab occupancy. Legacy trade-only APIs and is_filled() cannot distinguish all outcomes. Comparisons use process_event for submissions and the direct API results for reductions and amendments.

The first assertion mismatch reports the seed, one-based step and last operation. The full prefix goes to orderbook-seed-<seed>-step-<step>.txt in the GoogleTest temporary directory or to the log if creation fails. Actions 0, 1 and 2 mean event, quantity cancellation and modification respectively. In a temporary build, raising execution prices by one produced the same mismatch twice at seed 42 step 14 (101 versus 100). The saved prefix and fallback log matched byte for byte.

Debug baseline passed 11/11 targets and 132 cases. All 80,000 operations matched. A temporary instrumented run counted 59,869 event submissions including ID-only cancellations, 7,974 reductions and 12,157 amendments. All six event statuses occurred, including 19,594 rejections (8,842 capacity). No performance benchmark. These seeds exercise bounded single-threaded workloads.

All eight seeds also passed a focused UBSan run using `g++ -std=c++20 -g -O1 -fsanitize=undefined -fno-sanitize-recover=all -Iinclude tests/test_differential.cpp -lgtest_main -lgtest -pthread -o /tmp/differential52 && /tmp/differential52`.

### 5.3. Edge cases and stress tests — complete

Six deterministic pooled-book tests check exact results, slab occupancy and invariants. The production-capacity case fills 500,000 slots, rejects an extra order, replaces the odd IDs and checks all 500,000 FIFO fills. The two-slot case runs 100,000 cycles of ten operations covering duplicates, exhaustion, partial fills, cancellation, amendments and ID reuse. Each cycle ends with no live slots.

Another case amends 4,096 orders in reverse order for 16 rounds, then verifies the precise fill order and size. Other cases check a sweep across 8,192 price levels, empty-book expiry and stale requests on both sides, and UINT32_MAX quantities at INT64_MAX price with UINT64_MAX ID and timestamp.

```sh
./build-debug/test_order_book_stress
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --target test_order_book_stress -j$(nproc)
./build-release/test_order_book_stress --gtest_repeat=5 --gtest_break_on_failure
```

The baseline Debug commands passed 12/12 targets and 138 cases. The direct production book run passed 44/44. All six stress cases passed in Debug and in each of five Release repetitions. No production changes, sanitizer run or performance measurements in this step.

### 5.4. Basic sanitizer validation — complete with a gateway limitation

Separate GCC 12.4 builds on Ubuntu 24.04 under WSL2 use -O1, debug symbols and frame pointers. Run from the repository root. The process-local setarch option worked around intermittent TSan startup mapping failures here. Leak detection required running outside sandbox tracing.

```sh
for mode in asan ubsan tsan; do
    cmake -S . -B build-$mode -DCMAKE_BUILD_TYPE=$mode -DCMAKE_EXE_LINKER_FLAGS=-no-pie
    cmake --build build-$mode -j5
done
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir build-asan --output-on-failure
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ctest --test-dir build-ubsan --output-on-failure
TSAN_OPTIONS=halt_on_error=1 setarch x86_64 -R ctest --test-dir build-tsan -E GrpcGatewayTests --output-on-failure
TSAN_OPTIONS=halt_on_error=0 setarch x86_64 -R ./build-tsan/test_grpc_gateway --gtest_filter=GrpcGateway.ConcurrentUnaryAndStreamingPreserveClientOrder
```

Debug, ASan with leak detection and UBSan each passed 12/12 targets (138 cases). Direct Debug book tests passed 44/44. ASan and UBSan produced identical results for the 400,391-row AAPL snapshot replay from 4.3. C++ executables were instrumented, including those launched by Python. Differential seeds were 1, 17, 42, 101, 2025, 65537, 123456789 and 3735928559. Simulation used seeds 44 and 45 for repeatability.

TSan passed all 11 non-gateway targets (126 cases). The separate concurrent RPC test passed its assertions but exited 66 with 101 warnings using system libraries, including epoll and protobuf ReadTag. With temporary TSan builds of gRPC 1.51.1, protobuf 3.21.12 and Abseil 20220623.1 selected via LD_LIBRARY_PATH, the gateway suite stopped on the first report in Abseil Waiter::Post versus LowLevelAlloc during thread setup. GCC also warned about unsupported atomic fences. No project race was confirmed. Gateway race safety remains unresolved. No suppressions or production changes. Rebuilding dependencies is outside routine validation.

## 6. Essential measurement and instrumentation — complete

Simulated CSV replay supports `--metrics`. All events update the book, including the first 1,000 completions used for warm-up. Events per second divides subsequent completions, including reported rejections, by monotonic wall time from the last warm-up completion to the last measured completion. File reading, parsing and queue backpressure can limit that rate. Legacy trades per second uses the whole replay and counts fills.

Latency samples cover the first 100,000 post-warm-up events. Submission to dequeue includes enqueue retries and queue residence. Matching service runs from after dequeue to return from the matcher. Submission to match combines those intervals and excludes parsing and network time. The producer submits as fast as the bounded queue accepts work. These latencies describe that load. The report uses nearest-rank p50 and includes p99 for at least 100 samples. Storage is bounded and sorting happens after joining the workers. The queue entry carries one additional timestamp, including in normal runs.

```sh
python3 -c 'print("1,1,1,10,100,1\n2,1,2,10,100,-1\n"*100000, end="")' > /tmp/replay-module6.csv
cmake --build build-release --target engine -j4
./build-release/engine --metrics /tmp/replay-module6.csv
ctest --test-dir build-debug --output-on-failure
```

Three Release smoke runs on a Ryzen 7 5800H under WSL2 with GCC 12.4, -O2 and worker CPUs 0 and 2 each processed 200,000 events and generated 100,000 fills. The 199,000 timed completions per run included zero rejections. Measured throughput ranged from 3.46 to 3.90 million events/s. Matching service p50 ranged from 110 to 160 ns. For 10,000 back-to-back clock pairs per run, the elapsed interval was 50 ns at p50 and 51 ns at p99. This measures the clock interval and excludes the broader sampling and queue footprint costs. No clock correction was subtracted. These smoke results are workload-specific. Module 7 covers systematic benchmarking.

All 12 Debug CTest targets passed (140 cases). The two added replay cases verify post-warm-up counts including a rejection and output for a run with zero completions.

## 7. Focused benchmarks

### 7.1. Parser throughput — complete

Run from the repository root with the local AAPL ten-level message CSV from Module 4.3. SHA-256 is `e2cf587b27636dd6e041e4cb1c254195280232e79e3c2454f18476747740748b`. The benchmark scans all physical rows in order and keeps the parsed value observable. File I/O, preloading and the validation pass occur before timing. Results include the number of input rows and successfully parsed rows.

```sh
cmake --build build-release --target bench_engine -j4
LOBSTER_MESSAGE_FILE=data/AAPL_2012-06-21_34200000_57600000_message_10.csv \
    taskset -c 2 ./build-release/bench_engine --benchmark_filter='^BM_ParseOrder' \
    --benchmark_min_time=0.5s --benchmark_min_warmup_time=0.25 --benchmark_repetitions=5 \
    --benchmark_out=/tmp/parser71.json --benchmark_out_format=json
```

Release parser built with GCC 12.4 and -O2, pinned to logical CPU 2 on a Ryzen 7 5800H under WSL2. Five runs measured 5.964, 6.144, 6.314, 6.363 and 6.281 million rows/s in run order. Median was 6.281 million rows/s with 10 timed passes of 400,391 rows per run. The installed Google Benchmark library emitted its Debug-build warning. This measures repeated in-memory scans. Per-row latency percentiles were outside this measurement.

An independent Python Decimal and integer comparison matched all six fields across 400,391 rows. A mixed fixture counted three physical rows and one valid row. Missing input produced an error. The Debug build and all 12 CTest targets passed (140 cases), including seven parser cases.

### 7.2. Allocator throughput — complete

Each single-threaded iteration constructs 64 or 4,096 aligned `Order` objects, keeps the full batch live, then checks IDs and releases objects in the same stride-17 order. Standard allocation uses aligned `new`/`delete`. Slab allocation uses `make`/`destroy` with exact batch capacity. Each item is one allocation and release pair. Timing includes common object initialization, pointer traversal and checksum work. Slab mapping, free-list setup and unmapping are outside timing.

```sh
cmake --build build-release --target bench_allocator -j4
taskset -c 2 ./build-release/bench_allocator --benchmark_min_time=0.5s \
    --benchmark_min_warmup_time=0.25 --benchmark_repetitions=5 \
    --benchmark_enable_random_interleaving=true --benchmark_out=/tmp/allocator72.json --benchmark_out_format=json
```

Same WSL2 host, CPU 2, GCC 12.4 and -O2 as 7.1. Each cell reports median millions of pairs/s with the five-run range in parentheses.

| Live orders | Standard | Slab | Median ns/pair, standard / slab |
|---|---:|---:|---:|
| 64 | 6.660 (6.383–6.895) | 36.231 (35.707–36.484) | 150.16 / 27.60 |
| 4,096 | 6.372 (6.196–6.447) | 33.733 (33.546–34.445) | 156.95 / 29.64 |

The slab delivered 5.44× and 5.29× the median throughput for these workloads. The ns/pair figures are reciprocals of aggregate throughput. Individual-operation latency and pool setup cost were outside this measurement. The installed Google Benchmark library reported a Debug build. All configurations passed their checksum and slab drain checks. All 12 allocator cases and all 140 Debug cases passed.

### 7.3. SPSC throughput and latency — complete

The Linux benchmark uses the existing 65,536-slot OrderQueue and a fixed limit event with sequential IDs. The producer submits at maximum rate, yielding when full. The consumer polls and checks every ID in order. Two passes each warm up with 100,000 events and count 2 million subsequent dequeues. Throughput uses steady-clock wall time between the warm-up and final dequeue without per-event timestamps. The latency pass times every 32nd measured event from the first enqueue attempt to observation after dequeue. This includes enqueue retries, queue residence and clock-read overhead.

```sh
cmake --build build-release --target bench_spsc -j4
for run in 1 2 3 4 5; do timeout 15s taskset -c 0,2 ./build-release/bench_spsc; done
```

Same WSL2 host and GCC 12.4 -O2 build as 7.1. The producer ran on logical CPU 0 and consumer on CPU 2, from distinct reported sibling sets. Each latency pass collected 62,500 samples. These are per-run percentiles, with medians calculated across the five runs.

| Metric | Median across runs | Range |
|---|---:|---:|
| Throughput | 20.16M events/s | 19.79–36.74M events/s |
| p50 latency | 412 ns | 411 ns–32.32 µs |
| p99 latency | 247.14 µs | 104.02 µs–1.45 ms |

Throughput by run was 20.1635, 19.7937, 36.7372, 19.8825 and 20.2361 million events/s. The p50 values by run were 412, 32,321, 601, 411 and 411 ns. The p99 values were 104,018, 1,450,577, 250,155, 247,135 and 127,052 ns. Queue buildup and scheduling can affect these busy-loop results. The run measures the queue path without parsing or matching. A one-CPU mask was rejected as expected. All FIFO checks passed across 21 million dequeues, including warm-up, in ten passes. All 12 queue tests and 140 Debug cases passed.

### 7.4. Cancellation cost — complete

Each pass starts with a full prewarmed pooled bid book with eight orders per price level. A deterministic stride of 40,503 visits each ID once in the power-of-two book. Time the full drain using ID-only cancellations. One cancellation in eight removes a level. Timing includes lookup, unlinking, index erasure, level removal where applicable and slot reclamation. Refilling and invariant checks are outside timing. Every pass checks the successful cancellation count and empty slab.

```sh
cmake --build build-release --target bench_cancel -j4
taskset -c 2 ./build-release/bench_cancel --benchmark_min_time=0.25s \
    --benchmark_min_warmup_time=0.1 --benchmark_repetitions=5 \
    --benchmark_enable_random_interleaving=true --benchmark_out=/tmp/cancel74.json --benchmark_out_format=json
```

Same WSL2 host, GCC 12.4, -O2 and logical CPU 2 as 7.1. The installed Google Benchmark library reported a Debug build.

| Starting orders | Starting levels | Drains per run | Median ns/cancel | Range across five runs |
|---|---:|---:|---:|---:|
| 1,024 | 128 | 4,197 | 80.31 | 79.46–84.81 |
| 8,192 | 1,024 | 305 | 135.69 | 132.75–143.59 |
| 65,536 | 8,192 | 10 | 495.34 | 453.03–573.93 |

Each run value divides total drain time by the successful cancellation count. Book size decreases during a pass, so these are costs for draining from a specified starting size. Individual cancellation latency and the cause of the larger-book cost were outside this measurement. All nine cancellation-filtered cases and all 140 Debug cases passed.

### 7.5. End-to-end CSV replay — complete

Run the existing Release engine on a fixed-count synthetic workload. Seed 44 with NumPy 1.26.4 generated 70,974 submissions and 30,026 deletions. The input SHA-256 is `406c4c609bd790cfcf2188eb096306ee81de4ed728240773e6fcbb3227f36bf4`. Each run processed all 101,000 events, skipped the header, and generated 40,776 fills. There were zero rejections in each timed window. A separate caller-owned book replay confirmed every cancellation's ID, side, price and remaining size, including 3,391 partially filled orders, and reproduced the total fills.

```sh
cmake --build build-release --target engine -j4
python3 -B simulator/market_sim.py --n 101000 --seed 44 --arrivals fixed \
    --buy-prob 0.50 --cancel-prob 0.30 --out /tmp/replay75.csv
for run in 1 2 3 4 5; do
    timeout 15s taskset -c 0,2 ./build-release/engine --metrics /tmp/replay75.csv
done
```

Same Ryzen 7 5800H host under WSL2, GCC 12.4 and -O2 as 7.1. Workers reported CPU 0 for the producer and CPU 2 for matching. File replay is unpaced and backpressured. Completion throughput reflects parsing, publication and single-threaded matching running concurrently. After 1,000 warm-up completions, all 100,000 measured events had latency samples in each run. Per-event latency starts after parsing, at the first enqueue attempt. There is no network time.

| Run | Million events/s | Submit to dequeue p50 / p99 (ms) | Matching service p50 / p99 (ns) | Submit to match p50 / p99 (ms) |
|---|---:|---:|---:|---:|
| 1 | 3.185 | 28.195 / 30.664 | 181 / 521 | 28.195 / 30.664 |
| 2 | 3.156 | 30.149 / 32.106 | 190 / 511 | 30.149 / 32.106 |
| 3 | 3.330 | 24.013 / 25.522 | 181 / 501 | 24.013 / 25.522 |
| 4 | 3.397 | 24.082 / 25.226 | 180 / 491 | 24.082 / 25.226 |
| 5 | 3.300 | 23.662 / 26.058 | 181 / 521 | 23.662 / 26.058 |
| Median of runs | 3.300 | 24.082 / 26.058 | 181 / 511 | 24.082 / 26.058 |

Latency was dominated by enqueue backpressure and queue residence. Back-to-back clock p50 was 50 ns in each run, which is material for the service measurements. All 140 Debug cases passed. The measurements describe this instrumented workload and host.

## 8. Portfolio documentation — complete

[README.md](README.md) covers the build, replay modes, architecture and project limits. [PERFORMANCE.md](PERFORMANCE.md) summarizes measured results and timing boundaries with links to the benchmark commands. [INTERVIEW.md](INTERVIEW.md) contains brief revision notes and three CV bullets tied to verified evidence.

Verified documentation links and the matching, metrics and historical snapshot commands on a fresh Debug build. All 12 CTest targets passed (140 cases). The performance report uses the existing Release measurements.
