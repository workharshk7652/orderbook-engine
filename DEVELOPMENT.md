# Development log

Entries through Module 1 were reconstructed from Git history, the roadmap and recorded test runs. The first verified baseline already included 1.1–1.3. Test counts below cover all three suites unless stated otherwise. Complexity estimates describe algorithmic work. No latency or throughput measurements were recorded for these modules.

## 0. Reproducible baseline

**Objective** Establish a repeatable starting point for subsequent changes.

**Previous implementation** The project had CMake targets and tests, but the legacy CV test count was stale.

**Solution** Record the WSL2, C++20 and CMake Debug setup, commands and suite counts in the [roadmap](ROADMAP.md). Commit `f79008f` captured the workflow after verification at `9d48271`.

**Technical takeaway** CTest counts registered executables here. GoogleTest counts individual cases. Running an executable again repeats those cases.

**Results** The engine, benchmark and tests built. All three targets passed, with 17 book, 6 queue and 7 allocator cases (30 total).

**Limitations** Debug correctness runs provide no release performance or sanitizer evidence.

## 1.1. Validate incoming orders · 5ec9c09

**Objective** Prevent invalid submissions from changing active state.

**Previous implementation** A duplicate ID could overwrite the hash entry while the original order remained in its FIFO.

**Solution** Validate the pointer, supported type, side, price and quantity fields and reject active IDs before inserting or matching a new order. Handle cancellation separately.

**Technical takeaway** One expected O(1) ID lookup protects the correspondence between the index and FIFO. IDs become reusable after removal.

**Results** Duplicate ID, zero quantity and invalid price tests passed in the 30-case baseline.

**Limitations** An empty trade vector alone cannot identify a rejection. No separate run count was recorded for this commit.

## 1.2. Match before inserting · 0d63a68

**Objective** Avoid creating resting state for orders that execute immediately.

**Previous implementation** Every submission joined its own price level and ID index before matching, even on a full fill.

**Solution** Sweep the best opposing prices in FIFO order. Execute at the resting price, use the incoming timestamp and insert only a limit remainder.

**Technical takeaway** A full fill skips incoming map and index insertion. A residual can still require O(log P) work for P levels.

**Example** A buy for 200 consumes 100 at 500 and 50 at 501. With a limit of 501, the remaining 50 rest at 501.

**Results** Buy and sell sweep tests passed in the 30-case baseline.

**Limitations** No separate historical test count or measured speedup is available.

## 1.3. Index price levels for cancellation · 9d48271

**Objective** Remove the second lookup on cancellation.

**Previous implementation** The ID index yielded an order pointer, then the engine searched the price tree in O(log P).

**Solution** Store the price-map iterator alongside the pointer in the ID index. Unlink through intrusive FIFO links and erase an empty level by iterator.

**Technical takeaway** Map insertion preserves iterators. Erasing a level invalidates its iterator, so remove the final indexed order first. Expected amortized cancellation is O(1), with extra storage per index entry.

**Results** All 30 baseline cases passed, including cancellation within a FIFO, level recreation and growth by 4,096 orders. Order size remained 64 bytes.

**Limitations** Hash lookup has no constant worst-case guarantee. Resting pointers still depend on caller-managed lifetimes.

## 1.4A. Market orders and aggregate quantities · 8e76cd0

**Objective** Execute market orders and handle levels larger than a single 32-bit quantity.

**Previous implementation** The book rejected markets and the sum of valid quantities could wrap at 32 bits.

**Solution** Share the matching loop, apply the price bound only to limits and expire market remainders without indexing them. Widen level totals to uint64_t.

**Technical takeaway** Both order types follow the same price-time rules. Keeping individual quantities at 32 bits preserves the order layout.

**Example** A market sell for 50 finds bids for 30. The other 20 remain reportable and never rest.

**Results** Four new cases failed before the change and passed afterward. All 34 cases passed, including a total above UINT32_MAX.

