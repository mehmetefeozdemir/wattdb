#include "wattdb/wal_format.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <optional>
#include <string>
#include <type_traits>

#include "wattdb/crc32c.h"
#include "wattdb/validation.h"

namespace wattdb::wal {
namespace {

constexpr std::array<std::byte, 4> kMagic = {
    std::byte{'W'},
    std::byte{'W'},
    std::byte{'A'},
    std::byte{'L'},
};
constexpr std::uint8_t kPointRecordType = 1;

// Point payload without the name: type (1) + name length (2) + timestamp (8) + value (8).
constexpr std::size_t kPointPayloadFixedBytes = 1 + 2 + 8 + 8;
constexpr std::size_t kMinPayloadBytes = kPointPayloadFixedBytes + 1;  // name is never empty
constexpr std::size_t kMaxPayloadBytes = kPointPayloadFixedBytes + kMaxSeriesNameBytes;

// Appends `value` as sizeof(T) bytes, lowest byte first.
// WHY: written byte by byte with shifts, so the result is the same on every
// CPU, whatever byte order it uses in memory.
template <typename T>
void append_le(std::vector<std::byte>& out, T value) {
  static_assert(std::is_unsigned_v<T>);
  const auto wide = static_cast<std::uint64_t>(value);
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    out.push_back(static_cast<std::byte>((wide >> (8U * i)) & 0xFFU));
  }
}

// Reads a little-endian T from the first sizeof(T) bytes of `bytes`.
template <typename T>
T read_le(std::span<const std::byte> bytes) {
  static_assert(std::is_unsigned_v<T>);
  std::uint64_t value = 0;
  unsigned shift = 0;
  for (const std::byte b : bytes.first(sizeof(T))) {
    value |= std::to_integer<std::uint64_t>(b) << shift;
    shift += 8;
  }
  return static_cast<T>(value);
}

struct DecodedPoint {
  std::string_view series;
  Point point;
};

// Decodes a point payload whose checksum already matched.
std::optional<DecodedPoint> decode_point_payload(std::span<const std::byte> payload) {
  if (std::to_integer<std::uint8_t>(payload.front()) != kPointRecordType) {
    return std::nullopt;
  }
  const std::size_t name_size = read_le<std::uint16_t>(payload.subspan(1, 2));
  if (name_size == 0 || payload.size() != kPointPayloadFixedBytes + name_size) {
    return std::nullopt;
  }
  const auto name_bytes = payload.subspan(3, name_size);
  // WHY: the name is viewed as characters in place, without copying. Viewing
  // bytes as char is allowed in C++ (char may look at any object's bytes).
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const std::string_view series(reinterpret_cast<const char*>(name_bytes.data()), name_size);

  const auto fields = payload.subspan(3 + name_size);
  // WHY: uint64 -> int64 gives back the original bit pattern (defined since
  // C++20), so negative timestamps survive the round trip.
  const auto timestamp = static_cast<Timestamp>(read_le<std::uint64_t>(fields.first(8)));
  const auto value = std::bit_cast<double>(read_le<std::uint64_t>(fields.subspan(8, 8)));
  if (!std::isfinite(value)) {
    return std::nullopt;  // validate_write never lets such a value into the log
  }
  return DecodedPoint{.series = series, .point = {.timestamp = timestamp, .value = value}};
}

// True if `log` starts with a complete, valid header; false if it is a cut-off
// beginning of one. Throws FormatError if the bytes cannot be our header.
bool has_complete_header(std::span<const std::byte> log) {
  const std::vector<std::byte> expected = encode_file_header();
  const std::size_t magic_bytes = std::min(log.size(), kMagic.size());
  if (!std::ranges::equal(log.first(magic_bytes), std::span(kMagic).first(magic_bytes))) {
    throw FormatError("not a wattdb write-ahead log (wrong magic bytes)");
  }
  if (log.size() < kFileHeaderSize) {
    if (!std::ranges::equal(log, std::span(expected).first(log.size()))) {
      throw FormatError("unsupported write-ahead log format version");
    }
    return false;
  }
  const auto version = read_le<std::uint32_t>(log.subspan(kMagic.size(), 4));
  if (version != kFormatVersion) {
    throw FormatError("unsupported write-ahead log format version " + std::to_string(version));
  }
  return true;
}

}  // namespace

std::vector<std::byte> encode_file_header() {
  std::vector<std::byte> header(kMagic.begin(), kMagic.end());
  append_le<std::uint32_t>(header, kFormatVersion);
  return header;
}

std::vector<std::byte> encode_point_record(std::string_view series, Point point) {
  validate_write(series, point);
  const std::size_t payload_size = kPointPayloadFixedBytes + series.size();

  // `body` is the part the checksum covers: payload length + payload.
  std::vector<std::byte> body;
  body.reserve(4 + payload_size);
  append_le<std::uint32_t>(body, static_cast<std::uint32_t>(payload_size));
  append_le<std::uint8_t>(body, kPointRecordType);
  append_le<std::uint16_t>(body, static_cast<std::uint16_t>(series.size()));
  for (const char c : series) {
    body.push_back(static_cast<std::byte>(c));
  }
  // WHY: int64 -> uint64 keeps the exact bit pattern, so negative timestamps
  // (before 1970) round-trip.
  append_le<std::uint64_t>(body, static_cast<std::uint64_t>(point.timestamp));
  // WHY: bit_cast copies the double's 64 bits unchanged, so the value comes
  // back exactly, with no decimal rounding.
  append_le<std::uint64_t>(body, std::bit_cast<std::uint64_t>(point.value));

  std::vector<std::byte> record;
  record.reserve(4 + body.size());
  append_le<std::uint32_t>(record, crc32c(body));
  record.insert(record.end(), body.begin(), body.end());
  return record;
}

ParseResult parse(std::span<const std::byte> log, const RecordHandler& handler) {
  ParseResult result;
  if (log.empty()) {
    return result;
  }
  if (!has_complete_header(log)) {
    result.stop_reason = StopReason::kTruncatedHeader;
    return result;
  }

  std::size_t pos = kFileHeaderSize;
  result.valid_bytes = pos;
  while (pos < log.size()) {
    const auto rest = log.subspan(pos);
    if (rest.size() < kRecordHeaderSize) {
      result.stop_reason = StopReason::kTruncatedRecord;
      break;
    }
    const auto stored_checksum = read_le<std::uint32_t>(rest.first(4));
    const std::size_t payload_size = read_le<std::uint32_t>(rest.subspan(4, 4));
    // WHY: check the length before using it, so a damaged length can never
    // make us read or allocate far beyond a real record.
    if (payload_size < kMinPayloadBytes || payload_size > kMaxPayloadBytes) {
      result.stop_reason = StopReason::kInvalidRecord;
      break;
    }
    if (rest.size() - kRecordHeaderSize < payload_size) {
      result.stop_reason = StopReason::kTruncatedRecord;
      break;
    }
    if (crc32c(rest.subspan(4, 4 + payload_size)) != stored_checksum) {
      result.stop_reason = StopReason::kChecksumMismatch;
      break;
    }
    const auto decoded = decode_point_payload(rest.subspan(kRecordHeaderSize, payload_size));
    if (!decoded) {
      result.stop_reason = StopReason::kInvalidRecord;
      break;
    }
    handler(decoded->series, decoded->point);
    pos += kRecordHeaderSize + payload_size;
    result.valid_bytes = pos;
    ++result.records;
  }
  return result;
}

}  // namespace wattdb::wal
