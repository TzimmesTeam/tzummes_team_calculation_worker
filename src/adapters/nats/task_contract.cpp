#include "cashflow/adapters/nats/task_contract.hpp"

#include "cashflow.pb.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <limits>
#include <nlohmann/json.hpp>

namespace service {
namespace {

using Json = nlohmann::json;

void check_field(std::string_view value, const char *name, bool optional = false) {
  if ((!optional && value.empty()) || value.size() > 4096 ||
      std::ranges::any_of(value, [](unsigned char ch) { return ch < 32 || ch == 127; }))
    throw InputError(std::string("invalid string ") + name);
}

std::string field(const Json &object, const char *name, bool optional = false) {
  const auto it = object.find(name);
  if (it == object.end() && optional)
    return {};
  if (it == object.end() || !it->is_string())
    throw InputError(std::string("invalid string ") + name);
  auto value = it->get<std::string>();
  check_field(value, name, optional);
  return value;
}

int64_t integer(const Json &object, const char *name, int64_t minimum,
                int64_t maximum = std::numeric_limits<int64_t>::max()) {
  const auto it = object.find(name);
  if (it == object.end() || !it->is_number_integer() ||
      (it->is_number_unsigned() && it->get<uint64_t>() > static_cast<uint64_t>(maximum)))
    throw InputError(std::string("invalid integer ") + name);
  const auto value = it->get<int64_t>();
  if (value < minimum || value > maximum)
    throw InputError(std::string("out of range integer ") + name);
  return value;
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

Task parse_task(std::string_view body, std::string_view engine_version, bool legacy) {
  try {
    const auto json = Json::parse(body);
    if (!json.is_object() ||
        (legacy ? json.contains("contract_version")
                : integer(json, "contract_version", 2, 2) != 2) ||
        field(json, "stage") != "cashflow")
      throw InputError("unexpected cashflow task contract");
    const auto requested_engine = field(json, "engine_version", true);
    if (!requested_engine.empty() && requested_engine != engine_version)
      throw InputError("worker does not support requested engine_version");

    Task task{};
    task.run_id = field(json, "run_id");
    task.batch_id = field(json, "batch_id");
    task.task_id = field(json, "task_id");
    task.attempt = static_cast<int32_t>(integer(json, "attempt", 1, INT32_MAX));
    task.snapshot_id = field(json, "snapshot_id");
    task.portfolio_id = field(json, "portfolio_id");
    task.report_days = report_date(field(json, "report_dttm"));
    task.source = {field(json, "source_uri"), field(json, "source_version_id", true),
                   field(json, "source_etag", true),
                   legacy ? 0 : integer(json, "source_size_bytes", 12)};
    task.curves = {field(json, "curves_uri"), field(json, "curves_version_id", true),
                   field(json, "curves_etag", true), 0};
    uuid_bytes(task.run_id);
    uuid_bytes(task.batch_id);
    uuid_bytes(task.task_id);
    validate_revision(task.source);
    if (legacy) {
      task.ids_uri = field(json, "deal_ids_link");
      if (!task.ids_uri.starts_with("s3://") || !task.curves.uri.starts_with("s3://"))
        throw InputError("invalid legacy artifact URI");
      return task;
    }
    task.first_row_group = static_cast<int32_t>(integer(json, "first_row_group", 0, INT32_MAX));
    task.row_group_count = static_cast<int32_t>(integer(json, "row_group_count", 1, INT32_MAX));
    task.deal_count = integer(json, "deal_count", 1);
    validate_revision(task.curves);
    if (task.row_group_count > INT32_MAX - task.first_row_group)
      throw InputError("row group range overflows");
    return task;
  } catch (const Json::exception &error) {
    throw InputError(std::string("invalid task JSON: ") + error.what());
  }
}

std::string task_event(std::string_view task_id, std::string_view error_code,
                       std::string_view error, bool legacy) {
  Json result{{"contract_version", 2},
              {"task_id", task_id},
              {"status", error_code.empty() ? "success" : "error"}};
  if (legacy) {
    result.erase("contract_version");
    result["database_result"] = true;
  }
  if (!error_code.empty()) {
    result["error_code"] = error_code;
    result["error"] = error.substr(0, 512);
  }
  return result.dump(-1, ' ', false, Json::error_handler_t::replace);
}

namespace wire = zimmes::cashflow::v3;

Task parse_proto_task(std::string_view body, std::string_view engine_version,
                      std::string &task_id) {
  wire::Task input;
  if (body.size() > 1024 * 1024 ||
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
              {}};
}

std::string proto_progress(std::string_view id, int64_t completed) {
  wire::WorkerEvent event;
  event.set_task_id(std::string(id));
  event.mutable_progress()->set_processed_deals(completed);
  return event.SerializeAsString();
}

std::string proto_event(std::string_view id, std::string_view code, std::string_view message) {
  wire::WorkerEvent event;
  event.set_task_id(std::string(id));
  if (code.empty()) {
    event.mutable_success();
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
