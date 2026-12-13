#include "wattdb/wal_format.h"

#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>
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
      std::byte{1},   std::byte{0},   std::byte{0},   std::byte{0},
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
  header.at(4) = std::byte{2};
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

}  // namespace
}  // namespace wattdb::wal
