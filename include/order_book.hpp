
#pragma once

#include "order.hpp"

#include <map>
#include <unordered_map>
#include <vector>
#include <cstdint>
#include <iostream>
#include <algorithm>

struct Trade {
    uint64_t buy_order_id;
    uint64_t sell_order_id;
    int64_t price;
    uint32_t quantity;
    uint64_t timestamp;
};

struct PriceLevel {
    int64_t price = 0;
    uint32_t total_qty = 0;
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

    std::vector<Trade> add_order(Order* o) {
        if (!o) return {};

        if(o->type == OrderType::CANCEL) {
            cancel_order(o->id);
            return {};
        }

        // Validate new orders before mutating the book.
        if (o->type != OrderType::LIMIT)
        return {};

        if (o->side != Side::BUY && o->side != Side::SELL)
        return {};

        if (o->price <= 0 || o->quantity == 0 ||
        o->remaining_qty != o->quantity)
        return {};
                
        if (order_map.contains(o->id))
        return {};

        if(o->side == Side::BUY) {
            bid_levels[o->price].push_back(o);
            bid_levels[o->price].price = o->price;
        }
        else {
            ask_levels[o->price].push_back(o);
            ask_levels[o->price].price = o->price;
        }

        order_map[o->id] = o;

        return match(o);
    }

    void cancel_order(uint64_t order_id) {
        auto it = order_map.find(order_id);
        if(it == order_map.end()) return;

        Order* o = it->second;

        if(o->side == Side::BUY) {
            auto lvl_it = bid_levels.find(o->price);
            if(lvl_it != bid_levels.end()) {
                lvl_it->second.remove(o);
                if(lvl_it->second.empty())
                    bid_levels.erase(lvl_it);
            }
        }
        else {
            auto lvl_it = ask_levels.find(o->price);
            if(lvl_it != ask_levels.end()) {
                lvl_it->second.remove(o);
                if(lvl_it->second.empty())
                    ask_levels.erase(lvl_it);
            }
        }

        order_map.erase(it);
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

    std::map<int64_t, PriceLevel> bid_levels;

    std::map<int64_t, PriceLevel> ask_levels;

    std::unordered_map<uint64_t,Order*> order_map;

    std::vector<Trade> match(Order* incoming) {
        std::vector<Trade> trades;

        while(!bid_levels.empty() && !ask_levels.empty()) {

            auto bid_it = bid_levels.rbegin();
            PriceLevel& best_bid = bid_it->second;

            auto ask_it = ask_levels.begin();
            PriceLevel& best_ask = ask_it->second;

            if(best_bid.price < best_ask.price) break;

            Order* bid_order = best_bid.head;
            Order* ask_order = best_ask.head;

            uint32_t matched_qty = std::min(
                bid_order->remaining_qty,
                ask_order->remaining_qty
            );

            int64_t exec_price = (incoming->side == Side::BUY) ? best_ask.price : best_bid.price;

            trades.push_back(Trade{
                .buy_order_id  = bid_order->id,
                .sell_order_id = ask_order->id,
                .price         = exec_price,
                .quantity      = matched_qty,
                .timestamp     = incoming->timestamp
            });

            bid_order->remaining_qty -= matched_qty;
            ask_order->remaining_qty -= matched_qty;

            best_bid.total_qty -= matched_qty;
            best_ask.total_qty -= matched_qty;

            if (bid_order->is_filled()) {
                best_bid.remove(bid_order);
                order_map.erase(bid_order->id);
                if (best_bid.empty())
                    bid_levels.erase(--bid_levels.end());
            }
            if (ask_order->is_filled()) {
                best_ask.remove(ask_order);
                order_map.erase(ask_order->id);
                if (best_ask.empty())
                    ask_levels.erase(ask_levels.begin());
            }
        }

        return trades;
    }
};