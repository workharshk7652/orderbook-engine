
#pragma once

#include "order.hpp"
#include "order_result.hpp"
#include "slab_allocator.hpp"

#include <map>
#include <optional>
#include <unordered_map>
#include <vector>
#include <cstdint>
#include <iostream>
#include <iomanip>
#include <algorithm>
#include <iterator>

struct PriceLevel {
    int64_t price = 0;
    uint64_t total_qty = 0;
    Order* head = nullptr;
    Order* tail = nullptr;

    void push_back(Order* o) {
        o->prev = tail;
        o->next = nullptr;
        if (tail) tail->next = o;
        else head = o;
        tail = o;
        total_qty += o->remaining_qty;
    }

    void remove(Order* o) {
        if(o->prev) o->prev->next = o->next;
        else head = o->next;

        if(o->next) o->next->prev = o->prev;
        else tail = o->prev;

        total_qty -= o->remaining_qty;
        o->prev = o->next = nullptr;
    }

    bool empty() const { return head == nullptr;}
};

// Capacity zero keeps the caller-owned API. Pooled books retain only their own copies.
template<size_t Capacity>
class BasicOrderBook {
public:
    BasicOrderBook() requires (Capacity == 0) = default;

    explicit BasicOrderBook(SlabAllocator<Order, Capacity>& pool) requires (Capacity > 0)
        : pool_(&pool) {}

    BasicOrderBook(const BasicOrderBook&) = delete;
    BasicOrderBook& operator=(const BasicOrderBook&) = delete;

    ~BasicOrderBook() {
        if constexpr (Capacity > 0) {
            while (!order_map.empty())
                cancel_order(order_map.begin()->first);
        }
    }

    std::vector<Trade> add_order(Order* o) requires (Capacity == 0) {
        std::vector<Trade> trades;
        process(o, trades);
        return trades;
    }

    // A disengaged result means a limit could not rest because the pool was full.
    std::optional<std::vector<Trade>> add_event(const OrderEvent& event) requires (Capacity > 0) {
        std::vector<Trade> trades;
        if (!add_event(event, trades)) return std::nullopt;
        return trades;
    }

    // Replace the previous output, retaining capacity. False means slab exhaustion.
    bool add_event(const OrderEvent& event, std::vector<Trade>& trades) requires (Capacity > 0) {
        return process_event(event, trades).reason != RejectReason::POOL_EXHAUSTED;
    }

    OrderOutcome process_event(const OrderEvent& event, std::vector<Trade>& trades)
        requires (Capacity > 0) {
        Order incoming = event.to_order();
        return process(&incoming, trades);
    }

private:
    OrderOutcome process(Order* o, std::vector<Trade>& trades) {
        trades.clear();
        if (!o) return {OrderStatus::REJECTED, 0, RejectReason::INVALID_ORDER};
        if (symbol_id && o->symbol_id != *symbol_id)
            return {OrderStatus::REJECTED, 0, RejectReason::SYMBOL_MISMATCH};

        if (o->type == OrderType::CANCEL) {
            if (!cancel_order(o->id))
                return {OrderStatus::REJECTED, 0, RejectReason::UNKNOWN_ID};
            return {OrderStatus::CANCELLED};
        }

        const bool is_limit = o->type == OrderType::LIMIT;
        if (!is_limit && o->type != OrderType::MARKET)
            return {OrderStatus::REJECTED, 0, RejectReason::INVALID_TYPE};
        if (o->side != Side::BUY && o->side != Side::SELL)
            return {OrderStatus::REJECTED, 0, RejectReason::INVALID_SIDE};
        if (is_limit && o->price <= 0)
            return {OrderStatus::REJECTED, 0, RejectReason::INVALID_PRICE};
        if (o->quantity == 0 || o->remaining_qty != o->quantity)
            return {OrderStatus::REJECTED, 0, RejectReason::INVALID_QUANTITY};
        if (order_map.contains(o->id))
            return {OrderStatus::REJECTED, 0, RejectReason::DUPLICATE_ID};

        if (!symbol_id) symbol_id = o->symbol_id;
        match(o, trades);

        if (is_limit && !o->is_filled()) {
            if constexpr (Capacity > 0) {
                // A sweep with a residual has already freed at least one resting slot.
                if (pool_->full())
                    return {OrderStatus::REJECTED, 0, RejectReason::POOL_EXHAUSTED};
            }
            auto& levels = (o->side == Side::BUY) ? bid_levels : ask_levels;

            auto [lvl_it, created] = levels.try_emplace(o->price);
            auto& level = lvl_it->second;
            try {
                auto& entry = order_map.emplace(o->id, OrderEntry{o, lvl_it}).first->second;
                if constexpr (Capacity > 0)
                    entry.order = pool_->make(*o);
                level.price = o->price;
                level.push_back(entry.order);
            } catch (...) {
                if (created) levels.erase(lvl_it);
                throw;
            }
        }

        if (o->is_filled()) return {OrderStatus::FILLED};
        if (!is_limit) return {OrderStatus::EXPIRED, o->remaining_qty};
        return {trades.empty() ? OrderStatus::RESTING : OrderStatus::PARTIALLY_FILLED,
                o->remaining_qty};
    }

public:
    bool cancel_order(uint64_t order_id, std::optional<uint32_t> quantity = std::nullopt) {
        auto it = order_map.find(order_id);
        if (it == order_map.end()) return false;

        Order* o = it->second.order;
        auto lvl_it = it->second.level;

        auto& level = lvl_it->second;
        const uint32_t reduction = quantity.value_or(o->remaining_qty);
        if (reduction == 0 || reduction > o->remaining_qty)
            return false;

        if (reduction < o->remaining_qty) {
            o->remaining_qty -= reduction;
            level.total_qty -= reduction;
            return true;
        }

        auto& levels = (o->side == Side::BUY) ? bid_levels : ask_levels;
        level.remove(o);
        // ID-only cancellation preserves the unexecuted quantity for callers.
        if (quantity) o->remaining_qty = 0;
        order_map.erase(it);

        if (level.empty())
            levels.erase(lvl_it);
        if constexpr (Capacity > 0)
            pool_->destroy(o);
        return true;
    }

