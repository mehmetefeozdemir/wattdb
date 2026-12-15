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
constexpr std::uint8_t kBatchRecordType = 2;
constexpr std::uint32_t kFirstVersionWithBatches = 2;

// One point's fields: timestamp (8) + value bits (8).
constexpr std::size_t kPointFieldBytes = 8 + 8;
// Point payload without the name: type (1) + name length (2) + point fields (16).
constexpr std::size_t kPointPayloadFixedBytes = 1 + 2 + kPointFieldBytes;
// Batch payload without its groups: type (1) + group count (4).
constexpr std::size_t kBatchPayloadFixedBytes = 1 + 4;
// One batch group without its name and points: name length (2) + point count (4).
constexpr std::size_t kGroupFixedBytes = 2 + 4;
// WHY: the smallest possible record is a single point with a 1-byte name;
// every batch is bigger than that.
constexpr std::size_t kMinPayloadBytes = kPointPayloadFixedBytes + 1;
static_assert(kPointPayloadFixedBytes + kMaxSeriesNameBytes <= kMaxBatchPayloadBytes);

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

// ---------------------------------------------------------------------------
// Encoding
// ---------------------------------------------------------------------------

void append_name(std::vector<std::byte>& out, std::string_view name) {
  append_le<std::uint16_t>(out, static_cast<std::uint16_t>(name.size()));
  for (const char c : name) {
    out.push_back(static_cast<std::byte>(c));
  }
}

void append_point_fields(std::vector<std::byte>& out, Point point) {
  // WHY: int64 -> uint64 keeps the exact bit pattern, so negative timestamps
  // (before 1970) round-trip.
  append_le<std::uint64_t>(out, static_cast<std::uint64_t>(point.timestamp));
  // WHY: bit_cast copies the double's 64 bits unchanged, so the value comes
  // back exactly, with no decimal rounding.
  append_le<std::uint64_t>(out, std::bit_cast<std::uint64_t>(point.value));
}

// Starts a record body (the part the checksum covers) with the payload
// length; the caller appends the payload.
std::vector<std::byte> start_body(std::size_t payload_size) {
  std::vector<std::byte> body;
  body.reserve(4 + payload_size);
  append_le<std::uint32_t>(body, static_cast<std::uint32_t>(payload_size));
  return body;
}

// Puts the checksum in front of a finished body.
std::vector<std::byte> finish_record(const std::vector<std::byte>& body) {
  std::vector<std::byte> record;
  record.reserve(4 + body.size());
  append_le<std::uint32_t>(record, crc32c(body));
  record.insert(record.end(), body.begin(), body.end());
  return record;
}

// A run of consecutive batch points with the same series: `count` points
// starting at index `first`.
struct Group {
  std::string_view series;
  std::size_t first = 0;
  std::size_t count = 0;
};

std::vector<Group> split_into_groups(std::span<const SeriesPoint> points) {
  std::vector<Group> groups;
  std::size_t index = 0;
  for (const SeriesPoint& entry : points) {
    if (groups.empty() || groups.back().series != entry.series) {
      groups.push_back({.series = entry.series, .first = index, .count = 0});
    }
    ++groups.back().count;
    ++index;
  }
  return groups;
}

// Throws std::invalid_argument naming the first invalid point, so the whole
// batch is rejected before anything is written.
void validate_batch(std::span<const SeriesPoint> points) {
  if (points.empty()) {
    throw std::invalid_argument("a batch must hold at least one point");
  }
  std::size_t index = 0;
  for (const SeriesPoint& entry : points) {
    try {
      validate_write(entry.series, entry.point);
    } catch (const std::invalid_argument& error) {
      throw std::invalid_argument("batch point " + std::to_string(index) + ": " + error.what());
    }
    ++index;
  }
}

std::size_t batch_payload_size(const std::vector<Group>& groups) {
  std::size_t size = kBatchPayloadFixedBytes;
  for (const Group& group : groups) {
    size += kGroupFixedBytes + group.series.size() + (group.count * kPointFieldBytes);
  }
  return size;
}

// ---------------------------------------------------------------------------
// Decoding
// ---------------------------------------------------------------------------

