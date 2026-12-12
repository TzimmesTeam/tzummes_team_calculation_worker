#pragma once
#include "cashflow/domain/rates.hpp"

class RateSource {
public:
  virtual ~RateSource() = default;
  virtual Rates load() = 0;
};