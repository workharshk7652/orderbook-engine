# C++20 limit order book

A single-symbol matching engine for studying price-time priority, memory ownership, SPSC communication, and latency measurement. It supports limit and market orders, cancellations, and in-process amendments. Inputs come from synthetic CSV replay or unary and streaming gRPC. A separate mode reconstructs visible depth from recorded LOBSTER messages.

## Quick start

On Ubuntu or WSL2, install a C++20 compiler, CMake 3.20+, pkg-config, GoogleTest, and the gRPC and protobuf development packages and code generators. Google Benchmark enables the parser, allocator, and cancellation benchmarks. Python 3 and NumPy enable the simulator and its tests. Matplotlib is only needed for simulation plots.

```sh
sudo apt install build-essential cmake pkg-config libgtest-dev \
  libgrpc++-dev libprotobuf-dev protobuf-compiler protobuf-compiler-grpc \
  libbenchmark-dev python3-numpy
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build-debug -j4
ctest --test-dir build-debug --output-on-failure
```

Run a two-order smoke test from the repository root. The bid and ask cross for one fill.

```sh
printf '1,1,1,10,100,1\n2,1,2,10,100,-1\n' | ./build-debug/engine /dev/stdin
```

Run a seeded synthetic replay with latency sampling. The first 1,000 completions warm up the book.

```sh
python3 -B simulator/market_sim.py --n 101000 --seed 44 --out /tmp/lob-replay.csv
./build-debug/engine --metrics /tmp/lob-replay.csv
```

For recorded data, pass actual message and corresponding snapshot paths. The validator compares each event with its post-event snapshot.

```sh
./build-debug/engine --historical messages.csv --snapshots orderbook.csv
```

The LOBSTER reader parses CSV timestamps to integer nanoseconds and prices in units of 1/10,000. Historical reconstruction applies recorded updates directly. Missing initial orders and off-depth updates can leave reconstructed depth incomplete or stale. Simulated replay instead matches incoming commands and generates synthetic fills.

The local development gateway starts with `./build-debug/engine --grpc` and binds to `0.0.0.0:50051` without TLS. The request and response schema is in [proto/order.proto](proto/order.proto).

## Architecture

- A single matching thread owns the book. Ordered price maps select the best level, intrusive FIFO lists preserve arrival order within each price, and an ID hash index locates resting orders for cancellation.
- A slab holds up to 500,000 resting orders at stable addresses and reuses slots after fills or cancellations. An `Order` occupies 64 bytes on the measured build. Price-map nodes, hash nodes and buckets, and growing trade buffers still allocate.
- A 65,536-slot SPSC ring transfers 40-byte order events by value in 56-byte queue entries on the measured build. The gRPC gateway serializes publication by multiple handlers before the ring, and each admitted request carries its own completion.
- Replay uses backpressure while the gRPC gateway can reject admission when the queue is full.

## Evidence

The Debug suite passed **140 cases**, including eight differential seeds covering **80,000 operations** against an independent matcher. A deterministic stress case verified **500,000 FIFO fills** after cancellations and reinsertion. ASan and UBSan passed the 138 cases present at the time of their runs. TSan passed 126 cases outside the gateway. Reports from gateway dependency code remain unresolved.

A seeded Release replay reached a median of **3.30 million completed events/s** over five runs on a Ryzen 7 5800H under WSL2. The median run p99 was **511 ns** for matching service and **26.06 ms** from submission to match under unpaced load. The timings include instrumentation overhead.

See the [performance report](PERFORMANCE.md) for measurements, validation evidence and reproduction commands.
