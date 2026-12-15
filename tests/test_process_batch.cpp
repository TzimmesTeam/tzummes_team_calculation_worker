#include "cashflow/application/process_batch.hpp"
#include <gtest/gtest.h>
#include <vector>
namespace {
using namespace service;
TEST(ProcessBatch, ShrinksAndReportsOnlyWrittenRows) {
  cashflow::BlockBudget budget(8, 153600);
  int64_t completed = 0;
  std::vector<int64_t> attempts, reports;
  int writes = 0;
  BatchOperations ops{[](int64_t row) { return row + 100; },
                      [&](int64_t offset, int64_t take) {
                        EXPECT_EQ(offset, completed);
                        attempts.push_back(take);
                        if (take > 2)
                          throw BlockTooLarge("too many rows");
                        return take;
                      },
                      [&] { ++writes; }};
  process_batch(ops, 4, 153600, budget, completed, false, [&](int64_t count) {
    EXPECT_EQ(writes, int(reports.size() + 1));
    reports.push_back(count);
  });
  EXPECT_EQ(attempts, (std::vector<int64_t>{4, 2, 2}));
  EXPECT_EQ(reports, (std::vector<int64_t>{2, 4}));
}
TEST(ProcessBatch, WriteFailureNeverRetriesPartiallyWrittenBlock) {
  cashflow::BlockBudget budget(8, 153600);
  int64_t completed = 0;
  int writes = 0;
  BatchOperations ops{[](int64_t i) { return i; }, [](int64_t, int64_t n) { return n; },
                      [&] {
                        ++writes;
                        throw BlockTooLarge("write failed");
                      }};
  EXPECT_THROW(process_batch(ops, 8, 153600, budget, completed, false, [](int64_t) { FAIL(); }),
               BlockTooLarge);
  EXPECT_EQ(writes, 1);
  EXPECT_EQ(completed, 0);
}
TEST(ProcessBatch, RejectsOversizedDealById) {
  cashflow::BlockBudget budget(8, 153600);
  int64_t completed = 0;
  BatchOperations ops{[](int64_t) { return 123; },
                      [](int64_t, int64_t) -> int64_t { throw BlockTooLarge("limit"); },
                      [] { FAIL(); }};
  try {
    process_batch(ops, 1, 153600, budget, completed, false, [](int64_t) { FAIL(); });
    FAIL();
  } catch (const BlockTooLarge &e) {
    EXPECT_NE(std::string(e.what()).find("deal 123 exceeds budget 153600"), std::string::npos);
  }
}
} // namespace

TEST(BlockBudget, NativeAdaptsToScheduleAndRespectsManifestLimit) {
  cashflow::BlockBudget budget(2048, 512LL << 20, true);
  EXPECT_EQ(budget.flows(), 100000);
  EXPECT_EQ(budget.take(8192), 512);
  budget.observe(512, 1024);
  budget.observe(1024, 2048);
  EXPECT_EQ(budget.take(8192), 2048);
  EXPECT_TRUE(budget.shrink(2048));
  EXPECT_EQ(budget.take(8192), 1024);
  budget.observe(1024, 65536);
  EXPECT_EQ(budget.take(8192), 256);
}
