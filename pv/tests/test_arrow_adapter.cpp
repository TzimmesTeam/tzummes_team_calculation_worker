#include "pv/domain/prepared_curve.hpp"

#include "pv/adapters/arrow_adapter.hpp"
#include <algorithm>

#include <arrow/api.h>
#include <gtest/gtest.h>

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <locale>
#include <map>
#include <random>
#include <sstream>
#include <tuple>

namespace {

using Clock = std::chrono::steady_clock;
constexpr int32_t kReportDate = 20000;

struct Flow {
  int64_t deal;
  int64_t sequence;
  int32_t days;
  double amount;
};

struct Point {
  int32_t bucket;
  float tenor;
  std::string scenario;
  double factor_percent;
};

template <class Builder, class T>
std::shared_ptr<arrow::Array> Array(const std::vector<T> &values) {
  Builder builder;
  for (const auto &value : values)
    EXPECT_TRUE(builder.Append(value).ok());
  return builder.Finish().ValueOrDie();
}

std::shared_ptr<arrow::RecordBatch> MakeFlows(const std::vector<Flow> &flows) {
  std::vector<int64_t> ids, sequences;
  std::vector<int32_t> dates, accruals;
  std::vector<std::string> types;
  std::vector<double> amounts, balances;
  for (const auto &flow : flows) {
    ids.push_back(flow.deal);
    sequences.push_back(flow.sequence);
    dates.push_back(kReportDate + flow.days);
    accruals.push_back(30);
    types.push_back("interest");
    amounts.push_back(flow.amount);
    balances.push_back(321.123456);
  }
  return arrow::RecordBatch::Make(
      arrow::schema(
          {arrow::field("deal_id", arrow::int64()), arrow::field("flow_seq", arrow::int64()),
           arrow::field("payment_date", arrow::date32()), arrow::field("flow_type", arrow::utf8()),
           arrow::field("amount", arrow::float64()),
           arrow::field("balance_after", arrow::float64()),
           arrow::field("accrual_days", arrow::int32())}),
      static_cast<int64_t>(flows.size()),
      {Array<arrow::Int64Builder>(ids), Array<arrow::Int64Builder>(sequences),
       Array<arrow::Date32Builder>(dates), Array<arrow::StringBuilder>(types),
       Array<arrow::DoubleBuilder>(amounts), Array<arrow::DoubleBuilder>(balances),
       Array<arrow::Int32Builder>(accruals)});
}

std::shared_ptr<arrow::Table> MakeCurves(const std::vector<Point> &points) {
  std::vector<int32_t> buckets;
  std::vector<float> tenors;
  std::vector<std::string> scenarios;
  std::vector<double> factors;
  for (const auto &point : points) {
    buckets.push_back(point.bucket);
    tenors.push_back(point.tenor);
    scenarios.push_back(point.scenario);
    factors.push_back(point.factor_percent);
  }
  return arrow::Table::Make(
      arrow::schema(
          {arrow::field("bucket_id", arrow::int32()), arrow::field("tenor_years", arrow::float32()),
           arrow::field("scenario_code", arrow::utf8()), arrow::field("df", arrow::float64())}),
      {Array<arrow::Int32Builder>(buckets), Array<arrow::FloatBuilder>(tenors),
       Array<arrow::StringBuilder>(scenarios), Array<arrow::DoubleBuilder>(factors)});
}

std::vector<Point> PortfolioCurves() {
  std::vector<Point> curves;
  for (int s = 0; s < 7; ++s) {
    for (int k = 0; k < 19; ++k) {
      const auto tenor = static_cast<float>(std::pow(k + 1, 1.8) / 8.0);
      curves.push_back({k + 1, tenor, "scenario_" + std::to_string(s),
                        100 * std::exp(-(0.05 + s * 0.00123456789) * tenor)});
    }
  }
  return curves;
}

std::vector<Flow> PortfolioFlows(std::size_t count) {
  std::vector<Flow> flows;
  std::mt19937_64 random(670388);
  for (std::size_t i = 0; i < count; ++i) {
    const auto amount =
        static_cast<double>(static_cast<int64_t>(random() % 1000000000000) - 500000000000) / 1e6;
    flows.push_back({static_cast<int64_t>(i / 79 + 1), static_cast<int64_t>(i % 79),
                     static_cast<int32_t>(i % 79 * 125), amount});
  }
  return flows;
}

using Outputs = std::map<std::tuple<int64_t, int64_t, std::string>, double>;

Outputs LegacyOutput(const std::vector<Point> &points, const std::vector<Flow> &flows) {
  // Reproduce historical decimal I/O and ordering without the service or the SIMD kernel.
  auto fixed = [](double value, int digits) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << std::fixed << std::setprecision(digits) << value;
    return text.str();
  };
  using Knot = std::pair<long double, long double>;
  std::map<std::string, std::map<std::string, Knot>> groups;
  for (const auto &point : points) {
    auto t = fixed(point.tenor, 4);
    auto df = fixed(point.factor_percent / 100., 10);
    auto key = std::to_string(point.bucket);
    key.append(";").append(t).append(";").append(point.scenario).append(";").append(df);
    groups[point.scenario][key] = {std::stold(t), std::stold(df)};
  }
  Outputs expected;
  for (const auto &[name, ordered] : groups) {
    std::vector<Knot> knots;
    for (const auto &item : ordered)
      knots.push_back(item.second);
    std::sort(knots.begin(), knots.end(), [](auto a, auto b) { return a.first < b.first; });
    for (const auto &flow : flows) {
      auto tenor = flow.days / 365.L;
      auto factor = knots.front().second;
      if (tenor > knots.front().first) {
        factor = knots.back().second;
        for (size_t i = 1; i < knots.size(); ++i) {
          auto [end, right] = knots[i];
          if (end <= tenor)
            continue;
          auto [start, left] = knots[i - 1];
          factor = left + (tenor - start) / (end - start) * (right - left);
          break;
        }
      }
      double amount = static_cast<double>(std::stold(fixed(flow.amount, 8)));
      expected[{flow.deal, flow.sequence, name}] =
          std::stod(fixed(static_cast<double>(amount * factor), 8));
    }
  }
  return expected;
}