**Limitations** Expiry has no distinct response status.

## 1.4B. Partial cancellation · 39b01a9

**Objective** Reduce outstanding size without losing priority.

**Previous implementation** Cancellation always removed the entire order.

**Solution** An optional reduction distinguishes an omitted amount from zero. Reject unknown IDs, zero and excess amounts. Decrement the order and level together, unlinking only on full removal.

**Technical takeaway** Updating in place preserves FIFO and expected amortized O(1) cancellation.

**Example** Reducing the first of two bids sized 100 and 50 by 40 leaves 60 ahead of 50 and a total of 110.

**Results** Eight cancellation-filtered tests and all 38 cases passed.

**Limitations** ID-only cancellation preserves the unexecuted quantity. An exact explicit reduction leaves zero, so is_filled() alone cannot distinguish cancellation from execution.

## 1.4C. Amend limit orders · 7651e56

**Objective** Define priority and execution rules for changing a live order.

**Previous implementation** Partial cancellation could only reduce size.

**Solution** Treat quantity as the new outstanding target. Keep priority for reductions, move increases to the tail and resubmit price changes with the amendment timestamp. An empty optional signals rejection.

**Technical takeaway** Same-price changes take expected O(1). Repricing reuses the matcher and may execute before the remainder joins the new queue.

**Example** After a fill leaves 30 of 100, an amendment to 40 is an increase and loses priority.

**Results** Six amendment tests and all 44 cases passed, including crossing, residuals and ID reuse.

**Limitations** These are project-specific exchange rules. Repricing has no transactional rollback on allocation failure.

## 1.5. Book invariants and symbol isolation · 366d4f5

**Objective** Detect inconsistent state between events, prevent cross-symbol matching and display the best asks.

**Previous implementation** No whole-book consistency check existed. The gateway collapsed all symbols to ID 1, and deep displays selected the highest asks.

**Solution** Check the spread, FIFO links, level sums and index membership explicitly in tests. Bind the book to its first valid numeric symbol and both RPC methods to the first requested string. Display the five lowest asks.

**Technical takeaway** The diagnostic scan takes expected O(N + P) time for N orders and P levels with constant extra space. Explicit calls keep the scan off the matching path.

**Results** Five focused tests and all 49 cases passed (36 book, 6 queue, 7 allocator). A temporary in-process RPC test verified symbol rejection on both methods.

**Limitations** The checker requires live pointers and iterators. Gateway binding precedes validation and accepts an empty first symbol. Concurrent RPC producers still require sequencing.

## 2.1. Allocation and object lifetime audit

**Objective** Identify who owns each order and when its slot is safe to reuse.

**Previous implementation** Producers allocate one slot per input. Only failed CSV parses return storage. Popping the ring and removing a filled order from the book leave the slab count unchanged.

