#pragma once
#include "cashflow/application/task.hpp"
namespace service {
Task parse_proto_task(std::string_view body, std::string_view engine_version, std::string &task_id);
std::string proto_progress(std::string_view task_id, int64_t completed);
std::string proto_event(std::string_view task_id, std::string_view code = {},
                        std::string_view message = {});
} // namespace service