void CompareWithReference(const std::vector<Point> &points, const std::vector<Flow> &flows) {
  const auto prepared = pv::LoadCurves(*MakeCurves(points)).ValueOrDie();
  const auto batch = MakeFlows(flows);
  const auto scalar =
      pv::Discount(*batch, *prepared, kReportDate, pv::DiscountMode::kScalar).ValueOrDie();
  const auto automatic = pv::Discount(*batch, *prepared, kReportDate).ValueOrDie();
  EXPECT_TRUE(automatic->Equals(*scalar));
  if (pv::HasSimd()) {
    const auto simd =
        pv::Discount(*batch, *prepared, kReportDate, pv::DiscountMode::kSimd).ValueOrDie();
    EXPECT_TRUE(simd->Equals(*scalar));
    const auto simd_pv = std::static_pointer_cast<arrow::DoubleArray>(simd->column(8));
    const auto scalar_pv = std::static_pointer_cast<arrow::DoubleArray>(scalar->column(8));
    for (int64_t i = 0; i < scalar->num_rows(); ++i)
      EXPECT_EQ(std::bit_cast<uint64_t>(simd_pv->Value(i)),
                std::bit_cast<uint64_t>(scalar_pv->Value(i)));
  }

  const auto expected = LegacyOutput(points, flows);
  ASSERT_EQ(scalar->num_rows(), expected.size());
  for (const auto &field : scalar->schema()->fields())
    EXPECT_FALSE(field->nullable());
  const auto deals = std::static_pointer_cast<arrow::Int64Array>(scalar->column(0));
  const auto sequence = std::static_pointer_cast<arrow::Int64Array>(scalar->column(1));
  const auto scenario = std::static_pointer_cast<arrow::StringArray>(scalar->column(7));
  const auto amount = std::static_pointer_cast<arrow::DoubleArray>(scalar->column(4));
  const auto pv = std::static_pointer_cast<arrow::DoubleArray>(scalar->column(8));
  for (int64_t i = 0; i < scalar->num_rows(); ++i) {
    const auto &flow = flows[i % flows.size()];
    EXPECT_EQ(deals->Value(i), flow.deal);
    EXPECT_EQ(sequence->Value(i), flow.sequence);
    EXPECT_EQ(std::bit_cast<uint64_t>(amount->Value(i)), std::bit_cast<uint64_t>(flow.amount));
    const auto value = expected.at({flow.deal, flow.sequence, scenario->GetString(i)});
    EXPECT_EQ(std::bit_cast<uint64_t>(pv->Value(i)), std::bit_cast<uint64_t>(value)) << "row " << i;
  }
}

