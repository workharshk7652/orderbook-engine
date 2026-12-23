#include "order_book.hpp"
#include "spsc_queue.hpp"

#include <cstdio>
#include <cstdlib>
#include <new>

// Single-threaded probe. Only this executable replaces ordinary scalar new/delete.
struct Counts {
    size_t calls = 0;
    size_t bytes = 0;
    size_t frees = 0;
};

static Counts* active = nullptr;

void* operator new(size_t size) {
    void* ptr = std::malloc(size ? size : 1);
    if (!ptr) throw std::bad_alloc();
    if (active) {
        ++active->calls;
        active->bytes += size;
    }
    return ptr;
}

void operator delete(void* ptr) noexcept {
    if (ptr && active) ++active->frees;
    std::free(ptr);
}

void operator delete(void* ptr, size_t) noexcept {
    ::operator delete(ptr);
}

static void check(bool ok) {
    if (!ok) {
        std::fprintf(stderr, "Allocation probe workload failed\n");
        std::exit(1);
    }
}

template<class Operation>
void measure(bool reuse, const char* name, Operation operation) {
    Counts counts;
    active = &counts;
    operation();
    active = nullptr;
    std::printf("%s,%s,%zu,%zu,%zu\n", reuse ? "reuse" : "fresh", name,
                counts.calls, counts.bytes, counts.frees);
}

static void run(bool reuse) {
    SlabAllocator<Order, 256> pool;
    PooledOrderBook<256> book(pool);
    SPSCQueue<OrderEvent, 8> ring;
    OrderEvent bid{1, 500, 1, 10, 1, Side::BUY, OrderType::LIMIT};

    measure(reuse, "ring_round_trip", [&] {
        check(ring.push(bid));
        auto item = ring.pop();
        check(item && item->id == bid.id);
    });
    measure(reuse, "slab_make_destroy", [&] {
        Order* order = pool.make(bid.to_order());
        check(order && pool.destroy(order));
    });

    std::vector<Trade> buffer;
    auto submit = [&](const OrderEvent& event, size_t fills) {
        if (reuse) {
            check(book.add_event(event, buffer) && buffer.size() == fills);
        } else {
            auto result = book.add_event(event);
            check(result && result->size() == fills);
        }
    };

    measure(reuse, "first_limit", [&] { submit(bid, 0); });
    bid.id = 2;
    measure(reuse, "same_level", [&] { submit(bid, 0); });
    bid.id = 3;
    bid.price = 499;
    measure(reuse, "new_level", [&] { submit(bid, 0); });
    measure(reuse, "duplicate", [&] { submit(bid, 0); });
    check(pool.allocated() == 3 && book.check_invariants());
    measure(reuse, "partial_cancel", [&] { check(book.cancel_order(2, 4)); });
    measure(reuse, "cancel_keep_level", [&] { check(book.cancel_order(2)); });
    measure(reuse, "cancel_remove_level", [&] { check(book.cancel_order(3)); });

    OrderEvent sell{4, 0, 2, 4, 1, Side::SELL, OrderType::MARKET};
    measure(reuse, "partial_fill", [&] { submit(sell, 1); });
    sell.quantity = 6;
    measure(reuse, "full_fill", [&] { submit(sell, 1); });
    check(pool.empty() && book.check_invariants());

    for (int pass = 0; pass < 2; ++pass) {
        for (uint64_t i = 1; i <= 8; ++i)
            submit({i, 500 + static_cast<int64_t>(i), i, 1, 1, Side::BUY, OrderType::LIMIT}, 0);
        sell.id = 9;
        sell.quantity = 8;
        measure(reuse, pass == 0 ? "sweep_8" : "repeat_sweep_8", [&] { submit(sell, 8); });
        check(pool.empty() && book.check_invariants());
    }

    measure(reuse, "128_limits_one_level", [&] {
        for (bid.id = 1; bid.id <= 128; ++bid.id)
            submit(bid, 0);
    });
    check(pool.allocated() == 128 && book.check_invariants());
    measure(reuse, "increase_quantity", [&] { check(book.modify_order(1, 499, 20, 3).has_value()); });
    measure(reuse, "reprice", [&] { check(book.modify_order(1, 498, 20, 4).has_value()); });
    check(pool.allocated() == 128 && book.check_invariants());
}

int main() {
    std::puts("output,operation,new_calls,requested_bytes,delete_calls");
    run(false);
    run(true);
}
