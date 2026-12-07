#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "calc.hpp"

void write_ok(const std::filesystem::path& file, long long id,
    const std::vector<Flow>& flows);

void write_err(const std::filesystem::path& file, long long id,
    const std::string& error);