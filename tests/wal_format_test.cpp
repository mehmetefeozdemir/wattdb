#include "wattdb/wal_format.h"

#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "wattdb/crc32c.h"
#include "wattdb/validation.h"

namespace wattdb::wal {
namespace {

constexpr std::string_view kSeries = "pickering.u4.turbine.bearing_temp_c";

struct Write {
  std::string series;
  Point point;
  friend bool operator==(const Write&, const Write&) = default;
};

struct Parsed {
  ParseResult result;
  std::vector<Write> writes;
};

Parsed parse_bytes(std::span<const std::byte> log) {
  Parsed parsed;
  parsed.result = parse(log, [&parsed](std::string_view series, Point point) {
    parsed.writes.push_back({.series = std::string(series), .point = point});
  });
  return parsed;
}

void append_record(std::vector<std::byte>& log, const Write& write) {
  const auto record = encode_point_record(write.series, write.point);
  log.insert(log.end(), record.begin(), record.end());
}

std::vector<std::byte> make_log(const std::vector<Write>& writes) {
  std::vector<std::byte> log = encode_file_header();
  for (const Write& write : writes) {
    append_record(log, write);
  }
  return log;
}

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char c : text) {
    bytes.push_back(static_cast<std::byte>(c));
  }
  return bytes;
}

std::vector<Write> three_writes() {
  return {
      {.series = std::string(kSeries), .point = {.timestamp = 1'700'000'000'000, .value = 71.5}},
      {.series = "unit1.pressure_kpa", .point = {.timestamp = -5, .value = -0.25}},
      {.series = std::string(kSeries), .point = {.timestamp = 1'700'000'000'001, .value = 71.6}},
  };
}

// ---------------------------------------------------------------------------
// Byte layout
// ---------------------------------------------------------------------------

TEST(WalFormatTest, HeaderIsMagicThenVersion) {
  const std::vector<std::byte> expected = {
      std::byte{'W'}, std::byte{'W'}, std::byte{'A'}, std::byte{'L'},
      std::byte{2},   std::byte{0},   std::byte{0},   std::byte{0},
  };
  EXPECT_EQ(encode_file_header(), expected);
  EXPECT_EQ(encode_file_header().size(), kFileHeaderSize);
}

TEST(WalFormatTest, PointRecordHasTheDocumentedLayout) {
  const auto record = encode_point_record(kSeries, {.timestamp = 0x0102030405060708, .value = 1.0});
  ASSERT_EQ(kSeries.size(), 35U);
  ASSERT_EQ(record.size(), 62U);  // 8 (checksum + length) + 1 + 2 + 35 + 8 + 8

  const auto byte_at = [&record](std::size_t i) { return std::to_integer<unsigned>(record.at(i)); };
  // Payload length 54, little-endian.
  EXPECT_EQ(byte_at(4), 54U);
  EXPECT_EQ(byte_at(5), 0U);
  // Record type 1, then the name length 35.
  EXPECT_EQ(byte_at(8), 1U);
  EXPECT_EQ(byte_at(9), 35U);
  EXPECT_EQ(byte_at(10), 0U);
  EXPECT_EQ(byte_at(11), static_cast<unsigned>('p'));
  // Timestamp: lowest byte first.
  EXPECT_EQ(byte_at(46), 0x08U);
  EXPECT_EQ(byte_at(53), 0x01U);
  // Value 1.0 is 0x3FF0000000000000: the highest byte is last.
  EXPECT_EQ(byte_at(60), 0xF0U);
  EXPECT_EQ(byte_at(61), 0x3FU);
  // The checksum covers everything after itself.
  const std::uint32_t stored =
      byte_at(0) | (byte_at(1) << 8U) | (byte_at(2) << 16U) | (byte_at(3) << 24U);
  EXPECT_EQ(stored, crc32c(std::span(record).subspan(4)));
}

TEST(WalFormatTest, EncodingRejectsInvalidInput) {
  EXPECT_THROW((void)encode_point_record("", {.timestamp = 1, .value = 1.0}),
               std::invalid_argument);
  EXPECT_THROW((void)encode_point_record(kSeries, {.timestamp = 1, .value = std::nan("")}),
               std::invalid_argument);
  const std::string too_long(kMaxSeriesNameBytes + 1, 'x');
  EXPECT_THROW((void)encode_point_record(too_long, {.timestamp = 1, .value = 1.0}),
               std::invalid_argument);
}

// ---------------------------------------------------------------------------
// Round trips
// ---------------------------------------------------------------------------

