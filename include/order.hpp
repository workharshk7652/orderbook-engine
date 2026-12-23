
# pragma once

#include <cstdint>      // uint64_t, int64_t, uint32_t
#include <cstddef>      // size_t

inline constexpr int64_t PRICE_SCALE = 10'000;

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
        return static_cast<double>(price) / PRICE_SCALE;
    }
};

static_assert(sizeof(Order) <= 64,
    "Order exceeds one cache line (64 bytes) — "
    "rethink the struct layout");

struct OrderEvent {
    uint64_t id;
    int64_t price;
    uint64_t timestamp;
    uint32_t quantity;
    uint32_t symbol_id;
    Side side;
    OrderType type;

    Order to_order() const {
        return Order{
            .id = id,
            .price = price,
            .quantity = quantity,
            .remaining_qty = quantity,
            .timestamp = timestamp,
            .symbol_id = symbol_id,
            .side = side,
            .type = type,
            ._pad = {}
        };
    }
};
