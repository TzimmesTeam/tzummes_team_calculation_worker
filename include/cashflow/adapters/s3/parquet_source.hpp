#pragma once

#include "cashflow/application/task.hpp"
#include "cashflow/adapters/arrow/ports.hpp"
#include <arrow/api.h>
#include <arrow/io/interfaces.h>
#include <parquet/metadata.h>
#include <parquet/arrow/reader.h>

#include <atomic>

#include <future>
#include <list>
#include <mutex>
#include <unordered_map>

namespace service {

struct S3Config {
  std::string endpoint;
  std::string region;
  std::string access_key;
  std::string secret_key;
  std::string session_token;
  long timeout_ms = 30000;
  bool full_read = false;
};

class S3File;

struct DealsReader {
  std::unique_ptr<parquet::arrow::FileReader> file;
  std::unique_ptr<arrow::RecordBatchReader> batches;
  std::shared_ptr<std::exception_ptr> input_failure;
  std::shared_ptr<arrow::RecordBatch> next();
};

class ParquetSource final : public SnapshotSource {
public:
  ParquetSource(S3Config config, int64_t footer_cache_bytes);
  void pin(ObjectRevision &object) override;
  NextBatch read(const Task &task, const std::vector<std::string> &columns, int64_t rows,
                 int64_t prebuffer, arrow::MemoryPool *pool) override {
    auto cursor = std::make_shared<DealsReader>(open_deals(task, columns, rows, prebuffer, pool));
    return [cursor] { return cursor->next(); };
  }
  DealsReader open_deals(const Task &task, const std::vector<std::string> &columns,
                         int64_t batch_size, int64_t prebuffer_limit, arrow::MemoryPool *pool);
  std::shared_ptr<arrow::Table> read_curves(const ObjectRevision &object,
                                            arrow::MemoryPool *pool) override;
  uint64_t requests() const;
  uint64_t bytes() const;

private:
  std::shared_ptr<parquet::FileMetaData> footer(S3File &file, const ObjectRevision &object);

  struct FooterEntry {
    std::shared_ptr<parquet::FileMetaData> metadata;
    int64_t size;
    std::list<std::string>::iterator position;
  };
  S3Config config_;
  int64_t cache_limit_;
  int64_t cache_used_ = 0;
  std::mutex cache_mutex_;
  std::list<std::string> cache_order_;
  std::unordered_map<std::string, FooterEntry> cache_;
  std::unordered_map<std::string, std::shared_future<std::shared_ptr<parquet::FileMetaData>>>
      pending_;
  std::atomic<uint64_t> requests_{0};
  std::atomic<uint64_t> bytes_{0};
};

} // namespace service
