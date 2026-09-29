
#pragma once
#include "order.hpp"
#include "slab_allocator.hpp"
#include "spsc_queue.hpp"

void run_grpc_server(
    SlabAllocator<Order, 500'000>* pool,
    SPSCQueue<Order*, 65536>&      queue
);