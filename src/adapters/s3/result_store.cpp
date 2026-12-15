#include "cashflow/adapters/s3/result_store.hpp"
#include "cashflow.pb.h"
#include <arrow/io/memory.h>
#include <chrono>
#include <syncstream>
#include <iostream>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <parquet/arrow/writer.h>

namespace service {
namespace {
namespace wire = zimmes::cashflow::v3;

std::string hex(const unsigned char *data, size_t length) {
  constexpr char digits[] = "0123456789abcdef";
  std::string value;
  for (size_t index = 0; index < length; ++index) {
    value += digits[data[index] >> 4];
    value += digits[data[index] & 15];
  }
  return value;
}

template <class Value> Value unwrap(arrow::Result<Value> result) {
  if (!result.ok())
    throw BlockTooLarge(result.status().ToString());
  return std::move(result).ValueUnsafe();
}

class S3Writer final : public AttemptWriter {
  using Clock = std::chrono::steady_clock;
  Clock::duration encoding_{}, uploads_{};
  size_t bytes_{};
  bool timings_;
  S3Config storage_;
  std::string bucket_, prefix_;
  arrow::ProxyMemoryPool usage_{arrow::default_memory_pool()};
  arrow::CappedMemoryPool memory_;
  wire::ResultManifest manifest_;

  void put(const std::string &name, std::string_view data, wire::ResultObject *object) {
    if (data.empty() || data.size() > 32 << 20)
      throw BlockTooLarge("invalid result object size");
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(data.data()), data.size(), digest);
    object->set_sha256(hex(digest, sizeof(digest)));
    object->set_size(static_cast<int64_t>(data.size()));
    object->set_key(prefix_ + name);
    const auto start = Clock::now();
    object->set_version(upload_object(storage_, "s3://" + bucket_ + "/" + object->key(), data));
    uploads_ += Clock::now() - start;
    bytes_ += data.size();
  }

  void write(const arrow::RecordBatch &rows, const std::string &name, wire::ResultObject *object) {
    const auto start = Clock::now();
    auto output = unwrap(arrow::io::BufferOutputStream::Create(4096, &memory_));
    auto table = unwrap(arrow::Table::FromRecordBatches({rows.Slice(0)}));
    auto props =
        parquet::WriterProperties::Builder().compression(parquet::Compression::ZSTD)->build();
    const auto status = parquet::arrow::WriteTable(*table, &memory_, output, 16384, props);
    if (!status.ok())
      throw BlockTooLarge(status.ToString());
    auto data = unwrap(output->Finish());
    encoding_ += Clock::now() - start;
    put(name, {reinterpret_cast<const char *>(data->data()), static_cast<size_t>(data->size())},
        object);
  }

public:
  S3Writer(S3Config config, std::string bucket, int64_t limit, bool timings)
      : timings_(timings), storage_(std::move(config)), bucket_(std::move(bucket)),
        memory_(&usage_, limit) {}

  bool begin(const Task &task) override {
    if (!task.manifest || !manifest_.mutable_input()->ParseFromString(task.wire_input) ||
        manifest_.input().result_bucket() != bucket_)
      throw InputError("invalid result destination");
    unsigned char random[16];
    if (RAND_bytes(random, sizeof(random)) != 1)
      throw std::runtime_error("upload id unavailable");
    prefix_ = "runs/" + task.run_id + "/" + task.batch_id + "/" + task.task_id + "/" +
              hex(random, sizeof(random)) + "/";
    manifest_.set_schema_version(1);
    return true;
  }

  void append(const Task &, const arrow::RecordBatch &flows,
              const arrow::RecordBatch &pv) override {
    auto index = std::to_string(manifest_.parts_size());
    auto *part = manifest_.add_parts();
    write(flows, index + "-cf.parquet", part->mutable_cashflow());
    write(pv, index + "-pv.parquet", part->mutable_valuation());
  }

  void commit(const Task &task, int64_t deals) override {
    if (deals != task.deal_count || !manifest_.parts_size())
      throw InputError("missing output pairs");
    manifest_.set_deals(deals);
    wire::ResultObject pointer;
    put("manifest.pb", manifest_.SerializeAsString(), &pointer);
    *task.manifest = pointer.SerializeAsString();
    if (timings_) {
      using namespace std::chrono;
      std::osyncstream(std::clog) << "task_id=" << task.task_id
                                  << " encode_us=" << duration_cast<microseconds>(encoding_).count()
                                  << " upload_us=" << duration_cast<microseconds>(uploads_).count()
                                  << " upload_bytes=" << bytes_ << '\n';
    }
  }
};
} // namespace

std::unique_ptr<AttemptWriter> s3_writer(S3Config config, std::string bucket, int64_t limit,
                                         bool timings) {
  return std::make_unique<S3Writer>(std::move(config), std::move(bucket), limit, timings);
}
} // namespace service
