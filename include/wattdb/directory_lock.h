#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string_view>

#include "wattdb/posix_file.h"

namespace wattdb {

// Thrown when a data directory is already locked by another DirectoryLock,
// in this process or another one. Nothing in the directory was changed.
class DirectoryLockedError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// Holds an exclusive lock on a data directory for as long as it exists, so
// only one Engine at a time can use the directory.
//
// The lock is an flock() on the file LOCK in the directory. The operating
// system releases it when this object is destroyed or the process ends in
// any way (also SIGKILL), so a crash never leaves a stale lock behind.
// Local disks only: flock() is not reliable on network file systems.
class DirectoryLock {
 public:
  static constexpr std::string_view kFileName = "LOCK";

  // Takes the lock on `directory`, which must exist. Throws
  // DirectoryLockedError if the directory is already locked, std::system_error
  // on I/O errors.
  explicit DirectoryLock(const std::filesystem::path& directory);

 private:
  posix::File file_;
};

// The process id in the text of a LOCK file: decimal digits, optionally
// followed by one newline, greater than 0. nullopt for anything else
// (empty, letters, a sign, too large...).
// WHY: the id is for the error message only. It may be missing (a new holder
// has not written it yet) or stale (the process is gone); the lock itself is
// decided by flock() alone.
[[nodiscard]] std::optional<std::int64_t> parse_process_id(std::string_view text);

}  // namespace wattdb
