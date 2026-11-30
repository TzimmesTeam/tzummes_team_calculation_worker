#include "parse.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "core/util.hpp"

namespace {

    Rule make_rule(const std::string& start, const std::string& period,
        const std::string& day, const char* name) {
        Rule r;
        r.start = util::opt_day(start, name);
        if (!period.empty())
            r.period = period_from_code(util::to_int(period, name));
        if (!day.empty())
            r.day = int(util::to_int(day, name));
        return r;
    }

    void rate_pairs(const std::string& dates, const std::string& values,
        std::vector<Day>& outDates, std::vector<double>& outValues) {
        auto ds = util::items(dates), vs = util::items(values);
        if (ds.size() != vs.size())
            throw std::runtime_error("");
        std::vector<std::pair<Day, double>> pairs;
        for (size_t i = 0; i < ds.size(); ++i)
            pairs.push_back({ util::day_from_seconds(util::to_int(ds[i], "date")),
                             util::to_num(vs[i], "rate") });
        std::sort(pairs.begin(), pairs.end(),
            [](auto& a, auto& b) { return a.first < b.first; });
        for (auto& p : pairs) {
            outDates.push_back(p.first);
            outValues.push_back(p.second);
        }
    }

} // namespace

DealIn parse_deal(const std::vector<std::string>& f) {
    if (f.size() != 46)
        throw std::runtime_error("");
    DealIn d;
    d.id = util::to_int(f[0], "deal_id");
    d.report = util::day_from_seconds(util::to_int(f[1], "report_dttm"));
    d.maturity = util::day_from_seconds(util::to_int(f[2], "maturity_dttm"));
    d.deal_date = util::opt_day(f[3], "deal_dttm");
    d.disc = int(util::to_int(f[4], "discriminator"));
    d.rate_type = int(util::to_int(f[5], "rate_type_cd"));
    d.rate = util::to_num(f[6], "interest_rate");
    d.base_rate = util::opt_num(f[7], "base_indicator_rate");
    d.base_indicator = f[8];
    d.int_rule = make_rule(f[9], f[10], f[11], "interest_payment_rule");
    d.day_conv = int(util::to_int(f[12], "day_convention_cd"));
    d.reg_rule = make_rule(f[13], f[14], f[15], "regular_payment_rule");
    d.rep_rule = make_rule(f[16], f[17], f[18], "repricing_rule");
    d.accrued = util::opt_num(f[19], "accrued_interest");
    d.balance = util::to_num(f[20], "current_principal_amt");
    d.int_dates = util::day_list(f[21], "interest_payment");
    d.prin_dates = util::day_list(f[22], "principal_payment_dates");
    for (auto& t : util::items(f[23]))
        d.prin_amounts.push_back(
            t.empty() ? std::nullopt
            : std::optional<double>(
                util::to_num(t, "principal_payment_amounts")));
    d.rep_dates = util::day_list(f[24], "repricing_dttm_schedule");
    rate_pairs(f[25], f[26], d.rs_dates, d.rs_rates);
    rate_pairs(f[27], f[28], d.rf_dates, d.rf_rates);
    d.cap = util::opt_num(f[29], "cap");
    d.floor = util::opt_num(f[30], "floor");
    if (!f[31].empty())
        d.lag = period_from_code(util::to_int(f[31], "indicator_lag_cd"));
    d.behavior = f[45];

    if (!f[32].empty()) {
        SubsidyIn s;
        s.present = true;
        s.rate_type = int(util::to_int(f[32], "sub_rate_type_cd"));
        s.rate = util::to_num(f[33], "sub_interest_rate");
        s.indicator = f[34];
        s.coeff = util::opt_num(f[35], "sub_coeff_index").value_or(1.0);
        s.pay = make_rule(f[36], f[37], f[38], "sub_payment_rule");
        s.rep = make_rule(f[39], f[40], f[41], "sub_repricing_rule");
        s.cap = util::opt_num(f[42], "sub_cap");
        s.floor = util::opt_num(f[43], "sub_floor");
        if (!f[44].empty())
            s.lag = period_from_code(util::to_int(f[44], "sub_indicator_lag_cd"));
        d.sub = s;
    }
    return d;
}