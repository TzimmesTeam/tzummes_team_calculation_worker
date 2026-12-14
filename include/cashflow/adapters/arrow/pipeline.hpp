#pragma once

#include "cashflow/adapters/arrow/ports.hpp"
#include <mutex>
#include "cashflow/domain/rates.hpp"
#include "pv/adapters/arrow_adapter.hpp"

#include <atomic>
#include <list>
#include <functional>

namespace pv {
class PreparedCurves;
}

namespace service {

struct PipelineConfig {
  WriterFactory writer;
  int64_t bytes_per_task;
  int64_t batch_rows;
  pv::DiscountMode mode = pv::DiscountMode::kAuto;
  bool timings = false;
};

class Pipeline {
public:
  Pipeline(SnapshotSource &source, const Rates &rates, PipelineConfig config);
  bool run(Task task, const std::atomic<bool> &stopping, int threads,
           const std::function<void(int64_t)> &progress);

private:
  std::shared_ptr<const pv::PreparedCurves> curves(const ObjectRevision &object,
                                                   arrow::MemoryPool *pool);

  std::mutex curves_mutex_;
  std::list<std::pair<std::string, std::shared_ptr<const pv::PreparedCurves>>> curves_cache_;
  SnapshotSource &source_;
  const Rates &rates_;
  PipelineConfig config_;
};

} // namespace service
