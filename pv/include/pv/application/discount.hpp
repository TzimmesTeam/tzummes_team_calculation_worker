#pragma once
#include "pv/domain/discount_mode.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
namespace pv {
struct Scenario;
struct Payment {
  std::int64_t sequence;
  std::int64_t days;
  double amount;
  bool eligible;
};
struct Valuation {
  std::int64_t schedule;
  std::int64_t sequence;
  std::string scenario;
  long double factor;
  double amount;
};
std::vector<Valuation> PriceSchedule(std::int64_t schedule, std::span<const Payment> payments,
                                     std::span<const Scenario> scenarios);
bool SupportsVectorKernel();
void ScalarAmounts(const double *amounts, const long double *factors, std::size_t count,
                   double *out);
using AmountKernel = decltype(&ScalarAmounts);
AmountKernel SelectKernel(DiscountMode mode);
} // namespace pv
