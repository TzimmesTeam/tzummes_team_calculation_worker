#pragma once
#include <string>
using PrepaymentPolicy = double (&)(const std::string &model);
double monthly_prepayment_rate(const std::string &model);