**Solution** Traced ownership through ingestion, matching, benchmarks and teardown in the [audit](ROADMAP.md#21-allocation-and-lifetime-audit--complete). Added a one-slot test for make, exhaustion, destroy and reconstruction. Production behavior is unchanged.

**Technical takeaway** A slot alternates between a free-list link and a live order. Placement new starts the order lifetime. Recycling while a FIFO still references it can overwrite its ID. Constant-time reuse requires exclusive free-list access and a known last reference.

**Example** Two equal crossing orders consume two slots and leave an empty book. Releasing only the incoming order misses the resting counterparty.

**Results** The Debug engine exhausted 500,000 slots after 250,000 trades from 500,002 offered submissions. All 50 tests passed, including 8 allocator cases.

**Limitations** Reclamation, free-node construction, benchmark construction, concurrent access and shutdown remain open. No sanitizer or performance measurements were taken.

## 2.2. Separate events from resting orders

**Objective** Let the producer release its input immediately after publication without affecting the book.

**Previous implementation** The CSV, synthetic and RPC paths allocated linked Order objects and queued their addresses. Even a cancellation consumed a slab slot.

**Solution** Publish a trivially copyable OrderEvent by value. The consumer initializes remaining quantity and links. Only limits receive stable pool storage. A temporary admission count preserves the limit capacity bound. RPC handlers serialize submission because they share that count and a single-producer ring.

**Technical takeaway** A 40-byte event separates lifetimes at the cost of more copying and a larger ring payload (2.5 MiB versus 512 KiB here). The 64-byte resting layout stays unchanged.

**Example** A producer can overwrite its parsed sell event with a cancellation while the original order remains linked at its price.

**Results** All 52 cases passed, including two new queue tests. Synthetic replay processed 100,000 events with 50,000 trades. CSV and in-process RPC smoke checks passed.

**Limitations** Main still owns the slab. Without recycling, 500,000 limit submissions exhaust admission even when every pair trades. No latency or concurrent load measurements were taken.

## 2.3. Engine-owned slab allocator

**Objective** Keep slab operations on the matching thread and make slot reuse valid for both object representations.

**Previous implementation** Main owned a global pool pointer. Free-list writes relied on casts, odd-sized strides could misalign links, and throwing constructors consumed capacity.

**Solution** Construct the pool before the book in engine_fn. Align the mapping and slot stride for both types, explicitly construct free nodes and return the slot if make throws.

**Technical takeaway** Reverse destruction order keeps the pool alive until the book releases its references. Single-thread ownership permits O(1) free-list operations without synchronization. Setup remains O(N).

**Example** On this build, a nine-byte payload needs a 16-byte stride to keep every free-list pointer aligned. Order retains a 64-byte stride.

**Results** All 55 Debug cases passed. The 11 allocator cases passed separate ASan and UBSan runs. A temporary replay trace confirmed that the same worker mapped and unmapped the slab.

**Limitations** Individual orders still await reclamation. Duplicate and foreign returns are unchecked. Replay timing now includes pool setup and teardown. No speedup was measured.

## 2.4. Reclaim resting orders

**Objective** Bound slab use by concurrent resting orders and recover from genuine exhaustion.

**Previous implementation** Every incoming limit consumed a permanent admission. Replay stopped at 500,000 submissions even with an empty book.

**Solution** Match local events first. Allocate only a residual limit and recycle each resting order after unlinking it and erasing its ID. Copy before repricing and release remaining orders at teardown. Keep borrowed orders separate. Track live slots in a bitmap to reject invalid returns.

**Technical takeaway** Slot allocation and release remain O(1) with one extra bit per slot. A crossing order can execute at capacity because any fill leaving an incoming remainder also frees a counterparty slot.

**Example** A one-slot book holding a bid for 20 can accept a crossing sell for 30. The sell remainder of 10 reuses the bid slot.

**Results** The 500,002-row replay completed with 250,001 trades. A full-book replay rejected one bid and recovered after cancellation. All 61 tests passed in Debug, ASan and UBSan runs.

**Limitations** Enqueue acknowledgements omit engine rejections. A bitmap cannot distinguish stale addresses after reuse. No throughput, TSan or coordinated RPC shutdown result is claimed.

## 2.5. Measure allocations and reuse trade storage

**Objective** Identify remaining heap requests inside pooled matching and remove repeatable allocation work.

**Previous implementation** Each event returned a fresh trade vector. Eight fills triggered four growth allocations even when the preceding event had already produced eight fills.

**Solution** Isolate scalar new/delete counters in a standalone Release probe. Give the engine a reusable output vector, clearing it before validation. Keep the original API for callers that need independent results.

**Technical takeaway** Reuse retains peak capacity and avoids growth within that capacity. The ID hash table and ordered price maps still allocate nodes. Erasing levels and orders can free memory even on a zero-allocation sweep.

**Example** Eight 40-byte trades grew a fresh vector through capacities 1, 2, 4 and 8, requesting 600 bytes cumulatively.

**Results** Three identical probe runs showed 4 allocation calls with fresh output and 0 with reuse on the repeated eight-fill sweep. All 63 Debug tests passed. Replay produced 250,001 trades from 500,002 events.

**Limitations** These counts apply to the measured C++ allocator boundary and library build. They establish no latency improvement or engine-wide allocation freedom.

## 3.1. SPSC correctness

**Objective** Verify publication, slot reuse, full capacity and FIFO order across unsigned counter rollover.

**Previous implementation** The observer sampled two counters independently. All five pre-fix runs reported more than four items in a four-slot queue. The existing concurrent sum check could miss reordering.

**Solution** Keep the release/acquire handoffs, acquire head before sampling tail for occupancy and bound the estimate by capacity. Initialize both counters near rollover in tests and compare every field in sequence.

**Technical takeaway** Tail publishes a written slot. Head publishes completion of the read so the producer can reuse it. Each role owns one counter. Unsigned distance allows all N slots to be used with O(1) push and pop.

**Example** An observer can sample head 10, pause through multiple fill/drain cycles, then read tail 20. The difference of 10 spans multiple states.

**Results** All 66 Debug cases passed. Across 50 Release repetitions the concurrent test checked 5 million events. All 11 SPSC cases passed one TSan run. The 64-bit counters were lock-free on this x86-64 build.

**Limitations** Occupancy remains approximate. TSan startup encountered intermittent mapping failures. Blocking submission, RPC sequencing and shutdown require separate validation.

## 3.2. Cache locality and CPU affinity

**Objective** Pin workers within the launch mask and verify actual placement before processing.

**Previous implementation** Main requested CPUs 0 and 1 after starting the threads. Those CPUs share a guest core here, and pinning overrode a restricted 4,6 launch mask.

**Solution** Select from the inherited Linux mask using sysfs sibling groups. Each worker pins itself and checks its effective mask and current CPU. Fall back to sharing a core when necessary.

**Technical takeaway** Separate 64-byte lines prevent the two queue counters from sharing a line on this target. The threads still exchange counter updates. Busy polling spends CPU while idle and yielding on full queues can delay publication.

**Example** With CPUs 0, 1 and 2 available, the producer uses 0 and the engine uses 2 because 0 and 1 are siblings.

**Results** Verified live placement under four masks, including single-CPU fallback. All 66 GoogleTest and 3 Python integration cases passed. Synthetic replay produced 50,000 trades from 100,000 events.

**Limitations** WSL2 exposes guest topology. Startup samples cannot establish host scheduling, cache miss rates or a latency improvement.

## 3.3. Bound gRPC queue admission

**Objective** Preserve single-producer ordering across concurrent handlers and give clients a clear overload signal.

**Previous implementation** A full ring made an RPC handler yield repeatedly while holding the publication mutex. Other handlers could wait indefinitely for the consumer.

**Solution** Serialize one enqueue attempt with symbol validation. Return RESOURCE_EXHAUSTED for unary overload or a per-order QUEUE_FULL response on a stream. Keep RPC I/O outside the lock.

**Technical takeaway** Successful publications define FIFO order. The ring operation is O(1), but lock acquisition and transport latency remain unbounded. The engine consumer needs no gateway mutex.

**Example** Eight calls competing for the last slot produced one accepted order and seven explicit rejections. After a slot was released, the same saturated stream could submit again.

**Results** All four in-process tests passed 20 repetitions, including 5,120 mixed unary and streaming submissions. The full suite passed 70 GoogleTest and 3 Python cases.

**Limitations** ACCEPTED means enqueued. Engine results, disconnect ambiguity and coordinated shutdown remain separate concerns. In-process tests exclude network transport costs.

## 3.4. Return engine outcomes to RPC clients

**Objective** Report the result of each submitted event and its trades to the correct caller.

**Previous implementation** ACCEPTED only confirmed enqueue. A duplicate ID or exhausted resting pool could still cause rejection. An empty trade vector gave no explanation.

**Solution** Return a typed outcome from matching and send fills through a per-request promise. Unary and streaming handlers release the publication lock before waiting. The response separates acceptance, lifecycle status, remaining quantity and rejection reason.

**Technical takeaway** A completion belongs to a submission, since simultaneous requests can share an order ID. Moving the promise through the ring avoids borrowing handler memory. Each RPC adds completion storage and serializing K fills takes O(K) work.

**Example** A market sell for 25 against two bids of 10 returns accepted=true, EXPIRED, two fills and 5 unexecuted units.

**Results** All 79 cases passed. Ten gateway tests passed 20 repetitions against a pooled consumer. Replay processed 500,002 events and produced 250,001 trades.

**Limitations** A disconnect after enqueue can leave a caller uncertain about execution. Streams wait for each result in turn. Coordinated shutdown and network performance remain unverified.

## 3.5. Drain admitted orders on shutdown

**Objective** Stop accepting work and finish every published event before teardown.

**Previous implementation** A signal could stop the consumer while replay still published. The detached server could outlive the engine.

**Solution** The producer closes the queue after its final push. RPC closure shares the submission mutex. Main waits for server shutdown and joins the engine. The consumer acquires closure before checking for an empty ring.

**Technical takeaway** An empty ring can be temporary. Release/acquire orders the last publication before the final empty check. Closure costs O(1) and draining N orders requires O(N) queue work plus matching.

**Example** With the final slot occupied by a pending RPC, a late submission received UNAVAILABLE and the admitted caller received its result.

**Results** All 82 functional cases passed, including 20 gateway suite runs. Four live streams received 1,266 of 1,266 processed results on SIGTERM. TSan passed 12 queue tests and synthetic replay.

**Limitations** Full gateway TSan reported gRPC epoll and protobuf buffer races across separate runs. Both TCP shutdown tests passed with uninstrumented modules ignored. Blocking input can delay shutdown and the two-second RPC grace period limits reply delivery.

## 4.1. Parse LOBSTER messages precisely

**Objective** Preserve historical event meaning and exact numeric fields before matching or reconstruction.

**Previous implementation** The misleadingly named FIX header used strtod on a truncated buffer, accepted trailing junk and turned partial cancellations into full deletions. Display divided prices by 100.

**Solution** Parse six borrowed fields into a typed value with from_chars. Scale fractional seconds to nanoseconds using integers, retain prices in ten-thousandths and distinguish all seven message types. Only submissions and full deletions have matching commands.

**Technical takeaway** Parsing a row of length L costs O(L) time and O(1) auxiliary space. Field views expire with the row. The queue receives independent numeric values.

**Example** 34200.00424 becomes 34,200,004,240,000 ns. Price 5853301 displays as 585.3301.

**Results** All 90 cases passed. An independent Python check matched every field of 400,391 AAPL messages. All 10,000 generated commands reached the engine.

**Limitations** Existing synthetic type-2 deletions require regeneration. Partial cancellations and recorded executions await historical reconstruction. No speedup measured.

## 4.2. Reconstruct observed historical depth

**Objective** Apply exchange messages in file order without generating trades.

**Previous implementation** CSV simulation crossed incoming limits and skipped partial cancellations and recorded executions. It could produce a different sequence of fills.

**Solution** The --historical path indexes observed orders by ID and aggregates volume in separate bid and ask maps. Reductions target the recorded ID. Full deletions clear its remainder and flag inconsistent quantities. Missing IDs are counted without inventing liquidity.

**Technical takeaway** ID lookup averages O(1). Updating one of L price levels costs O(log L). Storage is O(N + L) for N observed active IDs. Recorded IDs determine which orders execute, so this path needs no FIFO traversal.

**Example** A bid at 101 and an ask at 100 both remain until updated. An execution of four against the ask reduces only that ask.

**Results** All 99 tests passed, including nine new cases. Seven focused UBSan tests passed. Independent aggregation matched all 1,970 final AAPL levels across 10,085 observed orders.

**Limitations** Missing initial state and depth filtering can leave stale levels. The sample contained 8,381 missing-ID events. Snapshot accuracy remains unverified.

## 4.3. Validate historical depth against snapshots

**Objective** Measure how much displayed liquidity the message stream can reconstruct.

**Previous implementation** Independent replays agreed on final depth but shared the same missing history.

**Solution** Pair each message with its post-event snapshot by row. Compare volume at the same side and price, track rank differences separately and partition message outcomes into four disjoint counts.

**Technical takeaway** A missing best price shifts deeper ranks. Matching by price avoids attributing every shift to wrong size. Comparing D ranks against L observed levels takes O(D log L) worst-case time and O(D) extra space.

**Example** A bid left the top ten at 102 shares and returned with 2. The intervening feed contained no update at that price.

**Results** 104 tests passed. Python reproduced the AAPL totals. Of 8,007,820 displayed observations, 24.89% matched side, price and size. No full ten-level row matched.

**Limitations** Missing initial orders and unobserved changes outside the top ten leave gaps and stale volume. Counts describe this session only.

## 4.4. Reproducible stochastic workloads

**Objective** Control arrival counts and workload composition while keeping cancellations consistent with matching.

**Previous implementation** The global RNG depended on call order. Arrival counts were always fixed. Filled IDs remained eligible for deletion with placeholder price, side and size.

**Solution** Seed each workload locally. Use GBM log returns and the exact OU transition before flooring spreads. Sample five-minute counts conditionally by multinomial or independently by Poisson. Track FIFO fills using bid and ask heaps and sample live remainders from a dense list.

**Technical takeaway** Swap removal and random selection cost O(1) in the list. Heap pushes and pops cost O(log A) for A live orders, with occasional linear cleanup of cancelled entries. A sweep can consume multiple orders.

**Example** A sell for 20 partially executed for 7 can only be deleted for its remaining 13 shares at its original price.

**Results** 114 tests passed. With seed 44 and n=100,000, fixed mode produced 100,000 events and Poisson mode 100,120. C++ replay verified all 59,432 cancellations across both workloads.

**Limitations** The simulator assumes sufficient matching capacity and no external orders. Mix probabilities are conditional. The synthetic parameters have no empirical calibration.

## 5.1. Independent reference matcher

**Objective** Provide a simple expected result for testing matching policies.

**Previous implementation** Hand-written production tests covered individual scenarios. No separate matcher could compute expected fills and resting state for arbitrary sequences.

**Solution** Store orders by arrival in a vector. Scan for the best crossing price on each fill, keeping the first tie. Rebuild level totals on demand. Share input and result types while keeping storage, validation and matching independent.

**Technical takeaway** With N resting orders and K fills, scanning and erasing cost O(N(K + 1)) in the worst case. The slower model avoids relying on production FIFO links, index iterators or pool lifetimes.

**Example** Two asks at 101 arrive with timestamps 50 and 10. The first arrival fills first despite its larger timestamp.

**Results** All 124 cases passed. Ten reference cases also passed separate ASan and UBSan builds.

**Limitations** Hand-calculated examples cannot establish equivalence. Seeded differential testing follows in 5.2.

## 5.2. Randomized differential testing

**Objective** Detect the first operation where the pooled matcher diverges from the independent model.

**Previous implementation** Both books passed separate examples. A wrong FIFO position could remain invisible until a later trade.

**Solution** Apply each seeded operation to both books. Compare outcomes, fills, every resting order in FIFO order, level totals and slab usage. Check invariants and preserve the failing prefix for replay.

**Technical takeaway** Sampling live IDs from the model keeps the generator independent of production errors. Scanning N reference orders for each of L levels costs O(NL) for FIFO comparisons. The 16-slot test book keeps this affordable.

**Example** A temporary one-unit execution price error failed twice at seed 42, step 14. Both 14-operation traces were identical.

**Results** Eight seeds matched across 80,000 operations. All 132 cases passed and focused UBSan passed 8/8.

**Limitations** Finite seeds and a small pool cannot establish equivalence across all workloads. The harness exercises single-threaded matching.

## 5.3. Stress FIFO and pooled order reuse

**Objective** Verify matching and reclamation under deep queues, repeated slot reuse and extreme values.

**Previous implementation** Differential tests used a 16-slot pool. Existing reuse cases exercised simple fills with limited amendment churn.

**Solution** Exercise the full production pool, a two-slot book for one million operations, 65,536 same-price amendments, 8,192 price levels, empty books and integer boundaries. Check fills, live slots and invariants at each phase.

**Technical takeaway** Reusing storage must preserve logical arrival order. Phase-boundary invariant scans keep deep tests linear in the number of orders checked per phase. Small books can afford checks every cycle.

**Example** After replacing odd IDs at one price, surviving even IDs must execute before all reinserted odd IDs, regardless of their slab addresses.

**Results** All 138 Debug cases passed. Six stress cases passed five Release repetitions. Every two-slot cycle finished empty.

**Limitations** These deterministic single-threaded tests measure correctness under load. They establish no throughput, latency or concurrency guarantees.

## 5.4. Basic sanitizer validation

**Objective** Check memory safety, undefined behavior and races in existing workloads.

**Previous implementation** Only TSan had a dedicated configuration. Gateway reports from 3.5 remained unresolved.

**Solution** Add separate ASan and UBSan builds and keep frame pointers in all three configurations. Stop UBSan at the first diagnostic.

**Technical takeaway** A test can pass its assertions while TSan reports a race. Instrumentation coverage affects which synchronization the tool observes.

**Example** The concurrent RPC test passed its assertions with system libraries but exited 66 under TSan.

**Results** Debug, ASan with leak detection and UBSan each passed 138 cases. TSan passed 126 cases outside the gateway. ASan and UBSan agreed on all AAPL replay totals.

**Limitations** Rebuilt transport libraries still produced an Abseil synchronization report. No project race was established. Gateway TSan validation remains incomplete.

## 6. Instrument replay latency and throughput

**Objective** Measure completed events and locate time spent before and during matching.

**Previous implementation** Replay reported fills per second using one timer around the whole run.

**Solution** Add opt-in monotonic timestamps around submission, dequeue and matching. Warm up on 1,000 completions and report percentiles over at most 100,000 samples.

**Technical takeaway** Queue backpressure contributes to submission-to-match latency. One event can complete with zero, one or multiple fills. Clock reads add measurable overhead.

**Results** All 140 Debug cases passed. Three Release runs each measured 199,000 completions with zero rejections. Back-to-back clock readings measured 50 ns at p50.

**Limitations** The instrumented rate and latency describe an unpaced replay. Samples cover the start of the measured window. Instrumentation adds clock reads, sample writes and a timestamp to the queue payload.

## 7.1. Measure parser throughput

**Objective** Measure LOBSTER parser throughput on a verified historical input.

**Previous implementation** The parser benchmark could silently substitute synthetic rows and did not report successful parses.

**Solution** Require an explicit input for parser timing. Preload rows and validate outside the timed loop. Scan the whole input sequentially and report consumed rows and valid parses.

**Technical takeaway** One timed iteration covers a full pass, which amortizes harness overhead. It measures parsing and row traversal over in-memory strings.

**Results** Median 6.281 million rows/s across five pinned Release runs (range 5.964–6.363 million). An independent check matched all six fields on 400,391 rows. All 140 Debug cases passed.

**Limitations** Results describe one file and WSL2 host. The installed benchmark library reported a Debug build. The timed loop excludes disk I/O and does not sample individual row latency.

## 7.2. Compare standard and slab allocation

**Objective** Measure steady-state allocation and release with equivalent order lifetimes.

**Previous implementation** The allocation probe counted calls inside the matcher. It did not time aligned standard allocation against slab reuse.

**Solution** Construct matching batches of 64 or 4,096 orders and release them in the same order. Verify the ID checksum and total slab reclamation.

**Technical takeaway** A slab pays to map storage and build its free list up front. The benchmark excludes that setup and measures reusing an existing pool.

**Results** Median throughput was 36.23 vs 6.66 million pairs/s for 64 live orders and 33.73 vs 6.37 million for 4,096, slab and standard respectively. All 140 Debug cases passed.

**Limitations** This measures warm, single-threaded reuse on WSL2 with two batch sizes. It excludes matcher work, tail latency and slab startup.

## 7.3. Benchmark SPSC transfer

**Objective** Measure event handoff rate and latency between pinned producer and consumer threads.

**Previous implementation** Queue tests verified ordering and drain behavior. Engine metrics mixed handoff with matching work.

**Solution** Drive the existing OrderQueue with sequential IDs. Verify every dequeue. Time a throughput pass and sample every 32nd event in a second pass, each after warm-up.

**Technical takeaway** A full queue creates backpressure before publication. Timestamping the first attempt captures retries as well as queue residence.

**Results** Median throughput was 20.16 million events/s across five runs. Median run p99 latency was 247.14 µs with substantial run-to-run variation. All 140 Debug cases passed.

**Limitations** This is unpaced, single-producer load on WSL2. Latency includes probe overhead and depends on backlog and scheduling.

## 7.4. Benchmark full cancellations

**Objective** Measure success-path cancellation cost at documented starting book sizes.

**Previous implementation** Existing tests verified cancellation and slot release. The allocation probe counted allocator calls without timing the operation.

**Solution** Prepopulate eight orders per level and drain the book in a deterministic ID permutation. Time only the drain and verify the successful count and reclaimed slots.

**Technical takeaway** Full cancellation combines an ID lookup, FIFO unlink, index erasure and slab reclaim. The final order at a price also removes the price level.

**Results** Median drain cost was 80.31, 135.69 and 495.34 ns/cancel for starting sizes of 1,024, 8,192 and 65,536 orders. All 140 Debug cases passed.

**Limitations** These aggregate averages describe shrinking one-sided books and one cancellation order on WSL2. They do not provide individual tail latency.

## 7.5. Measure instrumented CSV replay

**Objective** Measure completion throughput and submission-to-match latency on a realistic mixed workload.

**Previous implementation** The timing smoke test alternated crossing orders. Component benchmarks isolated queue, allocator, parser and cancellation costs.

**Solution** Reuse the replay metrics on five pinned Release runs of the same seeded workload. Check event counts, rejections and fills separately.

**Technical takeaway** Backpressure and queue residence dominate submit-to-match latency under unpaced replay. Short matching service time can coexist with a substantial queue delay.

**Results** Median throughput was 3.30 million events/s. Median run p99 was 26.06 ms from submission to match and 511 ns in matching service. Each run processed 101,000 events with 40,776 fills and zero measured rejections. All 140 Debug cases passed.

**Limitations** Per-event latency starts after parsing and includes clock overhead. Results cover one synthetic workload and WSL2 host.

## 8. Publish portfolio documentation

**Objective** Give readers a quick start and a defensible account of the engine, its correctness evidence and measured performance.

**Previous implementation** Reproduction commands and results were spread across the roadmap and development log.

**Solution** Add a README, performance report and interview notes with three evidence-backed CV bullets. Link measurements to the existing workloads and commands.

**Technical takeaway** Report service and submission-to-match latency with their timing boundaries, run counts and load. Claims about historical depth depend on feed coverage.

**Results** A fresh Debug build passed all 140 cases. The matching, metrics and snapshot examples ran successfully, and documentation links resolved.

**Limitations** Release performance values come from the recorded WSL2 runs. Gateway TSan reports remain unresolved.
