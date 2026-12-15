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
  const auto flows = calculate(deal, rates, nullptr, SIZE_MAX,
                               PrepaymentModel{"test", {{"PREPAYMENT_AUTO", .01}}});
  ASSERT_GE(flows.size(), 4U);
  EXPECT_EQ(flows[0].type, "interest");
  EXPECT_DOUBLE_EQ(flows[0].amount, 50. * 31 / 365);
  EXPECT_EQ(flows[1].type, "principal");
  EXPECT_DOUBLE_EQ(flows[1].amount, 500);
  EXPECT_EQ(flows[2].type, "prepayment");
  EXPECT_NEAR(flows[2].amount, 5, 1e-10);
  EXPECT_EQ(flows[3].type, "repricing");
  EXPECT_DOUBLE_EQ(flows[3].amount, .08);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(flows[i].date, Day{2024y / February / 1});
    EXPECT_DOUBLE_EQ(flows[i].balance_after, 495);
  }
}

TEST(Projection, AllInRateCountsIndexOnceAndDefaultsToContractualFlows) {
  using namespace std::chrono;
  DealIn d{};
  d.report = 2022y / August / 31;
  d.maturity = 2022y / October / 31;
  d.balance = 1000;
  d.disc = 3;
  d.day_conv = 3;
  d.rate_type = 2;
  d.rate = .10;
  d.base_rate = .08;
  d.base_indicator = "CBKEY1M";
  d.behavior = "PREPAYMENT_AUTO";
  d.int_rule = {d.report, {1}, 0};
  Rates rates;
  rates.floating_rate_includes_index = true;
  rates.add(d.base_indicator, d.report, .08);
  const auto flows = calculate(d, rates);
  ASSERT_FALSE(flows.empty());
  EXPECT_NEAR(flows.front().amount, 100. * 30 / 365, 1e-10);
  for (const auto &flow : flows)
    EXPECT_NE(flow.type, "prepayment");
  rates.add(d.base_indicator, d.maturity, .12);
  EXPECT_THROW(calculate(d, rates), std::runtime_error);
}

TEST(Mai, PaymentDayBelongsToTheNewYear) {
  Day start = 2023y / December / 31;
  EXPECT_DOUBLE_EQ(accrue({{start, .1}}, 2, 36600, start, start + days{1}, true), 10);
  EXPECT_DOUBLE_EQ(accrue({{start, .1}}, 1, 36500, start, start + days{1}, true,
                          2025y / January / 1), 10);
}

namespace {
DealIn mai_loan() {
  DealIn d{};
  d.mai = true;
  d.report = 2022y / August / 31;
  d.deal_date = 2022y / August / 30;
  d.maturity = 2023y / January / 1;
  d.balance = 36500;
  d.disc = 3;
  d.day_conv = 3;
  d.rate_type = 1;
  d.rate = .1;
  return d;
}
} // namespace

TEST(Mai, MissingAccrualUsesOriginationButExplicitZeroUsesReport) {
  auto d = mai_loan();
  d.maturity = 2022y / September / 1;
  EXPECT_DOUBLE_EQ(calculate(d, {}).front().amount, 20);
  d.accrued = 0;
  EXPECT_DOUBLE_EQ(calculate(d, {}).front().amount, 10);
  d.capitalization = true;
  const auto flows = calculate(d, {});
  ASSERT_EQ(flows.size(), 3U);
  EXPECT_EQ(flows[1].type, "principal");
  EXPECT_DOUBLE_EQ(flows[1].amount, -10);
  EXPECT_DOUBLE_EQ(flows[2].amount, 36510);
}

TEST(Mai, MaturityKeepsScheduledPrincipalAndResidualSeparate) {
  auto d = mai_loan();
  d.prin_dates = {d.maturity};
  d.prin_amounts = {d.balance};
  const auto flows = calculate(d, {});
  ASSERT_EQ(flows.size(), 3U);
  EXPECT_EQ(flows[1].type, "principal");
  EXPECT_EQ(flows[2].type, "close");
  EXPECT_EQ(flows[2].amount, 0);
  d.prin_amounts = {1000};
  EXPECT_EQ(calculate(d, {}).back().amount, 35500);
}

