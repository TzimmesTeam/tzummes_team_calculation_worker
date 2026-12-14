#pragma once

#include <yaff/yaff.h>

#include <array>
#include <cstdint>

namespace service::yaff_rates {

// v1 root: uint32 format tag, repeated Series offsets.
// Series: string code, repeated int32 calendar days since Unix epoch,
// repeated double rate values. Dates and values are parallel arrays.
constexpr std::uint32_t kFormatV1 = 0x31524659;

struct SnapshotLayout {
  static constexpr std::array<yaff::FieldOffset, 3> FLAT_OFFSETS = {0, 4, 8};
  static constexpr std::size_t LIMIT = FLAT_OFFSETS.back();
};

struct SeriesLayout {
  static constexpr std::array<yaff::FieldOffset, 4> FLAT_OFFSETS = {0, 4, 8, 12};
  static constexpr std::size_t LIMIT = FLAT_OFFSETS.back();
};

using Snapshot = yaff::FixedMessage<SnapshotLayout>;
using Series = yaff::FixedMessage<SeriesLayout>;
using SeriesArray = yaff::Array<yaff::InternalOffset<Series>>;
using DateArray = yaff::Array<std::int32_t>;
using RateArray = yaff::Array<double>;

} // namespace service::yaff_rates