TEST(WalFormatTest, RecordsComeBackInOrder) {
  const auto writes = three_writes();
  const Parsed parsed = parse_bytes(make_log(writes));

  EXPECT_EQ(parsed.writes, writes);
  EXPECT_EQ(parsed.result.records, 3U);
  EXPECT_EQ(parsed.result.valid_bytes, make_log(writes).size());
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kEndOfLog);
}

TEST(WalFormatTest, ValuesAndTimestampsRoundTripBitExact) {
  const std::vector<double> values = {
      0.1,
      -0.0,
      std::numeric_limits<double>::denorm_min(),
      std::numeric_limits<double>::max(),
      std::numeric_limits<double>::lowest(),
  };
  const std::vector<Timestamp> timestamps = {
      std::numeric_limits<Timestamp>::min(),
      -1,
      0,
      std::numeric_limits<Timestamp>::max(),
  };

  std::vector<Write> writes;
  for (const double value : values) {
    for (const Timestamp ts : timestamps) {
      writes.push_back({.series = "s", .point = {.timestamp = ts, .value = value}});
    }
  }
  const Parsed parsed = parse_bytes(make_log(writes));

  ASSERT_EQ(parsed.writes.size(), writes.size());
  for (std::size_t i = 0; i < writes.size(); ++i) {
    EXPECT_EQ(parsed.writes.at(i).point.timestamp, writes.at(i).point.timestamp);
    // WHY: compare the raw bits, because -0.0 == 0.0 is true for doubles.
    EXPECT_EQ(std::bit_cast<std::uint64_t>(parsed.writes.at(i).point.value),
              std::bit_cast<std::uint64_t>(writes.at(i).point.value));
  }
}

TEST(WalFormatTest, LongestAndNonAsciiSeriesNamesRoundTrip) {
  const std::vector<Write> writes = {
      {.series = std::string(kMaxSeriesNameBytes, 'x'), .point = {.timestamp = 1, .value = 1.0}},
      {.series = "kraftwerk.\xC3\xBC.temp", .point = {.timestamp = 2, .value = 2.0}},  // UTF-8 "ü"
  };
  EXPECT_EQ(parse_bytes(make_log(writes)).writes, writes);
}

// ---------------------------------------------------------------------------
// Empty and foreign input
// ---------------------------------------------------------------------------

TEST(WalFormatTest, EmptyInputHasNoRecordsAndNoHeader) {
  const Parsed parsed = parse_bytes({});

  EXPECT_EQ(parsed.result.records, 0U);
  EXPECT_EQ(parsed.result.valid_bytes, 0U);
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kEndOfLog);
}

TEST(WalFormatTest, HeaderOnlyLogIsValidAndEmpty) {
  const Parsed parsed = parse_bytes(encode_file_header());

  EXPECT_EQ(parsed.result.records, 0U);
  EXPECT_EQ(parsed.result.valid_bytes, kFileHeaderSize);
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kEndOfLog);
}

TEST(WalFormatTest, CutOffHeaderIsReportedNotThrown) {
  const auto header = encode_file_header();
  for (std::size_t size = 1; size < kFileHeaderSize; ++size) {
    const Parsed parsed = parse_bytes(std::span(header).first(size));
    EXPECT_EQ(parsed.result.stop_reason, StopReason::kTruncatedHeader) << "size " << size;
    EXPECT_EQ(parsed.result.valid_bytes, 0U);
  }
}

TEST(WalFormatTest, ForeignBytesAreRejected) {
  EXPECT_THROW(parse_bytes(bytes_of("hello world, not a log")), FormatError);
  EXPECT_THROW(parse_bytes(bytes_of("X")), FormatError);
  EXPECT_THROW(parse_bytes(bytes_of("WWAX\x01\x00\x00\x00")), FormatError);
}

TEST(WalFormatTest, UnknownFormatVersionIsRejected) {
  auto header = encode_file_header();
  header.at(4) = std::byte{3};
  EXPECT_THROW(parse_bytes(header), FormatError);
  EXPECT_THROW(parse_bytes(std::span(header).first(5)), FormatError);  // cut off, but already wrong
}

// ---------------------------------------------------------------------------
// Cut-off and damaged records
// ---------------------------------------------------------------------------

