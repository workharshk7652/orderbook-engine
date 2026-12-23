#pragma once

#include "order.hpp"

#include <array>
#include <charconv>
#include <optional>
#include <string_view>

enum class LobsterType : uint8_t {
    SUBMISSION = 1,
    PARTIAL_CANCEL,
    DELETION,
    VISIBLE_EXECUTION,
    HIDDEN_EXECUTION,
    CROSS_TRADE,
    HALT
};

struct LobsterMessage {
    uint64_t timestamp;
    LobsterType type;
    uint64_t id;
    uint32_t quantity;
    int64_t price;
    Side side;

    // Recorded fills and reductions cannot be expressed as matching commands.
    std::optional<OrderEvent> matching_event() const {
        if (type != LobsterType::SUBMISSION && type != LobsterType::DELETION)
            return std::nullopt;
        return OrderEvent{id, price, timestamp, quantity, 1, side,
                          type == LobsterType::SUBMISSION ? OrderType::LIMIT : OrderType::CANCEL};
    }
};

class LobsterParser {
    static bool integer(std::string_view field, auto& value) {
        if (field.empty()) return false;
        const char* end = field.data() + field.size();
        auto [ptr, error] = std::from_chars(field.data(), end, value);
        return error == std::errc{} && ptr == end;
    }

    static bool timestamp(std::string_view text, uint64_t& ns) {
        auto dot = text.find('.');
        uint32_t seconds;
        if (!integer(text.substr(0, dot), seconds) || seconds >= 86400) return false;
        ns = seconds * 1'000'000'000ULL;
        if (dot == text.npos) return true;

        auto fraction = text.substr(dot + 1);
        uint32_t digits;
        if (fraction.size() > 9 || !integer(fraction, digits)) return false;
        for (size_t i = fraction.size(); i < 9; ++i) digits *= 10;
        ns += digits;
        return true;
    }

public:
    static std::optional<LobsterMessage> parse_row(std::string_view line) {
        if (line.ends_with('\r')) line.remove_suffix(1);
        std::array<std::string_view, 6> fields;
        for (size_t i = 0; i < 5; ++i) {
            auto comma = line.find(',');
            if (comma == line.npos) return std::nullopt;
            fields[i] = line.substr(0, comma);
            line.remove_prefix(comma + 1);
        }
        fields[5] = line;

        LobsterMessage msg{};
        unsigned type;
        if (!timestamp(fields[0], msg.timestamp) ||
            !integer(fields[1], type) || type < 1 || type > 7 ||
            !integer(fields[2], msg.id) || !integer(fields[3], msg.quantity) ||
            !integer(fields[4], msg.price) || (fields[5] != "1" && fields[5] != "-1"))
            return std::nullopt;

        msg.type = static_cast<LobsterType>(type);
        msg.side = fields[5] == "1" ? Side::BUY : Side::SELL;
        if (msg.type == LobsterType::HALT) {
            // The price field encodes halt, quotation or trading resumption.
            if (msg.id || msg.quantity || msg.price < -1 || msg.price > 1 || msg.side != Side::SELL)
                return std::nullopt;
        } else {
            if (!msg.quantity || msg.price <= 0) return std::nullopt;
            if (!msg.id && msg.type <= LobsterType::VISIBLE_EXECUTION) return std::nullopt;
        }
        return msg;
    }
};