TEST(Mai, MonthlyMaturityReplacesSameMonthAndAddsMissingMonth) {
  auto d = mai_loan();
  d.disc = 2;
  d.reg_rule = {d.deal_date, {1}, 7};
  for (Day maturity : {Day{2022y / October / 6}, Day{2022y / October / 30}}) {
    d.maturity = maturity;
    const auto flows = calculate(d, {});
    ASSERT_EQ(flows.size(), 4U);
    EXPECT_EQ(flows.back().date, maturity);
    EXPECT_EQ(flows.back().amount, 18250);
  }
}

TEST(Mai, CurrentCouponAndIndexMultiplierAreDistinct) {
  auto d = mai_loan();
  d.rate_type = 2;
  d.base_indicator = "CBKEY1M";
  d.current_rate = .045;
  d.current_base = .03255;
  d.coeff = .9;
  d.rate = .05;
  d.rep_dates = {2022y / September / 1};
  d.int_dates = d.rep_dates;
  Rates rates;
  rates.floating_rate_includes_index = true;
  rates.add(d.base_indicator, d.report, .08);
  const auto flows = calculate(d, rates);
  ASSERT_GE(flows.size(), 2U);
  EXPECT_NEAR(flows.front().amount, 15.51, 1e-10);
  EXPECT_EQ(flows[1].type, "repricing");
  EXPECT_NEAR(flows[1].amount, .122, 1e-10);
}

TEST(Prepayment, DatedFractionsUseRemainingDebtBetweenCoupons) {
  DealIn d{};
  d.report = 2024y / January / 1;
  d.maturity = 2024y / February / 1;
  d.balance = -1000;
  d.disc = 3;
  d.rate_type = 1;
  d.day_conv = 3;
  d.rate = .365;
  d.prepayment_dates = {2024y / January / 11, 2024y / January / 21};
  d.prepayment_fractions = {.20, .25};
  auto flows = calculate(d, Rates{});
  ASSERT_EQ(flows.size(), 4U);
  EXPECT_EQ(flows[0].type, "prepayment");
  EXPECT_DOUBLE_EQ(flows[0].amount, -200);
  EXPECT_DOUBLE_EQ(flows[1].amount, -200);
  EXPECT_DOUBLE_EQ(flows[1].balance_after, -600);
  EXPECT_NEAR(flows[2].amount, -24.6, 1e-9);
  EXPECT_DOUBLE_EQ(flows[3].amount, -600);
  d.prepayment_fractions[1] = 1.1;
  EXPECT_THROW(calculate(d, Rates{}), std::invalid_argument);
  d.prepayment_fractions[1] = .25;
  d.prepayment_dates[1] = d.prepayment_dates[0];
  EXPECT_THROW(calculate(d, Rates{}), std::invalid_argument);
}

TEST(Prepayment, AccountModelIsOptInAndExplicitScheduleWins) {
  DealIn d{};
  d.report = 2024y / January / 1;
  d.maturity = 2024y / March / 1;
  d.balance = 1000;
  d.disc = 2;
  d.rate_type = 1;
  d.day_conv = 3;
  d.int_rule = {d.report, period_from_code(1), 0};
  d.mai_account = "TEST";
  Rates r;
  r.prepayment = {"v1", {}, {{"TEST", .01}}};
  auto base = calculate(d, r);
  for (auto &f : base)
    EXPECT_NE(f.type, "prepayment");
  d.mai = true;
  auto flows = calculate(d, r);
  ASSERT_GE(flows.size(), 3U);
  EXPECT_EQ(flows[2].type, "prepayment");
  EXPECT_NEAR(flows[2].amount, 5, 1e-10);
  d.prepayment_dates = {2024y / February / 1};
  d.prepayment_fractions = {1};
  flows = calculate(d, r);
  ASSERT_GE(flows.size(), 3U);
  EXPECT_DOUBLE_EQ(flows[2].amount, 500);
  EXPECT_DOUBLE_EQ(flows[2].balance_after, 0);
}
