#pragma once

#include "cashflow/application/task.hpp"
#include "cashflow/adapters/arrow/ports.hpp"
#include <arrow/record_batch.h>
#include <libpq-fe.h>

#include <memory>

namespace service {

class ResultStore final : public AttemptWriter {
public:
  ResultStore(const std::string &dsn, int64_t statement_timeout_ms);
  bool begin(const Task &task) override;
  void append(const Task &task, const arrow::RecordBatch &cashflow,
              const arrow::RecordBatch &pv) override;
  void commit(const Task &task, int64_t deals) override;

private:
  std::unique_ptr<PGconn, decltype(&PQfinish)> db_;
  int64_t statement_timeout_ms_;
  int64_t cashflow_count_ = 0;
  int64_t pv_count_ = 0;
};

} // namespace service