TEST(WalFormatTest, EveryCutInsideTheLastRecordKeepsTheEarlierRecords) {
  const auto writes = three_writes();
  const auto log = make_log(writes);
  const std::size_t last_start = make_log({writes.at(0), writes.at(1)}).size();

  for (std::size_t size = last_start + 1; size < log.size(); ++size) {
    const Parsed parsed = parse_bytes(std::span(log).first(size));
    EXPECT_EQ(parsed.result.stop_reason, StopReason::kTruncatedRecord) << "size " << size;
    EXPECT_EQ(parsed.result.valid_bytes, last_start) << "size " << size;
    EXPECT_EQ(parsed.writes, (std::vector<Write>{writes.at(0), writes.at(1)})) << "size " << size;
  }
}

TEST(WalFormatTest, EveryFlippedBitInTheLastRecordIsDetected) {
  const auto writes = three_writes();
  const auto log = make_log(writes);
  const std::size_t last_start = make_log({writes.at(0), writes.at(1)}).size();

  for (std::size_t i = last_start; i < log.size(); ++i) {
    for (unsigned bit = 0; bit < 8; ++bit) {
      auto damaged = log;
      damaged.at(i) ^= static_cast<std::byte>(1U << bit);
      const Parsed parsed = parse_bytes(damaged);
      // A flipped bit in the length field can also look like a cut-off or
      // impossible record; what matters is that the record is not accepted.
      EXPECT_NE(parsed.result.stop_reason, StopReason::kEndOfLog) << "byte " << i << " bit " << bit;
      EXPECT_EQ(parsed.result.valid_bytes, last_start) << "byte " << i << " bit " << bit;
      EXPECT_EQ(parsed.result.records, 2U) << "byte " << i << " bit " << bit;
    }
  }
}

TEST(WalFormatTest, DamageInTheMiddleDropsEverythingAfterIt) {
  const auto writes = three_writes();
  auto log = make_log(writes);
  const std::size_t second_start = make_log({writes.at(0)}).size();
  log.at(second_start + 20) ^= std::byte{0x40};  // inside the second record's name

  const Parsed parsed = parse_bytes(log);

  EXPECT_EQ(parsed.result.stop_reason, StopReason::kChecksumMismatch);
  EXPECT_EQ(parsed.writes, (std::vector<Write>{writes.at(0)}));
  EXPECT_EQ(parsed.result.valid_bytes, second_start);
}

TEST(WalFormatTest, AbsurdLengthIsRejectedWithoutReadingFurther) {
  auto log = encode_file_header();
  // Checksum (any) + length 0xFFFFFFFF + a few bytes.
  for (int i = 0; i < 4; ++i) {
    log.push_back(std::byte{0});
  }
  for (int i = 0; i < 4; ++i) {
    log.push_back(std::byte{0xFF});
  }
  log.push_back(std::byte{1});

  const Parsed parsed = parse_bytes(log);

  EXPECT_EQ(parsed.result.stop_reason, StopReason::kInvalidRecord);
  EXPECT_EQ(parsed.result.valid_bytes, kFileHeaderSize);
}

TEST(WalFormatTest, ZeroBytesAfterTheLastRecordAreNotARecord) {
  // Some file systems leave zero-filled space at the end of a file after a crash.
  const auto writes = three_writes();
  auto log = make_log(writes);
  const std::size_t valid_size = log.size();
  log.resize(valid_size + 64, std::byte{0});

  const Parsed parsed = parse_bytes(log);

  EXPECT_EQ(parsed.writes, writes);
  EXPECT_EQ(parsed.result.valid_bytes, valid_size);
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kInvalidRecord);  // length 0 is too small
}

// ---------------------------------------------------------------------------
// Batch records
// ---------------------------------------------------------------------------

// Views of `writes` as batch entries; `writes` must stay alive while they are used.
std::vector<SeriesPoint> as_batch(const std::vector<Write>& writes) {
  std::vector<SeriesPoint> batch;
  batch.reserve(writes.size());
  for (const Write& write : writes) {
    batch.push_back({.series = write.series, .point = write.point});
  }
  return batch;
}

// `count` writes to kSeries with timestamps 1..count.
std::vector<Write> series_writes(int count) {
  std::vector<Write> writes;
  for (int i = 1; i <= count; ++i) {
    writes.push_back({
        .series = std::string(kSeries),
        .point = {.timestamp = i, .value = static_cast<double>(i) / 4.0},
    });
  }
  return writes;
}

void append_bytes(std::vector<std::byte>& log, const std::vector<std::byte>& bytes) {
  log.insert(log.end(), bytes.begin(), bytes.end());
}

std::vector<std::byte> version_1_header() {
  auto header = encode_file_header();
  header.at(4) = std::byte{1};
  return header;
}

