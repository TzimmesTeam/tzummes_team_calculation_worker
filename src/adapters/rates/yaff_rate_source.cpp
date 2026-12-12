#include "cashflow/adapters/rates/yaff_rate_source.hpp"

#include "cashflow/adapters/rates/file_rate_source.hpp"
#include "cashflow/adapters/rates/yaff_rate_layout.hpp"

#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace service {
namespace {

using namespace yaff_rates;

static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);

// YaFF's accessors expect an already validated buffer. Check the packed wire
// bounds before handing any message or array offset to the upstream reader.
class RatesBuffer {
public:
  explicit RatesBuffer(const std::filesystem::path &file) : file_(file) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (!input || size < 0 || size > std::numeric_limits<std::int32_t>::max())
      Invalid("reading file size");
    bytes_.resize(static_cast<std::size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char *>(bytes_.data()), size))
      Invalid("reading file contents");
  }

  Rates Decode() const {
    const auto root_position =
        Target(0, {.field = 0, .minimum = sizeof(yaff::Offset), .size = SnapshotLayout::LIMIT});
    const auto &root = yaff::ReadMessage<Snapshot>(bytes_.data());
    if (root.ReadValue<std::uint32_t>(1, 0) != kFormatV1)
      Invalid("unknown format version");
    if (Read<yaff::Offset>(root_position + SnapshotLayout::FLAT_OFFSETS[1]) == 0)
      return {};
    const auto index_position = Target(root_position, {.field = SnapshotLayout::FLAT_OFFSETS[1],
                                                       .minimum = SnapshotLayout::LIMIT,
                                                       .size = sizeof(std::uint32_t)});
    const auto series_count = ArraySize(index_position, sizeof(yaff::Offset));
    const auto *index = root.ReadLayout<SeriesArray>(2);
    const auto entries = index_position + sizeof(std::uint32_t);
    const auto index_size = series_count * sizeof(yaff::Offset);
    Rates rates;
    std::string_view previous_code;
    for (std::size_t i = 0; i < series_count; ++i) {
      const auto position = Target(
          entries,
          {.field = i * sizeof(yaff::Offset), .minimum = index_size, .size = SeriesLayout::LIMIT});
      const auto code_position = Target(position, {.field = SeriesLayout::FLAT_OFFSETS[0],
                                                   .minimum = SeriesLayout::LIMIT,
                                                   .size = sizeof(std::uint32_t)});
      const auto day_position = Target(position, {.field = SeriesLayout::FLAT_OFFSETS[1],
                                                  .minimum = SeriesLayout::LIMIT,
                                                  .size = sizeof(std::uint32_t)});
      const auto rate_position = Target(position, {.field = SeriesLayout::FLAT_OFFSETS[2],
                                                   .minimum = SeriesLayout::LIMIT,
                                                   .size = sizeof(std::uint32_t)});
      const auto code_size = ArraySize(code_position, 1);
      const auto terminator = code_position + sizeof(std::uint32_t) + code_size;
      if (Read<char>(terminator) != '\0')
        Invalid("missing rate series string terminator");
      const auto count = ArraySize(day_position, sizeof(std::int32_t));
      if (count != ArraySize(rate_position, sizeof(double)) || count == 0)
        Invalid("inconsistent date and value array lengths");

      const auto &series = index->Get(i);
      const auto code_view = series.ReadLayout<yaff::String>(1)->AsStringView();
      if (i > 0 && code_view <= previous_code)
        Invalid("rate series are not strictly ordered");
      previous_code = code_view;
      const std::string code(code_view);
      const auto *dates = series.ReadLayout<DateArray>(2);
      const auto *values = series.ReadLayout<RateArray>(3);
      auto previous_day = std::numeric_limits<std::int32_t>::min();
      for (std::size_t j = 0; j < count; ++j) {
        const auto day = dates->Get(j);
        const auto value = values->Get(j);
        if (day < previous_day || !std::isfinite(value))
          Invalid("out-of-order date or nonfinite rate");
        rates.add(code, Day{std::chrono::days(day)}, value);
        previous_day = day;
      }
    }
    return rates;
  }

