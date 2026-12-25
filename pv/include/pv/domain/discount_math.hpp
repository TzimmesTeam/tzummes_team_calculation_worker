#pragma once

#include <cstdint>

namespace pv {

inline long double PaymentTenor(std::int64_t days) {
  return static_cast<long double>(days) / 365.0L;
}

inline double DiscountedAmount(double amount, long double factor) {
  return static_cast<double>(amount * factor);
}

} // namespace pv
