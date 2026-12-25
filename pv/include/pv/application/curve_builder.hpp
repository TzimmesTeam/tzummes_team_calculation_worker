#pragma once
#include "pv/domain/prepared_curve.hpp"
#include <cstdint>
#include <map>
#include <memory>
#include <string>
namespace pv {
struct CurveQuote {
  int32_t bucket;
  float tenor_years;
  std::string scenario;
  double factor_percent;
};

struct Scenario {
  std::string code;
  PreparedCurve curve;
};

class PreparedCurves {
public:
  std::vector<Scenario> scenarios;
};

class CurveBuilder {
public:
  void add(const CurveQuote &quote);
  std::shared_ptr<const PreparedCurves> finish() const;

private:
  // Duplicate rows and equal rounded tenors use the ordering of the
  // historical curve reader, which keyed normalized rows by their input text.
  std::map<std::string, std::map<std::string, CurvePoint>> ordered_;
};
} // namespace pv
