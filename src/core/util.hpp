#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "rates.hpp"

namespace util {

std::vector<std::string> split(const std::string &s, char sep);
std::string trim(const std::string &s);

long long to_int(const std::string &s, const char *name);
double to_num(const std::string &s, const char *name);
std::optional<double> opt_num(const std::string &s, const char *name);

Day day_from_seconds(long long secs);
std::optional<Day> opt_day(const std::string &s, const char *name);

std::vector<std::string> items(const std::string &s);
std::vector<Day> day_list(const std::string &s, const char *name);

} // namespace util