// Writes `value` little-endian into bytes[at ... at + sizeof(T) - 1].
template <typename T>
void put_le(std::vector<std::byte>& bytes, std::size_t at, T value) {
  const auto wide = static_cast<std::uint64_t>(value);
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    bytes.at(at + i) = static_cast<std::byte>((wide >> (8U * i)) & 0xFFU);
  }
}

template <typename T>
T get_le(const std::vector<std::byte>& bytes, std::size_t at) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    value |= std::to_integer<std::uint64_t>(bytes.at(at + i)) << (8U * i);
  }
  return static_cast<T>(value);
}

// The payload of one encoded record (everything after checksum and length).
std::vector<std::byte> payload_of(const std::vector<std::byte>& record) {
  return {record.begin() + static_cast<std::ptrdiff_t>(kRecordHeaderSize), record.end()};
}

// Wraps any payload in a record with a correct checksum, so a test can build
// a record whose checksum matches but whose content is impossible.
std::vector<std::byte> frame(const std::vector<std::byte>& payload) {
  std::vector<std::byte> body(4);
  put_le<std::uint32_t>(body, 0, static_cast<std::uint32_t>(payload.size()));
  append_bytes(body, payload);
  std::vector<std::byte> record(4);
  put_le<std::uint32_t>(record, 0, crc32c(body));
  append_bytes(record, body);
  return record;
}

// The message of the std::invalid_argument that encoding `batch` throws, or
// "" if it does not throw.
std::string batch_error(const std::vector<SeriesPoint>& batch) {
  try {
    (void)encode_batch_record(batch);
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  return "";
}

TEST(WalBatchFormatTest, BatchRecordLayout) {
  const auto writes = series_writes(3);

  const auto record = encode_batch_record(as_batch(writes));

  // 8 (checksum + length) + 1 (type) + 4 (groups) + 2 + 35 (name) + 4 (count) + 3 * 16.
  ASSERT_EQ(record.size(), 102U);
  EXPECT_EQ(get_le<std::uint32_t>(record, 4), 94U);   // payload length
  EXPECT_EQ(get_le<std::uint8_t>(record, 8), 2U);     // record type: batch
  EXPECT_EQ(get_le<std::uint32_t>(record, 9), 1U);    // one group
  EXPECT_EQ(get_le<std::uint16_t>(record, 13), 35U);  // name length
  EXPECT_EQ(get_le<std::uint32_t>(record, 50), 3U);   // points in the group
  EXPECT_EQ(get_le<std::uint64_t>(record, 54), 1U);   // first timestamp
  EXPECT_EQ(get_le<std::uint32_t>(record, 0), crc32c(std::span(record).subspan(4)));
}

TEST(WalBatchFormatTest, BatchRoundTripsInOrderWithOneGroupPerRun) {
  const std::vector<Write> writes = {
      {.series = std::string(kSeries), .point = {.timestamp = 2, .value = 1.0}},
      {.series = std::string(kSeries), .point = {.timestamp = 1, .value = 2.0}},
      {.series = "unit1.pressure_kpa", .point = {.timestamp = 1, .value = 3.0}},
      {.series = std::string(kSeries), .point = {.timestamp = 2, .value = 4.0}},  // duplicate
      {.series = "unit1.pressure_kpa", .point = {.timestamp = -7, .value = -5.5}},
  };
  const auto record = encode_batch_record(as_batch(writes));
  auto log = encode_file_header();
  append_bytes(log, record);

  const Parsed parsed = parse_bytes(log);

  EXPECT_EQ(get_le<std::uint32_t>(record, 9), 4U);  // runs: A A | B | A | B
  EXPECT_EQ(parsed.writes, writes);                 // same order, nothing merged
  EXPECT_EQ(parsed.result.records, 1U);
  EXPECT_EQ(parsed.result.points, 5U);
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kEndOfLog);
}

TEST(WalBatchFormatTest, BatchesAndSingleRecordsMixInOrder) {
  const auto writes = three_writes();
  const auto batch_writes = series_writes(4);
  auto log = make_log({writes.at(0)});
  append_bytes(log, encode_batch_record(as_batch(batch_writes)));
  append_record(log, writes.at(1));

  const Parsed parsed = parse_bytes(log);

  std::vector<Write> expected = {writes.at(0)};
  expected.insert(expected.end(), batch_writes.begin(), batch_writes.end());
  expected.push_back(writes.at(1));
  EXPECT_EQ(parsed.writes, expected);
  EXPECT_EQ(parsed.result.records, 3U);
  EXPECT_EQ(parsed.result.points, 6U);
}

