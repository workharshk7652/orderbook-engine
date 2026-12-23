#include "lobster_parser.hpp"
#include <gtest/gtest.h>
#include <string>

TEST(LobsterParser, PreservesPriceAndOwnsParsedValues) {
    std::string row = "34200.00424,1,16113575,18,5853301,1\r";
    auto message = LobsterParser::parse_row(row);
    row.clear();
    ASSERT_TRUE(message);
    EXPECT_EQ(message->type, LobsterType::SUBMISSION);
    EXPECT_EQ(message->timestamp, 34'200'004'240'000ULL);
    auto event = message->matching_event();
    ASSERT_TRUE(event);
    EXPECT_EQ(event->type, OrderType::LIMIT);
    EXPECT_EQ(event->id, 16113575u);
    EXPECT_EQ(event->quantity, 18u);
    EXPECT_EQ(event->side, Side::BUY);
    EXPECT_EQ(event->price, 5853301);
    EXPECT_DOUBLE_EQ(event->to_order().price_as_double(), 585.3301);
}

TEST(LobsterParser, ConvertsSecondsExactlyToNanoseconds) {
    for (auto [text, expected] : std::initializer_list<std::pair<std::string, uint64_t>>{
        {"0", 0}, {"1.2", 1'200'000'000}, {"0.000000001", 1},
        {"34713.685155243", 34'713'685'155'243}, {"86399.999999999", 86'399'999'999'999}}) {
        auto msg = LobsterParser::parse_row(text + ",1,1,1,1,1");
        ASSERT_TRUE(msg) << text;
        EXPECT_EQ(msg->timestamp, expected);
    }
}

TEST(LobsterParser, DistinguishesReductionsFromDeletions) {
    auto partial = LobsterParser::parse_row("1,2,5,2,100,-1");
    auto deletion = LobsterParser::parse_row("2,3,5,8,100,-1");
    ASSERT_TRUE(partial && deletion);
    EXPECT_EQ(partial->type, LobsterType::PARTIAL_CANCEL);
    EXPECT_EQ(partial->quantity, 2u);
    EXPECT_FALSE(partial->matching_event());
    EXPECT_EQ(deletion->type, LobsterType::DELETION);
    auto cancel = deletion->matching_event();
    ASSERT_TRUE(cancel);
    EXPECT_EQ(cancel->type, OrderType::CANCEL);
    EXPECT_EQ(cancel->id, 5u);
    EXPECT_EQ(cancel->side, Side::SELL);
}

TEST(LobsterParser, RecordedTradesAreNeverMatchingCommands) {
    auto visible = LobsterParser::parse_row("1,4,5740544,40,5857400,-1");
    auto hidden = LobsterParser::parse_row("2,5,0,100,5857900,-1");
    auto cross = LobsterParser::parse_row("3,6,0,200,5857900,1");
    ASSERT_TRUE(visible && hidden && cross);
    EXPECT_EQ(visible->type, LobsterType::VISIBLE_EXECUTION);
    EXPECT_EQ(visible->side, Side::SELL);
    EXPECT_EQ(hidden->type, LobsterType::HIDDEN_EXECUTION);
    EXPECT_EQ(cross->type, LobsterType::CROSS_TRADE);
    for (auto msg : {visible, hidden, cross}) EXPECT_FALSE(msg->matching_event());
}

TEST(LobsterParser, PreservesHaltIndicators) {
    for (int code : {-1, 0, 1}) {
        auto msg = LobsterParser::parse_row("1,7,0,0," + std::to_string(code) + ",-1");
        ASSERT_TRUE(msg);
        EXPECT_EQ(msg->type, LobsterType::HALT);
        EXPECT_EQ(msg->price, code);
        EXPECT_FALSE(msg->matching_event());
    }
}

TEST(LobsterParser, RejectsMalformedTimestamps) {
    for (std::string time : {"", "-1", "1.", ".2", "1.2.3", "1.1234567890", "1e2",
                             "nan", "inf", "86400", " 5", "0.5x", "4294967296"})
        EXPECT_FALSE(LobsterParser::parse_row(time + ",1,5,10,100,1")) << time;
}

TEST(LobsterParser, RejectsMalformedFieldsAndOverflow) {
    for (auto row : {"", "Time,Type,OrderID,Size,Price,Direction", "1,1,1,1,1", "1,1,1,1,1,",
                     "1,1,1,1,1,1,", "1,1,1,1,1,-1x", "1,1,1,1,1,0", "1,1,1,1,1,2",
                     "1,0,1,1,1,1", "1,8,1,1,1,1", "1,1,,1,1,1", "1,4,0,1,1,1",
                     "1,1,-1,1,1,1", "1,1,1,0,1,1", "1,1,1,1,0,1", "1,1,1,1,-1,1",
                     "1,1,1,1,1.2,1", "1,1,18446744073709551616,1,1,1",
                     "1,1,1,4294967296,1,1", "1,1,1,1,9223372036854775808,1",
                     "1,7,1,0,0,-1", "1,7,0,1,0,-1", "1,7,0,0,2,-1", "1,7,0,0,1,1"})
        EXPECT_FALSE(LobsterParser::parse_row(row)) << row;
}
