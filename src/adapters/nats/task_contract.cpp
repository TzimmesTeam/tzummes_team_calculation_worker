#include "cashflow/adapters/nats/task_contract.hpp"

#include "cashflow.pb.h"
#include <algorithm>
#include <charconv>
#include <chrono>

namespace service {
namespace {

void check_field(std::string_view value, const char *name, bool optional = false) {
  if ((!optional && value.empty()) || value.size() > 4096 ||
      std::ranges::any_of(value, [](unsigned char ch) { return ch < 32 || ch == 127; }))
    throw InputError(std::string("invalid string ") + name);
}

int32_t report_date(std::string_view value) {
  if (value.size() != 10 || value[4] != '-' || value[7] != '-')
    throw InputError("invalid report_dttm");
  auto part = [&value](size_t offset, size_t count) {
    unsigned result = 0;
    const auto *start = value.data() + offset;
    const auto [end, error] = std::from_chars(start, start + count, result);
    if (error != std::errc{} || end != start + count)
      throw InputError("invalid report_dttm");
    return result;
  };
  using namespace std::chrono;
  const auto yyyy = part(0, 4);
  const year_month_day date{year{static_cast<int>(yyyy)}, month{part(5, 2)}, day{part(8, 2)}};
  if (!yyyy || !date.ok())
    throw InputError("invalid report_dttm");
  return static_cast<int32_t>(sys_days(date).time_since_epoch().count());
}

void validate_revision(const ObjectRevision &object) {
  if (!object.uri.starts_with("s3://") || (object.version.empty() && object.etag.empty()))
    throw InputError("an S3 URI and a pinned revision are required");
  if (object.etag.find_first_of("\r\n") != std::string::npos)
    throw InputError("invalid ETag");
}

} // namespace

namespace wire = zimmes::cashflow::v3;

Task parse_proto_task(std::string_view body, std::string_view engine_version,
                      std::string &task_id) {
  wire::Task input;
  if (body.size() > 1024UL * 1024 ||
      !input.ParseFromArray(body.data(), static_cast<int>(body.size())))
    throw InputError("invalid protobuf task");
  uuid_bytes(input.task_id());
  task_id = input.task_id();
  uuid_bytes(input.run_id());
  uuid_bytes(input.batch_id());
  check_field(input.snapshot_id(), "snapshot_id");
  check_field(input.portfolio_id(), "portfolio_id");
  check_field(input.engine_version(), "engine_version", true);
  if (!input.engine_version().empty() && input.engine_version() != engine_version)
    throw InputError("worker does not support requested engine_version");
  if (input.attempt() < 1 || input.attempt() > INT32_MAX || input.source_size_bytes() < 12 ||
      !input.has_first_row_group() || input.first_row_group() < 0 ||
      input.first_row_group() > INT32_MAX || input.row_group_count() < 1 ||
      input.row_group_count() > INT32_MAX - input.first_row_group() || input.deal_count() < 1)
    throw InputError("invalid protobuf task bounds");
  auto revision = [](const wire::ObjectRevision &r, int64_t size) {
    check_field(r.uri(), "uri");
    check_field(r.version_id(), "version_id", true);
    check_field(r.etag(), "etag", true);
    ObjectRevision value{r.uri(), r.version_id(), r.etag(), size};
    validate_revision(value);
    return value;
  };
  const bool native = input.storage_mode() == "s3-v1";
  if ((!native && (!input.storage_mode().empty() || !input.result_bucket().empty() ||
                   input.scenarios_size() || !input.model_revision().empty())) ||
      (native && (input.model_revision() != "v2.1-discount-only" || input.scenarios_size() != 7)))
    throw InputError("unsupported storage or projection contract");
  return Task{input.run_id(),
              input.batch_id(),
              task_id,
              static_cast<int32_t>(input.attempt()),
              input.snapshot_id(),
              input.portfolio_id(),
              report_date(input.report_dttm()),
              revision(input.source(), input.source_size_bytes()),
              revision(input.curves(), 0),
              static_cast<int32_t>(input.first_row_group()),
              static_cast<int32_t>(input.row_group_count()),
              input.deal_count(),
              native ? std::string(body) : std::string{},
              native ? std::make_shared<std::string>() : nullptr};
}

std::string proto_progress(std::string_view id, int64_t completed) {
  wire::WorkerEvent event;
  event.set_task_id(std::string(id));
  event.mutable_progress()->set_processed_deals(completed);
  return event.SerializeAsString();
}

std::string proto_event(std::string_view id, WorkerFailure error, const std::string *manifest) {
  auto [code, message] = error;
  wire::WorkerEvent event;
  event.set_task_id(std::string(id));
  if (code.empty()) {
    auto *success = event.mutable_success();
    if (manifest && (manifest->empty() || !success->mutable_manifest()->ParseFromString(*manifest)))
      throw std::runtime_error("missing committed manifest");
  } else {
    auto *failure = event.mutable_failure();
    if (code == "invalid_input")
      failure->set_code(wire::ERROR_CODE_INVALID_INPUT);
    else if (code == "deal_too_large")
      failure->set_code(wire::ERROR_CODE_DEAL_TOO_LARGE);
    else
      throw std::logic_error("unknown worker error code");
    // Exceptions may contain arbitrary bytes. Keep the protobuf string valid UTF-8.
    std::string text(message.substr(0, 512));
    for (char &c : text)
      if (static_cast<unsigned char>(c) >= 127 || c < 32)
        c = '?';
    failure->set_message(text.empty() ? std::string(code) : text);
  }
  return event.SerializeAsString();
}
} // namespace service
