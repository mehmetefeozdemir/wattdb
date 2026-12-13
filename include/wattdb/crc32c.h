#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace wattdb {

// CRC32C (Castagnoli) checksum of `data`.
// A checksum is a small number computed from a block of bytes; if any byte
// changes, the number almost certainly changes too.
[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> data) noexcept;

}  // namespace wattdb
