#pragma once

#include "cashflow/domain/rates.hpp"

#include <filesystem>

namespace service {

Rates LoadYaffRates(const std::filesystem::path &file);
void WriteYaffRates(const Rates &rates, const std::filesystem::path &file);

// When a configured YaFF cache cannot be loaded, read the JSON rate source.
Rates LoadWorkerRates(const std::filesystem::path &json_file,
                      const std::filesystem::path &yaff_file = {},
                      std::string *cache_error = nullptr);

} // namespace service
