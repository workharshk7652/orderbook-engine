#include "historical_book.hpp"
#include <gtest/gtest.h>

class HistoricalReplay : public testing::Test {
protected:
    HistoricalBook book;

    ReplayResult apply(std::string_view row) {
        return book.apply(LobsterParser::parse_row(row).value());
    }
};

TEST_F(HistoricalReplay, CrossedSubmissionsDoNotMatch) {
    ASSERT_EQ(apply("1,1,1,10,101,1"), ReplayResult::APPLIED);
    ASSERT_EQ(apply("2,1,2,7,100,-1"), ReplayResult::APPLIED);
    EXPECT_EQ(book.bids().at(101), 10u);
    EXPECT_EQ(book.asks().at(100), 7u);
    EXPECT_EQ(book.order_count(), 2u);
    ASSERT_EQ(apply("3,4,2,7,100,-1"), ReplayResult::APPLIED);
    EXPECT_TRUE(book.asks().empty());
    EXPECT_EQ(book.bids().at(101), 10u);
}

TEST_F(HistoricalReplay, ReductionsTargetTheRecordedIdAtASharedPrice) {
    apply("1,1,1,10,500,-1");
    apply("2,1,2,20,500,-1");
    ASSERT_EQ(apply("3,2,2,5,500,-1"), ReplayResult::APPLIED);
    EXPECT_EQ(book.asks().at(500), 25u);
    ASSERT_EQ(apply("4,4,2,12,500,-1"), ReplayResult::APPLIED);
    EXPECT_EQ(book.asks().at(500), 13u);
    ASSERT_EQ(apply("5,4,2,3,500,-1"), ReplayResult::APPLIED);
    EXPECT_EQ(apply("6,3,2,3,500,-1"), ReplayResult::MISSING_ORDER);
    ASSERT_EQ(apply("7,3,1,10,500,-1"), ReplayResult::APPLIED);
    EXPECT_TRUE(book.asks().empty());
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(HistoricalReplay, MissingHistoryDoesNotCreateLiquidity) {
    for (auto row : {"1,2,1,1,100,1", "2,3,2,5,100,1", "3,4,3,10,200,-1"})
        EXPECT_EQ(apply(row), ReplayResult::MISSING_ORDER);
    EXPECT_TRUE(book.bids().empty());
    EXPECT_TRUE(book.asks().empty());
    EXPECT_EQ(book.order_count(), 0u);
}

TEST_F(HistoricalReplay, InvalidUpdatesLeaveRestingOrderIntact) {
    apply("1,1,1,10,500,1");
    for (auto row : {"2,1,1,1,501,-1", "3,2,1,10,500,1", "4,2,1,11,500,1",
                     "5,4,1,11,500,1", "6,3,1,10,501,1", "7,4,1,5,500,-1"})
        EXPECT_EQ(apply(row), ReplayResult::INVALID_UPDATE) << row;
    EXPECT_TRUE(book.asks().empty());
    EXPECT_EQ(book.bids().at(500), 10u);
    EXPECT_EQ(apply("8,4,1,10,500,1"), ReplayResult::APPLIED);
    EXPECT_TRUE(book.bids().empty());
}

TEST_F(HistoricalReplay, FullDeletionReportsInconsistentQuantityAndAllowsReuse) {
    apply("1,1,1,20,100,1");
    apply("2,1,2,15,100,1");
    EXPECT_EQ(apply("3,3,1,5,100,1"), ReplayResult::DELETED_WITH_MISMATCH);
    EXPECT_EQ(book.bids().at(100), 15u);
    EXPECT_EQ(apply("4,1,1,10,101,-1"), ReplayResult::APPLIED);
    EXPECT_EQ(book.asks().at(101), 10u);
}

TEST_F(HistoricalReplay, NonDisplayedEventsDoNotChangeDepth) {
    apply("1,1,1,10,500,1");
    EXPECT_EQ(apply("2,5,1,7,500,1"), ReplayResult::NON_DISPLAYED);
    EXPECT_EQ(apply("3,6,0,10,500,-1"), ReplayResult::NON_DISPLAYED);
    EXPECT_EQ(apply("4,7,0,0,-1,-1"), ReplayResult::UNSUPPORTED);
    EXPECT_EQ(book.bids().at(500), 10u);
    EXPECT_TRUE(book.asks().empty());
}

TEST_F(HistoricalReplay, LevelVolumeExceedsIndividualOrderWidth) {
    apply("1,1,1,4294967295,500,1");
    apply("2,1,2,4294967295,500,1");
    EXPECT_EQ(book.bids().at(500), 8589934590ULL);
    EXPECT_EQ(apply("3,4,1,4294967295,500,1"), ReplayResult::APPLIED);
    EXPECT_EQ(book.bids().at(500), 4294967295ULL);
}
