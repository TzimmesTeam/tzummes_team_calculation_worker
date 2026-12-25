#pragma once
#include "pv/application/discount.hpp"
#include "pv/domain/prepared_curve.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <stdexcept>
namespace pv {
// The sink consumes each borrowed slice synchronously before the buffer is reused.
template <class Sink>
bool PriceScenario(const PreparedCurve &curve, const std::vector<long double> &tenors,
                   const std::vector<double> &normalized_amounts, AmountKernel kernel,
                   Sink consume) {
  if (tenors.size() != normalized_amounts.size())
    throw std::invalid_argument("tenor count differs from amount count");
  constexpr std::size_t kBlockSize = 256;
  std::array<long double, kBlockSize> factors{};
  std::array<double, kBlockSize> values{};

  for (std::size_t offset = 0; offset < normalized_amounts.size(); offset += kBlockSize) {
    const auto length = std::min(kBlockSize, normalized_amounts.size() - offset);
    for (std::size_t i = 0; i < length; ++i)
      factors[i] = curve.Factor(tenors[offset + i]);
    kernel(normalized_amounts.data() + offset, factors.data(), length, values.data());

    if (!consume(values.data(), length))
      return false;
  }
  return true;
}
} // namespace pv