    // A rejected amendment returns nullopt. An accepted one may have no trades.
    std::optional<std::vector<Trade>> modify_order(uint64_t order_id, int64_t price,
                                                   uint32_t quantity, uint64_t timestamp) {
        auto it = order_map.find(order_id);
        if (it == order_map.end() || price <= 0 || quantity == 0)
            return std::nullopt;

        Order* o = it->second.order;
        if (price != o->price) {
            Order replacement{};
            if constexpr (Capacity > 0) {
                replacement = *o;
                o = &replacement;
            }
            cancel_order(order_id);
            o->price = price;
            o->quantity = o->remaining_qty = quantity;
            o->timestamp = timestamp;
            std::vector<Trade> trades;
            if (process(o, trades).status == OrderStatus::REJECTED) return std::nullopt;
            return trades;
        }

        auto& level = it->second.level->second;
        if (quantity < o->remaining_qty) {
            level.total_qty -= o->remaining_qty - quantity;
            o->quantity = o->remaining_qty = quantity;
        } else if (quantity > o->remaining_qty) {
            level.remove(o);
            o->quantity = o->remaining_qty = quantity;
            o->timestamp = timestamp;
            level.push_back(o);
        }

        return std::vector<Trade>{};
    }

    bool check_invariants() const {
        if (!bid_levels.empty() && !ask_levels.empty() &&
            bid_levels.rbegin()->first >= ask_levels.begin()->first)
            return false;

        size_t count = 0;
        auto check_side = [&](const PriceMap& levels, Side side) {
            for (const auto& [price, level] : levels) {
                if (price <= 0 || level.price != price || !level.head || !level.tail)
                    return false;

                uint64_t total = 0;
                const Order* prev = nullptr;
                for (auto* o = level.head; o; o = o->next) {
                    // Bound traversal even if a corrupt link forms a cycle.
                    if (++count > order_map.size() || o->prev != prev ||
                        o->side != side || o->price != price || o->symbol_id != symbol_id ||
                        o->type != OrderType::LIMIT || o->is_filled() ||
                        o->remaining_qty > o->quantity)
                        return false;

                    auto it = order_map.find(o->id);
                    if (it == order_map.end() || it->second.order != o ||
                        &it->second.level->second != &level)
                        return false;

                    total += o->remaining_qty;
                    prev = o;
                }
                if (prev != level.tail || total != level.total_qty)
                    return false;
            }
            return true;
        };

        return check_side(bid_levels, Side::BUY) && check_side(ask_levels, Side::SELL) &&
               count == order_map.size();
    }

    void print_book() const {
        auto print_level = [](const PriceLevel& level) {
            const char fill = std::cout.fill('0');
            std::cout << "    " << level.price / PRICE_SCALE << '.'
                      << std::setw(4) << level.price % PRICE_SCALE
                      << "  qty=" << level.total_qty << "\n";
            std::cout.fill(fill);
        };

        std::cout << "\n=== ORDER BOOK ===\n";
        std::cout << "  ASK side (sellers):\n";

        int count = 0;
        for (auto it = ask_levels.begin();
             it != ask_levels.end() && count < 5; ++it, ++count) {
            print_level(it->second);
        }

        std::cout << "  ---------- SPREAD ----------\n";
        std::cout << "  BID side (buyers):\n";

        count = 0;
        for (auto it = bid_levels.rbegin();
             it != bid_levels.rend() && count < 5; ++it, ++count) {
            print_level(it->second);
        }
        std::cout << "==================\n\n";
    }

    private:

    friend struct DifferentialBookCheck;

    using PriceMap = std::map<int64_t, PriceLevel>;

    struct OrderEntry {
        Order* order;
        PriceMap::iterator level;
    };

    SlabAllocator<Order, Capacity>* pool_ = nullptr;
    std::optional<uint32_t> symbol_id;
    PriceMap bid_levels;
    PriceMap ask_levels;

    std::unordered_map<uint64_t, OrderEntry> order_map;

    void match(Order* incoming, std::vector<Trade>& trades) {
        const bool is_buy = incoming->side == Side::BUY;
        auto& levels = is_buy ? ask_levels : bid_levels;

        while (!incoming->is_filled() && !levels.empty()) {
            auto it = is_buy ? levels.begin() : std::prev(levels.end());
            PriceLevel& level = it->second;

            if (incoming->type == OrderType::LIMIT &&
                (is_buy ? incoming->price < it->first : incoming->price > it->first))
                break;

            Order* resting = level.head;

            uint32_t qty = std::min(
                incoming->remaining_qty,
                resting->remaining_qty
            );

            trades.push_back(Trade{
                .buy_order_id = is_buy ? incoming->id : resting->id,
                .sell_order_id = is_buy ? resting->id : incoming->id,
                .price = it->first,
                .quantity = qty,
                .timestamp = incoming->timestamp
            });

            incoming->remaining_qty -= qty;
            resting->remaining_qty -= qty;
            level.total_qty -= qty;

            if (resting->is_filled()) {
                level.remove(resting);
                order_map.erase(resting->id);

                if (level.empty())
                    levels.erase(it);
                if constexpr (Capacity > 0)
                    pool_->destroy(resting);
            }
        }
    }
};

using OrderBook = BasicOrderBook<0>;

template<size_t Capacity>
using PooledOrderBook = BasicOrderBook<Capacity>;
