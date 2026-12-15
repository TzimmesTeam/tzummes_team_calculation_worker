#pragma once

#include "cashflow/domain/calc.hpp"
#include <arrow/api.h>
#include <vector>

namespace service {

const std::vector<std::string> &deal_columns();

class DealBatch {
public:
  explicit DealBatch(std::shared_ptr<arrow::RecordBatch> batch);
  int64_t id(int64_t row) const;
  DealIn deal(int64_t row, std::size_t dateLimit = SIZE_MAX) const;
  int64_t size() const { return batch_->num_rows(); }

private:
  std::shared_ptr<arrow::RecordBatch> batch_;
  std::vector<const arrow::Array *> columns_;
};

struct DealFlows {
  int64_t deal_id = 0;
  std::vector<Flow> flows;
};

std::vector<DealFlows> calculate_deals(const DealBatch &batch, int64_t from, int64_t count,
                                       const Rates &rates, int threads, int64_t max_flows,
                                       std::optional<int32_t> report_days = {},
                                       std::size_t scheduleLimit = SIZE_MAX);
std::shared_ptr<arrow::RecordBatch> cashflow_batch(const std::vector<DealFlows> &results,
                                                   arrow::MemoryPool *pool,
                                                   bool payments_only = false);

} // namespace service
