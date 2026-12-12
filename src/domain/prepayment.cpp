#include "cashflow/domain/prepayment.hpp"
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
