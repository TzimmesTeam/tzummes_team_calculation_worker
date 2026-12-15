#include "cashflow/domain/prepayment.hpp"
#include <cmath>
#include <stdexcept>

double PrepaymentModel::operator()(const std::string &model) const {
  if (revision.empty() || model.empty())
    throw std::invalid_argument("missing prepayment model or revision");
  const auto entry = monthly_rates.find(model);
  if (entry == monthly_rates.end())
    throw std::invalid_argument("unknown prepayment policy " + model + " in " + revision);
  const double rate = entry->second;
  if (!std::isfinite(rate) || rate < 0 || rate > 1)
    throw std::invalid_argument("invalid monthly prepayment rate for " + model);
  return rate;
}

// Preserve the historical monthly assumptions until calibrated rates are supplied.
double monthly_prepayment_rate(const std::string &model) {
  if (model == "PREPAYMENT_CONSUMER")
    return 0.010;
  if (model == "PREPAYMENT_AUTO")
    return 0.010;
  if (model == "PREPAYMENT_MORTGAGE")
    return 0.005;
  if (model == "PREPAYMENT_MR8_CRED")
    return 0.005;
  return 0.0;
}
