#pragma once

#include "lobster_parser.hpp"

#include <map>
#include <unordered_map>

enum class ReplayResult {
    APPLIED,
    DELETED_WITH_MISMATCH,
    MISSING_ORDER,
    INVALID_UPDATE,
    NON_DISPLAYED,
    UNSUPPORTED
};

// A single symbol's observed liquidity. Only recorded messages change the book.
class HistoricalBook {
    struct RestingOrder {
        Side side;
        int64_t price;
        uint32_t remaining;
    };

    std::unordered_map<uint64_t, RestingOrder> orders_;
    std::map<int64_t, uint64_t> bids_;
    std::map<int64_t, uint64_t> asks_;

public:
    const auto& bids() const { return bids_; }
    const auto& asks() const { return asks_; }
    size_t order_count() const { return orders_.size(); }

    ReplayResult apply(const LobsterMessage& msg) {
        if (msg.type == LobsterType::HIDDEN_EXECUTION || msg.type == LobsterType::CROSS_TRADE)
            return ReplayResult::NON_DISPLAYED;
        if (msg.type == LobsterType::HALT)
            return ReplayResult::UNSUPPORTED;
        if (!msg.id || !msg.quantity || msg.price <= 0 ||
            (msg.side != Side::BUY && msg.side != Side::SELL))
            return ReplayResult::INVALID_UPDATE;

        auto& levels = msg.side == Side::BUY ? bids_ : asks_;
        if (msg.type == LobsterType::SUBMISSION) {
            auto [order, inserted] = orders_.try_emplace(msg.id, msg.side, msg.price, msg.quantity);
            if (!inserted) return ReplayResult::INVALID_UPDATE;
            try {
                levels[msg.price] += msg.quantity;
            } catch (...) {
                orders_.erase(order);
                throw;
            }
            return ReplayResult::APPLIED;
        }

        auto it = orders_.find(msg.id);
        if (it == orders_.end()) return ReplayResult::MISSING_ORDER;
        auto& order = it->second;
        if (order.side != msg.side || order.price != msg.price)
            return ReplayResult::INVALID_UPDATE;

        auto result = ReplayResult::APPLIED;
        uint32_t reduction = msg.quantity;
        switch (msg.type) {
            case LobsterType::DELETION:
                // A depth-limited feed may omit earlier reductions. Delete the entire ID.
                if (reduction != order.remaining)
                    result = ReplayResult::DELETED_WITH_MISMATCH;
                reduction = order.remaining;
                break;
            case LobsterType::PARTIAL_CANCEL:
                if (reduction >= order.remaining) return ReplayResult::INVALID_UPDATE;
                break;
            case LobsterType::VISIBLE_EXECUTION:
                if (reduction > order.remaining) return ReplayResult::INVALID_UPDATE;
                break;
            default:
                return ReplayResult::UNSUPPORTED;
        }

        auto level = levels.find(order.price);
        order.remaining -= reduction;
        level->second -= reduction;
        if (!level->second) levels.erase(level);
        if (!order.remaining) orders_.erase(it);
        return result;
    }
};
