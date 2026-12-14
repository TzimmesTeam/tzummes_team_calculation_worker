#include "cashflow/adapters/rates/file_rate_source.hpp"
#include "cashflow/adapters/rates/yaff_rate_source.hpp"

#include <iostream>

int main(int argc, char **argv) {
  if (argc != 3) {
    std::cerr << "Usage: rates_to_yaff INPUT.json OUTPUT.yaff\n";
    return 2;
  }
  try {
    service::WriteYaffRates(JsonFileRateSource(argv[1]).load(), argv[2]);
  } catch (const std::exception &error) {
    std::cerr << "Convert rates to YaFF: " << error.what() << '\n';
    return 1;
  }
}
