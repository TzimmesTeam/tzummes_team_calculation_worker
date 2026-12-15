#include "cashflow/adapters/arrow/cashflow_arrow.hpp"
#include <arrow/io/api.h>
#include <arrow/ipc/api.h>
#include <iomanip>
#include <iostream>

// Read one original curated Arrow row and the worker's market data.
int main(int argc, char **argv) try {
  if (argc != 2)
    return 2;
  auto input = arrow::io::ReadableFile::Open(argv[1]).ValueOrDie();
  auto reader = arrow::ipc::RecordBatchStreamReader::Open(input).ValueOrDie();
  auto batch = reader->Next().ValueOrDie();
  if (!batch || batch->num_rows() != 1)
    return 2;
  service::DealBatch deals(batch);
  const auto deal = deals.deal(0, 100000);
  Rates rates;
  std::cin >> rates.floating_rate_includes_index;
  std::string kind, code;
  double value;
  int day;
  while (std::cin >> kind >> code >> day >> value) {
    if (kind == "fix")
      rates.add(code, Day{std::chrono::days(day)}, value);
    else if (kind == "model")
      rates.prepayment.monthly_rates[code] = value;
    else if (kind == "account")
      rates.prepayment.mai_account_rates[code] = value;
    else
      return 2;
  }
  rates.prepayment.revision = "replay";
  std::cout << std::setprecision(17);
  std::cout << "opening " << deal.report.time_since_epoch().count() << ' ' << deal.balance << ' '
            << deal.accrued.value_or(0) << ' ' << deal.day_conv << '\n';
  auto results = service::calculate_deals(deals, 0, 1, rates, 1, 100000, {}, 100000);
  auto output = service::cashflow_batch(results, arrow::default_memory_pool());
  const auto &amount = static_cast<const arrow::DoubleArray &>(*output->column(4));
  const auto &closing = static_cast<const arrow::DoubleArray &>(*output->column(5));
  for (int64_t i = 0; i < output->num_rows(); ++i)
    std::cout << "check " << i << ' ' << amount.Value(i) << ' ' << closing.Value(i) << '\n';
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
