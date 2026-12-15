#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "wattdb/point.h"
#include "wattdb/posix_file.h"
#include "wattdb/wal_format.h"

namespace wattdb::wal {

// When appended records are forced from the operating system's memory to disk.
enum class SyncMode : std::uint8_t {
  kEveryWrite,  // fsync after every record: a confirmed write survives a power loss (default)
  kNone,        // never fsync: survives a program crash only; for tests and benchmarks
};

// What recover() found and did.
struct RecoveryReport {
  std::uint64_t records_replayed = 0;  // a batch counts as one record
  std::uint64_t points_replayed = 0;
  StopReason stop_reason = StopReason::kEndOfLog;
  bool created = false;                                 // the log did not exist and was created
  std::uint64_t discarded_bytes = 0;                    // bytes removed from the end of the log
  std::optional<std::filesystem::path> discarded_copy;  // side file holding those bytes
  bool upgraded =
      false;  // the header said an older format version and was changed to the current one
};

// Replays the log at `path` and prepares it for appending:
// - creates the log if it does not exist;
// - calls `handler` for every valid record, in order;
// - if the log ends in a cut-off or damaged record, copies everything from that
//   record to the end into a side file "<log name>.corrupt-<UTC milliseconds>",
//   then shortens the log to its last valid record. Nothing is thrown away
//   without a copy;
// - if the header has an older format version, changes it to kFormatVersion,
//   so an older wattdb refuses the log instead of misreading new records.
// Throws FormatError if the file is not a wattdb log (the file is not changed),
// std::system_error on I/O errors.
RecoveryReport recover(const std::filesystem::path& path, const RecordHandler& handler);

// Appends records to a log that recover() has prepared. Not thread-safe.
class Writer {
 public:
  // Opens the log for appending. Throws std::system_error if that fails.
  Writer(const std::filesystem::path& path, SyncMode mode);

  // Appends one point record and, in kEveryWrite mode, fsyncs it before
  // returning.
  // Throws std::invalid_argument for invalid input; nothing is written then.
  // Throws std::system_error on an I/O error; after that, every further
  // append throws std::runtime_error until the log is recovered again.
  void append(std::string_view series, Point point);

  // Appends all points as one batch record with one write and, in
  // kEveryWrite mode, one fsync. All or nothing: one invalid point throws
  // std::invalid_argument and nothing is written. An empty batch writes
  // nothing. I/O errors are handled as in append().
  void append_batch(std::span<const SeriesPoint> points);

  [[nodiscard]] SyncMode sync_mode() const noexcept { return mode_; }

 private:
  void throw_if_failed() const;
  void write_record(const std::vector<std::byte>& record);

  posix::File file_;
  SyncMode mode_;
  bool failed_ = false;
};

}  // namespace wattdb::wal
