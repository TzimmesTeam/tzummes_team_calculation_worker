#pragma once
#include "cashflow/application/task.hpp"
namespace service {
Task parse_task(std::string_view body, std::string_view engine_version, bool legacy = false);

std::string task_event(std::string_view task_id, std::string_view error_code = {},
                       std::string_view error = {}, bool legacy = false);

} // namespace service
