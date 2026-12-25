#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
namespace pv {
constexpr double kDecimalScale = 1e8;
constexpr double kMaxExactInteger = 0x1p52;
// Covers conversion of the factor to double, both product roundings on the
// reference path, the SIMD multiplication, and scaling to decimal units.
constexpr double kRoundingError = 8 * std::numeric_limits<double>::epsilon();
constexpr auto kFixed = std::chars_format::fixed;

inline std::string_view FormatFixed(double value, int digits, char *begin, char *end) {
  const auto formatted = std::to_chars(begin, end, value, kFixed, digits);
  return {begin, static_cast<std::size_t>(formatted.ptr - begin)};
}

// The buffer fits any finite double in fixed notation and all supported
// decimal precisions. charconv uses the same fixed rounding independent of
// locale as the Go input writer and the historical C++ output stream.
using DecimalBuffer = std::array<char, std::numeric_limits<double>::max_exponent10 + 32>;

inline long double NormalizeCurveValue(double value, int digits, std::string &key) {
  DecimalBuffer text;
  const auto decimal = FormatFixed(value, digits, text.data(), text.data() + text.size());
  key.append(decimal);
  long double result{};
  std::from_chars(decimal.data(), decimal.data() + decimal.size(), result, kFixed);
  return result;
}

template <class DecimalFloat = double> double RoundEight(double value) {
  // At this magnitude the distance to the nearest binary rounding boundary
  // exceeds the largest change from rounding to eight decimal places.
  if (std::abs(value) >= 0x1p27 || !std::isfinite(value))
    return value;

  const double scaled = value * kDecimalScale;
  const double integral = std::round(scaled);
  if (std::abs(scaled) < kMaxExactInteger &&
      std::abs(scaled - integral) + std::abs(scaled) * kRoundingError < 0.5) {
    return static_cast<double>(static_cast<DecimalFloat>(integral) /
                               static_cast<DecimalFloat>(kDecimalScale));
  }

  DecimalBuffer text;
  const auto decimal = FormatFixed(value, 8, text.data(), text.data() + text.size());
  DecimalFloat rounded{};
  std::from_chars(decimal.data(), decimal.data() + decimal.size(), rounded, kFixed);
  return static_cast<double>(rounded);
}

} // namespace pv
