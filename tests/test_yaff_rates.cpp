#include "cashflow/adapters/rates/file_rate_source.hpp"
#include "cashflow/adapters/rates/yaff_rate_source.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include <unistd.h>

namespace {

class YaffRates : public testing::Test {
protected:
  void SetUp() override {
    const auto pattern = std::filesystem::temp_directory_path() / "zimmes-rates-XXXXXX";
    auto path = pattern.string();
    ASSERT_NE(mkdtemp(path.data()), nullptr);
    folder = path;
  }

  void TearDown() override {
    if (!folder.empty())
      std::filesystem::remove_all(folder);
  }

  std::filesystem::path folder;
};

void CompareRates(const Rates &expected, const Rates &actual) {
  ASSERT_EQ(expected.series().size(), actual.series().size());
  for (const auto &[code, rows] : expected.series()) {
    const auto found = actual.series().find(code);
    ASSERT_NE(found, actual.series().end());
    ASSERT_EQ(rows.size(), found->second.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
      EXPECT_EQ(rows[i].first, found->second[i].first);
      EXPECT_EQ(std::bit_cast<std::uint64_t>(rows[i].second),
                std::bit_cast<std::uint64_t>(found->second[i].second));
    }
  }
}

TEST_F(YaffRates, PreservesJsonRatesAndLookupSemantics) {
  const auto json = folder / "rates.json";
  std::ofstream(json) << R"({
    "BASE": [
      {"from": "2026-01-03", "value": -1.2345678901234567},
      {"from": "1969-12-31", "value": -0.0},
      {"from": "2026-01-03", "value": 0.20123456789012345}
    ],
    "": [{"from": "2025-01-01", "value": 1e-300}],
    "OTHER": []
  })";

  const auto source = JsonFileRateSource(json).load();
  const auto cache = folder / "rates.yaff";
  service::WriteYaffRates(source, cache);
  const auto decoded = service::LoadWorkerRates(folder / "unavailable.json", cache);
  CompareRates(source, decoded);
  EXPECT_EQ(decoded.value("BASE", Day{std::chrono::year{2026} / 1 / 4}), 0.20123456789012345);
  EXPECT_FALSE(decoded.value("BASE", Day{std::chrono::year{1969} / 12 / 30}));
}

TEST_F(YaffRates, RejectsInvalidCacheAndLoadsJson) {
  const auto json = std::filesystem::path(ZIMMES_RATES_FIXTURE);
  const auto source = JsonFileRateSource(json).load();
  const auto cache = folder / "rates.yaff";
  std::string fallback;
  CompareRates(source, service::LoadWorkerRates(json, {}, &fallback));
  EXPECT_TRUE(fallback.empty());
  CompareRates(source, service::LoadWorkerRates(json, cache, &fallback));
  EXPECT_FALSE(fallback.empty());

  service::WriteYaffRates(source, cache);
  CompareRates(source, service::LoadWorkerRates(json, cache, &fallback));
  EXPECT_TRUE(fallback.empty());
  std::filesystem::resize_file(cache, std::filesystem::file_size(cache) - 1);
  EXPECT_THROW(service::LoadYaffRates(cache), std::runtime_error);
  CompareRates(source, service::LoadWorkerRates(json, cache, &fallback));
  EXPECT_FALSE(fallback.empty());

  service::WriteYaffRates(source, cache);
  std::fstream invalid_offset(cache, std::ios::in | std::ios::out | std::ios::binary);
  invalid_offset.write("\xff\xff\xff\xff", 4);
  invalid_offset.close();
  EXPECT_THROW(service::LoadYaffRates(cache), std::runtime_error);
}

TEST_F(YaffRates, SupportsEmptyRates) {
  const auto cache = folder / "empty.yaff";
  service::WriteYaffRates(Rates{}, cache);
  EXPECT_TRUE(service::LoadYaffRates(cache).series().empty());
}

TEST_F(YaffRates, DISABLED_MeasureStartupLoad) {
  const auto json = std::filesystem::path(ZIMMES_RATES_FIXTURE);
  const auto source = JsonFileRateSource(json).load();
  const auto cache = folder / "rates.yaff";
  service::WriteYaffRates(source, cache);

  constexpr int samples = 1001;
  using Clock = std::chrono::steady_clock;
  std::vector<double> json_us, cache_us;
  const auto measure = [&](auto load, auto &timings) {
    const auto start = Clock::now();
    const auto rates = load();
    timings.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    EXPECT_EQ(rates.series().size(), source.series().size());
  };
  for (int i = 0; i < samples; ++i) {
    if (i % 2 == 0)
      measure([&] { return JsonFileRateSource(json).load(); }, json_us);
    measure([&] { return service::LoadYaffRates(cache); }, cache_us);
    if (i % 2 != 0)
      measure([&] { return JsonFileRateSource(json).load(); }, json_us);
  }
  std::sort(json_us.begin(), json_us.end());
  std::sort(cache_us.begin(), cache_us.end());
  std::cout << "Worker rates startup, median of " << samples
            << " loads with warm filesystem cache\n"
            << "  JSON: " << std::filesystem::file_size(json) << " bytes, " << json_us[samples / 2]
            << " us\n"
            << "  YaFF: " << std::filesystem::file_size(cache) << " bytes, "
            << cache_us[samples / 2] << " us\n";
}

} // namespace
