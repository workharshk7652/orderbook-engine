# Interview revision notes

| Topic | What to explain |
|---|---|
| Price-time priority | Ordered maps choose the best price. FIFO at a price follows arrival order, even if supplied timestamps are out of order. Fills execute at the resting price. Only a limit remainder can rest. |
| Cancel and amend | ID lookup is expected O(1). The index stores the level iterator and resting pointer, so removal avoids a level search. Same-price reductions preserve priority. Increasing size loses priority, and a price change rematches at the new price. |
| Slab lifetime | A slot holds a live order or a free-list node. Resting objects have stable addresses. Unlink and erase the index entry before reclaiming the slot. The slab must outlive the book. Map and hash entries still allocate. |
| SPSC memory ordering | A producer release-publishes the tail after writing the slot. A consumer acquires that publication before reading. In the other direction, releasing the head after reading allows the producer to reuse the slot. Head and tail have separate cache-line alignment. |
| Gateway and shutdown | gRPC handlers serialize enqueue access. Per-request completions associate each response with its request. Shutdown stops admission, closes the queue, drains admitted events and joins the engine before releasing shared state. |
| Correctness evidence | The reference matcher stores resting orders in arrival order and scans for the best fill. Differential tests check outcomes, fills, price levels, FIFO and slab occupancy after each operation. Sanitizer coverage for the gRPC gateway remains unresolved. |
| Benchmark boundaries | Explain why queue residence can dominate submit-to-match latency under unpaced load, why clock overhead matters for service timing, and what the slab timing excludes. |
| Historical reconstruction | The reader parses LOBSTER CSV. Recorded executions reduce the targeted resting order directly. Starting without the initial book and receiving a depth-limited feed can leave missing and stale prices. |

## CV bullets

- Built a C++20 price-time priority matching engine with intrusive FIFO lists, an indexed order book and a reusable slab. Verified 500,000 FIFO fills at full pool capacity and matched an independent reference model across 80,000 seeded operations.
- Benchmarked a two-thread CSV replay at a median 3.30 million completed events/s across five pinned Release runs on WSL2. Measured p99 separately for matching service (511 ns) and submission to match under unpaced load (26.06 ms), using the median of run-level percentiles.
- Implemented a LOBSTER CSV parser with integer nanosecond timestamps and validated all six fields on 400,391 AAPL rows. Compared 8.01 million displayed level observations to source snapshots and quantified 24.89% side, price and quantity agreement under partial reconstruction.

The [correctness history](ROADMAP.md#5-correctness-validation), [historical validation](ROADMAP.md#43-validate-observed-depth--complete), and [performance report](PERFORMANCE.md) carry the evidence for these claims.
