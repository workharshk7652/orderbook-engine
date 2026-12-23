
#pragma once

#include "order.hpp"

#include <map>
#include <optional>
#include <unordered_map>
#include <vector>
#include <cstdint>
#include <iostream>
#include <algorithm>
#include <iterator>

struct Trade {
    uint64_t buy_order_id;
    uint64_t sell_order_id;
    int64_t price;
    uint32_t quantity;
    uint64_t timestamp;
};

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

class OrderBook {
    public:

    OrderBook() = default;

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    OrderBook(OrderBook&&) = delete;
    OrderBook& operator=(OrderBook&&) = delete;

    std::vector<Trade> add_order(Order* o) {
        if (!o) return {};

        if(o->type == OrderType::CANCEL) {
            cancel_order(o->id);
            return {};
        }

        const bool is_limit = o->type == OrderType::LIMIT;
        if (!is_limit && o->type != OrderType::MARKET)
            return {};

        if (o->side != Side::BUY && o->side != Side::SELL)
            return {};

        if ((is_limit && o->price <= 0) || o->quantity == 0 ||
            o->remaining_qty != o->quantity)
            return {};

        if (order_map.contains(o->id))
            return {};

        auto trades = match(o);

        if (is_limit && !o->is_filled()) {
            auto& levels = (o->side == Side::BUY) ? bid_levels : ask_levels;

            auto lvl_it = levels.try_emplace(o->price).first;
            auto& level = lvl_it->second;

            level.price = o->price;
            level.push_back(o);

            order_map.emplace(o->id, OrderEntry{o, lvl_it});
        }

        return trades;
    }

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
            cancel_order(order_id);
            o->price = price;
            o->quantity = o->remaining_qty = quantity;
            o->timestamp = timestamp;
            return add_order(o);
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

    void print_book() const {
        std::cout << "\n=== ORDER BOOK ===\n";
        std::cout << "  ASK side (sellers):\n";

        int count = 0;
        for (auto it = ask_levels.rbegin();
             it != ask_levels.rend() && count < 5; ++it, ++count) {
            std::cout << "    ₹" << it->second.price / 100.0
                      << "  qty=" << it->second.total_qty << "\n";
        }

        std::cout << "  ---------- SPREAD ----------\n";
        std::cout << "  BID side (buyers):\n";

        count = 0;
        for (auto it = bid_levels.rbegin();
             it != bid_levels.rend() && count < 5; ++it, ++count) {
            std::cout << "    ₹" << it->second.price / 100.0
                      << "  qty=" << it->second.total_qty << "\n";
        }
        std::cout << "==================\n\n";
    }

    private:

    using PriceMap = std::map<int64_t, PriceLevel>;

    struct OrderEntry {
        Order* order;
        PriceMap::iterator level;
    };

    PriceMap bid_levels;
    PriceMap ask_levels;

    std::unordered_map<uint64_t, OrderEntry> order_map;

    std::vector<Trade> match(Order* incoming) {
    std::vector<Trade> trades;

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
            }
        }

        return trades;
    }
};