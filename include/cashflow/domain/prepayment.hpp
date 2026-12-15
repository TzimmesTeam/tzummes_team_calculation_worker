#pragma once
#include <functional>
#include <map>
#include <string>
using PrepaymentPolicy = std::function<double(const std::string &)>;
struct PrepaymentModel {
  std::string revision;
  std::map<std::string, double> monthly_rates;
  std::map<std::string, double> mai_account_rates{};
  double operator()(const std::string &model) const;
};
