#include "order_book.hpp"
#include "reference_matcher.hpp"

#include <gtest/gtest.h>
#include <cstdio>
#include <random>
#include <sstream>

constexpr size_t capacity = 16;

struct DifferentialBookCheck {
    static void compare(const PooledOrderBook<capacity>& book, const ReferenceMatcher& model) {
        ASSERT_TRUE(book.check_invariants());
        ASSERT_EQ(book.order_map.size(), model.orders().size());
        for (Side side : {Side::BUY, Side::SELL}) {
            const auto& actual = side == Side::BUY ? book.bid_levels : book.ask_levels;
            const auto totals = model.levels(side);
            ASSERT_EQ(actual.size(), totals.size());
            for (auto [price, quantity] : totals) {
                auto level = actual.find(price);
                ASSERT_NE(level, actual.end()) << "missing price " << price;
                ASSERT_EQ(level->second.total_qty, quantity) << "price " << price;
                const Order* current = level->second.head;
                for (const auto& expected : model.orders()) {
                    const auto& terms = expected.terms;
                    if (terms.side != side || terms.price != price) continue;
                    ASSERT_NE(current, nullptr);
                    ASSERT_EQ(current->id, terms.id) << "FIFO at price " << price;
                    ASSERT_EQ(current->price, terms.price);
                    ASSERT_EQ(current->side, terms.side);
                    ASSERT_EQ(current->type, terms.type);
                    ASSERT_EQ(current->symbol_id, terms.symbol_id);
                    ASSERT_EQ(current->timestamp, terms.timestamp);
                    ASSERT_EQ(current->quantity, terms.quantity);
                    ASSERT_EQ(current->remaining_qty, expected.remaining);
                    current = current->next;
                }
                ASSERT_EQ(current, nullptr);
            }
        }
    }
};

namespace {

enum class Action { SUBMIT, REDUCE, MODIFY };

struct Operation {
    Action action;
    OrderEvent event;
};

Operation generate(std::mt19937& rng, const ReferenceMatcher& model, uint64_t step) {
    const auto& orders = model.orders();
    const auto choice = rng() % 100;
    auto side = rng() % 2 ? Side::BUY : Side::SELL;
    int64_t price = 100 + (side == Side::BUY ? -1 : 1) * static_cast<int64_t>(rng() % 5);
    if (rng() % 5 == 0) price = 95 + rng() % 11;
    OrderEvent event{step, price, step / 3, static_cast<uint32_t>(1 + rng() % 30),
                     1, side, OrderType::LIMIT};
    Action action = Action::SUBMIT;
    if (choice >= 85) action = Action::MODIFY;
    else if (choice >= 75) action = Action::REDUCE;
    else if (choice >= 65) event.type = OrderType::CANCEL;
    else if (choice >= 55) event.type = OrderType::MARKET;

    // Prefer new IDs for submissions and live IDs for reductions and amendments.
    const bool new_order = action == Action::SUBMIT && event.type != OrderType::CANCEL;
    if (!orders.empty() && rng() % 10 < (new_order ? 1u : 9u)) {
        const auto& target = orders[rng() % orders.size()];
        event.id = target.terms.id;
        if (action == Action::MODIFY && rng() % 2) event.price = target.terms.price;
        if (action == Action::REDUCE && rng() % 4)
            event.quantity = 1 + rng() % target.remaining;
    }

    switch (rng() % 50) {
        case 0: event.quantity = 0; break;
        case 1: event.price = -1; break;
        case 2: event.symbol_id = 2; break;
        case 3: event.side = static_cast<Side>(9); break;
        case 4: event.type = static_cast<OrderType>(9); break;
    }
    return {action, event};
}

void compare_trades(const std::vector<Trade>& actual, const std::vector<Trade>& expected) {
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
        ASSERT_EQ(actual[i].buy_order_id, expected[i].buy_order_id) << "trade " << i;
        ASSERT_EQ(actual[i].sell_order_id, expected[i].sell_order_id) << "trade " << i;
        ASSERT_EQ(actual[i].price, expected[i].price) << "trade " << i;
        ASSERT_EQ(actual[i].quantity, expected[i].quantity) << "trade " << i;
        ASSERT_EQ(actual[i].timestamp, expected[i].timestamp) << "trade " << i;
    }
}

void apply(const Operation& op, PooledOrderBook<capacity>& book, ReferenceMatcher& model,
           std::vector<Trade>& trades) {
    const auto& e = op.event;
    switch (op.action) {
        case Action::SUBMIT: {
            auto expected = model.process_event(e);
            auto actual = book.process_event(e, trades);
            ASSERT_EQ(actual.status, expected.outcome.status);
            ASSERT_EQ(actual.reason, expected.outcome.reason);
            ASSERT_EQ(actual.remaining_qty, expected.outcome.remaining_qty);
            compare_trades(trades, expected.trades);
            break;
        }
        case Action::REDUCE:
            ASSERT_EQ(book.cancel_order(e.id, e.quantity), model.cancel_order(e.id, e.quantity));
            break;
        case Action::MODIFY: {
            auto expected = model.modify_order(e.id, e.price, e.quantity, e.timestamp);
            auto actual = book.modify_order(e.id, e.price, e.quantity, e.timestamp);
            ASSERT_EQ(actual.has_value(), expected.has_value());
            if (actual) compare_trades(*actual, *expected);
            break;
        }
    }
}

std::string describe(const Operation& op) {
    const auto& e = op.event;
    std::ostringstream line;
    line << static_cast<int>(op.action) << ' ' << e.id << ' ' << e.price << ' ' << e.timestamp
         << ' ' << e.quantity << ' ' << e.symbol_id << ' ' << static_cast<int>(e.side)
         << ' ' << static_cast<int>(e.type);
    return line.str();
}

std::string failure_trace(uint32_t seed, const std::vector<Operation>& history) {
    std::string trace = "action id price timestamp quantity symbol side type\n";
    for (const auto& op : history) trace += describe(op) + '\n';

    const auto path = testing::TempDir() + "orderbook-seed-" + std::to_string(seed) +
                      "-step-" + std::to_string(history.size()) + ".txt";
    // Never overwrite an earlier reproducer. Fall back to the full test log.
    if (auto file = std::fopen(path.c_str(), "wx")) {
        const auto written = std::fwrite(trace.data(), 1, trace.size(), file);
        if (std::fclose(file) == 0 && written == trace.size()) return "Trace: " + path;
    }
    return trace;
}

class Differential : public testing::TestWithParam<uint32_t> {};

TEST_P(Differential, MatchesEveryStep) {
    std::mt19937 rng(GetParam());
    SlabAllocator<Order, capacity> pool;
    PooledOrderBook<capacity> book(pool);
    ReferenceMatcher model(capacity);
    std::vector<Trade> trades;
    std::vector<Operation> history;

    for (uint64_t step = 1; step <= 10000; ++step) {
        history.push_back(generate(rng, model, step));
        apply(history.back(), book, model, trades);
        if (!HasFailure()) DifferentialBookCheck::compare(book, model);
        EXPECT_EQ(pool.allocated(), model.orders().size());
        if (HasFailure()) {
            FAIL() << "seed=" << GetParam() << " step=" << step << " last=" << describe(history.back())
                   << "\n" << failure_trace(GetParam(), history);
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Seeds, Differential,
    testing::Values(1u, 17u, 42u, 101u, 2025u, 65537u, 123456789u, 0xdeadbeefu),
    [](const testing::TestParamInfo<uint32_t>& info) { return "Seed" + std::to_string(info.param); });

}  // namespace
