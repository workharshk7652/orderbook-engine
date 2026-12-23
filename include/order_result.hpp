#pragma once

#include <cstdint>
#include <vector>

struct Trade {
    uint64_t buy_order_id;
    uint64_t sell_order_id;
    int64_t price;
    uint32_t quantity;
    uint64_t timestamp;
};

enum class OrderStatus {
    RESTING, PARTIALLY_FILLED, FILLED, CANCELLED, EXPIRED, REJECTED
};

enum class RejectReason {
    NONE, INVALID_ORDER, SYMBOL_MISMATCH, UNKNOWN_ID, INVALID_TYPE,
    INVALID_SIDE, INVALID_PRICE, INVALID_QUANTITY, DUPLICATE_ID, POOL_EXHAUSTED
};

struct OrderOutcome {
    OrderStatus status;
    uint32_t remaining_qty = 0;
    RejectReason reason = RejectReason::NONE;
};

struct ExecutionReport {
    OrderOutcome outcome;
    std::vector<Trade> trades;
};
