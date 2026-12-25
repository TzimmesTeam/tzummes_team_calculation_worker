#include "pv/adapters/arrow_adapter.hpp"
#include "pv/application/curve_builder.hpp"
#include "pv/application/price_scenario.hpp"
#include "pv/domain/prepared_curve.hpp"
#include "pv/domain/discount_math.hpp"
#include "pv/domain/rounding.hpp"

#include <arrow/api.h>
#include <arrow/array/concatenate.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace pv {
namespace {

const auto &CashflowSchema() {
  static const auto schema = arrow::schema({
      arrow::field("deal_id", arrow::int64(), false),
      arrow::field("flow_seq", arrow::int64(), false),
      arrow::field("payment_date", arrow::date32(), false),
      arrow::field("flow_type", arrow::utf8(), false),
      arrow::field("amount", arrow::float64(), false),
      arrow::field("balance_after", arrow::float64(), false),
      arrow::field("accrual_days", arrow::int32(), false),
  });
  return schema;
}

const auto &PvSchema() {
  static const auto schema = [] {
    auto fields = CashflowSchema()->fields();
    fields.push_back(arrow::field("scenario_code", arrow::utf8(), false));
    fields.push_back(arrow::field("pv_amount", arrow::float64(), false));
    return arrow::schema(std::move(fields));
  }();
  return schema;
}

const auto &CurveSchema() {
  static const auto schema = arrow::schema({
      arrow::field("bucket_id", arrow::int32(), false),
      arrow::field("tenor_years", arrow::float32(), false),
      arrow::field("scenario_code", arrow::utf8(), false),
      arrow::field("df", arrow::float64(), false),
  });
  return schema;
}

template <class Input>
arrow::Result<std::vector<int>> ColumnIndices(const Input &input, const arrow::Schema &required) {
  std::vector<int> indices;
  indices.reserve(required.num_fields());
  for (const auto &field : required.fields()) {
    const int index = input.schema()->GetFieldIndex(field->name());
    if (index < 0)
      return arrow::Status::Invalid("Missing or ambiguous field ", field->name());
    if (!input.schema()->field(index)->type()->Equals(field->type())) {
      return arrow::Status::TypeError("Expected ", field->type()->ToString(), " for ",
                                      field->name());
    }
    if (input.column(index)->null_count() > 0)
      return arrow::Status::Invalid("Null is not allowed in field ", field->name());
    indices.push_back(index);
  }
  return indices;
}

// Discounted rows are grouped by scenario, preserving input order inside each group.
arrow::Result<arrow::ArrayVector> RepeatCashflows(const arrow::RecordBatch &cashflows,
                                                  const std::vector<int> &indices,
                                                  std::size_t scenario_count,
                                                  arrow::MemoryPool *pool) {
  arrow::ArrayVector result;
  result.reserve(indices.size() + 2);
  for (int index : indices) {
    const auto &column = cashflows.column(index);
    if (scenario_count == 1) {
      result.push_back(column);
    } else {
      ARROW_ASSIGN_OR_RAISE(auto repeated,
                            arrow::Concatenate(arrow::ArrayVector(scenario_count, column), pool));
      result.push_back(std::move(repeated));
    }
  }
  return result;
}

} // namespace

bool HasSimd() { return SupportsVectorKernel(); }

arrow::Result<std::shared_ptr<const PreparedCurves>> LoadCurves(const arrow::Table &table) {
  ARROW_RETURN_NOT_OK(table.Validate());
  ARROW_ASSIGN_OR_RAISE(auto indices, ColumnIndices(table, *CurveSchema()));
  CurveBuilder builder;
  arrow::TableBatchReader batches(table);
  for (;;) {
    ARROW_ASSIGN_OR_RAISE(auto batch, batches.Next());
    if (!batch)
      break;
    const auto &bucket = static_cast<const arrow::Int32Array &>(*batch->column(indices[0]));
    const auto &tenor = static_cast<const arrow::FloatArray &>(*batch->column(indices[1]));
    const auto &scenario = static_cast<const arrow::StringArray &>(*batch->column(indices[2]));
    const auto &df = static_cast<const arrow::DoubleArray &>(*batch->column(indices[3]));
    for (int64_t i = 0; i < batch->num_rows(); ++i) {
      if (!std::isfinite(tenor.Value(i)) || !std::isfinite(df.Value(i)))
        return arrow::Status::Invalid("Nonfinite tenor_years or df in curve row");
      builder.add({bucket.Value(i), tenor.Value(i), scenario.GetString(i), df.Value(i)});
    }
  }

  return builder.finish();
}

