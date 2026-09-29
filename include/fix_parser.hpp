
#pragma once

#include "order.hpp"
#include <string_view>
#include <charconv>
#include <cstring>
#include <optional>

class LobsterParser {

public:
    static bool parse_row(std::string_view line, Order* out) {

        if(line.empty() || line[0] == 'T') return false;

        double      timestamp_sec   = 0;
        int         event_type      = 0;
        uint64_t    order_id        = 0;
        uint32_t    size            = 0;
        int64_t     price           = 0;
        int         direction       = 0;

        const char* p = line.data();
        const char* end = line.data() + line.size();

        // ---- col 0: timestamp (double) ----
        const char* comma0 = find_char(p, end, ',');
        if(!comma0) return false;
        timestamp_sec = fast_double(p, comma0);
        p = comma0 + 1;

        // ---- col 1: event type ----
        auto [p1, ec1] = std::from_chars(p, end, event_type);
        if(ec1 != std::errc{}) return false;
        p = skip_comma(p1, end);
        if(!p) return false;

        if(event_type != 1 && event_type != 2 && event_type != 3)
        return false;

        // ---- col 2: order id ----
        auto [p2, ec2] = std::from_chars(p,end, order_id);
        if(ec2 != std::errc{}) return false;
        p = skip_comma(p2,end);
        if(!p) return false;

        // ---- col 3: size ----
        auto [p3, ec3] = std::from_chars(p, end, size);
        if (ec3 != std::errc{}) return false;
        p = skip_comma(p3, end);
        if (!p) return false;

        // ---- col 4: price ----
        auto [p4, ec4] = std::from_chars(p, end, price);
        if (ec4 != std::errc{}) return false;
        p = skip_comma(p4, end);
        if (!p) return false;

        // ---- col 5: direction ----
        auto [p5, ec5] = std::from_chars(p, end, direction);
        if (ec5 != std::errc{}) return false;

        // Fill Order Struct
        out->id = order_id;
        out->quantity = size;
        out->remaining_qty = size;
        out->price = price;
        out->symbol_id = 1;
        out->timestamp = static_cast<uint64_t>(timestamp_sec * 1e9);

        if(event_type == 1) {
            out->type = OrderType::LIMIT;
            out->side = (direction == 1) ? Side::BUY : Side::SELL;
        } else {
            out->type = OrderType::CANCEL;
            out->side = (direction == 1) ? Side::BUY : Side::SELL;
        }

        return true;
    }

private:
    static const char* find_char(const char* p,
                                  const char* end,
                                  char c) {
        while (p < end && *p != c) ++p;
        return (p < end) ? p : nullptr;
    }

    static const char* skip_comma(const char* p,
                                   const char* end) {
        if (p < end && *p == ',') return p + 1;
        // handle \r\n line endings from Windows CSV
        return nullptr;
    }

    static double fast_double(const char* p, const char* end) {
        // copy to small null-terminated buffer for strtod
        char buf[32] = {};
        size_t len = std::min(static_cast<size_t>(end - p),
                              sizeof(buf) - 1);
        memcpy(buf, p, len);
        return strtod(buf, nullptr);
    }
};