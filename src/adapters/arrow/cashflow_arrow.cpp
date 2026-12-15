#include "cashflow/adapters/arrow/cashflow_arrow.hpp"
#include "cashflow/application/task.hpp"

#include <arrow/table_builder.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <limits>
#include <mutex>

namespace service {
namespace {

enum Field : unsigned char {
  DealId,
  Report,
  Maturity,
  DealDate,
  Discriminator,
  RateType,
  InterestRate,
  BaseRate,
  BaseIndicator,
  InterestStart,
  InterestPeriod,
  InterestDay,
  DayConvention,
  RegularStart,
  RegularPeriod,
  RegularDay,
  RepricingStart,
  RepricingPeriod,
  RepricingDay,
  Accrued,
  Balance,
  InterestDates,
  PrincipalDates,
  PrincipalAmounts,
  RepricingDates,
  RepricingRateDates,
  RepricingRates,
  FixedRateDates,
  FixedRates,
  Cap,
  Floor,
  Lag,
  SubsidyType,
  SubsidyRate,
  SubsidyIndicator,
  SubsidyCoeff,
  SubsidyStart,
  SubsidyPeriod,
  SubsidyDay,
  SubsidyRepricingStart,
  SubsidyRepricingPeriod,
  SubsidyRepricingDay,
  SubsidyCap,
  SubsidyFloor,
  SubsidyLag,
  Behavior,
  MaiProfile,
  CurrentRate,
  CurrentBase,
  IndexCoeff,
  Capitalization,
  MaiAccount,
  PrepaymentDates,
  PrepaymentFractions
};

struct FieldSpec {
  const char *name{};
  arrow::Type::type type{};
  arrow::Type::type child = arrow::Type::NA;
};

using enum arrow::Type::type;
constexpr FieldSpec specs[] = {
    {"deal_id", INT64},
    {"report_dttm", INT64},
    {"maturity_dttm", INT64},
    {"deal_dttm", INT64},
    {"discriminator", INT32},
    {"rate_type_cd", INT32},
    {"interest_rate", DOUBLE},
    {"base_indicator_rate", DOUBLE},
    {"base_indicator", STRING},
    {"interest_payment_rule_start_dttm", INT64},
    {"interest_payment_rule_period_cd", INT32},
    {"interest_payment_rule_day_num", INT32},
    {"day_convention_cd", INT32},
    {"regular_payment_rule_start_dttm", INT64},
    {"regular_payment_rule_period_cd", INT32},
    {"regular_payment_rule_day_num", INT32},
    {"repricing_rule_start_dttm", INT64},
    {"repricing_rule_period_cd", INT32},
    {"repricing_rule_day_num", INT32},
    {"accrued_interest", DOUBLE},
    {"current_principal_amt", DOUBLE},
    {"interest_payment", LIST, INT64},
    {"principal_payment_dates", LIST, INT64},
    {"principal_payment_amounts", LIST, DOUBLE},
    {"repricing_dttm_schedule", LIST, INT64},
    {"repricing_dttm_rate_schedule_dates", LIST, INT64},
    {"repricing_dttm_rate_schedule_rates", LIST, DOUBLE},
    {"repricing_dttm_rate_schedule_fixed_dates", LIST, INT64},
    {"repricing_dttm_rate_schedule_fixed_rates", LIST, DOUBLE},
    {"cap_limit_interest_rate", DOUBLE},
    {"floor_limit_interest_rate", DOUBLE},
    {"indicator_lag_cd", INT32},
    {"sub_rate_type_cd", INT32},
    {"sub_interest_rate", DOUBLE},
    {"sub_float_indicator", STRING},
    {"sub_coeff_index", DOUBLE},
    {"sub_payment_rule_start_dttm", INT64},
    {"sub_payment_rule_period_cd", INT32},
    {"sub_payment_rule_day_num", INT32},
    {"sub_repricing_rule_start_dttm", INT64},
    {"sub_repricing_rule_period_cd", INT32},
    {"sub_repricing_rule_day_num", INT32},
    {"sub_cap_limit_interest_rate", DOUBLE},
    {"sub_floor_limit_interest_rate", DOUBLE},
    {"sub_indicator_lag_cd", INT32},
    {"behavior_model_cd", STRING},
    {"mai_profile", INT32},
    {"current_period_interest_rate", DOUBLE},
    {"current_period_base_indicator_rate", DOUBLE},
    {"coeff_index", DOUBLE},
    {"capitalization_flg", INT32},
    {"mai_account_cd", STRING},
    {"prepayment_dates", LIST, INT64},
    {"prepayment_fractions", LIST, DOUBLE},
};
static_assert(std::size(specs) == PrepaymentFractions + 1);

bool required_column(size_t field) {
  switch (field) {
  case DealId:
  case Report:
  case Maturity:
  case Discriminator:
  case RateType:
  case InterestRate:
  case DayConvention:
  case Balance:
    return true;
  default:
    return false;
  }
}

Day day_from_epoch_seconds(int64_t seconds) {
  if (seconds % 86400 != 0)
    throw InputError("expected UTC midnight");
  const int64_t days = seconds / 86400;
  constexpr int64_t earliest = -719162;
  constexpr int64_t latest = 2932896;
  if (days < earliest || days > latest)
    throw InputError("deal date is outside calendar range");
  return Day{std::chrono::days(days)};
}

template <class T> T require(std::optional<T> value, Field field) {
  if (!value)
    throw InputError(std::string("null required value: ") + specs[field].name);
  return *value;
}

template <class Column> auto value(const arrow::Array *array, int64_t row) {
  using T = typename Column::value_type;
  if (!array || array->IsNull(row))
    return std::optional<T>{};
  const auto item = static_cast<const Column *>(array)->Value(row);
  if constexpr (std::is_floating_point_v<T>) {
    if (!std::isfinite(item))
      throw InputError("nonfinite numeric input");
  }
  return std::optional<T>{item};
}

template <class Column, class Convert>
auto read_list(const arrow::Array *array, int64_t row, Convert convert) {
  using Item = std::remove_cvref_t<decltype(convert(typename Column::value_type{}))>;
  std::vector<Item> result;
  if (!array || array->IsNull(row))
    return result;
  const auto *list = static_cast<const arrow::ListArray *>(array);
  const auto *values = static_cast<const Column *>(list->values().get());
  if (list->value_length(row) > 100000)
    throw InputError("deal schedule exceeds 100000 entries");
  result.reserve(list->value_length(row));
  for (int64_t i = list->value_offset(row); i < list->value_offset(row + 1); ++i) {
    auto item = value<Column>(values, i);
    if (!item)
      throw InputError("unexpected null in deal schedule");
    result.push_back(convert(*item));
  }
  return result;
}

void check(const arrow::Status &status) {
  if (status.IsOutOfMemory())
    throw BlockTooLarge(status.ToString());
  if (!status.ok())
    throw InputError(status.ToString());
}

double round_six_decimals(double value) {
  if (!std::isfinite(value))
    throw InputError("nonfinite cashflow result");
  char text[400];
  const auto written = std::to_chars(text, text + sizeof text, value, std::chars_format::fixed, 6);
  double rounded = 0;
  if (written.ec != std::errc{} ||
      std::from_chars(text, written.ptr, rounded, std::chars_format::fixed).ec != std::errc{})
    throw InputError("cashflow value cannot be rounded");
  return rounded;
}

std::shared_ptr<arrow::Schema> cashflow_schema() {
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

} // namespace

const std::vector<std::string> &deal_columns() {
  static const auto names = [] {
    std::vector<std::string> columns;
    for (const auto &spec : specs)
      columns.emplace_back(spec.name);
    return columns;
  }();
  return names;
}

DealBatch::DealBatch(std::shared_ptr<arrow::RecordBatch> batch) : batch_(std::move(batch)) {
  columns_.reserve(std::size(specs));
  for (size_t field = 0; field < std::size(specs); ++field) {
    const auto &spec = specs[field];
    const auto indices = batch_->schema()->GetAllFieldIndices(spec.name);
    if (indices.empty()) {
      if (required_column(field))
        throw InputError(std::string("missing required Arrow column: ") + spec.name);
      columns_.push_back(nullptr);
      continue;
    }
    if (indices.size() != 1)
      throw InputError(std::string("duplicate Arrow column: ") + spec.name);
    const auto &array = batch_->column(indices.front());
    if (array->type_id() != spec.type ||
        (spec.type == LIST &&
         static_cast<const arrow::ListType &>(*array->type()).value_type()->id() != spec.child))
      throw InputError(std::string("incompatible Arrow type: ") + spec.name);
    columns_.push_back(array.get());
  }
}

int64_t DealBatch::id(int64_t row) const {
  return require(value<arrow::Int64Array>(columns_[DealId], row), DealId);
}
namespace {
void check_schedules(const std::vector<const arrow::Array *> &columns, int64_t row,
                     size_t dateLimit) {
  for (auto field : {PrepaymentDates, InterestDates, PrincipalDates, RepricingDates,
                     RepricingRateDates, FixedRateDates}) {
    if (!columns[field] || columns[field]->IsNull(row))
      continue;
    const auto n = static_cast<size_t>(
        static_cast<const arrow::ListArray *>(columns[field])->value_length(row));
    if (n > dateLimit)
      throw FlowLimitExceeded("input dates exceed scratch budget");
    dateLimit -= n;
  }

  auto length = [&](Field field) -> int64_t {
    const auto *list = static_cast<const arrow::ListArray *>(columns[field]);
    return list && !list->IsNull(row) ? list->value_length(row) : 0;
  };
  if (length(PrepaymentDates) != length(PrepaymentFractions))
    throw InputError("prepayment dates and fractions must match");
}
} // namespace
DealIn DealBatch::deal(int64_t row, std::size_t dateLimit) const {
  check_schedules(columns_, row, dateLimit);
  auto number = [this, row](Field field) { return value<arrow::Int32Array>(columns_[field], row); };
  auto real = [this, row](Field field) { return value<arrow::DoubleArray>(columns_[field], row); };
  auto date = [this, row](Field field) -> std::optional<Day> {
    auto raw = value<arrow::Int64Array>(columns_[field], row);
    return raw ? std::optional<Day>{day_from_epoch_seconds(*raw)} : std::nullopt;
  };
  auto text = [this, row](Field field) {
    const auto *column = static_cast<const arrow::StringArray *>(columns_[field]);
    return !column || column->IsNull(row) ? std::string{} : column->GetString(row);
  };
  auto period = [&number](Field field) {
    auto raw = number(field);
    return raw ? period_from_code(*raw) : Period{};
  };
  auto rule = [&](Field start, Field length, Field day) {
    return Rule{date(start), period(length), number(day).value_or(0)};
  };
  auto dates = [this, row](Field field) {
    return read_list<arrow::Int64Array>(columns_[field], row, day_from_epoch_seconds);
  };

  DealIn d;
  d.id = id(row);
  d.report = require(date(Report), Report);
  d.maturity = require(date(Maturity), Maturity);
  d.deal_date = date(DealDate);
  d.disc = require(number(Discriminator), Discriminator);
  d.rate_type = require(number(RateType), RateType);
  d.rate = require(real(InterestRate), InterestRate);
  d.base_rate = real(BaseRate);
  d.base_indicator = text(BaseIndicator);
  d.int_rule = rule(InterestStart, InterestPeriod, InterestDay);
  d.day_conv = require(number(DayConvention), DayConvention);
  d.reg_rule = rule(RegularStart, RegularPeriod, RegularDay);
  d.rep_rule = rule(RepricingStart, RepricingPeriod, RepricingDay);
  d.accrued = real(Accrued);
  d.balance = require(real(Balance), Balance);
  d.int_dates = dates(InterestDates);
  d.prin_dates = dates(PrincipalDates);
  d.prin_amounts = read_list<arrow::DoubleArray>(columns_[PrincipalAmounts], row,
                                                 [](double v) { return std::optional<double>{v}; });
  d.prepayment_dates = dates(PrepaymentDates);
  d.prepayment_fractions =
      read_list<arrow::DoubleArray>(columns_[PrepaymentFractions], row, std::identity{});
  d.rep_dates = dates(RepricingDates);
  d.rs_dates = dates(RepricingRateDates);
  d.rs_rates = read_list<arrow::DoubleArray>(columns_[RepricingRates], row, std::identity{});
  d.rf_dates = dates(FixedRateDates);
  d.rf_rates = read_list<arrow::DoubleArray>(columns_[FixedRates], row, std::identity{});
  if (d.rf_dates.size() != d.rf_rates.size() || d.rs_dates.size() != d.rs_rates.size())
    throw InputError("repricing dates and rates must match");
  d.cap = real(Cap);
  d.floor = real(Floor);
  d.lag = period(Lag);
  d.behavior = text(Behavior);
  d.mai = number(MaiProfile).value_or(0) == 1;
  if (d.mai) {
    d.current_rate = real(CurrentRate);
    d.current_base = real(CurrentBase);
    d.mai_account = text(MaiAccount);
    d.coeff = real(IndexCoeff);
    d.capitalization = number(Capitalization).value_or(0) == 1;
  }
  if (auto type = number(SubsidyType)) {
    d.sub.present = true;
    d.sub.rate_type = *type;
    d.sub.rate = require(real(SubsidyRate), SubsidyRate);
    d.sub.indicator = text(SubsidyIndicator);
    d.sub.coeff = real(SubsidyCoeff).value_or(1.0);
    d.sub.pay = rule(SubsidyStart, SubsidyPeriod, SubsidyDay);
    d.sub.rep = rule(SubsidyRepricingStart, SubsidyRepricingPeriod, SubsidyRepricingDay);
    d.sub.cap = real(SubsidyCap);
    d.sub.floor = real(SubsidyFloor);
    d.sub.lag = period(SubsidyLag);
  }
  return d;
}

namespace {
DealFlows calculate_one(const DealIn &deal, const Rates &rates, std::atomic<int64_t> &remaining,
                        std::size_t dateLimit, std::optional<int32_t> report_days) {
  if (report_days && deal.report.time_since_epoch().count() != *report_days)
    throw InputError("report_dttm mismatch for deal " + std::to_string(deal.id));
  auto flows = rates.prepayment.monthly_rates.empty() || deal.behavior.empty()
                   ? calculate(deal, rates, &remaining, dateLimit)
                   : calculate(deal, rates, &remaining, dateLimit, std::cref(rates.prepayment));
  if (flows.empty())
    throw InputError("no flows produced for deal " + std::to_string(deal.id));
  return {deal.id, std::move(flows)};
}
} // namespace

std::vector<DealFlows> calculate_deals(const DealBatch &batch, int64_t from, int64_t count,
                                       const Rates &rates, int threads, int64_t max_flows,
                                       std::optional<int32_t> report_days,
                                       std::size_t scheduleLimit) {
  if (from < 0 || count <= 0 || from > batch.size() || count > batch.size() - from ||
      threads <= 0 || max_flows < 0)
    throw InputError("invalid calculation slice");
  // Reserve scratch per live producer. Retrying a smaller block increases its share.
  const auto dateLimit = scheduleLimit / std::min<int64_t>(threads, count);
  std::vector<DealFlows> result(count);
  std::atomic<int64_t> remaining{max_flows};
  std::atomic<bool> failed{false};
  std::exception_ptr failure;
  std::mutex error_mutex;
#pragma omp parallel for schedule(dynamic, 1) num_threads(threads)
  for (int64_t i = 0; i < count; ++i) {
    if (failed.load(std::memory_order_relaxed))
      continue;
    try {
      result[i] =
          calculate_one(batch.deal(from + i, dateLimit), rates, remaining, dateLimit, report_days);
    } catch (const FlowLimitExceeded &error) {
      std::lock_guard lock(error_mutex);
      if (!failed.exchange(true, std::memory_order_relaxed))
        failure = std::make_exception_ptr(BlockTooLarge(error.what()));
    } catch (const std::exception &error) {
      std::lock_guard lock(error_mutex);
      if (!failed.exchange(true, std::memory_order_relaxed))
        failure = std::make_exception_ptr(InputError(error.what()));
    }
  }
  if (failure)
    std::rethrow_exception(failure);
  return result;
}

std::shared_ptr<arrow::RecordBatch> cashflow_batch(const std::vector<DealFlows> &results,
                                                   arrow::MemoryPool *pool, bool payments_only) {
  auto builder_result = arrow::RecordBatchBuilder::Make(cashflow_schema(), pool);
  check(builder_result.status());
  auto builder = std::move(builder_result).ValueUnsafe();
  auto *ids = builder->GetFieldAs<arrow::Int64Builder>(0);
  auto *sequence = builder->GetFieldAs<arrow::Int64Builder>(1);
  auto *dates = builder->GetFieldAs<arrow::Date32Builder>(2);
  auto *types = builder->GetFieldAs<arrow::StringBuilder>(3);
  auto *amounts = builder->GetFieldAs<arrow::DoubleBuilder>(4);
  auto *balances = builder->GetFieldAs<arrow::DoubleBuilder>(5);
  auto *days = builder->GetFieldAs<arrow::Int32Builder>(6);

  int64_t rows = 0;
  for (const auto &result : results) {
    int64_t index = 0;
    for (const auto &flow : result.flows) {
      if (payments_only && (flow.type == "repricing" || flow.type == "subsidy_repricing" ||
                            flow.type == "time_bucket_end")) {
        ++index;
        continue;
      }
      if (flow.days < INT32_MIN || flow.days > INT32_MAX)
        throw InputError("accrual_days out of int32 range");
      check(ids->Append(result.deal_id));
      check(sequence->Append(index++));
      check(dates->Append(static_cast<int32_t>(flow.date.time_since_epoch().count())));
      check(types->Append(flow.type));
      check(amounts->Append(round_six_decimals(flow.amount)));
      check(balances->Append(round_six_decimals(flow.balance_after)));
      check(days->Append(static_cast<int32_t>(flow.days)));
      ++rows;
    }
  }
  auto batch = builder->Flush();
  check(batch.status());
  auto output = std::move(batch).ValueUnsafe();
  if (output->num_rows() != rows)
    throw InputError("cashflow Arrow batch has an invalid row count");
  return output;
}

} // namespace service
