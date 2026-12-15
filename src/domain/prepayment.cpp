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
