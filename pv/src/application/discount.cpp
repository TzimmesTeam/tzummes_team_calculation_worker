#include "pv/application/discount.hpp"
#include "pv/application/curve_builder.hpp"
#include <set>
#include <stdexcept>
#include "pv/domain/discount_math.hpp"
#include "pv/domain/rounding.hpp"
#include "pv/domain/discount_mode.hpp"
#include <cfenv>
#include <cstddef>
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define PV_HAS_AVX2_TARGET 1
#endif

namespace pv {
std::vector<Valuation> PriceSchedule(std::int64_t schedule, std::span<const Payment> payments,
                                     std::span<const Scenario> scenarios) {
  if (scenarios.empty())
    throw std::invalid_argument("schedule has no scenarios");
  std::set<std::string> codes;
  std::vector<Valuation> result;
  for (const auto &scenario : scenarios) {
    if (scenario.code.empty() || !codes.insert(scenario.code).second)
      throw std::invalid_argument("missing or duplicate scenario");
    std::int64_t previous = -1;
    for (const auto &payment : payments) {
      if (payment.sequence <= previous)
        throw std::invalid_argument("flow sequence must increase");
      previous = payment.sequence;
      if (!payment.eligible)
        continue;
      const auto factor = scenario.curve.Factor(PaymentTenor(payment.days));
      const auto amount =
          RoundEight(DiscountedAmount(RoundEight<long double>(payment.amount), factor));
      if (!std::isfinite(factor) || !std::isfinite(amount))
        throw std::invalid_argument("nonfinite valuation");
      result.push_back({schedule, payment.sequence, scenario.code, factor, amount});
    }
  }
  return result;
}

bool SupportsVectorKernel() {
#if PV_HAS_AVX2_TARGET
  return __builtin_cpu_supports("avx2");
#else
  return false;
#endif
}

void ScalarAmounts(const double *amounts, const long double *factors, std::size_t count,
                   double *out) {
  for (std::size_t i = 0; i < count; ++i)
    out[i] = RoundEight(DiscountedAmount(amounts[i], factors[i]));
}

#if PV_HAS_AVX2_TARGET
// This kernel is selected only at runtime on AVX2-capable x86 processors.
// NOLINTBEGIN(portability-simd-intrinsics)
__attribute__((target("avx2"))) void
VectorAmounts(const double *amounts, const long double *factors, std::size_t count, double *out) {
  const auto scale = _mm256_set1_pd(kDecimalScale);
  const auto mask = _mm256_set1_pd(-0.0);
  const auto roundingError = _mm256_set1_pd(kRoundingError);
  std::size_t i = 0;
  for (; count - i >= 4; i += 4) {
    // SIMD is a double-precision fast path. Ambiguous lanes are recomputed below.
    const auto discount =
        _mm256_setr_pd(static_cast<double>(factors[i]), static_cast<double>(factors[i + 1]),
                       static_cast<double>(factors[i + 2]), static_cast<double>(factors[i + 3]));
    const auto value = _mm256_mul_pd(_mm256_loadu_pd(amounts + i), discount);
    const auto scaled = _mm256_mul_pd(value, scale);
    const auto rounded = _mm256_round_pd(scaled, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    const auto magnitude = _mm256_andnot_pd(mask, scaled);
    const auto distance = _mm256_andnot_pd(mask, _mm256_sub_pd(scaled, rounded));
    const auto upper_bound = _mm256_add_pd(distance, _mm256_mul_pd(magnitude, roundingError));
    const auto within_error_bound = _mm256_cmp_pd(upper_bound, _mm256_set1_pd(0.5), _CMP_LT_OQ);
    const auto exact_integer_range =
        _mm256_cmp_pd(magnitude, _mm256_set1_pd(kMaxExactInteger), _CMP_LT_OQ);
    const auto safe = _mm256_and_pd(within_error_bound, exact_integer_range);
    _mm256_storeu_pd(out + i, _mm256_div_pd(rounded, scale));

    // Close to a decimal half step or outside the exactly representable
    // range, only the original long double arithmetic can decide the result.
    unsigned fallback = static_cast<unsigned>(_mm256_movemask_pd(safe)) ^ 0xf;
    while (fallback) {
      const unsigned lane = __builtin_ctz(fallback);
      out[i + lane] = RoundEight(DiscountedAmount(amounts[i + lane], factors[i + lane]));
      fallback &= fallback - 1;
    }
  }
  ScalarAmounts(amounts + i, factors + i, count - i, out + i);
}
// NOLINTEND(portability-simd-intrinsics)
#endif

AmountKernel SelectKernel(DiscountMode mode) {
#if PV_HAS_AVX2_TARGET
  if (mode != DiscountMode::kScalar && SupportsVectorKernel() && std::fegetround() == FE_TONEAREST)
    return VectorAmounts;
#else
  (void)mode;
#endif
  return ScalarAmounts;
}

} // namespace pv
