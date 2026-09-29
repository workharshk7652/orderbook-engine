
# pragma once

#include <cstdint>      // uint64_t, int64_t, uint32_t
#include <cstddef>      // size_t

enum class Side : uint8_t {
    BUY = 0,
    SELL = 1
};

enum class OrderType : uint8_t {
    LIMIT = 0,
    MARKET = 1,
    CANCEL = 2
};

struct alignas(64) Order {
    uint64_t id;
    int64_t price;

    uint32_t quantity;
    uint32_t remaining_qty;

    uint64_t timestamp;
    uint32_t symbol_id;

    Side side;
    OrderType type;
    uint8_t _pad[2];

    Order* prev = nullptr;
    Order* next = nullptr;

    bool is_filled() const {
        return remaining_qty == 0;
    }

    double price_as_double() const {
        return static_cast<double>(price) / 100.0;
    }
};

static_assert(sizeof(Order) <= 64,
    "Order exceeds one cache line (64 bytes) — "
    "rethink the struct layout");
