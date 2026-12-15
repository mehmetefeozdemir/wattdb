#pragma once

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "wattdb/directory_lock.h"
#include "wattdb/memtable.h"
#include "wattdb/point.h"
#include "wattdb/wal.h"

namespace wattdb {

struct EngineOptions {
  wal::SyncMode sync_mode = wal::SyncMode::kEveryWrite;
};

// The storage engine: every write goes to the write-ahead log first, then to
// the memtable. Opening an engine replays the log, so writes that were
// confirmed before a crash are back in the memtable.
//
// Not thread-safe. Only one Engine can use a directory at a time: a second
// Engine on the same directory (in this or another process) throws
// DirectoryLockedError (see DirectoryLock).
class Engine {
 public:
  // File name of the write-ahead log inside the data directory.
  static constexpr std::string_view kWalFileName = "wal.log";

  // Opens the database in `directory`, creating the directory if needed,
  // locks it, and replays its write-ahead log into a new memtable.
  // Throws DirectoryLockedError if another Engine has the directory open (the
  // directory is not changed then), wal::FormatError if wal.log is not a
  // wattdb log, std::system_error on I/O errors.
  explicit Engine(const std::filesystem::path& directory, EngineOptions options = {});

  // Stores one point. When this returns, the point is in the log (and, in
  // kEveryWrite mode, on disk) and in the memtable.
  // Throws std::invalid_argument for invalid input; nothing is stored then.
  // Throws std::system_error on an I/O error; the memtable is not changed,
  // and every later write fails until the engine is opened again.
  void write(std::string_view series, Point point);

  // Stores many points as one batch: one log record and, in kEveryWrite mode,
  // one fsync. Same result as calling write() for each point in order.
  // All or nothing: if any point is invalid, std::invalid_argument is thrown
  // (naming the point's index) and nothing is stored. After a crash, the
  // batch is either fully replayed or not at all. An empty batch does nothing.
  // Throws std::system_error on an I/O error, as write() does.
  void write_batch(std::span<const SeriesPoint> points);

  // Points of `series` with start <= timestamp < end, sorted by timestamp.
  [[nodiscard]] std::vector<Point> range(std::string_view series, Timestamp start,
                                         Timestamp end) const;

  [[nodiscard]] const Memtable& memtable() const noexcept { return memtable_; }

  // What happened to the log when the engine was opened.
  [[nodiscard]] const wal::RecoveryReport& recovery_report() const noexcept { return recovery_; }

  [[nodiscard]] const std::filesystem::path& wal_path() const noexcept { return wal_path_; }

 private:
  // WHY: members are built in the order they are declared here. The lock
  // comes first, so a second Engine stops before it reads or changes the log.
  // memtable_ must exist before recovery_ (which replays the log into it),
  // and the log must be recovered before writer_ opens it for appending.
  std::filesystem::path wal_path_;
  DirectoryLock lock_;
  Memtable memtable_;
  wal::RecoveryReport recovery_;
  wal::Writer writer_;
};

}  // namespace wattdb
