#include "cashflow/application/process_batch.hpp"
namespace service {
void process_batch(const BatchOperations &operations, int64_t rows, int64_t bytes,
                   cashflow::BlockBudget &budget, int64_t &completed,
                   const std::atomic<bool> &stopping, const ReportProgress &report) {
  for (int64_t start = 0; start < rows;) {
    if (stopping.load())
      throw std::runtime_error("worker shutting down");
    const auto take = budget.take(rows - start);
    int64_t emitted;
    try {
      emitted = operations.calculate(start, take);
    } catch (const BlockTooLarge &) {
      if (!budget.shrink(take))
        throw BlockTooLarge("deal " + std::to_string(operations.deal_id(start)) +
                            " exceeds budget " + std::to_string(bytes) + " bytes, flow limit " +
                            std::to_string(budget.flows()));
      continue;
    }
    operations.append();
    start += take;
    completed += take;
    report(completed);
    budget.observe(take, emitted);
  }
}
} // namespace service
