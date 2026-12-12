#pragma once
#include "cashflow/application/task.hpp"
#include <functional>
#include <memory>
#include <vector>

// The port passes opaque column batches by reference. Only the adapters
// depend on Arrow, Parquet, libpq and the transport libraries.
namespace arrow {
class MemoryPool;
class Table;
class RecordBatch;
} // namespace arrow
namespace service {
using NextBatch = std::function<std::shared_ptr<arrow::RecordBatch>()>;
struct SnapshotSource {
  virtual ~SnapshotSource() = default;
  virtual void pin(ObjectRevision &) = 0;
  virtual NextBatch read(const Task &, const std::vector<std::string> &, int64_t, int64_t,
                         arrow::MemoryPool *) = 0;
  virtual std::shared_ptr<arrow::Table> read_curves(const ObjectRevision &,
                                                    arrow::MemoryPool *) = 0;
};
struct AttemptWriter {
  virtual ~AttemptWriter() = default;
  virtual bool begin(const Task &) = 0;
  virtual void append(const Task &, const arrow::RecordBatch &, const arrow::RecordBatch &) = 0;
  virtual void commit(const Task &, int64_t) = 0;
};
using WriterFactory = std::function<std::unique_ptr<AttemptWriter>()>;
} // namespace service