// Reads from the front of a byte span, and never past its end.
// WHY: every count and length inside a payload comes from the file and may be
// wrong; each read checks that enough bytes are left instead of trusting them.
class ByteReader {
 public:
  explicit ByteReader(std::span<const std::byte> bytes) : rest_(bytes) {}

  [[nodiscard]] bool at_end() const noexcept { return rest_.empty(); }

  // The next `count` bytes, or nullopt if fewer are left.
  std::optional<std::span<const std::byte>> take(std::size_t count) {
    if (rest_.size() < count) {
      return std::nullopt;
    }
    const auto taken = rest_.first(count);
    rest_ = rest_.subspan(count);
    return taken;
  }

  template <typename T>
  std::optional<T> take_le() {
    const auto bytes = take(sizeof(T));
    if (!bytes) {
      return std::nullopt;
    }
    return read_le<T>(*bytes);
  }

 private:
  std::span<const std::byte> rest_;
};

struct DecodedPoint {
  std::string_view series;
  Point point;
};
using DecodedPoints = std::vector<DecodedPoint>;

std::optional<std::string_view> read_name(ByteReader& in) {
  const auto size = in.take_le<std::uint16_t>();
  if (!size || *size == 0) {
    return std::nullopt;
  }
  const auto bytes = in.take(*size);
  if (!bytes) {
    return std::nullopt;
  }
  // WHY: the name is viewed as characters in place, without copying. Viewing
  // bytes as char is allowed in C++ (char may look at any object's bytes).
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  return std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

std::optional<Point> read_point_fields(ByteReader& in) {
  const auto timestamp_bits = in.take_le<std::uint64_t>();
  const auto value_bits = in.take_le<std::uint64_t>();
  if (!timestamp_bits || !value_bits) {
    return std::nullopt;
  }
  const auto value = std::bit_cast<double>(*value_bits);
  if (!std::isfinite(value)) {
    return std::nullopt;  // validate_write never lets such a value into the log
  }
  // WHY: uint64 -> int64 gives back the original bit pattern (defined since
  // C++20), so negative timestamps survive the round trip.
  return Point{.timestamp = static_cast<Timestamp>(*timestamp_bits), .value = value};
}

std::optional<DecodedPoints> decode_point_payload(ByteReader& in) {
  const auto series = read_name(in);
  if (!series) {
    return std::nullopt;
  }
  const auto point = read_point_fields(in);
  if (!point || !in.at_end()) {
    return std::nullopt;
  }
  return DecodedPoints{{.series = *series, .point = *point}};
}

// Reads one batch group and appends its points to `out`. False if the group
// is impossible (empty name, zero points, or not enough bytes).
bool read_group(ByteReader& in, DecodedPoints& out) {
  const auto series = read_name(in);
  if (!series) {
    return false;
  }
  const auto count = in.take_le<std::uint32_t>();
  if (!count || *count == 0) {
    return false;
  }
  for (std::uint32_t i = 0; i < *count; ++i) {
    const auto point = read_point_fields(in);
    if (!point) {
      return false;
    }
    out.push_back({.series = *series, .point = *point});
  }
  return true;
}

// WHY: the whole batch is decoded before any point is handed on, so a batch
// is replayed completely or not at all.
std::optional<DecodedPoints> decode_batch_payload(ByteReader& in) {
  const auto group_count = in.take_le<std::uint32_t>();
  if (!group_count || *group_count == 0) {
    return std::nullopt;
  }
  DecodedPoints points;
  for (std::uint32_t g = 0; g < *group_count; ++g) {
    if (!read_group(in, points)) {
      return std::nullopt;
    }
  }
  if (!in.at_end()) {
    return std::nullopt;
  }
  return points;
}

// Decodes a payload whose checksum already matched.
std::optional<DecodedPoints> decode_payload(std::span<const std::byte> payload,
                                            std::uint32_t version) {
  ByteReader in(payload);
  const auto type = in.take_le<std::uint8_t>();
  if (type == kPointRecordType) {
    return decode_point_payload(in);
  }
  // WHY: a version-1 log cannot hold a batch, because recover() changes the
  // header to version 2 before the first batch can be written.
  if (type == kBatchRecordType && version >= kFirstVersionWithBatches) {
    return decode_batch_payload(in);
  }
  return std::nullopt;
}

// ---------------------------------------------------------------------------
// File header
// ---------------------------------------------------------------------------

std::vector<std::byte> header_for(std::uint32_t version) {
  std::vector<std::byte> header(kMagic.begin(), kMagic.end());
  append_le<std::uint32_t>(header, version);
  return header;
}

// True if `log` is the beginning of the header of a version we can read.
bool is_start_of_readable_header(std::span<const std::byte> log) {
  for (std::uint32_t version = kOldestReadableVersion; version <= kFormatVersion; ++version) {
    const std::vector<std::byte> header = header_for(version);
    if (std::ranges::equal(log, std::span(header).first(log.size()))) {
      return true;
    }
  }
  return false;
}

// The format version in `log`'s header, or nullopt if `log` is a cut-off
// beginning of a header. Throws FormatError if the bytes cannot be a header
// this code can read.
std::optional<std::uint32_t> read_header_version(std::span<const std::byte> log) {
  const std::size_t magic_bytes = std::min(log.size(), kMagic.size());
  if (!std::ranges::equal(log.first(magic_bytes), std::span(kMagic).first(magic_bytes))) {
    throw FormatError("not a wattdb write-ahead log (wrong magic bytes)");
  }
  if (log.size() < kFileHeaderSize) {
    if (!is_start_of_readable_header(log)) {
      throw FormatError("unsupported write-ahead log format version");
    }
    return std::nullopt;
  }
  const auto version = read_le<std::uint32_t>(log.subspan(kMagic.size(), 4));
  if (version < kOldestReadableVersion || version > kFormatVersion) {
    throw FormatError("unsupported write-ahead log format version " + std::to_string(version));
  }
  return version;
}

}  // namespace