TEST(WalBatchFormatTest, EmptyBatchIsRejected) {
  EXPECT_THROW((void)encode_batch_record({}), std::invalid_argument);
}

TEST(WalBatchFormatTest, OneInvalidPointRejectsTheBatchAndNamesThePoint) {
  const auto writes = series_writes(4);
  const std::string too_long(kMaxSeriesNameBytes + 1, 'x');
  struct Case {
    std::size_t index;
    SeriesPoint bad;
  };
  const std::vector<Case> cases = {
      {.index = 0, .bad = {.series = "", .point = {.timestamp = 1, .value = 1.0}}},
      {.index = 2, .bad = {.series = kSeries, .point = {.timestamp = 1, .value = std::nan("")}}},
      {
          .index = 3,
          .bad =
              {
                  .series = kSeries,
                  .point = {.timestamp = 1, .value = std::numeric_limits<double>::infinity()},
              },
      },
      {.index = 1, .bad = {.series = too_long, .point = {.timestamp = 1, .value = 1.0}}},
  };
  for (const Case& c : cases) {
    auto batch = as_batch(writes);
    batch.at(c.index) = c.bad;
    EXPECT_NE(batch_error(batch).find("batch point " + std::to_string(c.index) + ":"),
              std::string::npos)
        << "index " << c.index << ": " << batch_error(batch);
  }
}

TEST(WalBatchFormatTest, LargestBatchIsAcceptedAndOneMorePointIsNot) {
  // Payload: type (1) + group count (4) + name length (2) + name + point count (4) + 16 per point.
  const std::size_t fixed = 1 + 4 + 2 + kSeries.size() + 4;
  const std::size_t max_points = (kMaxBatchPayloadBytes - fixed) / 16;
  const std::vector<SeriesPoint> batch(
      max_points + 1, SeriesPoint{.series = kSeries, .point = {.timestamp = 1, .value = 1.0}});

  auto log = encode_file_header();
  append_bytes(log, encode_batch_record(std::span(batch).first(max_points)));
  std::size_t points_seen = 0;
  const ParseResult result = parse(log, [&points_seen](std::string_view, Point) { ++points_seen; });

  EXPECT_LE(log.size() - kFileHeaderSize - kRecordHeaderSize, kMaxBatchPayloadBytes);
  EXPECT_EQ(points_seen, max_points);
  EXPECT_EQ(result.records, 1U);
  EXPECT_NE(batch_error(batch).find("too large"), std::string::npos);
}

TEST(WalBatchFormatTest, EveryCutInsideABatchDropsTheWholeBatch) {
  const auto first = three_writes().at(0);
  auto log = make_log({first});
  const std::size_t batch_start = log.size();
  const auto batch_writes = series_writes(4);
  append_bytes(log, encode_batch_record(as_batch(batch_writes)));

  for (std::size_t size = batch_start + 1; size < log.size(); ++size) {
    const Parsed parsed = parse_bytes(std::span(log).first(size));
    EXPECT_EQ(parsed.writes, std::vector<Write>{first}) << "size " << size;
    EXPECT_EQ(parsed.result.valid_bytes, batch_start) << "size " << size;
    EXPECT_EQ(parsed.result.stop_reason, StopReason::kTruncatedRecord) << "size " << size;
  }
}

TEST(WalBatchFormatTest, EveryFlippedBitInABatchIsDetected) {
  const auto first = three_writes().at(0);
  auto log = make_log({first});
  const std::size_t batch_start = log.size();
  const auto batch_writes = series_writes(4);
  append_bytes(log, encode_batch_record(as_batch(batch_writes)));

  for (std::size_t i = batch_start; i < log.size(); ++i) {
    for (unsigned bit = 0; bit < 8; ++bit) {
      auto damaged = log;
      damaged.at(i) ^= static_cast<std::byte>(1U << bit);
      const Parsed parsed = parse_bytes(damaged);
      EXPECT_NE(parsed.result.stop_reason, StopReason::kEndOfLog) << "byte " << i << " bit " << bit;
      EXPECT_EQ(parsed.result.points, 1U) << "byte " << i << " bit " << bit;
      EXPECT_EQ(parsed.result.valid_bytes, batch_start) << "byte " << i << " bit " << bit;
    }
  }
}

