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

The [recorded per-run data](bench/results/release-runs.csv) contains compact numeric extracts from the benchmark outputs.

## End-to-end CSV replay

Five runs used the same seed-44 fixed-count workload with 70,974 submissions and 30,026 deletions. Each run generated 40,776 fills and had zero rejections in the measured window. The first 1,000 completions warmed up the book, and the remaining 100,000 completions were timed and sampled in each run.

| Metric | Median across five runs | Run range |
|---|---:|---:|
| Completed events/s | 3.30M | 3.16–3.40M |
| Submission to dequeue p99 | 26.06 ms | 25.23–32.11 ms |
| Matching service p99 | 511 ns | 491–521 ns |
| Submission to match p99 | 26.06 ms | 25.23–32.11 ms |

Throughput measures completions while parsing, submission and matching run concurrently. Per-event latency starts after parsing. The service interval covers the matching call, and the submission interval includes backpressure and queue residence. Back-to-back clock reads measured 50 ns at p50, a material share of the service measurement. These numbers characterize a local unpaced CSV replay with instrumentation. Network and client latency were outside the workload.

The same five runs produced both the throughput and latency figures. The latency values are medians of the per-run percentiles. For each run, samples were sorted and the element at one-based rank `ceil(p × N)` was selected. Throughput divides the 100,000 completions by wall time from the return of the 1,000th matching call to the return of the last measured call.

The producer takes the first steady-clock timestamp after parsing, just before attempting submission. The consumer takes the second timestamp after dequeue and before calling the matcher, and the third immediately after the matcher returns. The 65,536-slot queue corresponds to about 19.9 ms of work at the median drain rate. A full queue stalls the producer and drain rates vary within runs, so this estimate is no latency bound. The recorded submission-to-match p99 ranged from 25.23 to 32.11 ms and closely tracked submission-to-dequeue. Instantaneous occupancy was not recorded.

## Reproduce the benchmarks

Run from the repository root. Use available CPUs on separate cores for the two-thread runs and record any change from the measured host. Each SPSC run warms up 100,000 transfers before timing 2 million more. Cancellation starts with 128, 1,024 or 8,192 price levels and visits every ID in a deterministic stride-40,503 permutation. The allocator uses batches of 64 and 4,096 orders and releases them in the same stride-17 order for both variants.

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --target engine bench_engine bench_allocator bench_spsc bench_cancel -j4
```

Obtain the AAPL 2012-06-21 ten-level message and order book CSVs from the [LOBSTER sample page](https://php.lobsterdata.com/info/DataSamples.php) and keep them local. The timed message CSV was the local 400,391-row copy with rounded timestamps and SHA-256 `e2cf587b27636dd6e041e4cb1c254195280232e79e3c2454f18476747740748b`. All five non-time fields matched the archive, and local timestamp differences were at most 5 µs. Record the actual input hash if using the original archive. Parser timing excludes loading and the validation pass.

```sh
LOBSTER_MESSAGE_FILE=data/AAPL_2012-06-21_34200000_57600000_message_10.csv \
    taskset -c 2 ./build-release/bench_engine --benchmark_filter='^BM_ParseOrder' \
    --benchmark_min_time=0.5s --benchmark_min_warmup_time=0.25 --benchmark_repetitions=5 \
    --benchmark_out=/tmp/parser71.json --benchmark_out_format=json
```

```sh
taskset -c 2 ./build-release/bench_allocator --benchmark_min_time=0.5s \
    --benchmark_min_warmup_time=0.25 --benchmark_repetitions=5 \
    --benchmark_enable_random_interleaving=true --benchmark_out=/tmp/allocator72.json --benchmark_out_format=json
```

```sh
for run in 1 2 3 4 5; do timeout 15s taskset -c 0,2 ./build-release/bench_spsc; done
```

```sh
taskset -c 2 ./build-release/bench_cancel --benchmark_min_time=0.25s \
    --benchmark_min_warmup_time=0.1 --benchmark_repetitions=5 \
    --benchmark_enable_random_interleaving=true --benchmark_out=/tmp/cancel74.json --benchmark_out_format=json
```

```sh
python3 -B simulator/market_sim.py --n 101000 --seed 44 --arrivals fixed \
    --buy-prob 0.50 --cancel-prob 0.30 --out /tmp/replay75.csv
for run in 1 2 3 4 5; do
    timeout 15s taskset -c 0,2 ./build-release/engine --metrics /tmp/replay75.csv
done
```

For snapshot validation with a Debug engine, run `./build-debug/engine --historical data/AAPL*message_10.csv --snapshots data/AAPL*orderbook_10.csv`.

The seed-44 replay used NumPy 1.26.4. Its generated CSV SHA-256 was `406c4c609bd790cfcf2188eb096306ee81de4ed728240773e6fcbb3227f36bf4`.

## Correctness evidence and limits

- The final Debug build passed 140 cases across 12 CTest targets. Eight fixed seeds verified 80,000 operations against an independent matcher. The full-pool stress case fills 500,000 slots, replaces every other order and checks 500,000 FIFO fills and full slab reclamation.
- An independent check matched all six parsed fields on 400,391 AAPL rows. The historical replay applied 380,678 updates, skipped 11,332 hidden executions and rejected 8,381 missing-ID updates. Of 8,007,820 displayed level observations, 1,993,316 matched side, price and quantity (24.89%). No full ten-level row matched. Missing initial state and updates out of view limit reconstruction.
- ASan with leak detection and UBSan passed the earlier 138-case suite. TSan passed 126 cases outside the gateway. Gateway runs produced reports in gRPC and protobuf with installed libraries and in Abseil with instrumented dependencies. Gateway race safety remains unresolved.
- Full cancellation uses expected constant-time hash lookup and erasure, constant-time FIFO unlink and slot reclamation, and amortized constant-time ordered-map erasure by stored iterator when the level empties. These bounds describe successful cancellation and allow hash collisions and allocator effects.
