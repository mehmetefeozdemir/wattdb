#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "wattdb/point.h"

// Byte layout of the write-ahead log (WAL). No file I/O here: these functions
// turn writes into bytes and bytes back into writes.
//
// All numbers are little-endian (lowest byte first).
//
//   File header (8 bytes):  magic "WWAL" (4) | format version, uint32 (4)
//   Record:                 CRC32C checksum, uint32 (4) | payload length, uint32 (4) | payload
//   Point payload:          record type, uint8 = 1 (1) | name length, uint16 (2) | name (K)
//                           | timestamp, int64 (8) | value: the 64 raw bits of the double (8)
//   Batch payload:          record type, uint8 = 2 (1) | group count, uint32 (4) | groups
//     Group:                name length, uint16 (2) | name (K) | point count, uint32 (4)
//                           | per point: timestamp (8) | value bits (8)
//
// A group is a run of consecutive batch points with the same series, so the
// name is stored once per run. Group count, name length and point count are
// never 0. The checksum covers the payload length field and the payload.
//
// Format versions: 1 = point records only; 2 = point and batch records.
namespace wattdb::wal {

// The version this code writes, and the oldest one it can still read.
// recover() changes a version-1 header to version 2 when it opens the log.
inline constexpr std::uint32_t kFormatVersion = 2;
inline constexpr std::uint32_t kOldestReadableVersion = 1;
inline constexpr std::size_t kFileHeaderSize = 8;
inline constexpr std::size_t kRecordHeaderSize = 8;
// Largest payload of any record (16 MiB, about a million points of one series).
inline constexpr std::size_t kMaxBatchPayloadBytes = std::size_t{16} * 1024 * 1024;

// Thrown when bytes are not a wattdb log (wrong magic) or use an unknown
// format version. The file is then left untouched.
class FormatError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Why parsing stopped.
enum class StopReason : std::uint8_t {
  kEndOfLog,          // every byte belonged to a valid record (or the log is empty)
  kTruncatedHeader,   // the file is shorter than its header (crash while creating it)
  kTruncatedRecord,   // the last record is cut off
  kChecksumMismatch,  // a record's bytes do not match its checksum
  kInvalidRecord,     // impossible content: length out of range, unknown type, bad name length...
};

struct ParseResult {
  std::uint64_t records = 0;         // valid records (a batch counts as one)
  std::uint64_t points = 0;          // points passed to the handler
  std::uint32_t format_version = 0;  // version in the header; 0 if there is no complete header
  std::size_t valid_bytes = 0;       // header + valid records; 0 if there is no complete header
  StopReason stop_reason = StopReason::kEndOfLog;
};

// Called once per point of every valid record, in log order. `series` points into the
// bytes being parsed and is only valid during the call.
using RecordHandler = std::function<void(std::string_view series, Point point)>;

[[nodiscard]] std::vector<std::byte> encode_file_header();

// Encodes one point write as a complete record.
// Throws std::invalid_argument for invalid input (see validate_write).
[[nodiscard]] std::vector<std::byte> encode_point_record(std::string_view series, Point point);

// Encodes many point writes as one complete batch record. Replaying it gives
// the same result as writing the points one by one, in this order.
// Throws std::invalid_argument if `points` is empty, if any point is invalid
// (the message names its index), or if the payload would exceed
// kMaxBatchPayloadBytes. Nothing is encoded then.
[[nodiscard]] std::vector<std::byte> encode_batch_record(std::span<const SeriesPoint> points);

// Calls `handler` for every point of every valid record in `log`, in order,
// and stops at the first record that is cut off or damaged. A batch is fully
// checked before any of its points is handed on. Never throws for a damaged
// tail. Throws FormatError if `log` does not start with a wattdb header of a
// version from kOldestReadableVersion to kFormatVersion.
ParseResult parse(std::span<const std::byte> log, const RecordHandler& handler);

}  // namespace wattdb::wal