TEST(WalBatchFormatTest, ImpossibleBatchWithAMatchingChecksumIsRejectedWhole) {
  const auto first = three_writes().at(0);
  const auto batch_writes = series_writes(3);
  const auto record = encode_batch_record(as_batch(batch_writes));
  ASSERT_EQ(frame(payload_of(record)), record);  // the test helper builds real records
  // Payload offsets: type 0, group count 1-4, name length 5-6, name 7-41,
  // point count 42-45, first point 46-61 (timestamp, then value).
  struct Damage {
    std::string what;
    std::function<void(std::vector<std::byte>&)> apply;
  };
  const std::vector<Damage> damages = {
      {.what = "group count 0", .apply = [](auto& p) { put_le<std::uint32_t>(p, 1, 0); }},
      {.what = "2 groups, 1 there", .apply = [](auto& p) { put_le<std::uint32_t>(p, 1, 2); }},
      {.what = "name length 0", .apply = [](auto& p) { put_le<std::uint16_t>(p, 5, 0); }},
      {.what = "name too long", .apply = [](auto& p) { put_le<std::uint16_t>(p, 5, 200); }},
      {.what = "point count 0", .apply = [](auto& p) { put_le<std::uint32_t>(p, 42, 0); }},
      {.what = "point count too large", .apply = [](auto& p) { put_le<std::uint32_t>(p, 42, 4); }},
      {.what = "point count too small", .apply = [](auto& p) { put_le<std::uint32_t>(p, 42, 2); }},
      {.what = "extra byte at the end", .apply = [](auto& p) { p.push_back(std::byte{0}); }},
      {.what = "unknown record type 3", .apply = [](auto& p) { p.at(0) = std::byte{3}; }},
      {
          .what = "NaN value",
          .apply =
              [](auto& p) {
                put_le<std::uint64_t>(
                    p, 54, std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN()));
              },
      },
  };
  for (const Damage& damage : damages) {
    auto payload = payload_of(record);
    damage.apply(payload);
    auto log = make_log({first});
    const std::size_t batch_start = log.size();
    append_bytes(log, frame(payload));

    const Parsed parsed = parse_bytes(log);

    EXPECT_EQ(parsed.writes, std::vector<Write>{first}) << damage.what;
    EXPECT_EQ(parsed.result.stop_reason, StopReason::kInvalidRecord) << damage.what;
    EXPECT_EQ(parsed.result.valid_bytes, batch_start) << damage.what;
  }
}

// ---------------------------------------------------------------------------
// Format versions
// ---------------------------------------------------------------------------

TEST(WalBatchFormatTest, VersionOneLogWithSingleRecordsIsRead) {
  const auto writes = three_writes();
  auto log = version_1_header();
  for (const Write& write : writes) {
    append_record(log, write);
  }

  const Parsed parsed = parse_bytes(log);

  EXPECT_EQ(parsed.result.format_version, 1U);
  EXPECT_EQ(parsed.writes, writes);
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kEndOfLog);
}

TEST(WalBatchFormatTest, VersionTwoLogWithOnlySingleRecordsIsRead) {
  const auto writes = three_writes();

  const Parsed parsed = parse_bytes(make_log(writes));

  EXPECT_EQ(parsed.result.format_version, 2U);
  EXPECT_EQ(parsed.writes, writes);
  EXPECT_EQ(parsed.result.records, 3U);
  EXPECT_EQ(parsed.result.points, 3U);
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kEndOfLog);
}

TEST(WalBatchFormatTest, BatchInAVersionOneLogIsInvalid) {
  // Cannot happen with this code (the header is upgraded before any batch is
  // written); if it does, the batch is treated like any impossible record.
  const auto first = three_writes().at(0);
  auto log = version_1_header();
  append_record(log, first);
  const std::size_t batch_start = log.size();
  const auto batch_writes = series_writes(2);
  append_bytes(log, encode_batch_record(as_batch(batch_writes)));

  const Parsed parsed = parse_bytes(log);

  EXPECT_EQ(parsed.writes, std::vector<Write>{first});
  EXPECT_EQ(parsed.result.stop_reason, StopReason::kInvalidRecord);
  EXPECT_EQ(parsed.result.valid_bytes, batch_start);
}

TEST(WalBatchFormatTest, CutOffVersionOneHeaderIsATruncatedHeader) {
  const auto header = version_1_header();
  for (std::size_t size = 1; size < kFileHeaderSize; ++size) {
    EXPECT_EQ(parse_bytes(std::span(header).first(size)).result.stop_reason,
              StopReason::kTruncatedHeader)
        << "size " << size;
  }
}

}  // namespace
}  // namespace wattdb::wal
