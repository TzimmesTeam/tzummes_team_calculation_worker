#include "cashflow/domain/calendar.hpp"
#include "cashflow/domain/calc.hpp"
#include "cashflow/domain/trace.hpp"
#include <algorithm>
#include <cmath>

#include <stdexcept>

using namespace std::chrono;

namespace {

constexpr double kBalanceTolerance = 1e-6;

using namespace cashflow::calendar;

double annuity_payment(double balance, double periodic_rate, size_t count) {
  if (count == 0)
    return balance;
  if (std::fabs(periodic_rate) < 1e-15)
    return balance / static_cast<double>(count);
  const double growth = std::pow(1.0 + periodic_rate, static_cast<double>(count));
  return balance * periodic_rate * growth / (growth - 1.0);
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

namespace {
void validate_deal(const DealIn &deal) {
  const Day maturity = deal.maturity;
  if (maturity <= deal.report)
    throw std::runtime_error("maturity must follow report date");
  if (deal.disc < 1 || deal.disc > 3)
    throw std::runtime_error("unsupported discriminator");
  if (deal.rate_type < 1 || deal.rate_type > 2)
    throw std::runtime_error("unsupported rate type");
  if (deal.day_conv < 1 || deal.day_conv > 3)
    throw std::runtime_error("unsupported day convention");
  if (deal.rate_type == 2 && deal.base_indicator.empty())
    throw std::runtime_error("floating rate requires a base indicator");
  auto validate = [](const auto &dates, const auto &values) {
    if (dates.size() != values.size() || !std::is_sorted(dates.begin(), dates.end()))
      throw std::invalid_argument("schedule pairs must be ordered and complete");
  };
  validate(deal.rf_dates, deal.rf_rates);
  validate(deal.rs_dates, deal.rs_rates);
  validate(deal.prin_dates, deal.prin_amounts);
  validate(deal.prepayment_dates, deal.prepayment_fractions);
  Day previous = std::max(deal.report, deal.deal_date.value_or(deal.report));
  for (size_t i = 0; i < deal.prepayment_dates.size(); ++i) {
    const auto fraction = deal.prepayment_fractions[i];
    const auto date = deal.prepayment_dates[i];
    if (!std::isfinite(fraction) || fraction <= 0 || fraction > 1 || date <= previous ||
        date >= maturity)
      throw std::invalid_argument("invalid prepayment date or fraction");
    previous = date;
  }
}

// Declaration order is settlement order within one day.
enum class Kind : unsigned char {
  Interest,
  Principal,
  Prepayment,
  Repricing,
  Subsidy,
  SubsidyRepricing
};
struct Event {
  Day date;
  Kind kind;
  size_t index;
};
using Dates = std::vector<Day>;

class Schedule {
  const DealIn &deal;
  const Rates &rates;
  const Day maturity;
  size_t schedule_limit;

  Dates resets, subsidy_fixings;

  // For a monthly MAI payment schedule, maturity is the payment for its month.
  // Never move a historical payment, an explicit date or a rate reset.
  Dates payment_dates(const Rule &rule) {
    auto dates = series(rule, maturity, start, &schedule_limit);
    if (!deal.mai || rule.period.months != 1)
      return dates;
    if (!dates.empty() && dates.back() > start &&
        year_month_day{dates.back()}.year() == year_month_day{maturity}.year() &&
        year_month_day{dates.back()}.month() == year_month_day{maturity}.month())
      dates.back() = maturity;
    else
      dates.push_back(maturity);
    return dates;
  }

  Dates regular_payments() {
    if (deal.reg_rule.period.end)
      return {maturity};
    if (deal.reg_rule.usable())
      return payment_dates(deal.reg_rule);
    if (deal.disc == 2 && deal.int_rule.usable())
      return payment_dates(deal.int_rule);
    if (deal.disc == 1)
      throw std::runtime_error("regular payment rule is required for ANN");
    return {maturity};
  }
  Dates interest_payments(const Dates &regular) {
    if (!deal.int_dates.empty())
      return close_at(sorted_unique(deal.int_dates), maturity);
    if (deal.int_rule.period.end)
      return {maturity};
    if (deal.int_rule.usable())
      return close_at(payment_dates(deal.int_rule), maturity);
    if (deal.disc == 3)
      return {maturity};
    return close_at(regular, maturity);
  }

  void build_base(const Dates &interest_dates) {
    std::vector<Day> reset_dates;
    if (deal.rate_type == 2) {
      if (!deal.rep_dates.empty())
        reset_dates = close_at(sorted_unique(deal.rep_dates), maturity);
      else if (deal.rep_rule.usable())
        reset_dates =
            close_at(series(deal.rep_rule, maturity, accrual_start, &schedule_limit), maturity);
      else if (deal.mai && deal.deal_date && !deal.rep_rule.period.end &&
               deal.base_indicator == "CBKEY1M")
        reset_dates = close_at(
            series({deal.deal_date, {1}, 0}, maturity, accrual_start, &schedule_limit), maturity);
      else
        reset_dates = interest_dates;
    }

    std::vector<Day> changes = reset_dates;
    changes.insert(changes.end(), deal.rs_dates.begin(), deal.rs_dates.end());
    changes.insert(changes.end(), deal.rf_dates.begin(), deal.rf_dates.end());
    changes = sorted_unique(changes);

    resets = reset_dates;
    resets.push_back(accrual_start);
    resets.push_back(interest_anchor);
    resets = sorted_unique(resets);

    base_steps.push_back({accrual_start, base_rate(accrual_start)});
    for (Day date : changes) {
      if (date <= accrual_start || date >= maturity)
        continue;
      base_steps.push_back({date, base_rate(date)});
      if (date > start)
        events.push_back({date, Kind::Repricing, 0});
    }
  }

  void build_subsidy() {
    const auto &subsidy = deal.sub;
    if (!subsidy.present)
      return;
    Dates subsidy_dates, subsidy_resets;
    if (subsidy.pay.period.end)
      subsidy_dates = {maturity};
    else if (subsidy.pay.usable())
      subsidy_dates = close_at(payment_dates(subsidy.pay), maturity);
    else
      throw std::runtime_error("subsidy payment rule is required");

    if (subsidy.pay.period.end)
      subsidy_anchor = start;
    else
      subsidy_anchor = last_on_or_before(subsidy_dates, start).value_or(subsidy_dates.front());

    if (subsidy.rate_type == 2)
      subsidy_resets =
          subsidy.rep.usable()
              ? close_at(series(subsidy.rep, maturity, subsidy_anchor, &schedule_limit), maturity)
              : subsidy_dates;
    subsidy_fixings = subsidy_resets;
    subsidy_fixings.push_back(subsidy_anchor);
    subsidy_fixings = sorted_unique(subsidy_fixings);

    subsidy_steps.push_back({subsidy_anchor, sub_rate(subsidy_anchor)});
    for (Day date : subsidy_resets) {
      if (date > subsidy_anchor && date < maturity)
        subsidy_steps.push_back({date, sub_rate(date)});
      if (subsidy.rep.usable() && date > start && date < maturity)
        events.push_back({date, Kind::SubsidyRepricing, 0});
    }
    for (Day date : subsidy_dates)
      if (date > subsidy_anchor)
        events.push_back({date, Kind::Subsidy, 0});
  }

  void build_prepayments(const Dates &interest_dates, bool periodic) {
    if (periodic)
      for (Day date : interest_dates)
        if (date > start && date < maturity)
          events.push_back({date, Kind::Prepayment, 0});
    for (size_t i = 0; i < deal.prepayment_dates.size(); ++i)
      events.push_back({deal.prepayment_dates[i], Kind::Prepayment, i});
  }

  void build_principal() {
    Day last = start;
    if (explicit_principal) {
      for (size_t i = 0; i < deal.prin_dates.size(); ++i) {
        const auto date = deal.prin_dates[i];
        if (date <= start || date > maturity)
          continue;
        events.push_back({date, Kind::Principal, i});
        last = date;
      }
    } else {
      for (size_t i = 0; i < installments_due.size(); ++i) {
        events.push_back({installments_due[i], Kind::Principal, i});
        last = installments_due[i];
      }
    }
    if (last < maturity)
      events.push_back({maturity, Kind::Principal, 0});
  }

public:
  const Day start;
  const bool explicit_principal;
  Day interest_anchor{}, principal_anchor{}, subsidy_anchor{}, accrual_start{};
  Dates installments_due;
  std::vector<Step> base_steps, subsidy_steps;
  std::vector<Event> events;

  Schedule(const DealIn &input, const Rates &market, size_t limit, bool periodic)
      : deal(input), rates(market), maturity(input.maturity), schedule_limit(limit),
        start(std::max(deal.report, deal.deal_date.value_or(deal.report))),
        explicit_principal(deal.disc == 3 && !deal.prin_dates.empty()), subsidy_anchor(start) {
    if (start >= maturity)
      throw std::invalid_argument("maturity must follow deal date");
    // Explicit lists share the date limit with the generated schedules.
    auto explicit_dates = deal.int_dates.size() + deal.rep_dates.size() + deal.rf_dates.size() +
                          deal.rs_dates.size() + deal.prin_dates.size() +
                          deal.prepayment_dates.size();
    if (explicit_dates > schedule_limit)
      throw FlowLimitExceeded("explicit schedule exceeds scratch budget");
    schedule_limit -= explicit_dates;

    auto regular_dates = regular_payments();
    if (regular_dates.empty())
      regular_dates.push_back(maturity);
    const auto interest_dates = interest_payments(regular_dates);
    for (Day date : regular_dates)
      if (date > start)
        installments_due.push_back(date);
    for (Day date : interest_dates)
      if (date > start)
        events.push_back({date, Kind::Interest, 0});
    const Day origin = deal.mai && !deal.accrued ? deal.deal_date.value_or(start) : start;
    interest_anchor =
        deal.accrued ? deal.report : last_on_or_before(interest_dates, start).value_or(origin);
    if (deal.mai && deal.disc == 3 && !deal.accrued && deal.int_dates.empty() &&
        deal.int_rule.period.months == 1 && deal.int_rule.start == deal.deal_date &&
        year_month_day{origin}.year() == year_month_day{interest_anchor}.year() &&
        year_month_day{origin}.month() == year_month_day{interest_anchor}.month())
      interest_anchor = origin;
    principal_anchor =
        last_on_or_before(regular_dates, start).value_or(deal.disc == 1 ? origin : start);
    accrual_start = std::min(interest_anchor, principal_anchor);

    build_base(interest_dates);
    build_subsidy();
    if (deal.mai && deal.sub.present)
      accrual_start = std::min(accrual_start, subsidy_anchor);
    build_principal();
    build_prepayments(interest_dates, periodic);
    std::stable_sort(events.begin(), events.end(), [](const Event &a, const Event &b) {
      return a.date != b.date ? a.date < b.date : a.kind < b.kind;
    });
  }
  size_t installments() const { return std::max<size_t>(1, installments_due.size()); }
  double base_rate(Day date) const {
    const auto &dates = deal.rate_type == 1 ? deal.rf_dates : deal.rs_dates;
    const auto &scheduled_rates = deal.rate_type == 1 ? deal.rf_rates : deal.rs_rates;
    const auto it = std::upper_bound(dates.begin(), dates.end(), date);
    if (it != dates.begin())
      return scheduled_rates[it - dates.begin() - 1];
    if (deal.rate_type == 1)
      return deal.rate;

    const Day reset = last_on_or_before(resets, date).value_or(accrual_start);
    if (deal.mai && reset <= deal.report && deal.current_rate && deal.current_base)
      return *deal.current_rate + *deal.current_base;
    const Day fixing = shift_day(reset, deal.lag);
    double index;
    if (auto v = rates.value(deal.base_indicator, fixing))
      index = *v;
    else if (deal.base_rate)
      index = *deal.base_rate;
    else
      throw std::runtime_error("base rate is unavailable and has no fallback");

    double spread = deal.rate;
    if (!deal.mai && rates.floating_rate_includes_index) {
      if (!deal.base_rate)
        throw std::runtime_error("all-in floating rate requires base_indicator_rate");
      spread -= *deal.base_rate;
    }
    const double multiplier = deal.mai && reset > deal.report ? deal.coeff.value_or(1) : 1;
    double r = spread + multiplier * index;
    if (deal.cap && r > *deal.cap)
      r = *deal.cap;
    if (deal.floor && r < *deal.floor)
      r = *deal.floor;
    return r;
  }
  double sub_rate(Day date) const {
    const auto &subsidy = deal.sub;
    if (subsidy.rate_type == 1)
      return subsidy.rate;
    const Day reset = last_on_or_before(subsidy_fixings, date).value_or(subsidy_anchor);
    const Day fixing = shift_day(reset, subsidy.lag);
    auto v = rates.value(subsidy.indicator, fixing);
    if (!v)
      throw std::runtime_error("subsidy indicator rate is unavailable");
    double r = subsidy.rate + subsidy.coeff * *v;
    if (subsidy.cap && r > *subsidy.cap)
      r = *subsidy.cap;
    if (subsidy.floor && r < *subsidy.floor)
      r = *subsidy.floor;
    return r;
  }
};

double period_prepayment(const DealIn &deal, const Rates &rates,
                         const PrepaymentPolicy &prepayment) {
  // A dated schedule overrides model-based payments, never stack both.
  if (!deal.prepayment_dates.empty())
    return 0;
  double smm_month;
  if (prepayment)
    smm_month = prepayment(deal.behavior);
  else if (deal.mai && deal.behavior.empty() && !deal.mai_account.empty()) {
    const auto &models = rates.prepayment.mai_account_rates;
    const auto it = models.find(deal.mai_account);
    if (it == models.end())
      return 0;
    smm_month = it->second;
  } else
    return 0;
  if (!std::isfinite(smm_month) || smm_month < 0 || smm_month > 1)
    throw std::invalid_argument("invalid monthly prepayment rate");
  const double months_per_period =
      deal.int_rule.period.months > 0
          ? deal.int_rule.period.months
          : (deal.int_rule.period.days > 0 ? deal.int_rule.period.days / 30.4 : 1.0);
  return 1.0 - std::pow(1.0 - smm_month, months_per_period);
}

class Projection {
  const DealIn &deal;
  const Schedule &plan;
  std::atomic<int64_t> *remaining;
  const Day maturity;
  const bool is_annuity;
  const double sign, years_per_period, prepay_rate;
  double balance, accrued_interest;
  double principal_interest = 0, accrued_subsidy = 0;
  Day interest_start, principal_start, subsidy_start, cursor;
  double annuity = 0, equal_part;
  std::vector<Flow> flows;

  // For ACT/ACT in MAI the denominator belongs to the coupon end year.
  // Intermediate subsidy and reset events do not change that denominator.
  Day coupon_end{};
#ifdef CASHFLOW_TRACE
  double previous_balance = deal.balance;
  double previous_rate = plan.base_rate(plan.start);
  double previous_sub_rate = deal.sub.present ? plan.sub_rate(plan.subsidy_anchor) : 0;
#endif
  void advance(Day date) {
    if (date <= cursor)
      return;
#ifdef CASHFLOW_TRACE
    trace::leg = "interest";
#endif
    const Day interest_from = std::max(cursor, plan.interest_anchor);
    if (date > interest_from) {
      const auto basis = deal.mai && deal.day_conv == 1 ? coupon_end : date;
      accrued_interest +=
          accrue(plan.base_steps, deal.day_conv, balance, interest_from, date, deal.mai, basis);
    }
#ifdef CASHFLOW_TRACE
    trace::leg = "principal_basis";
#endif
    const Day principal_from = std::max(cursor, plan.principal_anchor);
    if (date > principal_from)
      principal_interest +=
          accrue(plan.base_steps, deal.day_conv, balance, principal_from, date, deal.mai);
    if (deal.sub.present) {
#ifdef CASHFLOW_TRACE
      trace::leg = "subsidy";
#endif
      const Day subsidy_from = std::max(cursor, plan.subsidy_anchor);
      if (date > subsidy_from)
        accrued_subsidy +=
            accrue(plan.subsidy_steps, deal.day_conv, balance, subsidy_from, date, deal.mai);
    }
    cursor = date;
  }
  void emit(Flow flow) {
    // All deals in this block share one reservation, including parallel producers.
    if (remaining && remaining->fetch_sub(1, std::memory_order_relaxed) <= 0)
      throw FlowLimitExceeded("cashflow block exceeds its reserved bytes");
#ifdef CASHFLOW_TRACE
    auto &rate = (flow.type == "subsidy" || flow.type == "subsidy_repricing") ? previous_sub_rate
                                                                              : previous_rate;
    const auto old_rate = rate;
    if (flow.type == "repricing" || flow.type == "subsidy_repricing")
      rate = flow.amount;
    std::cout << "event " << flows.size() << ' ' << flow.type << ' '
              << flow.date.time_since_epoch().count() << ' ' << flow.days << ' ' << previous_balance
              << ' ' << sign * balance << ' ' << old_rate << ' ' << rate << ' ' << flow.amount
              << ' ' << annuity << '\n';
    previous_balance = sign * balance;
#endif
    flows.push_back(std::move(flow));
  }

  void pay_interest(Day date) {
    const double paid = accrued_interest;
    const auto interest_days = (date - interest_start).count();
    interest_start = date;
    accrued_interest = 0;
    if (date == maturity && std::fabs(paid) < 1e-9)
      return;
    emit({date, "interest", sign * paid, 0, interest_days});

    if (deal.mai && deal.capitalization && deal.disc == 3 && paid != 0) {
      balance += paid;
      emit({date, "principal", -sign * paid, 0, interest_days});
    }
  }

  void prepay(Day date, double fraction) {
    if (date >= maturity || balance <= kBalanceTolerance || fraction <= 0)
      return;
    const double prepaid = balance * fraction;
    balance -= prepaid;
    emit({date, "prepayment", sign * prepaid, 0, (date - principal_start).count()});
    const auto &due = plan.installments_due;
    const auto left = due.end() - std::upper_bound(due.begin(), due.end(), date);
    if (left > 0 && is_annuity)
      annuity = annuity_payment(balance, plan.base_rate(date) * years_per_period, left);
    else if (left > 0 && !plan.explicit_principal)
      equal_part = balance / double(left);
  }

  bool settle_explicit_maturity(const Event &event) {
    const Day date = event.date;
    if (deal.mai && plan.explicit_principal && deal.prin_dates[event.index] == date) {
      const auto scheduled = deal.prin_amounts[event.index];
      const double part = scheduled ? std::min(std::fabs(*scheduled), balance) : balance;
      balance -= part;
      emit({date, "principal", sign * part, 0, (date - principal_start).count()});
      principal_start = date;
      if (balance <= kBalanceTolerance) {
        balance = 0;
        emit({date, "close", 0, 0, 0});
        return true;
      }
    }
    return false;
  }
  void pay_principal(const Event &event) {
    const Day date = event.date;
    std::string type = "principal";
    double pay;
    const bool last_scheduled = event.index + 1 >= plan.installments();
    if (date == maturity) {
      if (settle_explicit_maturity(event))
        return;
      pay = balance;
      type = "close";
    } else if (plan.explicit_principal) {
      const auto amount = deal.prin_amounts[event.index];
      pay = amount ? std::min(std::fabs(*amount), balance) : balance;
    } else if (is_annuity) {
      pay = std::min(std::max(annuity - principal_interest, 0.0), balance);
    } else {
      pay = last_scheduled ? balance : std::min(equal_part, balance);
      if (last_scheduled)
        type = "close";
    }
    const auto principal_days = (date - principal_start).count();
    principal_start = date;
    principal_interest = 0;
    if (pay <= kBalanceTolerance)
      return;
    balance -= pay;
    if (std::fabs(balance) < kBalanceTolerance)
      balance = 0;
    emit({date, type, sign * pay, 0, principal_days});
    if (deal.mai && is_annuity && date < maturity && balance == 0)
      emit({date, "close", 0, 0, 0});
  }

  void reprice(Day date) {
    // Today's principal has already settled. Recalculate only future installments.
    const double rate = plan.base_rate(date);
    if (is_annuity) {
      const auto left =
          plan.installments_due.end() -
          std::upper_bound(plan.installments_due.begin(), plan.installments_due.end(), date);
      if (left > 0)
        annuity = annuity_payment(balance, rate * years_per_period, left);
    }
    emit({date, "repricing", rate, 0, (date - interest_start).count()});
  }

  void pay_subsidy(Day date) {
    const double paid = accrued_subsidy;
    const auto subsidy_days = (date - subsidy_start).count();
    subsidy_start = date;
    accrued_subsidy = 0;
    if (std::fabs(paid) < 1e-9)
      return;
    emit({date, "subsidy", sign * paid, 0, subsidy_days});
  }

  void settle(const Event &event) {
    const auto date = event.date;
    switch (event.kind) {
    case Kind::Interest:
      return pay_interest(date);
    case Kind::Principal:
      return pay_principal(event);
    case Kind::Prepayment:
      return prepay(date, prepay_rate > 0 ? prepay_rate : deal.prepayment_fractions[event.index]);
    case Kind::Repricing:
      return reprice(date);
    case Kind::Subsidy:
      return pay_subsidy(date);
    case Kind::SubsidyRepricing:
      emit({date, "subsidy_repricing", plan.sub_rate(date), 0, (date - subsidy_start).count()});
      return;
    }
  }

public:
  Projection(const DealIn &input, const Schedule &schedule, std::atomic<int64_t> *budget,
             double fraction)
      : deal(input), plan(schedule), remaining(budget), maturity(input.maturity),
        is_annuity(deal.disc == 1), sign(deal.balance < 0 ? -1.0 : 1.0),
        years_per_period(deal.reg_rule.usable() ? period_years(deal.reg_rule.period) : 1.0 / 12.0),
        prepay_rate(fraction), balance(std::fabs(deal.balance)),
        accrued_interest(deal.accrued.value_or(0.0)), interest_start(plan.interest_anchor),
        principal_start(plan.principal_anchor), subsidy_start(plan.subsidy_anchor),
        cursor(plan.accrual_start), equal_part(balance / static_cast<double>(plan.installments())) {
    if (is_annuity)
      annuity = annuity_payment(balance, plan.base_rate(plan.start) * years_per_period,
                                plan.installments());
  }

  std::vector<Flow> run() {
    size_t next = 0;
    const auto &events = plan.events;
    while (next < events.size()) {
      const Day date = events[next].date;
      if (deal.mai && deal.day_conv == 1 && coupon_end < date) {
        const auto due =
            std::find_if(events.begin() + static_cast<std::ptrdiff_t>(next), events.end(),
                         [](const Event &e) { return e.kind == Kind::Interest; });
        coupon_end = due == events.end() ? maturity : due->date;
      }
      const auto first = flows.size();
      advance(date);
      do {
        settle(events[next++]);
      } while (next < events.size() && events[next].date == date);
      // Every row for a date carries the same closing balance.
      for (size_t row = first; row < flows.size(); ++row)
        flows[row].balance_after = balance > kBalanceTolerance ? sign * balance : 0.0;
    }
    return std::move(flows);
  }
};
} // namespace
std::vector<Flow> calculate(const DealIn &deal, const Rates &rates, std::atomic<int64_t> *remaining,
                            std::size_t schedule_limit, const PrepaymentPolicy &prepayment) {

  validate_deal(deal);
  if (rates.floating_rate_includes_index) {
    for (const auto &[code, history] : rates.series())
      if (!history.empty() && history.back().first > deal.report)
        throw std::runtime_error("future fixing in market snapshot for " + code);
  }
  if (deal.balance == 0)
    return {};
  const double fraction = period_prepayment(deal, rates, prepayment);
  const Schedule schedule(deal, rates, schedule_limit, fraction > 0);
  return Projection(deal, schedule, remaining, fraction).run();
}
