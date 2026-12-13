#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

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
  std::uint64_t records_replayed = 0;
  StopReason stop_reason = StopReason::kEndOfLog;
  bool created = false;                                 // the log did not exist and was created
  std::uint64_t discarded_bytes = 0;                    // bytes removed from the end of the log
  std::optional<std::filesystem::path> discarded_copy;  // side file holding those bytes
};

// Replays the log at `path` and prepares it for appending:
// - creates the log if it does not exist;
// - calls `handler` for every valid record, in order;
// - if the log ends in a cut-off or damaged record, copies everything from that
//   record to the end into a side file "<log name>.corrupt-<UTC milliseconds>",
//   then shortens the log to its last valid record. Nothing is thrown away
//   without a copy.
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

  [[nodiscard]] SyncMode sync_mode() const noexcept { return mode_; }

 private:
  posix::File file_;
  SyncMode mode_;
  bool failed_ = false;
};

}  // namespace wattdb::wal