TEST(ArrowAdapter, MatchesHistoricalAndSimdAcrossFullBatch) {
  CompareWithReference(PortfolioCurves(), PortfolioFlows(3001));
}

TEST(ArrowAdapter, PreservesDuplicateFlowsAndDecimalEdges) {
  const std::vector<Point> curves{{1, 0, "half", 50},
                                  {10, 0, "half", 49},
                                  {1, 0, "half", 50},
                                  {2, 1, "half", 50},
                                  {2, 1, "unit", 100},
                                  {3, 1, "unit", 100.01},
                                  {1, 0.0028f, "base", 100.12345678956},
                                  {2, 25.00001f, "base", 27.12345678956}};
  const std::vector<Flow> flows{{1, 0, 0, -0.0},
                                {1, 1, 0, 0.0},
                                {1, 2, 0, -0.00000001},
                                {1, 3, 0, 0.00000001},
                                {1, 4, 1, 0.000000015},
                                {1, 5, 1, -0.000000015},
                                {1, 6, 365, 45035996.27371234},
                                {1, 7, 365, 0.0244140625},
                                {1, 14, 365, 0.00000491},
                                {1, 8, 9999, -1000000000000000.1},
                                {1, 9, -2, 12.34567890123},
                                {1, 10, 1, 134217728.0},
                                {1, 11, 0, 1e-200},
                                {1, 12, 0, -1e-200},
                                {1, 13, 0, 1e300}};
  CompareWithReference(curves, flows);
}

TEST(ArrowAdapter, RejectsInvalidColumnsAndSupportsSlicedBatches) {
  const auto curves = MakeCurves({{1, 1, "base", 100.0}});
  const auto prepared = pv::LoadCurves(*curves).ValueOrDie();
  const auto flows = MakeFlows({{5, 19, 300, 3}, {5, 20, 365, 4}});
  const auto valid = pv::Discount(*flows->Slice(1, 1), *prepared, kReportDate).ValueOrDie();
  EXPECT_EQ(valid->num_rows(), 1);
  EXPECT_EQ(std::static_pointer_cast<arrow::Int64Array>(valid->column(1))->Value(0), 20);
  const auto missing = pv::Discount(*flows->RemoveColumn(4).ValueOrDie(), *prepared, kReportDate);
  EXPECT_TRUE(missing.status().IsInvalid());
  EXPECT_NE(missing.status().message().find("amount"), std::string::npos);
  const auto wrong = pv::LoadCurves(
      *curves->SetColumn(0, arrow::field("bucket_id", arrow::float32()), curves->column(1))
           .ValueOrDie());
  EXPECT_TRUE(wrong.status().IsTypeError());
  EXPECT_NE(wrong.status().message().find("bucket_id"), std::string::npos);
  const auto nulls = arrow::MakeArrayOfNull(arrow::date32(), flows->num_rows()).ValueOrDie();
  const auto with_nulls = flows->SetColumn(2, flows->schema()->field(2), nulls).ValueOrDie();
  const auto rejected = pv::Discount(*with_nulls, *prepared, kReportDate);
  EXPECT_TRUE(rejected.status().IsInvalid());
  EXPECT_NE(rejected.status().message().find("payment_date"), std::string::npos);
  EXPECT_EQ(pv::Discount(*flows->Slice(0, 0), *prepared, kReportDate).ValueOrDie()->num_rows(), 0);
}

TEST(ArrowAdapter, AccountsForOutputInTheSuppliedArrowPool) {
  arrow::ProxyMemoryPool pool(arrow::default_memory_pool());
  const auto prepared = pv::LoadCurves(*MakeCurves(PortfolioCurves())).ValueOrDie();
  const auto flows = MakeFlows(PortfolioFlows(10));
  {
    const auto output =
        pv::Discount(*flows, *prepared, kReportDate, pv::DiscountMode::kAuto, &pool).ValueOrDie();
    EXPECT_EQ(output->num_rows(), 70);
    EXPECT_GT(pool.bytes_allocated(), 0);
  }
  EXPECT_EQ(pool.bytes_allocated(), 0);
}

