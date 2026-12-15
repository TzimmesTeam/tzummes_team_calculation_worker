#pragma once

#include <array>
#include <memory>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace service {

struct InputError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct BlockTooLarge : InputError {
  using InputError::InputError;
};

std::array<uint8_t, 16> uuid_bytes(std::string_view value);

struct ObjectRevision {
  std::string uri;
  std::string version;
  std::string etag;
  int64_t size = 0;
};

struct Task {
  std::string run_id;
  std::string batch_id;
  std::string task_id;
  int32_t attempt;
  std::string snapshot_id;
  std::string portfolio_id;
  int32_t report_days;
  ObjectRevision source;
  ObjectRevision curves;
  int32_t first_row_group;
  int32_t row_group_count;
  int64_t deal_count;
  std::string wire_input;
  std::shared_ptr<std::string> manifest;
};

} // namespace service
