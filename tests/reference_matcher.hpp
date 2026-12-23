#pragma once

#include "order.hpp"
#include "order_result.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

class ReferenceMatcher {
public:
    struct Resting {
        OrderEvent terms;
        uint32_t remaining;
    };

    explicit ReferenceMatcher(size_t capacity = std::numeric_limits<size_t>::max())
        : capacity_(capacity) {}

    const std::vector<Resting>& orders() const { return orders_; }

    std::map<int64_t, uint64_t> levels(Side side) const {
        std::map<int64_t, uint64_t> totals;
        for (const auto& order : orders_) {
            if (order.terms.side == side)
                totals[order.terms.price] += order.remaining;
        }
        return totals;
    }

    ExecutionReport process_event(const OrderEvent& event) {
        if (symbol_ && *symbol_ != event.symbol_id)
            return reject(RejectReason::SYMBOL_MISMATCH);

        switch (event.type) {
            case OrderType::CANCEL:
                if (!cancel_order(event.id)) return reject(RejectReason::UNKNOWN_ID);
                return {{OrderStatus::CANCELLED}, {}};
            case OrderType::LIMIT:
            case OrderType::MARKET:
                break;
            default:
                return reject(RejectReason::INVALID_TYPE);
        }
        if (event.side != Side::BUY && event.side != Side::SELL)
            return reject(RejectReason::INVALID_SIDE);
        if (event.type == OrderType::LIMIT && event.price <= 0)
            return reject(RejectReason::INVALID_PRICE);
        if (!event.quantity) return reject(RejectReason::INVALID_QUANTITY);
        if (find(event.id) != orders_.end()) return reject(RejectReason::DUPLICATE_ID);

        symbol_ = event.symbol_id;
        uint32_t remaining = event.quantity;
        std::vector<Trade> trades;
        while (remaining) {
            auto best = orders_.end();
            for (auto it = orders_.begin(); it != orders_.end(); ++it) {
                if (it->terms.side == event.side) continue;
                const auto price = it->terms.price;
                const bool buy = event.side == Side::BUY;
                if (event.type == OrderType::LIMIT &&
                    (buy ? price > event.price : price < event.price)) continue;
                // Strict improvement leaves the earliest arrival first at equal prices.
                if (best == orders_.end() ||
                    (buy ? price < best->terms.price : price > best->terms.price))
                    best = it;
            }
            if (best == orders_.end()) break;

            auto quantity = std::min(remaining, best->remaining);
            const auto& bid = event.side == Side::BUY ? event : best->terms;
            const auto& ask = event.side == Side::SELL ? event : best->terms;
            trades.push_back({bid.id, ask.id, best->terms.price, quantity, event.timestamp});
            remaining -= quantity;
            best->remaining -= quantity;
            if (!best->remaining) orders_.erase(best);
        }

        if (!remaining) return {{OrderStatus::FILLED}, std::move(trades)};
        if (event.type == OrderType::MARKET)
            return {{OrderStatus::EXPIRED, remaining}, std::move(trades)};
        if (orders_.size() == capacity_) return reject(RejectReason::POOL_EXHAUSTED);

        orders_.push_back({event, remaining});
        auto status = trades.empty() ? OrderStatus::RESTING : OrderStatus::PARTIALLY_FILLED;
        return {{status, remaining}, std::move(trades)};
    }

    bool cancel_order(uint64_t id, std::optional<uint32_t> quantity = std::nullopt) {
        auto it = find(id);
        if (it == orders_.end()) return false;
        if (quantity && (*quantity == 0 || *quantity > it->remaining)) return false;
        if (!quantity || *quantity == it->remaining) orders_.erase(it);
        else it->remaining -= *quantity;
        return true;
    }

    std::optional<std::vector<Trade>> modify_order(uint64_t id, int64_t price,
                                                   uint32_t quantity, uint64_t timestamp) {
        auto it = find(id);
        if (it == orders_.end() || price <= 0 || !quantity) return std::nullopt;
        if (price == it->terms.price && quantity <= it->remaining) {
            if (quantity < it->remaining) {
                it->terms.quantity = quantity;
                it->remaining = quantity;
            }
            return std::vector<Trade>{};
        }

        // Increased size and changed prices both get a new arrival position.
        auto replacement = it->terms;
        orders_.erase(it);
        replacement.price = price;
        replacement.quantity = quantity;
        replacement.timestamp = timestamp;
        return process_event(replacement).trades;
    }

private:
    std::vector<Resting>::iterator find(uint64_t id) {
        return std::find_if(orders_.begin(), orders_.end(),
                            [id](const Resting& order) { return order.terms.id == id; });
    }

    static ExecutionReport reject(RejectReason reason) {
        return {{OrderStatus::REJECTED, 0, reason}, {}};
    }

    size_t capacity_;
    std::optional<uint32_t> symbol_;
    std::vector<Resting> orders_;
};
