#include "cashflow/domain/calendar.hpp"
#include "cashflow/domain/calc.hpp"
#include <algorithm>
#include <cmath>

#include <stdexcept>

using namespace std::chrono;

namespace {

const double kEps = 1e-6;

using namespace cashflow::calendar;
double annuity_payment(double balance, double yearRate, double periodYears, size_t n) {
  if (n == 0)
    return balance;
  double r = yearRate * periodYears;
  if (std::fabs(r) < 1e-15)
    return balance / double(n);
  double pw = std::pow(1.0 + r, double(n));
  return balance * r * pw / (pw - 1.0);
}

double period_years(const Period &p) {
  if (p.months != 0)
    return p.months / 12.0;
  if (p.days != 0)
    return p.days / 365.0;
  return 1.0 / 12.0;
}

} // namespace

Period period_from_code(long long code) {
  if (code < -2147483648LL || code > 2147483647LL || code == 1000000)
    throw std::invalid_argument("invalid period code");
  Period p;
  if (code < 0) {
    p = period_from_code(-code);
    p.months = -p.months;
    p.days = -p.days;
    p.end = false;
    return p;
  }
  if (code == 0)
    p.end = true;
  else if (code < 1000000)
    p.months = int(code);
  else
    p.days = int(code - 1000000);
  return p;
}

