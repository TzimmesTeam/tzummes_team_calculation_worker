#include "cashflow/adapters/arrow/cashflow_arrow.hpp"
#include "cashflow/adapters/nats/task_contract.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>

namespace {

template <class Builder, class T> std::shared_ptr<arrow::Array> value(T item) {
  Builder builder;
  if (auto status = builder.Append(item); !status.ok())
    throw std::runtime_error(status.ToString());
  auto array = builder.Finish();
  if (!array.ok())
    throw std::runtime_error(array.status().ToString());
  return std::move(array).ValueUnsafe();
}

std::shared_ptr<arrow::RecordBatch> simple_deal() {
  using namespace std::chrono;
  const auto report = sys_days(year{2026} / 11 / 28).time_since_epoch().count() * 86400;
  const auto maturity = report + 30 * 86400;
  auto schema = arrow::schema({
      arrow::field("deal_id", arrow::int64()),
      arrow::field("report_dttm", arrow::int64()),
      arrow::field("maturity_dttm", arrow::int64()),
      arrow::field("discriminator", arrow::int32()),
      arrow::field("rate_type_cd", arrow::int32()),
      arrow::field("interest_rate", arrow::float64()),
      arrow::field("day_convention_cd", arrow::int32()),
      arrow::field("current_principal_amt", arrow::float64()),
  });
  return arrow::RecordBatch::Make(schema, 1,
                                  {
                                      value<arrow::Int64Builder>(42),
                                      value<arrow::Int64Builder>(report),
                                      value<arrow::Int64Builder>(maturity),
                                      value<arrow::Int32Builder>(3),
                                      value<arrow::Int32Builder>(1),
                                      value<arrow::DoubleBuilder>(0.12),
                                      value<arrow::Int32Builder>(3),
                                      value<arrow::DoubleBuilder>(1000),
                                  });
}

TEST(NativeWorker, MissingOptionalColumnsPreserveCashflowDefaults) {
  service::DealBatch rows(simple_deal());
  auto result = service::calculate_deals(rows, 0, 1, Rates{}, 1, 1000);
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result.front().deal_id, 42);
  ASSERT_FALSE(result.front().flows.empty());
  const auto cashflow = service::cashflow_batch(result, arrow::default_memory_pool());
  EXPECT_EQ(cashflow->num_columns(), 7);
  EXPECT_EQ(cashflow->num_rows(), result.front().flows.size());
}

TEST(NativeWorker, OversizedBlockFailsBeforeArrowOrDatabaseAllocation) {
  service::DealBatch rows(simple_deal());
  EXPECT_THROW(service::calculate_deals(rows, 0, 1, Rates{}, 1, 0), service::BlockTooLarge);
}

TEST(NativeWorker, ParallelDealsShareFlowReservation) {
  auto single = simple_deal();
  auto pair = arrow::ConcatenateRecordBatches({single, single}).ValueOrDie();
  service::DealBatch rows(pair);
  auto result = service::calculate_deals(rows, 0, 1, Rates{}, 1, 1000);
  const auto exact = static_cast<int64_t>(result.front().flows.size()) * 2;
  EXPECT_THROW(service::calculate_deals(rows, 0, 2, Rates{}, 2, exact - 1), service::BlockTooLarge);
  EXPECT_EQ(service::calculate_deals(rows, 0, 2, Rates{}, 2, exact).size(), 2);
}

TEST(NativeWorker, MissingRequiredColumnsFailWithFieldName) {
  auto missing = simple_deal()->RemoveColumn(5);
  ASSERT_TRUE(missing.ok());
  try {
    service::DealBatch row(std::move(missing).ValueUnsafe());
    FAIL() << "required interest_rate was not rejected";
  } catch (const service::InputError &error) {
    EXPECT_NE(std::string_view(error.what()).find("interest_rate"), std::string_view::npos);
  }
}

TEST(NativeWorker, ReadsSharedV2TaskAndRejectsUnpinnedRevision) {
  std::ifstream input(ZIMMES_V2_TASK_FIXTURE);
  ASSERT_TRUE(input);
  nlohmann::json payload;
  input >> payload;
  const auto required_engine = payload.value("engine_version", "");
  auto task = service::parse_task(payload.dump(), required_engine);
  EXPECT_GT(task.deal_count, 0);
  EXPECT_GT(task.row_group_count, 0);
  EXPECT_EQ(nlohmann::json::parse(service::task_event(task.task_id)).at("status"), "success");
  EXPECT_THROW(service::parse_task(payload.dump(), required_engine, true), service::InputError);
  auto legacy = payload;
  legacy.erase("contract_version");
  legacy["deal_ids_link"] = "s3://artifacts/ids.parquet";
  EXPECT_THROW(service::parse_task(legacy.dump(), required_engine), service::InputError);
  EXPECT_EQ(service::parse_task(legacy.dump(), required_engine, true).ids_uri,
            "s3://artifacts/ids.parquet");
  payload.erase("source_etag");
  payload.erase("source_version_id");
  EXPECT_THROW(service::parse_task(payload.dump(), required_engine), service::InputError);
}

} // namespace

TEST(NativeWorker, RejectsDifferentReportDate) {
  service::DealBatch rows(simple_deal());
  EXPECT_THROW(service::calculate_deals(rows, 0, 1, Rates{}, 1, 1000, 0), service::InputError);
}
