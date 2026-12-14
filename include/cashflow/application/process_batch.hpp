#pragma once
#include "cashflow/application/block_budget.hpp"
#include "cashflow/application/task.hpp"
#include <atomic>
#include <functional>
namespace service {
using ReportProgress = std::function<void(int64_t)>;
using ExecuteTask = std::function<bool(Task, const ReportProgress &)>;

// A failed calculation can shrink the block. Appending it is never retried in-place.
struct BatchOperations {
  std::function<int64_t(int64_t)> deal_id;
  std::function<int64_t(int64_t, int64_t)> calculate;
  std::function<void()> append;
};

void process_batch(const BatchOperations &operations, int64_t rows, int64_t bytes,
                   cashflow::BlockBudget &budget, int64_t &completed,
                   const std::atomic<bool> &stopping, const ReportProgress &report);
} // namespace service