std::vector<Flow> calculate(const DealIn &d, const Rates &rates, std::atomic<int64_t> *remaining,
                            std::size_t scheduleLimit, PrepaymentPolicy prepayment) {

  const Day mat = d.maturity;
  if (mat <= d.report)
    throw std::runtime_error("maturity must follow report date");
  if (d.disc < 1 || d.disc > 3)
    throw std::runtime_error("unsupported discriminator");
  if (d.rate_type < 1 || d.rate_type > 2)
    throw std::runtime_error("unsupported rate type");
  if (d.day_conv < 1 || d.day_conv > 3)
    throw std::runtime_error("unsupported day convention");
  if (d.rate_type == 2 && d.base_indicator.empty())
    throw std::runtime_error("floating rate requires a base indicator");
  auto validate = [](const auto &dates, const auto &values) {
    if (dates.size() != values.size() || !std::is_sorted(dates.begin(), dates.end()))
      throw std::invalid_argument("schedule pairs must be ordered and complete");
  };
  validate(d.rf_dates, d.rf_rates);
  validate(d.rs_dates, d.rs_rates);
  validate(d.prin_dates, d.prin_amounts);
  if (d.balance == 0)
    return {};

  const bool ann = d.disc == 1;
  const bool simple = d.disc == 3;
  const bool explicit_principal = simple && !d.prin_dates.empty();
  const double sign = d.balance < 0 ? -1.0 : 1.0;
  const double start_balance = std::fabs(d.balance);

  // дата, с которой сделка учитывается
  const Day S = (d.deal_date && *d.deal_date > d.report) ? *d.deal_date : d.report;

  if (S >= mat)
    throw std::invalid_argument("maturity must follow deal date");
  // Explicit lists share the date limit with the generated schedules.
  auto explicitDates = d.int_dates.size() + d.rep_dates.size() + d.rf_dates.size() +
                       d.rs_dates.size() + d.prin_dates.size();
  if (explicitDates > scheduleLimit)
    throw FlowLimitExceeded("explicit schedule exceeds scratch budget");
  scheduleLimit -= explicitDates;
  // расписания
  std::vector<Day> reg;
  if (d.reg_rule.period.end)
    reg = {mat};
  else if (d.reg_rule.usable())
    reg = series(d.reg_rule, mat, S, &scheduleLimit);
  else if (d.disc == 2 && d.int_rule.usable())
    reg = series(d.int_rule, mat, S, &scheduleLimit);
  else if (!ann)
    reg = {mat};
  else
    throw std::runtime_error("regular payment rule is required for ANN");
  if (reg.empty())
    reg = {mat};

  std::vector<Day> ints; // проценты
  if (!d.int_dates.empty())
    ints = close_at(sorted_unique(d.int_dates), mat);
  else if (d.int_rule.period.end)
    ints = {mat};
  else if (d.int_rule.usable())
    ints = close_at(series(d.int_rule, mat, S, &scheduleLimit), mat);
  else if (simple)
    ints = {mat};
  else
    ints = close_at(reg, mat);

  std::vector<Day> sched;
  for (Day x : reg)
    if (x > S)
      sched.push_back(x);
  const size_t n_sched = std::max<size_t>(1, sched.size());

  const Day anchorI = d.accrued ? d.report : last_on_or_before(ints, S).value_or(S);
  const Day anchorR = last_on_or_before(reg, S).value_or(S);
  const Day t0 = std::min(anchorI, anchorR);

  std::vector<Day> rep;
  if (d.rate_type == 2) {
    if (!d.rep_dates.empty())
      rep = close_at(sorted_unique(d.rep_dates), mat);
    else if (d.rep_rule.usable())
      rep = close_at(series(d.rep_rule, mat, t0, &scheduleLimit), mat);
    else
      rep = ints;
  }

  std::vector<Day> changes = rep;
  changes.insert(changes.end(), d.rs_dates.begin(), d.rs_dates.end());
  changes.insert(changes.end(), d.rf_dates.begin(), d.rf_dates.end());
  changes = sorted_unique(changes);

  std::vector<Day> resets = rep;
  resets.push_back(t0);
  resets.push_back(anchorI);
  resets = sorted_unique(resets);

  auto base_rate = [&](Day t) -> double {
    const auto &dates = d.rate_type == 1 ? d.rf_dates : d.rs_dates;
    const auto &ratesByDate = d.rate_type == 1 ? d.rf_rates : d.rs_rates;
    const auto it = std::upper_bound(dates.begin(), dates.end(), t);
    if (it != dates.begin())
      return ratesByDate[it - dates.begin() - 1];
    if (d.rate_type == 1)
      return d.rate;

    const Day reset = last_on_or_before(resets, t).value_or(t0);
    const Day fixing = shift_day(reset, d.lag);
    double index;
    if (auto v = rates.value(d.base_indicator, fixing))
      index = *v;
    else if (d.base_rate)
      index = *d.base_rate;
    else
      throw std::runtime_error("base rate is unavailable and has no fallback");

    double r = d.rate + index;
    if (d.cap && r > *d.cap)
      r = *d.cap;
    if (d.floor && r < *d.floor)
      r = *d.floor;
    return r;
  };

  std::vector<Step> base_steps{{t0, base_rate(t0)}};
  std::vector<Day> chg;
  for (Day x : changes)
    if (x > t0 && x < mat) {
      chg.push_back(x);
      base_steps.push_back({x, base_rate(x)});
    }

  const SubsidyIn &s = d.sub;
  std::vector<Day> sub_pay, sub_rep, sub_resets;
  Day anchorS = S;
  std::vector<Step> sub_steps;
  if (s.present) {
    if (s.pay.period.end)
      sub_pay = {mat};
    else if (s.pay.usable())
      sub_pay = close_at(series(s.pay, mat, S, &scheduleLimit), mat);
    else
      throw std::runtime_error("subsidy payment rule is required");

    if (s.pay.period.end)
      anchorS = S;
    else
      anchorS = last_on_or_before(sub_pay, S).value_or(sub_pay.front());

    if (s.rate_type == 2)
      sub_rep =
          s.rep.usable() ? close_at(series(s.rep, mat, anchorS, &scheduleLimit), mat) : sub_pay;
    sub_resets = sub_rep;
    sub_resets.push_back(anchorS);
    sub_resets = sorted_unique(sub_resets);
  }

  auto sub_rate = [&](Day t) -> double {
    if (s.rate_type == 1)
      return s.rate;
    const Day reset = last_on_or_before(sub_resets, t).value_or(anchorS);
    const Day fixing = shift_day(reset, s.lag);
    auto v = rates.value(s.indicator, fixing);
    if (!v)
      throw std::runtime_error("subsidy indicator rate is unavailable");
    double r = s.rate + s.coeff * *v;
    if (s.cap && r > *s.cap)
      r = *s.cap;
    if (s.floor && r < *s.floor)
      r = *s.floor;
    return r;
  };

  if (s.present) {
    sub_steps.push_back({anchorS, sub_rate(anchorS)});
    for (Day x : sub_rep)
      if (x > anchorS && x < mat)
        sub_steps.push_back({x, sub_rate(x)});
  }

  std::vector<Day> sub_chg;
  if (s.present && s.rate_type == 2 && s.rep.usable()) {
    for (Day x : sub_rep)
      if (x > S && x < mat)
        sub_chg.push_back(x);
  }

  std::vector<Day> prin; // даты платежей долга
  std::vector<std::optional<double>> prin_sum;
  if (explicit_principal) {
    if (d.prin_amounts.size() != d.prin_dates.size() || d.prin_amounts.empty())
      throw std::runtime_error("principal dates and amounts must match");
    for (size_t i = 0; i < d.prin_dates.size(); ++i) {
      if (d.prin_dates[i] <= S || d.prin_dates[i] > mat)
        continue;
      prin.push_back(d.prin_dates[i]);
      prin_sum.push_back(d.prin_amounts[i]);
    }
    if (prin.empty() || prin.back() < mat) {
      prin.push_back(mat);
      prin_sum.push_back(std::nullopt);
    }
  } else {
    prin = sched;
    if (prin.empty() || prin.back() < mat)
      prin.push_back(mat);
    prin_sum.assign(prin.size(), std::nullopt);
  }

  const double period_yrs = d.reg_rule.usable() ? period_years(d.reg_rule.period) : 1.0 / 12.0;
  double equal_part = start_balance / double(n_sched);

  const double months_per_period =
      d.int_rule.period.months > 0
          ? d.int_rule.period.months
          : (d.int_rule.period.days > 0 ? d.int_rule.period.days / 30.4 : 1.0);
  const double smm_month = prepayment(d.behavior);
  const double prepay_rate = 1.0 - std::pow(1.0 - smm_month, months_per_period);

  // kind: 0 проценты, 1 тело, 2 репрайсинг основного долга, 3 выплата субсидии,
  // 4 репрайсинг субсидии
  struct Event {
    Day date;
    int kind;
    size_t index;
  };

  std::vector<Event> events;
  for (size_t i = 0; i < ints.size(); ++i)
    if (ints[i] > S)
      events.push_back({ints[i], 0, i});
  for (size_t j = 0; j < prin.size(); ++j)
    events.push_back({prin[j], 1, j});
  for (size_t k = 0; k < chg.size(); ++k)
    if (chg[k] > S)
      events.push_back({chg[k], 2, k});
  if (s.present)
    for (size_t i = 0; i < sub_pay.size(); ++i)
      if (sub_pay[i] > anchorS)
        events.push_back({sub_pay[i], 3, i});
  for (size_t k = 0; k < sub_chg.size(); ++k)
    events.push_back({sub_chg[k], 4, k});
  std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) {
    return a.date != b.date ? a.date < b.date : a.kind < b.kind;
  });

  double balance = start_balance;
  double accInterest = d.accrued.value_or(0.0);
  double accPrincipal = 0;
  double accSubsidy = 0;
  Day interestStart = anchorI, principalStart = anchorR, subsidyStart = anchorS;
  Day cursor = t0;

  auto advance = [&](Day t) {
    if (t <= cursor)
      return;
    const Day fromI = std::max(cursor, anchorI);
    if (t > fromI)
      accInterest += accrue(base_steps, d.day_conv, balance, fromI, t);
    const Day fromR = std::max(cursor, anchorR);
    if (t > fromR)
      accPrincipal += accrue(base_steps, d.day_conv, balance, fromR, t);
    if (s.present) {
      const Day fromS = std::max(cursor, anchorS);
      if (t > fromS)
        accSubsidy += accrue(sub_steps, d.day_conv, balance, fromS, t);
    }
    cursor = t;
  };

  double annuity = ann ? annuity_payment(start_balance, base_rate(S), period_yrs, n_sched) : 0;
  std::vector<Flow> flows;
  auto emit = [&](Flow flow) {
    // All deals in this block share one reservation, including parallel producers.
    if (remaining && remaining->fetch_sub(1, std::memory_order_relaxed) <= 0)
      throw FlowLimitExceeded("cashflow block exceeds its reserved bytes");
    flows.push_back(std::move(flow));
  };
  size_t i = 0;
  while (i < events.size()) {
    const Day t = events[i].date;
    const size_t firstRow = flows.size();
    for (; i < events.size() && events[i].date == t; ++i) {
      const Event &e = events[i];
      advance(t);

      if (e.kind == 0) {
        const double paid = accInterest;
        const auto interestDays = (t - interestStart).count();
        interestStart = t;
        accInterest = 0;
        if (t == mat && std::fabs(paid) < 1e-9)
          continue;
        emit({t, "interest", sign * paid, 0, interestDays});

        if (prepay_rate > 0 && t < mat && balance > kEps) {
          const double prepaid = balance * prepay_rate;
          balance -= prepaid;
          emit({t, "prepayment", sign * prepaid, 0, interestDays});
          const auto left = sched.end() - std::lower_bound(sched.begin(), sched.end(), t);
          if (left > 0 && ann)
            annuity = annuity_payment(balance, base_rate(t), period_yrs, left);
          if (left > 0 && !ann && !explicit_principal)
            equal_part = balance / double(left);
        }
      } else if (e.kind == 1) {
        std::string type = "principal";
        double pay;
        const bool last_scheduled = e.index + 1 >= n_sched;
        if (t == mat) {
          pay = balance;
          type = "close";
        } else if (explicit_principal) {
          pay = prin_sum[e.index] ? std::min(std::fabs(*prin_sum[e.index]), balance) : balance;
        } else if (ann) {
          pay = std::min(std::max(annuity - accPrincipal, 0.0), balance);
        } else {
          pay = last_scheduled ? balance : std::min(equal_part, balance);
          if (last_scheduled)
            type = "close";
        }
        const auto principalDays = (t - principalStart).count();
        principalStart = t;
        accPrincipal = 0;
        if (pay <= kEps)
          continue;
        balance -= pay;
        if (std::fabs(balance) < kEps)
          balance = 0;
        emit({t, type, sign * pay, 0, principalDays});
      } else if (e.kind == 2) {
        const Day x = chg[e.index];
        const double rate = base_rate(x);
        if (ann) {
          const auto left = sched.end() - std::upper_bound(sched.begin(), sched.end(), x);
          if (left > 0)
            annuity = annuity_payment(balance, rate, period_yrs, left);
        }
        emit({x, "repricing", rate, 0, (x - interestStart).count()});
      } else if (e.kind == 3) {
        const double paid = accSubsidy;
        const auto subsidyDays = (t - subsidyStart).count();
        subsidyStart = t;
        accSubsidy = 0;
        if (std::fabs(paid) < 1e-9)
          continue;
        emit({t, "subsidy", sign * paid, 0, subsidyDays});
      } else {
        const Day x = sub_chg[e.index];
        emit({x, "subsidy_repricing", sub_rate(x), 0, (x - subsidyStart).count()});
      }
    }
    for (size_t k = firstRow; k < flows.size(); ++k)
      flows[k].balance_after = balance > kEps ? sign * balance : 0.0;
  }
  return flows;
}