arrow::Result<std::shared_ptr<arrow::RecordBatch>>
Discount(const arrow::RecordBatch &cashflows, const PreparedCurves &curves,
         std::int32_t report_date_days, DiscountMode mode, arrow::MemoryPool *pool) {
  ARROW_RETURN_NOT_OK(cashflows.Validate());
  ARROW_ASSIGN_OR_RAISE(auto indices, ColumnIndices(cashflows, *CashflowSchema()));
  const auto kernel = SelectKernel(mode);
  if (mode == DiscountMode::kSimd && kernel == ScalarAmounts)
    return arrow::Status::NotImplemented("PV SIMD requires AVX2 and round-to-nearest");
  if (cashflows.num_rows() == 0 || curves.scenarios.empty())
    return arrow::RecordBatch::MakeEmpty(PvSchema(), pool);

  const auto count = cashflows.num_rows();
  if (curves.scenarios.size() > static_cast<uint64_t>(INT64_MAX / count))
    return arrow::Status::CapacityError("Too many cashflow/scenario pairs");
  const int64_t output_count = count * static_cast<int64_t>(curves.scenarios.size());
  const auto &dates = static_cast<const arrow::Date32Array &>(*cashflows.column(indices[2]));
  const auto &amounts = static_cast<const arrow::DoubleArray &>(*cashflows.column(indices[4]));
  const auto &balances = static_cast<const arrow::DoubleArray &>(*cashflows.column(indices[5]));
  std::vector<long double> tenors(count);
  std::vector<double> normalized_amounts(count);
  for (int64_t i = 0; i < count; ++i) {
    if (!std::isfinite(amounts.Value(i)) || !std::isfinite(balances.Value(i)))
      return arrow::Status::Invalid("Nonfinite amount or balance_after in cashflow row");
    tenors[i] = PaymentTenor(static_cast<int64_t>(dates.Value(i)) - report_date_days);
    // The historical cashflow reader parsed to long double, then narrowed.
    normalized_amounts[i] = RoundEight<long double>(amounts.Value(i));
  }

  arrow::StringBuilder scenarios(pool);
  arrow::DoubleBuilder discounted(pool);
  ARROW_RETURN_NOT_OK(scenarios.Reserve(output_count));
  ARROW_RETURN_NOT_OK(discounted.Reserve(output_count));
  for (const auto &scenario : curves.scenarios) {
    arrow::Status status;
    PriceScenario(
        scenario.curve, tenors, normalized_amounts, kernel,
        [&](const double *values, std::size_t length) {
          if (!std::all_of(values, values + length, [](double v) { return std::isfinite(v); }))
            status = arrow::Status::Invalid("Nonfinite pv_amount in scenario ", scenario.code);
          else
            status = discounted.AppendValues(values, static_cast<int64_t>(length));
          return status.ok();
        });
    ARROW_RETURN_NOT_OK(status);
    if (scenario.code.size() > static_cast<uint64_t>(INT32_MAX / count))
      return arrow::Status::CapacityError("Scenario code column exceeds Arrow utf8 capacity");
    ARROW_RETURN_NOT_OK(scenarios.ReserveData(count * scenario.code.size()));
    for (int64_t i = 0; i < count; ++i)
      scenarios.UnsafeAppend(scenario.code);
  }

  ARROW_ASSIGN_OR_RAISE(auto result,
                        RepeatCashflows(cashflows, indices, curves.scenarios.size(), pool));
  ARROW_ASSIGN_OR_RAISE(auto scenario_column, scenarios.Finish());
  ARROW_ASSIGN_OR_RAISE(auto pv_column, discounted.Finish());
  result.push_back(std::move(scenario_column));
  result.push_back(std::move(pv_column));
  return arrow::RecordBatch::Make(PvSchema(), output_count, std::move(result));
}

} // namespace pv