double MedianMilliseconds(std::vector<double> samples) {
  std::sort(samples.begin(), samples.end());
  return samples[samples.size() / 2];
}

TEST(ArrowAdapter, DISABLED_MeasureFullBatchAndCurvePreparation) {
  const auto points = PortfolioCurves();
  const auto table = MakeCurves(points);
  const auto batch = MakeFlows(PortfolioFlows(30001));
  std::vector<double> scalar_ms, simd_ms, load_ms;
  for (int sample = 0; sample < 16; ++sample) {
    const auto load_start = Clock::now();
    const auto loaded = pv::LoadCurves(*table).ValueOrDie();
    if (sample)
      load_ms.push_back(
          std::chrono::duration<double, std::milli>(Clock::now() - load_start).count());
    const auto measure = [&](auto mode, auto &timings) {
      const auto start = Clock::now();
      const auto output = pv::Discount(*batch, *loaded, kReportDate, mode).ValueOrDie();
      if (sample)
        timings.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
      EXPECT_EQ(output->num_rows(), 210007);
    };
    if (sample % 2 == 0)
      measure(pv::DiscountMode::kScalar, scalar_ms);
    if (pv::HasSimd())
      measure(pv::DiscountMode::kSimd, simd_ms);
    if (sample % 2 != 0)
      measure(pv::DiscountMode::kScalar, scalar_ms);
  }
  std::cout << "Arrow PV 30001 flows x 7 scenarios (median ms, 15 runs):\n"
            << "  curve load and preparation: " << MedianMilliseconds(load_ms) << '\n'
            << "  prepared scalar batch: " << MedianMilliseconds(scalar_ms) << '\n';
  if (!simd_ms.empty())
    std::cout << "  prepared AVX2 batch: " << MedianMilliseconds(simd_ms) << '\n';
}

TEST(ArrowAdapter, DISABLED_MeasureInterpolation) {
  const auto points = PortfolioCurves();
  std::vector<pv::CurvePoint> scenario;
  scenario.reserve(19);
  for (int i = 0; i < 19; ++i)
    scenario.push_back({points[i].tenor, points[i].factor_percent / 100.0});
  const pv::PreparedCurve prepared_scenario(scenario);
  const auto raw = [&](long double t) {
    if (t <= scenario.front().tenor)
      return scenario.front().factor;
    if (t >= scenario.back().tenor)
      return scenario.back().factor;
    const auto hi =
        std::upper_bound(scenario.begin(), scenario.end(), t,
                         [](long double t, const auto &point) { return t < point.tenor; });
    const auto lo = hi - 1;
    return lo->factor + (t - lo->tenor) / (hi->tenor - lo->tenor) * (hi->factor - lo->factor);
  };
  std::mt19937 random(456);
  std::vector<long double> tenors;
  tenors.reserve(100000);
  for (int i = 0; i < 100000; ++i)
    tenors.push_back(pv::PaymentTenor(static_cast<int64_t>(random() % 10000)));
  std::vector<double> unprepared_ms, prepared_ms;
  for (int sample = 0; sample < 16; ++sample) {
    const auto measure = [&](const auto &interpolate, auto &timings) {
      const auto start = Clock::now();
      long double checksum = 0;
      for (long double tenor : tenors)
        checksum += interpolate(tenor);
      if (sample)
        timings.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
      return checksum;
    };
    const auto before = measure(raw, unprepared_ms);
    const auto after =
        measure([&](long double t) { return prepared_scenario.Factor(t); }, prepared_ms);
    EXPECT_EQ(before, after);
  }
  std::cout << "Curve interpolation 100000 lookups (median ms, 15 runs):\n"
            << "  raw points: " << MedianMilliseconds(unprepared_ms) << '\n'
            << "  prepared coefficients: " << MedianMilliseconds(prepared_ms) << '\n';
}

} // namespace
