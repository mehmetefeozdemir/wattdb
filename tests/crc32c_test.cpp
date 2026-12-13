#include "wattdb/crc32c.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

namespace wattdb {
namespace {

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char c : text) {
    bytes.push_back(static_cast<std::byte>(c));
  }
  return bytes;
}

std::vector<std::byte> repeated(std::uint8_t value, std::size_t count) {
  // WHY: a named variable instead of `return {count, value};`, which would
  // read like a vector holding the two elements `count` and `value`.
  std::vector<std::byte> bytes(count, static_cast<std::byte>(value));
  return bytes;
}

TEST(Crc32cTest, EmptyInputGivesZero) { EXPECT_EQ(crc32c({}), 0U); }

TEST(Crc32cTest, MatchesPublishedCheckValue) {
  // The standard check value for CRC32C: the checksum of the ASCII text "123456789".
  EXPECT_EQ(crc32c(bytes_of("123456789")), 0xE3069283U);
}

TEST(Crc32cTest, MatchesRfc3720TestVectors) {
  // Test vectors from RFC 3720 (iSCSI), appendix B.4.
  EXPECT_EQ(crc32c(repeated(0x00, 32)), 0x8A9136AAU);
  EXPECT_EQ(crc32c(repeated(0xFF, 32)), 0x62A8AB43U);

  std::vector<std::byte> ascending;
  std::vector<std::byte> descending;
  for (std::uint8_t i = 0; i < 32; ++i) {
    ascending.push_back(static_cast<std::byte>(i));
    descending.push_back(static_cast<std::byte>(31 - i));
  }
  EXPECT_EQ(crc32c(ascending), 0x46DD794EU);
  EXPECT_EQ(crc32c(descending), 0x113FDB5CU);
}

TEST(Crc32cTest, EverySingleBitFlipChangesTheChecksum) {
  std::vector<std::byte> data = bytes_of("pickering.u4.turbine.bearing_temp_c 71.5");
  const std::uint32_t original = crc32c(data);

  for (std::byte& b : data) {
    for (int bit = 0; bit < 8; ++bit) {
      const auto mask = static_cast<std::byte>(1U << static_cast<unsigned>(bit));
      b ^= mask;
      EXPECT_NE(crc32c(data), original);
      b ^= mask;  // restore
    }
  }
  EXPECT_EQ(crc32c(data), original);
}

}  // namespace
}  // namespace wattdb