std::vector<std::byte> encode_file_header() { return header_for(kFormatVersion); }

std::vector<std::byte> encode_point_record(std::string_view series, Point point) {
  validate_write(series, point);
  std::vector<std::byte> body = start_body(kPointPayloadFixedBytes + series.size());
  append_le<std::uint8_t>(body, kPointRecordType);
  append_name(body, series);
  append_point_fields(body, point);
  return finish_record(body);
}

std::vector<std::byte> encode_batch_record(std::span<const SeriesPoint> points) {
  validate_batch(points);
  const std::vector<Group> groups = split_into_groups(points);
  const std::size_t payload_size = batch_payload_size(groups);
  if (payload_size > kMaxBatchPayloadBytes) {
    throw std::invalid_argument("batch is too large (" + std::to_string(payload_size) +
                                " bytes, limit 16 MiB); split it into smaller batches");
  }

  std::vector<std::byte> body = start_body(payload_size);
  append_le<std::uint8_t>(body, kBatchRecordType);
  append_le<std::uint32_t>(body, static_cast<std::uint32_t>(groups.size()));
  for (const Group& group : groups) {
    append_name(body, group.series);
    append_le<std::uint32_t>(body, static_cast<std::uint32_t>(group.count));
    for (const SeriesPoint& entry : points.subspan(group.first, group.count)) {
      append_point_fields(body, entry.point);
    }
  }
  return finish_record(body);
}

ParseResult parse(std::span<const std::byte> log, const RecordHandler& handler) {
  ParseResult result;
  if (log.empty()) {
    return result;
  }
  const auto version = read_header_version(log);
  if (!version) {
    result.stop_reason = StopReason::kTruncatedHeader;
    return result;
  }
  result.format_version = *version;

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
    if (payload_size < kMinPayloadBytes || payload_size > kMaxBatchPayloadBytes) {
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
    const auto decoded = decode_payload(rest.subspan(kRecordHeaderSize, payload_size), *version);
    if (!decoded) {
      result.stop_reason = StopReason::kInvalidRecord;
      break;
    }
    for (const DecodedPoint& entry : *decoded) {
      handler(entry.series, entry.point);
    }
    pos += kRecordHeaderSize + payload_size;
    result.valid_bytes = pos;
    ++result.records;
    result.points += decoded->size();
  }
  return result;
}

}  // namespace wattdb::wal
