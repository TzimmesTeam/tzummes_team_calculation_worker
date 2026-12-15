#pragma once
#include "cashflow/domain/calc.hpp"

namespace cashflow::calendar {
struct Step {
  Day from;
  double rate{};
};
Day add_months(Day d, int months, int dayOfMonth = 0);
Day shift_day(Day d, const Period &p);

std::vector<Day> series(const Rule &r, Day mat, Day report, std::size_t *remainingDates = nullptr);
std::vector<Day> sorted_unique(std::vector<Day> v);
std::vector<Day> close_at(std::vector<Day> v, Day mat);
std::optional<Day> last_on_or_before(const std::vector<Day> &v, Day d);
double accrue(const std::vector<Step> &steps, int convention, double balance, Day from, Day to,
              bool include_end = false, std::optional<Day> coupon_end = {});
} // namespace cashflow::calendar
