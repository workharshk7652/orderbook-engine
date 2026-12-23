# Performance report

Measurements use Release builds with GCC 12.4 at `-O2` on an AMD Ryzen 7 5800H under Ubuntu 24.04 / WSL2. Single-threaded benchmarks were pinned to logical CPU 2. Queue and replay runs used CPUs 0 and 2 from distinct reported sibling sets. The installed Google Benchmark library reported a Debug build for the parser, allocator, and cancellation runs.

## Component benchmarks

| Workload | Median result across five runs | Measurement boundary |
|---|---:|---|
| LOBSTER parser, 400,391 AAPL rows | 6.28M rows/s, range 5.96–6.36M | Repeated scans of preloaded CSV strings |
| Allocation and release, 4,096 live orders | 33.73M slab pairs/s, 6.37M standard pairs/s | Equal object lifetimes, slab setup outside timing |
| SPSC handoff, 65,536 slots | 20.16M events/s, range 19.79–36.74M | Two pinned threads and unpaced producer with backpressure |
| Full cancellation, starting with 1,024 / 8,192 / 65,536 orders | 80.31 / 135.69 / 495.34 ns per cancel | Full drain, eight orders per price initially, book refill outside timing |

The SPSC latency pass sampled every 32nd measured event after warm-up. Across five runs, the median run p50 was 412 ns and the median run p99 was 247.14 µs. Individual p99 values ranged from 104.02 µs to 1.45 ms. Timing starts at the first enqueue attempt and includes retries and queue residence. The throughput pass omits per-event timestamps.

The allocator comparison measures steady-state reuse with a warm slab. The slab returned 5.29× the median pair throughput at 4,096 live orders. Cancellation numbers are averages over whole drains from the stated starting sizes.

Reproduction commands and workload definitions are in the [benchmark roadmap](ROADMAP.md#7-focused-benchmarks).

## End-to-end CSV replay

Five runs used the same seed-44 fixed-count workload with 70,974 submissions and 30,026 deletions. Each run generated 40,776 fills and had zero rejections in the measured window. The first 1,000 completions warmed up the book, and the remaining 100,000 completions were timed and sampled in each run.

| Metric | Median across five runs | Run range |
|---|---:|---:|
| Completed events/s | 3.30M | 3.16–3.40M |
| Submission to dequeue p99 | 26.06 ms | 25.23–32.11 ms |
| Matching service p99 | 511 ns | 491–521 ns |
| Submission to match p99 | 26.06 ms | 25.23–32.11 ms |

Throughput measures completions while parsing, submission and matching run concurrently. Per-event latency starts after parsing. The service interval covers the matching call, and the submission interval includes backpressure and queue residence. Back-to-back clock reads measured 50 ns at p50, a material share of the service measurement. These numbers characterize a local unpaced CSV replay with instrumentation. Network and client latency were outside the workload.

The [end-to-end benchmark record](ROADMAP.md#75-end-to-end-csv-replay--complete) contains the exact generator settings, input hash, run commands and per-run results.
