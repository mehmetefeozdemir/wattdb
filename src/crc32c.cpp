#include "wattdb/crc32c.h"

#include <array>

namespace wattdb {
namespace {

// WHY: 0x82F63B78 is the Castagnoli polynomial with its bits in reverse order
// ("reflected"), because CRC32C processes the lowest bit of each byte first.
constexpr std::uint32_t kPolynomial = 0x82F63B78U;
constexpr std::size_t kTableSize = 256;

// The table holds the CRC step for every possible byte value (0-255), so the
// main loop handles a whole byte at a time instead of one bit at a time.
// constexpr: the table is computed by the compiler, not at program start.
constexpr std::array<std::uint32_t, kTableSize> make_table() {
  std::array<std::uint32_t, kTableSize> table{};
  for (std::uint32_t byte = 0; byte < kTableSize; ++byte) {
    std::uint32_t crc = byte;
    for (int bit = 0; bit < 8; ++bit) {
      // Shift one bit out; if it was a 1, "subtract" (XOR) the polynomial.
      crc = (crc & 1U) != 0 ? (crc >> 1U) ^ kPolynomial : crc >> 1U;
    }
    table.at(byte) = crc;
  }
  return table;
}

constexpr std::array<std::uint32_t, kTableSize> kTable = make_table();

}  // namespace

std::uint32_t crc32c(std::span<const std::byte> data) noexcept {
  // WHY: starting from all ones (and flipping at the end) is part of the
  // CRC32C standard; it makes leading zero bytes change the result.
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const std::byte b : data) {
    const std::uint32_t index = (crc ^ std::to_integer<std::uint32_t>(b)) & 0xFFU;
    // index is masked to 0-255, so it is always inside the table:
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
    crc = kTable[index] ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

}  // namespace wattdb
