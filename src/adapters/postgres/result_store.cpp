#include "cashflow/adapters/postgres/result_store.hpp"

#include <arrow/array.h>
#include <bit>
#include <limits>
#include <string>
#include <vector>

namespace service {
namespace {

using Reply = std::unique_ptr<PGresult, decltype(&PQclear)>;

void expect(PGconn *db, PGresult *reply, ExecStatusType expected) {
  if (reply && PQresultStatus(reply) == expected)
    return;
  if (reply) {
    const char *sqlstate = PQresultErrorField(reply, PG_DIAG_SQLSTATE);
    if (sqlstate && (std::string_view(sqlstate).starts_with("22") ||
                     std::string_view(sqlstate).starts_with("23")))
      throw InputError("PostgreSQL rejected a calculated row: " + std::string(sqlstate));
  }
  throw std::runtime_error(std::string("PostgreSQL: ") + PQerrorMessage(db));
}

Reply sql(PGconn *db, const char *query, ExecStatusType expected = PGRES_COMMAND_OK,
          const std::vector<const char *> &args = {}) {
  Reply reply(args.empty() ? PQexec(db, query)
                           : PQexecParams(db, query, static_cast<int>(args.size()), nullptr,
                                          args.data(), nullptr, nullptr, 0),
              PQclear);
  expect(db, reply.get(), expected);
  return reply;
}

class BinaryCopy {
public:
  BinaryCopy(PGconn *db, const char *copy, const Task &task) : db_(db) {
    buffer_.reserve(64UL * 1024);
    ids_[0] = uuid_bytes(task.run_id);
    ids_[1] = uuid_bytes(task.batch_id);
    ids_[2] = uuid_bytes(task.task_id);
    sql(db, copy, PGRES_COPY_IN);
    constexpr char signature[] = "PGCOPY\n\xff\r\n\0";
    buffer_.append(signature, sizeof(signature) - 1);
    raw(uint32_t{0}); // flags
    raw(uint32_t{0}); // extension length
  }

  void row(uint16_t fields, int64_t deal_id, int64_t flow_seq) {
    if (buffer_.size() >= 64UL * 1024)
      flush();
    raw(fields);
    for (const auto &uuid : ids_) {
      raw(uint32_t{16});
      buffer_.append(reinterpret_cast<const char *>(uuid.data()), uuid.size());
    }
    bigint(deal_id);
    bigint(flow_seq);
  }

  void bigint(int64_t value) {
    raw(uint32_t{8});
    raw(static_cast<uint64_t>(value));
  }

  void integer(int32_t value) {
    raw(uint32_t{4});
    raw(static_cast<uint32_t>(value));
  }

  void real(double value) {
    raw(uint32_t{8});
    raw(std::bit_cast<uint64_t>(value));
  }

  void text(std::string_view value) {
    if (value.size() > 1024)
      throw InputError("invalid result text length");
    raw(static_cast<uint32_t>(value.size()));
    buffer_ += value;
  }

  void finish() {
    raw(std::numeric_limits<uint16_t>::max());
    flush();
    if (PQputCopyEnd(db_, nullptr) != 1)
      throw std::runtime_error(std::string("PostgreSQL COPY end: ") + PQerrorMessage(db_));
    Reply reply(PQgetResult(db_), PQclear);
    expect(db_, reply.get(), PGRES_COMMAND_OK);
    Reply remaining(PQgetResult(db_), PQclear);
    if (remaining)
      throw std::runtime_error("unexpected PostgreSQL COPY reply");
  }

private:
  template <class T> void raw(T value) {
    for (int i = sizeof(T) - 1; i >= 0; --i)
      buffer_.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
  }

  void flush() {
    if (PQputCopyData(db_, buffer_.data(), static_cast<int>(buffer_.size())) != 1)
      throw std::runtime_error(std::string("PostgreSQL COPY: ") + PQerrorMessage(db_));
    buffer_.clear();
  }