private:
  [[noreturn]] void Invalid(std::string_view reason) const {
    throw std::runtime_error("YaFF rates " + file_.string() + ": " + std::string(reason));
  }

  void RequireBytes(std::size_t position, std::size_t size) const {
    if (position > bytes_.size() || size > bytes_.size() - position)
      Invalid("malformed or truncated buffer");
  }

  template <class T> T Read(std::size_t position) const {
    RequireBytes(position, sizeof(T));
    return yaff::ReadValue<T>(bytes_.data() + position);
  }

  struct TargetLayout {
    std::size_t field, minimum, size;
  };
  std::size_t Target(std::size_t base, TargetLayout layout) const {
    const auto [field, minimum, target_size] = layout;
    const auto offset = Read<yaff::Offset>(base + field);
    if (offset < minimum || offset > bytes_.size() - base)
      Invalid("offset outside buffer");
    const auto target = base + offset;
    RequireBytes(target, target_size);
    return target;
  }

  std::size_t ArraySize(std::size_t position, std::size_t element_size) const {
    const auto count = Read<std::uint32_t>(position);
    if (count > (bytes_.size() - position - sizeof(count)) / element_size)
      Invalid("array outside buffer");
    return count;
  }

  const std::filesystem::path &file_;
  std::vector<std::byte> bytes_;
};

} // namespace

Rates LoadYaffRates(const std::filesystem::path &file) { return RatesBuffer(file).Decode(); }

void WriteYaffRates(const Rates &rates, const std::filesystem::path &file) {
  yaff::Serializer serializer;
  std::vector<yaff::InternalOffset<Series>> series;
  series.reserve(rates.series().size());
  for (const auto &[code, rows] : rates.series()) {
    std::vector<std::int32_t> days;
    std::vector<double> values;
    days.reserve(rows.size());
    values.reserve(rows.size());
    for (const auto &[day, value] : rows) {
      const auto epoch_days = day.time_since_epoch().count();
      if (!std::in_range<std::int32_t>(epoch_days) || !std::isfinite(value))
        throw std::runtime_error("YaFF rates source contains an invalid date or rate");
      days.push_back(static_cast<std::int32_t>(epoch_days));
      values.push_back(value);
    }
    const auto name = serializer.SerializeString(code);
    const auto day_array = serializer.SerializeArray(days);
    const auto value_array = serializer.SerializeArray(values);
    serializer.StartFixedMessage<SeriesLayout>();
    serializer.AddField(3, value_array);
    serializer.AddField(2, day_array);
    serializer.AddField(1, name);
    series.emplace_back(serializer.FinishFixedMessage());
  }
  const auto index = serializer.SerializeArray(series);
  serializer.StartFixedMessage<SnapshotLayout>();
  serializer.AddField(2, index);
  serializer.AddField(1, kFormatV1, std::uint32_t{0});
  serializer.Finish(yaff::InternalOffset<Snapshot>(serializer.FinishFixedMessage()));

  std::ofstream output(file, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char *>(serializer.Data()),
               static_cast<std::streamsize>(serializer.Size()));
  output.close();
  if (!output)
    throw std::runtime_error("Writing YaFF rates " + file.string());
}

Rates LoadWorkerRates(const std::filesystem::path &json_file,
                      const std::filesystem::path &yaff_file, std::string *cache_error) {
  if (cache_error)
    cache_error->clear();
  if (!yaff_file.empty()) {
    try {
      return LoadYaffRates(yaff_file);
    } catch (const std::runtime_error &error) {
      if (cache_error)
        *cache_error = error.what();
    }
  }
  return JsonFileRateSource(json_file).load();
}

} // namespace service
