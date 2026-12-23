#pragma once

#include "historical_book.hpp"

#include <charconv>
#include <string_view>
#include <vector>

struct SnapshotLevel {
    int64_t price;
    uint64_t quantity;
};

struct SnapshotRank {
    SnapshotLevel ask;
    SnapshotLevel bid;
};

// The first row establishes depth. Empty ranks must be trailing LOBSTER padding.
inline bool parse_snapshot(std::string_view row, std::vector<SnapshotRank>& levels) {
    if (row.ends_with('\r')) row.remove_suffix(1);
    const size_t depth = levels.size();
    levels.clear();
    const char* next = row.data();
    if (row.empty()) return false;
    const char* end = next + row.size();
    auto read = [&](auto& value) {
        auto [ptr, error] = std::from_chars(next, end, value);
        if (error != std::errc{}) return false;
        next = ptr;
        return true;
    };
    auto comma = [&] { return next != end && *next++ == ','; };
    constexpr int64_t padding = 9'999'999'999;
    auto valid = [](SnapshotLevel level, int64_t empty_price) {
        if (!level.quantity) return level.price == empty_price;
        return level.price > 0 && level.price != padding;
    };
    while (true) {
        SnapshotRank rank;
        auto& [ask, bid] = rank;
        if (!read(ask.price) || !comma() || !read(ask.quantity) || !comma() ||
            !read(bid.price) || !comma() || !read(bid.quantity)) return false;
        if (!valid(ask, padding) || !valid(bid, -padding)) return false;
        if (!levels.empty()) {
            const auto& previous = levels.back();
            if (ask.quantity && (!previous.ask.quantity || ask.price <= previous.ask.price))
                return false;
            if (bid.quantity && (!previous.bid.quantity || bid.price >= previous.bid.price))
                return false;
        }
        levels.push_back(rank);
        if (next == end) return !depth || depth == levels.size();
        if (!comma()) return false;
    }
}

struct SnapshotComparison {
    uint64_t rows = 0;
    uint64_t exact_rows = 0;
    uint64_t exact = 0;
    uint64_t missing = 0;
    uint64_t below = 0;
    uint64_t above = 0;
    uint64_t rank_mismatches = 0;
    uint64_t unexpected_levels = 0;

    void compare(const HistoricalBook& book, const std::vector<SnapshotRank>& levels) {
        bool matches = true;
        auto ask = book.asks().begin();
        auto bid = book.bids().rbegin();
        auto check = [&](SnapshotLevel expected, const auto& side, auto& current, auto end) {
            // Check rank separately so an absent price does not shift quantity comparisons.
            if (!expected.quantity) {
                if (current != end) {
                    ++unexpected_levels;
                    ++current;
                    matches = false;
                }
                return;
            }
            uint64_t quantity = 0;
            if (current != end && current->first == expected.price) {
                quantity = current->second;
            } else {
                ++rank_mismatches;
                matches = false;
                auto found = side.find(expected.price);
                if (found != side.end()) quantity = found->second;
            }
            if (!quantity) ++missing;
            else if (quantity < expected.quantity) ++below;
            else if (quantity > expected.quantity) ++above;
            else ++exact;
            if (quantity != expected.quantity) matches = false;
            if (current != end) ++current;
        };
        for (const auto& rank : levels) {
            check(rank.ask, book.asks(), ask, book.asks().end());
            check(rank.bid, book.bids(), bid, book.bids().rend());
        }
        ++rows;
        if (matches) ++exact_rows;
    }
};