  PGconn *db_;
  std::string buffer_;
  std::array<std::array<uint8_t, 16>, 3> ids_{};
};

template <class Array> const Array &column(const arrow::RecordBatch &batch, int index) {
  return static_cast<const Array &>(*batch.column(index));
}

} // namespace

ResultStore::ResultStore(const std::string &dsn, int64_t statement_timeout_ms)
    : db_(nullptr, PQfinish), statement_timeout_ms_(statement_timeout_ms) {
  const char *keys[] = {"connect_timeout", "dbname", nullptr};
  const char *values[] = {"5", dsn.c_str(), nullptr};
  db_.reset(PQconnectdbParams(keys, values, 1));
  if (!db_ || PQstatus(db_.get()) != CONNECTION_OK)
    throw std::runtime_error(db_ ? std::string("PostgreSQL connect: ") + PQerrorMessage(db_.get())
                                 : "PostgreSQL connection allocation failed");
}

bool ResultStore::begin(const Task &task) {
  auto *db = db_.get();
  sql(db, "BEGIN");
  const auto timeout = std::to_string(statement_timeout_ms_);
  sql(db, "SELECT set_config('statement_timeout', $1, true)", PGRES_TUPLES_OK, {timeout.c_str()});
  sql(db, "SELECT pg_advisory_xact_lock(hashtextextended(($1::uuid)::text, 0))", PGRES_TUPLES_OK,
      {task.task_id.c_str()});
  const auto count = std::to_string(task.deal_count);
  const auto reply =
      sql(db,
          "SELECT (run_id=$2::uuid AND batch_id=$3::uuid AND deal_count=$4::bigint) "
          "FROM worker_results.completed_attempts WHERE task_id=$1::uuid",
          PGRES_TUPLES_OK,
          {task.task_id.c_str(), task.run_id.c_str(), task.batch_id.c_str(), count.c_str()});
  if (PQntuples(reply.get()) == 0)
    return true;
  if (std::string_view(PQgetvalue(reply.get(), 0, 0)) != "t")
    throw InputError("existing task_id has different run, batch or deal count");
  sql(db, "COMMIT");
  return false;
}

void ResultStore::append(const Task &task, const arrow::RecordBatch &cashflow,
                         const arrow::RecordBatch &pv) {
  constexpr int32_t postgres_epoch = 10957; // days between 1970-01-01 and 2000-01-01
  {
    BinaryCopy copy(db_.get(),
                    "COPY worker_results.cashflow "
                    "(run_id,batch_id,task_id,deal_id,flow_seq,payment_date,flow_type,amount,"
                    "balance_after,accrual_days) FROM STDIN (FORMAT binary)",
                    task);
    const auto &ids = column<arrow::Int64Array>(cashflow, 0);
    const auto &seqs = column<arrow::Int64Array>(cashflow, 1);
    const auto &dates = column<arrow::Date32Array>(cashflow, 2);
    const auto &types = column<arrow::StringArray>(cashflow, 3);
    const auto &amounts = column<arrow::DoubleArray>(cashflow, 4);
    const auto &balances = column<arrow::DoubleArray>(cashflow, 5);
    const auto &days = column<arrow::Int32Array>(cashflow, 6);
    for (int64_t i = 0; i < cashflow.num_rows(); ++i) {
      copy.row(10, ids.Value(i), seqs.Value(i));
      copy.integer(dates.Value(i) - postgres_epoch);
      copy.text(types.GetView(i));
      copy.real(amounts.Value(i));
      copy.real(balances.Value(i));
      copy.integer(days.Value(i));
    }
    copy.finish();
  }
  {
    BinaryCopy copy(db_.get(),
                    "COPY worker_results.pv "
                    "(run_id,batch_id,task_id,deal_id,flow_seq,scenario_code,pv_amount) "
                    "FROM STDIN (FORMAT binary)",
                    task);
    const auto &ids = column<arrow::Int64Array>(pv, 0);
    const auto &seqs = column<arrow::Int64Array>(pv, 1);
    const auto &scenarios = column<arrow::StringArray>(pv, 7);
    const auto &amounts = column<arrow::DoubleArray>(pv, 8);
    for (int64_t i = 0; i < pv.num_rows(); ++i) {
      copy.row(7, ids.Value(i), seqs.Value(i));
      copy.text(scenarios.GetView(i));
      copy.real(amounts.Value(i));
    }
    copy.finish();
  }
  cashflow_count_ += cashflow.num_rows();
  pv_count_ += pv.num_rows();
}

void ResultStore::commit(const Task &task, int64_t deals) {
  if (deals != task.deal_count || cashflow_count_ < deals ||
      cashflow_count_ > std::numeric_limits<int64_t>::max() / 7 || pv_count_ != cashflow_count_ * 7)
    throw InputError("incomplete calculated result");
  const auto count = std::to_string(deals);
  const auto cashflow = std::to_string(cashflow_count_);
  const auto pv = std::to_string(pv_count_);
  auto *db = db_.get();
  sql(db,
      "INSERT INTO worker_results.completed_attempts "
      "(run_id,batch_id,task_id,deal_count,cashflow_count,pv_count) "
      "VALUES ($1::uuid,$2::uuid,$3::uuid,$4::bigint,$5::bigint,$6::bigint)",
      PGRES_COMMAND_OK,
      {task.run_id.c_str(), task.batch_id.c_str(), task.task_id.c_str(), count.c_str(),
       cashflow.c_str(), pv.c_str()});
  sql(db, "COMMIT");
}

} // namespace service
