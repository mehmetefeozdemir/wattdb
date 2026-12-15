#include "wattdb/wal.h"

#include <fcntl.h>

#include <chrono>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace wattdb::wal {
namespace {

// How many numbered names ("-1", "-2", ...) to try if a side file name is taken.
constexpr int kMaxSideFileAttempts = 100;

std::filesystem::path parent_directory(const std::filesystem::path& path) {
  const auto parent = path.parent_path();
  return parent.empty() ? std::filesystem::path(".") : parent;
}

void write_header(const posix::File& file) {
  posix::write_all_at(file, encode_file_header(), 0);
  posix::sync(file);
}

// Creates a new, empty side file next to the log and returns it with its path.
// WHY: O_EXCL makes open() fail if the name exists, so an older side file is
// never overwritten.
std::pair<posix::File, std::filesystem::path> create_side_file(
    const std::filesystem::path& log_path) {
  const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
  const std::string base = log_path.filename().string() + ".corrupt-" + std::to_string(now_ms);
  for (int attempt = 0; attempt < kMaxSideFileAttempts; ++attempt) {
    const std::string name = attempt == 0 ? base : base + "-" + std::to_string(attempt);
    const auto side_path = parent_directory(log_path) / name;
    try {
      return {posix::open_file(side_path, O_WRONLY | O_CREAT | O_EXCL), side_path};
    } catch (const std::system_error& error) {
      if (error.code() != std::errc::file_exists) {
        throw;
      }
    }
  }
  throw std::runtime_error("no free name for a side file next to " + log_path.string());
}

// Copies `bytes` into a new side file and makes the copy durable.
std::filesystem::path save_discarded_bytes(const std::filesystem::path& log_path,
                                           std::span<const std::byte> bytes) {
  auto [side_file, side_path] = create_side_file(log_path);
  posix::write_all(side_file, bytes);
  posix::sync(side_file);
  posix::sync_directory(parent_directory(log_path));
  return side_path;
}

}  // namespace

RecoveryReport recover(const std::filesystem::path& path, const RecordHandler& handler) {
  RecoveryReport report;

  posix::File file = posix::open_if_exists(path, O_RDWR);
  if (!file.is_open()) {
    file = posix::open_file(path, O_RDWR | O_CREAT | O_EXCL);
    write_header(file);
    // WHY: a file's name lives in its directory. Without syncing the directory,
    // a power loss could make the new log disappear even though its contents
    // were synced.
    posix::sync_directory(parent_directory(path));
    report.created = true;
    return report;
  }

  const std::vector<std::byte> contents = posix::read_all(file);
  const ParseResult parsed = parse(contents, handler);
  report.records_replayed = parsed.records;
  report.points_replayed = parsed.points;
  report.stop_reason = parsed.stop_reason;

  if (parsed.valid_bytes < contents.size()) {
    const auto discarded = std::span(contents).subspan(parsed.valid_bytes);
    // WHY: copy first, shorten second. If the program crashes in between, the
    // next start finds the same bad tail and copies it again: a duplicate side
    // file at worst, but no bytes are ever lost.
    report.discarded_copy = save_discarded_bytes(path, discarded);
    report.discarded_bytes = discarded.size();
    posix::truncate(file, parsed.valid_bytes);
    posix::sync(file);
  }

  if (parsed.format_version != 0 && parsed.format_version < kFormatVersion) {
    // WHY: change the header before anything new is appended. An older wattdb
    // then refuses this log with FormatError, instead of taking a batch record
    // for damage and cutting it off. Only the 4 version bytes change, inside
    // the first disk sector.
    write_header(file);
    report.upgraded = true;
  }

  if (parsed.valid_bytes == 0) {
    // Empty file, or even the header was cut off: the crash happened while
    // the log was being created, so no write was ever confirmed. Start fresh.
    write_header(file);
    posix::sync_directory(parent_directory(path));
  }
  return report;
}

Writer::Writer(const std::filesystem::path& path, SyncMode mode)
    : file_(posix::open_file(path, O_WRONLY | O_APPEND)), mode_(mode) {}

void Writer::append(std::string_view series, Point point) {
  throw_if_failed();
  // Invalid input throws here, before anything is written.
  write_record(encode_point_record(series, point));
}

void Writer::append_batch(std::span<const SeriesPoint> points) {
  throw_if_failed();
  if (points.empty()) {
    return;
  }
  // Invalid input (any point) throws here, before anything is written.
  write_record(encode_batch_record(points));
}

void Writer::throw_if_failed() const {
  if (failed_) {
    throw std::runtime_error("write-ahead log stopped after an I/O error; reopen to recover");
  }
}

void Writer::write_record(const std::vector<std::byte>& record) {
  try {
    posix::write_all(file_, record);
    if (mode_ == SyncMode::kEveryWrite) {
      posix::sync(file_);
    }
  } catch (...) {
    // WHY: after a failed write or fsync the file's state is unknown: part of
    // the record may be on disk, and Linux may drop unsynced data after a
    // failed fsync, so a retry could report success for lost data
    // (PostgreSQL's "fsyncgate", 2018). The writer stops; reopening runs
    // recover(), which cleans up a cut-off tail.
    failed_ = true;
    throw;
  }
}

}  // namespace wattdb::wal
