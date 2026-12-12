#include "cashflow/application/process_batch.hpp"
#include "cashflow/adapters/arrow/pipeline.hpp"
#include "cashflow/adapters/arrow/cashflow_arrow.hpp"

#include "pv/adapters/arrow_adapter.hpp"

#include <algorithm>
#include <chrono>
#include <syncstream>
#include <iostream>
#include <unordered_set>

namespace service {

Pipeline::Pipeline(SnapshotSource &source, const Rates &rates, PipelineConfig config)
    : source_(source), rates_(rates), config_(std::move(config)) {}

std::shared_ptr<const pv::PreparedCurves> Pipeline::curves(const ObjectRevision &object,
                                                           arrow::MemoryPool *pool) {
  const auto key = object.uri + "\n" + object.version + "\n" + object.etag;
  {
    std::lock_guard lock(curves_mutex_);
    auto found =
        std::ranges::find(curves_cache_, key, [](const auto &entry) { return entry.first; });
    if (found != curves_cache_.end()) {
      curves_cache_.splice(curves_cache_.begin(), curves_cache_, found);
      return found->second;
    }
  }
  auto loaded = pv::LoadCurves(*source_.read_curves(object, pool));
  if (!loaded.ok())
    throw InputError(loaded.status().ToString());
  auto prepared = std::move(loaded).ValueUnsafe();
  {
    std::lock_guard lock(curves_mutex_);
    auto found =
        std::ranges::find(curves_cache_, key, [](const auto &entry) { return entry.first; });
    if (found != curves_cache_.end())
      return found->second;
    curves_cache_.emplace_front(key, prepared);
    if (curves_cache_.size() > 32)
      curves_cache_.pop_back();
  }
  return prepared;
}

bool Pipeline::run(Task task, const std::atomic<bool> &stopping, int threads,
                   const std::function<void(int64_t)> &progress) {
  arrow::ProxyMemoryPool usage(arrow::default_memory_pool());
  arrow::CappedMemoryPool memory(&usage, config_.bytes_per_task * 3 / 4);
  std::unordered_set<int64_t> selected;
  if (!task.ids_uri.empty()) {
    Task ids{};
    ids.ids_uri = task.ids_uri;
    ids.source.uri = task.ids_uri;
    source_.pin(ids.source);
    auto reader = source_.read(ids, {"deal_id"}, config_.batch_rows, 0, &memory);
    while (auto rows = reader()) {
      auto values = std::dynamic_pointer_cast<arrow::Int64Array>(rows->GetColumnByName("deal_id"));
      if (!values || values->null_count())
        throw InputError("invalid legacy deal IDs");
      for (int64_t i = 0; i < values->length(); ++i) {
        if (selected.size() >= static_cast<size_t>(config_.bytes_per_task / 1024) ||
            !selected.insert(values->Value(i)).second)
          throw InputError("oversized or duplicate legacy deal IDs");
      }
    }
    if (selected.empty())
      throw InputError("empty legacy batch");
    task.deal_count = selected.size();
    source_.pin(task.source);
    source_.pin(task.curves);
    if (task.curves.size > 2 * 1024 * 1024)
      throw InputError("oversized legacy curves");
  }
  auto store = config_.writer();
  if (!store->begin(task))
    return false;
  auto prepared = curves(task.curves, &memory);

  auto reader =
      source_.read(task, deal_columns(), config_.batch_rows, config_.bytes_per_task / 8, &memory);

  // The flow budget also reserves room for vectors and the seven PV scenarios.
  cashflow::BlockBudget budget(config_.batch_rows, config_.bytes_per_task);
  using Clock = std::chrono::steady_clock;
  Clock::duration calculation{}, packing{}, discount{}, copy{};
  int64_t deal_count = 0;
  while (auto rows = reader()) {
    if (!task.ids_uri.empty()) {
      auto ids = std::dynamic_pointer_cast<arrow::Int64Array>(rows->GetColumnByName("deal_id"));
      if (!ids || ids->null_count())
        throw InputError("invalid source deal IDs");
      int64_t first = -1, count = 0;
      // The legacy planner writes consecutive source rows into each ID file.
      for (int64_t i = 0; i < ids->length(); ++i) {
        if (!selected.erase(ids->Value(i)))
          continue;
        if (first < 0)
          first = i;
        if (i != first + count)
          throw InputError("non-contiguous legacy batch");
        ++count;
      }
      if (!count)
        continue;
      rows = rows->Slice(first, count);
    }
    if (rows->num_rows() > task.deal_count - deal_count)
      throw InputError("decoded more deals than declared");
    DealBatch input(std::move(rows));
    std::shared_ptr<arrow::RecordBatch> cashflow, pv_rows;
    BatchOperations operations{
        [&](int64_t row) { return input.id(row); },
        [&](int64_t start, int64_t take) {
          pv_rows.reset();
          cashflow.reset();
          auto stage = Clock::now();
          auto results = calculate_deals(input, start, take, rates_, threads, budget.flows(),
                                         task.report_days, config_.bytes_per_task / 4096);
          calculation += Clock::now() - stage;
          stage = Clock::now();
          cashflow = cashflow_batch(results, &memory);
          packing += Clock::now() - stage;
          stage = Clock::now();
          auto discounted =
              pv::Discount(*cashflow, *prepared, task.report_days, config_.mode, &memory);
          discount += Clock::now() - stage;
          if (discounted.status().IsOutOfMemory())
            throw BlockTooLarge(discounted.status().ToString());
          if (!discounted.ok())
            throw InputError(discounted.status().ToString());
          pv_rows = std::move(discounted).ValueUnsafe();
          return cashflow->num_rows();
        },
        [&] {
          const auto beginCopy = Clock::now();
          store->append(task, *cashflow, *pv_rows);
          copy += Clock::now() - beginCopy;
          pv_rows.reset();
          cashflow.reset();
        }};
    process_batch(operations, input.size(), config_.bytes_per_task, budget, deal_count, stopping,
                  progress);
  }

  if (!selected.empty())
    throw InputError("missing legacy deal IDs");
  const auto commit = Clock::now();
  store->commit(task, deal_count);
  if (config_.timings) {
    auto us = [](auto t) {
      return std::chrono::duration_cast<std::chrono::microseconds>(t).count();
    };
    const auto committed = Clock::now();
    std::osyncstream(std::clog) << "task_id=" << task.task_id << " calc_us=" << us(calculation)
                                << " packing_us=" << us(packing) << " pv_us=" << us(discount)
                                << " copy_us=" << us(copy)
                                << " commit_us=" << us(committed - commit)
                                << " arrow_peak_bytes=" << usage.max_memory() << '\n';
  }
  return true;
}

} // namespace service
