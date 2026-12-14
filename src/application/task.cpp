#include "cashflow/application/task.hpp"
#include <charconv>
namespace service {
std::array<uint8_t, 16> uuid_bytes(std::string_view value) {
  if (value.size() != 36 || value[8] != '-' || value[13] != '-' || value[18] != '-' ||
      value[23] != '-')
    throw InputError("invalid UUID");
  std::array<uint8_t, 16> bytes{};
  size_t offset = 0;
  for (auto &byte : bytes) {
    if (value[offset] == '-' && (offset == 8 || offset == 13 || offset == 18 || offset == 23))
      ++offset;
    unsigned number = 0;
    const auto *start = value.data() + offset;
    const auto [end, error] = std::from_chars(start, start + 2, number, 16);
    if (error != std::errc{} || end != start + 2)
      throw InputError("invalid UUID");
    byte = static_cast<uint8_t>(number);
    offset += 2;
  }
  return bytes;
}

} // namespace service
