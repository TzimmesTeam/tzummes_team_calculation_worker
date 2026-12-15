#pragma once
#include "cashflow/application/task.hpp"
namespace service {
Task parse_proto_task(std::string_view body, std::string_view engine_version, std::string &task_id);
std::string proto_progress(std::string_view task_id, int64_t completed);
struct WorkerFailure {
  std::string_view code, message;
};
std::string proto_event(std::string_view task_id, WorkerFailure error = {},
                        const std::string *manifest = nullptr);
} // namespace service
