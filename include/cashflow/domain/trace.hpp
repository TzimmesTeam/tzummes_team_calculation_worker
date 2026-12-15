#pragma once
// The standalone tracer handles exactly one deal per process. The production
// worker compiles without this instrumentation.
#ifdef CASHFLOW_TRACE
#include <iostream>
namespace trace {
inline const char *leg = "interest";
inline void interval(Day from, Day to, double balance, double rate, double denominator) {
  const auto days = (to - from).count();
  std::cout << "interval " << leg << ' ' << from.time_since_epoch().count() << ' '
            << to.time_since_epoch().count() << ' ' << balance << ' ' << rate << ' ' << denominator
            << ' ' << balance * rate * double(days) / denominator << '\n';
}
} // namespace trace
#endif
