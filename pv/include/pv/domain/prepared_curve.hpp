#pragma once

#include "pv/domain/discount_math.hpp"

#include <vector>

namespace pv {

struct CurvePoint {
  long double tenor;
  long double factor;
};

// A sorted curve with precomputed coefficients for each interpolation interval.
class PreparedCurve {
public:
  explicit PreparedCurve(const std::vector<CurvePoint> &points);
  long double Factor(long double tenor) const;

private:
  struct Segment {
    long double left;
    long double factor;
    long double span;
    long double change;
  };

  const CurvePoint last_;
  std::vector<Segment> segments_;
};

} // namespace pv
