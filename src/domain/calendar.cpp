#include "cashflow/domain/calendar.hpp"
#include "cashflow/domain/trace.hpp"
#include <algorithm>
namespace cashflow::calendar {
using namespace std::chrono;
Day add_months(Day d, int months, int dayOfMonth) {
  year_month_day ymd{d};
  int64_t total = int64_t(int(ymd.year())) * 12 + int(unsigned(ymd.month())) - 1 + months;
  if (total < 12 || total >= 120000)
    throw std::invalid_argument("calendar overflow");
  year y{int(total / 12)};
  month m{unsigned(total % 12 + 1)};
  unsigned last = unsigned(year_month_day_last{y, month_day_last{m}}.day());
  unsigned wanted =
      dayOfMonth == 0 ? unsigned(ymd.day()) : (dayOfMonth < 0 ? last : unsigned(dayOfMonth));
  return Day{year_month_day{y, m, day{std::min(wanted, last)}}};
}

Day shift_day(Day d, const Period &p) {
  if (p.months != 0)
    d = add_months(d, p.months);
  return d + days{p.days};
}

static int month_index(Day d) {
  year_month_day date{d};
  return int(date.year()) * 12 + int(unsigned(date.month()));
}

// Keep the prior anchor without materializing the full history.
std::vector<Day> series(const Rule &r, Day mat, Day report, std::size_t *remainingDates) {
  if (!r.start)
    throw std::invalid_argument("schedule start is required");
  const Day start = *r.start;
  const bool monthly = r.period.months != 0;
  const auto step = monthly ? r.period.months : r.period.days;
  if (step <= 0)
    throw std::invalid_argument("schedule step must be positive");
  if (start > mat)
    return {};
  auto offset = [&](Day d) -> int64_t {
    return monthly ? month_index(d) - month_index(start) : (d - start).count();
  };
  const auto last = offset(mat) / step;
  const auto first = std::max<int64_t>(0, offset(report) / step - 1);
  std::vector<Day> out;
  for (auto i = first; i <= last; ++i) {
    const auto delta = i * step;
    Day date = monthly ? add_months(start, static_cast<int>(delta), r.day) : start + days{delta};
    if (date > mat)
      break;
    if (date < start)
      continue;
    if (out.size() >= 100000)
      throw std::length_error("schedule exceeds 100000 dates");
    if (remainingDates) {
      if (!*remainingDates)
        throw FlowLimitExceeded("schedule scratch budget exhausted");
      --*remainingDates;
    }
    out.push_back(date);
  }
  return out;
}
std::vector<Day> sorted_unique(std::vector<Day> v) {
  std::sort(v.begin(), v.end());
  v.erase(std::unique(v.begin(), v.end()), v.end());
  return v;
}

std::vector<Day> close_at(std::vector<Day> v, Day mat) {
  v.erase(std::remove_if(v.begin(), v.end(), [&](Day d) { return d > mat; }), v.end());
  if (v.empty() || v.back() < mat)
    v.push_back(mat);
  return v;
}

// последняя дата <= d в отсортированном списке
std::optional<Day> last_on_or_before(const std::vector<Day> &v, Day d) {

  auto it = std::upper_bound(v.begin(), v.end(), d);
  if (it == v.begin())
    return {};
  return *std::prev(it);
}
double accrue(const std::vector<Step> &steps, int convention, double balance, Day from, Day to,
              bool include_end, std::optional<Day> coupon_end) {
  auto next = std::upper_bound(steps.begin(), steps.end(), from,
                               [](Day d, const Step &step) { return d < step.from; });
  // MAI accrues (from, to]. Keep rate reset dates unchanged.
  const days shift{include_end && convention == 2 ? 1 : 0};
  double sum = 0;
  while (from < to) {
    Day end = next == steps.end() ? to : std::min(next->from, to);
    const auto year = year_month_day{from + shift}.year();
    if (convention == 2)
      end = std::min(end, Day{(year + years{1}) / January / 1} - shift);
    const auto basis = convention == 1 ? year_month_day{coupon_end.value_or(end)}.year() : year;
    const auto denominator = convention != 3 && basis.is_leap() ? 366. : 365.;
    const auto rate = next == steps.begin() ? steps.front().rate : std::prev(next)->rate;
#ifdef CASHFLOW_TRACE
    trace::interval(from, end, balance, rate, denominator);
#endif
    sum += balance * rate * double((end - from).count()) / denominator;
    from = end;
    if (next != steps.end() && next->from == from)
      ++next;
  }
  return sum;
}
} // namespace cashflow::calendar
