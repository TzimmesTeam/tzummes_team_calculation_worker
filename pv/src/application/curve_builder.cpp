#include "pv/application/curve_builder.hpp"
#include "pv/domain/rounding.hpp"
#include <algorithm>

namespace pv {
void CurveBuilder::add(const CurveQuote &quote) {
  // The key reproduces the ordering and deduplication of decimal source rows.
  std::string key = std::to_string(quote.bucket) + ';';
  const auto tenor = NormalizeCurveValue(quote.tenor_years, 4, key);
  key += ';';
  key += quote.scenario;
  key += ';';
  const auto factor = NormalizeCurveValue(quote.factor_percent / 100.0, 10, key);
  ordered_[quote.scenario].insert_or_assign(std::move(key), CurvePoint{tenor, factor});
}

std::shared_ptr<const PreparedCurves> CurveBuilder::finish() const {
  auto prepared = std::make_shared<PreparedCurves>();
  prepared->scenarios.reserve(ordered_.size());
  for (const auto &[code, rows] : ordered_) {
    std::vector<CurvePoint> points;
    points.reserve(rows.size());
    for (const auto &[key, point] : rows)
      points.push_back(point);
    std::sort(points.begin(), points.end(),
              [](const auto &a, const auto &b) { return a.tenor < b.tenor; });

    prepared->scenarios.push_back({code, PreparedCurve(points)});
  }
  return prepared;
}
} // namespace pv
