#pragma once

#include <filesystem>
#include <vector>

#include "calc.hpp"

void write_ok(const std::filesystem::path &file, long long id,
              const std::vector<Flow> &flows);