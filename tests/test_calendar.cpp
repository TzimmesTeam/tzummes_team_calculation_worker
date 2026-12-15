#include "cashflow/domain/calendar.hpp"
#include "cashflow/application/block_budget.hpp"
#include <gtest/gtest.h>
using namespace std::chrono;
using namespace cashflow::calendar;
TEST(Prepayment, RequiresExplicitPolicyAndRevision) {
  PrepaymentModel model{"synthetic-v1", {{"NONE", 0}, {"TEST", .02}, {"BAD", 1.1}}};
  EXPECT_EQ(model("NONE"), 0);
  EXPECT_EQ(model("TEST"), .02);
  EXPECT_THROW(model("UNKNOWN"), std::invalid_argument);
  EXPECT_THROW(model("BAD"), std::invalid_argument);
  model.revision.clear();
  EXPECT_THROW(model("NONE"), std::invalid_argument);
}
TEST(Calendar, IsdaYearBoundary) {
  Day start = 2023y / December / 31, jan = 2024y / January / 1;
  auto expected = 3650 * (1. / 365 + 1. / 366);
  EXPECT_DOUBLE_EQ(accrue({{start, .1}}, 2, 36500, start, jan + days{1}), expected);
  EXPECT_DOUBLE_EQ(accrue({{start, .1}, {jan, .1}}, 2, 36500, start, jan + days{1}), expected);
  EXPECT_DOUBLE_EQ(accrue({{start, .1}}, 2, 36500, start, jan), 10);
  EXPECT_DOUBLE_EQ(accrue({{start, .1}}, 3, 36500, start, jan + days{1}), 20);
  EXPECT_DOUBLE_EQ(accrue({{start, .1}}, 2, 36500, jan, 2026y / January / 1), 7300);
}
TEST(Calendar, DailyPeriodsAndOrderedSchedules) {
  DealIn d{};
  d.report = 2024y / February / 28;
  d.maturity = d.report + days{3};
  d.balance = 36500;
  d.disc = 3;
  d.day_conv = 3;
  d.rate_type = 1;
  d.rate = .1;
  d.int_rule = {d.report, period_from_code(1000001), 0};
  int count = 0;
  for (auto &f : calculate(d, {}))
    if (f.type == "interest") {
      ++count;
      EXPECT_EQ(f.days, 1);
      EXPECT_EQ(f.amount, 10);
    }
  EXPECT_EQ(count, 3);
  d.rf_dates = {d.maturity, d.report};
  d.rf_rates = {.1, .2};
  EXPECT_THROW(calculate(d, {}), std::invalid_argument);
  EXPECT_THROW(series(d.int_rule, d.report + days{100005}, d.report), std::length_error);
  EXPECT_EQ(series(d.int_rule, d.report + days{100005}, d.report + days{100003}).size(), 4);
  EXPECT_EQ(add_months(2025y / January / 31, 1), Day{2025y / February / 28});
}
TEST(BlockBudget, StopsAtOne) {
  cashflow::BlockBudget b(100, 153600);
  EXPECT_EQ(b.take(20), 8);
  EXPECT_TRUE(b.shrink(8));
  EXPECT_EQ(b.take(20), 4);
  EXPECT_FALSE(b.shrink(1));
  b.observe(4, 100);
  EXPECT_EQ(b.take(20), 2);
}
TEST(Calendar, ScratchLimitPrecedesFlowEmission) {
  Day start = 2024y / January / 1;
  Rule daily{start, period_from_code(1000001), 0};
  std::size_t limit = 4;
  EXPECT_THROW(series(daily, start + days{4}, start, &limit), FlowLimitExceeded);
  EXPECT_EQ(limit, 0);
}
TEST(Calendar, RgmUsesInterestCalendarOrMaturity) {
  DealIn d{};
  d.disc = 2;
  d.rate_type = 1;
  d.day_conv = 3;
  d.balance = 100;
  d.rate = .1;
  d.report = 2026y / January / 1;
  d.maturity = 2026y / March / 1;
  auto flows = calculate(d, {});
  ASSERT_FALSE(flows.empty());
  EXPECT_EQ(flows.back().amount, 100);
  d.int_rule = {d.report, period_from_code(1), 0};
  flows = calculate(d, {});
  ASSERT_EQ(flows.size(), 4);
  EXPECT_EQ(flows[1].amount, 50);
  EXPECT_EQ(flows[3].amount, 50);
}

TEST(Calendar, MissingScheduleStartIsRejected) {
  Rule monthly{};
  monthly.period = period_from_code(1);
  EXPECT_THROW(series(monthly, 2025y / January / 1, 2024y / January / 1), std::invalid_argument);
}

TEST(Calendar, SettlesSameDayPaymentsBeforeRepricing) {
  DealIn deal;
  deal.report = 2024y / January / 1;
  deal.maturity = 2024y / March / 1;
  deal.balance = 1000;
  deal.disc = 2;
  deal.day_conv = 3;
  deal.rate_type = 2;
  deal.base_indicator = "index";
  deal.behavior = "PREPAYMENT_AUTO";
  deal.int_rule = {deal.report, period_from_code(1), 0};
  Rates rates;
  rates.add("index", deal.report, .05);
  rates.add("index", 2024y / February / 1, .08);
  const auto flows = calculate(deal, rates);
  ASSERT_GE(flows.size(), 4U);
  EXPECT_EQ(flows[0].type, "interest");
  EXPECT_DOUBLE_EQ(flows[0].amount, 50. * 31 / 365);
  EXPECT_EQ(flows[1].type, "prepayment");
  EXPECT_NEAR(flows[1].amount, 10, 1e-10);
  EXPECT_EQ(flows[2].type, "principal");
  EXPECT_DOUBLE_EQ(flows[2].amount, 495);
  EXPECT_EQ(flows[3].type, "repricing");
  EXPECT_DOUBLE_EQ(flows[3].amount, .08);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(flows[i].date, Day{2024y / February / 1});
    EXPECT_DOUBLE_EQ(flows[i].balance_after, 495);
  }
}
